// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "GameStates/UpgradeGameState.h"
#include "Net/UnrealNetwork.h"
#include "EngineUtils.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "GameFramework/GameModeBase.h"
#include "HAL/PlatformTime.h"
#include "Characters/Unit/LevelUnit.h"
#include "GAS/AutoAbility.h"
#include "Engine/DataTable.h"

AUpgradeGameState::AUpgradeGameState()
{
    // Initialize the team upgrades array (empty array by default)
}

void AUpgradeGameState::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
    Super::GetLifetimeReplicatedProps(OutLifetimeProps);
    DOREPLIFETIME(AUpgradeGameState, TeamUpgradesArray);
    DOREPLIFETIME(AUpgradeGameState, TeamAttributeTrees);
    DOREPLIFETIME(AUpgradeGameState, TeamAutoAbilityGrants);
    DOREPLIFETIME(AUpgradeGameState, TreeAutoAbilityPicks);
}

void AUpgradeGameState::RequestTalentPause(ACameraControllerBase* Requester, float Seconds)
{
    UWorld* World = GetWorld();
    if (!HasAuthority() || !World || !Requester || Seconds <= 0.f)
    {
        return;
    }

    const int32 TeamId = Requester->SelectableTeamId;
    if (!bTalentPauseActive)
    {
        AGameModeBase* GameMode = World->GetAuthGameMode();
        // Schon aus dem Menue pausiert: das gehoert dem Spieler, nicht uns.
        if (!GameMode || World->IsPaused())
        {
            return;
        }
        if (!GameMode->AllowPausing(Requester))
        {
            UE_LOG(LogTemp, Warning, TEXT("[Talentpause] GameMode erlaubt keine Pause - es geht ohne weiter."));
            return;
        }
        // Angehalten wird erst nach der Vorlaufzeit (TickTalentPause) - siehe TalentPauseAudioLeadSeconds.
        const double Now = FPlatformTime::Seconds();
        const double Lead = FMath::Max(0.f, TalentPauseAudioLeadSeconds);
        bTalentPauseActive = true;
        bTalentPauseFrozen = false;
        TalentPauseRequester = Requester;
        TalentPauseFreezeTime = Now + Lead;

        // Alone there is nobody to wait for: no countdown, the pause ends when the player has chosen.
        int32 Humans = 0;
        for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
        {
            const ACameraControllerBase* PC = Cast<ACameraControllerBase>(It->Get());
            Humans += PC && !PC->bIsAi ? 1 : 0;
        }
        bTalentPauseUnlimited = bTalentPauseTimeLimitOnlyInMultiplayer && Humans <= 1;
        TalentPauseEndTime = bTalentPauseUnlimited ? TNumericLimits<double>::Max() : Now + Lead + Seconds;
        TalentPauseTicker = FTSTicker::GetCoreTicker().AddTicker(
            FTickerDelegate::CreateWeakLambda(this, [this](float DeltaTime) { return TickTalentPause(DeltaTime); }), 0.f);
    }

    TalentPauseWaitingTeams.Add(TeamId);
    // Negative = no time limit (single player); the client then shows no countdown.
    const float Remaining = bTalentPauseUnlimited ? -1.f : FMath::Max(0.f, float(TalentPauseEndTime - FPlatformTime::Seconds()));

    // Alle Spieler sehen den Countdown; den Baum oeffnen nur die Teams, die waehlen sollen.
    for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
    {
        if (ACameraControllerBase* PC = Cast<ACameraControllerBase>(It->Get()))
        {
            PC->Client_BeginTalentPause(Remaining, TalentPauseWaitingTeams.Contains(PC->SelectableTeamId));
        }
    }
    UE_LOG(LogTemp, Log, TEXT("[Talentpause] Team %d waehlt - Spiel haelt an, noch %.1f s (%d Teams warten)."),
        TeamId, Remaining, TalentPauseWaitingTeams.Num());
}

void AUpgradeGameState::NotifyTalentPauseChoice(int32 TeamId)
{
    if (!bTalentPauseActive || !TalentPauseWaitingTeams.Contains(TeamId))
    {
        return;
    }
    // Erst wenn alle Punkte vergeben sind (gemeldet 02.11.2026: der Baum ging nach dem ersten
    // von fuenf Punkten zu).
    if (TeamCanStillInvest(TeamId))
    {
        UE_LOG(LogTemp, Log, TEXT("[Talentpause] Team %d hat noch %d Punkt(e) - Pause laeuft weiter."),
            TeamId, GetTeamAttributeTreePoints(TeamId));
        return;
    }
    TalentPauseWaitingTeams.Remove(TeamId);
    if (TalentPauseWaitingTeams.Num() == 0)
    {
        EndTalentPause(TEXT("alle haben gewaehlt"));
    }
}

void AUpgradeGameState::EndTalentPause(const TCHAR* Reason)
{
    if (!bTalentPauseActive)
    {
        return;
    }
    bTalentPauseActive = false;
    const bool bWasFrozen = bTalentPauseFrozen;
    bTalentPauseFrozen = false;
    TalentPauseRequester.Reset();
    TalentPauseWaitingTeams.Reset();
    if (TalentPauseTicker.IsValid())
    {
        FTSTicker::GetCoreTicker().RemoveTicker(TalentPauseTicker);
        TalentPauseTicker.Reset();
    }

    if (UWorld* World = GetWorld())
    {
        AGameModeBase* GameMode = World->GetAuthGameMode();
        if (GameMode && bWasFrozen)
        {
            GameMode->ClearPause();
        }
        for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
        {
            if (ACameraControllerBase* PC = Cast<ACameraControllerBase>(It->Get()))
            {
                PC->Client_EndTalentPause();
            }
        }
    }
    UE_LOG(LogTemp, Log, TEXT("[Talentpause] Ende (%s) - es geht weiter."), Reason);
}

bool AUpgradeGameState::TickTalentPause(float DeltaTime)
{
    if (!bTalentPauseActive)
    {
        TalentPauseTicker.Reset();
        return false;
    }
    const double Now = FPlatformTime::Seconds();
    if (!bTalentPauseFrozen && Now >= TalentPauseFreezeTime)
    {
        UWorld* World = GetWorld();
        AGameModeBase* GameMode = World ? World->GetAuthGameMode() : nullptr;
        ACameraControllerBase* Requester = TalentPauseRequester.Get();
        if (!GameMode || !Requester
            || !GameMode->SetPause(Requester, FCanUnpause::CreateUObject(this, &AUpgradeGameState::CanUnpauseTalentPause)))
        {
            UE_LOG(LogTemp, Warning, TEXT("[Talentpause] Anhalten fehlgeschlagen - es geht ohne Pause weiter."));
            EndTalentPause(TEXT("kein SetPause"));
            return false;
        }
        bTalentPauseFrozen = true;
        UE_LOG(LogTemp, Log, TEXT("[Talentpause] Spiel angehalten."));
    }
    if (Now >= TalentPauseEndTime)
    {
        EndTalentPause(TEXT("Zeit abgelaufen"));
        return false;
    }
    return true;
}

bool AUpgradeGameState::TeamCanStillInvest(int32 TeamId) const
{
    if (GetTeamAttributeTreePoints(TeamId) <= 0)
    {
        return false;
    }
    UWorld* World = GetWorld();
    for (TActorIterator<ALevelUnit> It(World); World && It; ++It)
    {
        if (IsValid(*It) && It->TeamId == TeamId && It->HasInvestableAttributeTreeNode())
        {
            return true;
        }
    }
    return false;
}

bool AUpgradeGameState::CanUnpauseTalentPause()
{
    return !bTalentPauseActive;
}

void AUpgradeGameState::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    if (TalentPauseTicker.IsValid())
    {
        FTSTicker::GetCoreTicker().RemoveTicker(TalentPauseTicker);
        TalentPauseTicker.Reset();
    }
    bTalentPauseActive = false;
    Super::EndPlay(EndPlayReason);
}

void AUpgradeGameState::OnRep_TeamUpgrades()
{
    // Handle UI updates or gameplay reactions when TeamUpgradesArray changes
}

void AUpgradeGameState::SetTeamUpgrades(int32 TeamId, const TArray<FUpgradeStatus>& Upgrades)
{
    if (HasAuthority() && TeamId >= 1)
    {
        int32 TeamIndex = TeamId - 1;

        // Ensure the array is large enough
        if (TeamIndex >= TeamUpgradesArray.Num())
        {
            TeamUpgradesArray.SetNum(TeamIndex + 1);
        }

        TeamUpgradesArray[TeamIndex].Upgrades = Upgrades;
        TeamUpgradesArray[TeamIndex].MarkArrayDirty();
    }
}

void AUpgradeGameState::SetUpgradeResearched(int32 TeamId, int32 UpgradeIndex, bool bResearched)
{
    if (HasAuthority() && TeamId >= 1)
    {
        int32 TeamIndex = TeamId - 1;

        if (TeamIndex < TeamUpgradesArray.Num() && UpgradeIndex < TeamUpgradesArray[TeamIndex].Upgrades.Num())
        {
            TeamUpgradesArray[TeamIndex].Upgrades[UpgradeIndex].Researched = bResearched;
            TeamUpgradesArray[TeamIndex].MarkItemDirty(TeamUpgradesArray[TeamIndex].Upgrades[UpgradeIndex]);
        }
    }
}

TSubclassOf<UGameplayEffect> AUpgradeGameState::GetUpgradeInvestmentEffect(int32 TeamId, const FString& UpgradeName) const
{
    if (TeamId >= 1)
    {
        int32 TeamIndex = TeamId - 1;

        if (TeamIndex < TeamUpgradesArray.Num())
        {
            const FTeamUpgrades& TeamUpgrades = TeamUpgradesArray[TeamIndex];

            for (const FUpgradeStatus& Upgrade : TeamUpgrades.Upgrades)
            {
                if (Upgrade.Name.Equals(UpgradeName, ESearchCase::IgnoreCase))
                {
                    return Upgrade.InvestmentEffect;
                }
            }
        }
    }
    return nullptr;
}

void AUpgradeGameState::AddUpgradeToTeam(int32 TeamId, const FUpgradeStatus& Upgrade)
{
    if (HasAuthority() && TeamId >= 1)
    {
        int32 TeamIndex = TeamId - 1;

        if (TeamIndex >= TeamUpgradesArray.Num())
        {
            TeamUpgradesArray.SetNum(TeamIndex + 1);
        }

        TeamUpgradesArray[TeamIndex].Upgrades.Add(Upgrade);
        TeamUpgradesArray[TeamIndex].MarkArrayDirty();
    }
}

bool AUpgradeGameState::GetUpgradeResearchedStatus(int32 TeamId, FString UpgradeName) const
{
    if (TeamId >= 1)
    {
        int32 TeamIndex = TeamId - 1;

        if (TeamIndex < TeamUpgradesArray.Num())
        {
            for (const FUpgradeStatus& Upgrade : TeamUpgradesArray[TeamIndex].Upgrades)
            {
                if (Upgrade.Name.Equals(UpgradeName))
                {
                    return Upgrade.Researched;
                }
            }
        }
    }
    return false;
}

void AUpgradeGameState::ResearchUpgradeByName(int32 TeamId, FString UpgradeName)
{
    if (HasAuthority() && TeamId >= 1 && !UpgradeName.IsEmpty())
    {
        int32 TeamIndex = TeamId - 1;
        TeamUpgradesArray.SetNum(FMath::Max(TeamUpgradesArray.Num(), TeamIndex + 1));

        for (FUpgradeStatus& Upgrade : TeamUpgradesArray[TeamIndex].Upgrades)
        {
            if (Upgrade.Name.Equals(UpgradeName))
            {
                Upgrade.Researched = true;
                TeamUpgradesArray[TeamIndex].MarkItemDirty(Upgrade);
                return;
            }
        }

        // Not in the game mode's initial list (e.g. the research abilities' UpgradeName "UpgradeMultishot", which
        // GameplayAbilityBase::CooldownResearchName reads): add it - before, such a research was silently lost.
        FUpgradeStatus NewUpgrade;
        NewUpgrade.Name = UpgradeName;
        NewUpgrade.Researched = true;
        TeamUpgradesArray[TeamIndex].Upgrades.Add(NewUpgrade);
        TeamUpgradesArray[TeamIndex].MarkArrayDirty();
    }
}

// --------------------------------------------------------------------------
//  Attributbaum je Team
// --------------------------------------------------------------------------

void AUpgradeGameState::OnRep_TeamAttributeTrees()
{
    // Das Widget liest den Topf bei jedem Zeichnen neu; hier ist nichts zu tun.
    // Der Haken bleibt stehen, weil eine spaetere Anzeige-Aktualisierung genau hier hingehoert.
}

const FTeamAttributeTree* AUpgradeGameState::FindTeamAttributeTree(int32 TeamId) const
{
    const int32 TeamIndex = TeamId - 1;
    return TeamAttributeTrees.IsValidIndex(TeamIndex) ? &TeamAttributeTrees[TeamIndex] : nullptr;
}

FTeamAttributeTree* AUpgradeGameState::FindOrAddTeamAttributeTree(int32 TeamId)
{
    if (!HasAuthority() || TeamId < 1)
    {
        return nullptr;
    }

    const int32 TeamIndex = TeamId - 1;
    if (TeamIndex >= TeamAttributeTrees.Num())
    {
        TeamAttributeTrees.SetNum(TeamIndex + 1);
    }
    return &TeamAttributeTrees[TeamIndex];
}

void AUpgradeGameState::GrantTeamAttributeTreePoints(int32 TeamId, int32 Count)
{
    if (Count <= 0)
    {
        return;
    }
    if (FTeamAttributeTree* Tree = FindOrAddTeamAttributeTree(TeamId))
    {
        Tree->AvailablePoints += Count;
    }
}

int32 AUpgradeGameState::GetTeamAttributeTreePoints(int32 TeamId) const
{
    const FTeamAttributeTree* Tree = FindTeamAttributeTree(TeamId);
    return Tree ? Tree->AvailablePoints : 0;
}

int32 AUpgradeGameState::GetTeamUsedAttributeTreePoints(int32 TeamId) const
{
    const FTeamAttributeTree* Tree = FindTeamAttributeTree(TeamId);
    return Tree ? Tree->UsedPoints : 0;
}

int32 AUpgradeGameState::GetTeamAttributeTreeNodePoints(int32 TeamId, FName NodeId) const
{
    const FTeamAttributeTree* Tree = FindTeamAttributeTree(TeamId);
    if (!Tree)
    {
        return 0;
    }
    for (const FAttributeTreeNodeState& Node : Tree->Nodes)
    {
        if (Node.NodeId == NodeId)
        {
            return Node.Points;
        }
    }
    return 0;
}

TArray<FAttributeTreeNodeState> AUpgradeGameState::GetTeamAttributeTreeNodes(int32 TeamId) const
{
    const FTeamAttributeTree* Tree = FindTeamAttributeTree(TeamId);
    return Tree ? Tree->Nodes : TArray<FAttributeTreeNodeState>();
}

bool AUpgradeGameState::InvestTeamAttributeTreeNode(int32 TeamId, FName NodeId, int32 MaxPoints)
{
    FTeamAttributeTree* Tree = FindOrAddTeamAttributeTree(TeamId);
    if (!Tree || Tree->AvailablePoints <= 0 || NodeId.IsNone())
    {
        return false;
    }

    FAttributeTreeNodeState* Existing = nullptr;
    for (FAttributeTreeNodeState& Node : Tree->Nodes)
    {
        if (Node.NodeId == NodeId)
        {
            Existing = &Node;
            break;
        }
    }

    const int32 Current = Existing ? Existing->Points : 0;
    if (MaxPoints > 0 && Current >= MaxPoints)
    {
        return false;
    }

    if (Existing)
    {
        Existing->Points = Current + 1;
    }
    else
    {
        FAttributeTreeNodeState NewNode;
        NewNode.NodeId = NodeId;
        NewNode.Points = 1;
        Tree->Nodes.Add(NewNode);
    }

    Tree->AvailablePoints -= 1;
    Tree->UsedPoints += 1;
    return true;
}

void AUpgradeGameState::ResetTeamAttributeTree(int32 TeamId)
{
    FTeamAttributeTree* Tree = FindOrAddTeamAttributeTree(TeamId);
    if (!Tree)
    {
        return;
    }

    Tree->AvailablePoints += Tree->UsedPoints;
    Tree->UsedPoints = 0;
    Tree->Nodes.Reset();
    RemoveTreeAutoAbilities(TeamId);
}

// --------------------------------------------------------------------------
//  Automatische Faehigkeiten je Team
// --------------------------------------------------------------------------

void AUpgradeGameState::OnRep_AutoAbilities()
{
    OnAutoAbilitiesChanged.Broadcast();
}

void AUpgradeGameState::AutoAbilitiesChanged()
{
    ++AutoAbilityVersion;
    OnAutoAbilitiesChanged.Broadcast();
    ForceNetUpdate();
}

void AUpgradeGameState::GrantTeamAutoAbility(int32 TeamId, FGameplayTag UnitTag, TSubclassOf<UAutoAbility> Ability, bool bFromCard)
{
    if (!HasAuthority() || !Ability || !UnitTag.IsValid())
    {
        return;
    }
    FTeamAutoAbilityGrant* Grant = TeamAutoAbilityGrants.FindByPredicate([&](const FTeamAutoAbilityGrant& G)
    {
        return G.TeamId == TeamId && G.UnitTag == UnitTag && G.Ability == Ability;
    });
    if (!Grant)
    {
        Grant = &TeamAutoAbilityGrants.AddDefaulted_GetRef();
        Grant->TeamId = TeamId;
        Grant->UnitTag = UnitTag;
        Grant->Ability = Ability;
    }
    (bFromCard ? Grant->bFromCard : Grant->bFromTree) = true;
    UE_LOG(LogTemp, Log, TEXT("[AutoAbility] Team %d: %s for %s (%s)%s."), TeamId, *Ability->GetName(), *UnitTag.ToString(),
        bFromCard ? TEXT("card") : TEXT("attribute tree"), GetAutoAbilityCooldownMultiplier(TeamId, Ability) < 1.f ? TEXT(" - chosen twice, cooldown halved") : TEXT(""));
    AutoAbilitiesChanged();
}

void AUpgradeGameState::RemoveTreeAutoAbilities(int32 TeamId)
{
    if (!HasAuthority())
    {
        return;
    }
    bool bChanged = false;
    for (int32 i = TeamAutoAbilityGrants.Num() - 1; i >= 0; --i)
    {
        FTeamAutoAbilityGrant& Grant = TeamAutoAbilityGrants[i];
        if (Grant.TeamId == TeamId && Grant.bFromTree)
        {
            Grant.bFromTree = false;
            bChanged = true;
            if (!Grant.bFromCard)
            {
                TeamAutoAbilityGrants.RemoveAt(i);
            }
        }
    }
    if (bChanged)
    {
        AutoAbilitiesChanged();
    }
}

bool AUpgradeGameState::HasAutoAbilityFrom(int32 TeamId, TSubclassOf<UAutoAbility> Ability, bool bCard) const
{
    for (const FTeamAutoAbilityGrant& Grant : TeamAutoAbilityGrants)
    {
        if (Grant.TeamId == TeamId && Grant.Ability == Ability && (bCard ? Grant.bFromCard : Grant.bFromTree))
        {
            return true;
        }
    }
    return false;
}

float AUpgradeGameState::GetAutoAbilityCooldownMultiplier(int32 TeamId, TSubclassOf<UAutoAbility> Ability) const
{
    return Ability && HasAutoAbilityFrom(TeamId, Ability, true) && HasAutoAbilityFrom(TeamId, Ability, false) ? 0.5f : 1.f;
}

const FTreeAutoAbilityPick* AUpgradeGameState::FindTreeAutoAbilityPick(int32 TeamId, FName NodeId) const
{
    return TreeAutoAbilityPicks.FindByPredicate([&](const FTreeAutoAbilityPick& P) { return P.TeamId == TeamId && P.NodeId == NodeId; });
}

void AUpgradeGameState::EnsureTreeAutoAbilityPicks(int32 TeamId)
{
    if (!HasAuthority() || TeamId < 0 || TreePicksRolled.Contains(TeamId))
    {
        return;
    }
    const UDataTable* Table = FindTeamAttributeTreeTable(TeamId);
    if (!Table)
    {
        return;
    }
    TreePicksRolled.Add(TeamId);
    TArray<FName> RowNames = Table->GetRowNames();
    RowNames.Sort([](const FName& A, const FName& B) { return A.LexicalLess(B); });
    // Two nodes of one unit type never draw the same ability while the pool has others.
    TMap<FGameplayTag, TArray<UClass*>> Used;
    int32 Drawn = 0;
    for (const FName& RowName : RowNames)
    {
        const FAttributeTreeNodeRow* Row = Table->FindRow<FAttributeTreeNodeRow>(RowName, TEXT("EnsureTreeAutoAbilityPicks"), false);
        if (!Row || !Row->bAutoAbilitySlot || Row->AutoAbilityPool.Num() == 0 || FindTreeAutoAbilityPick(TeamId, RowName))
        {
            continue;
        }
        TArray<UClass*>& Taken = Used.FindOrAdd(Row->UnitTag);
        TArray<TSubclassOf<UAutoAbility>> Candidates;
        for (const TSubclassOf<UAutoAbility>& Ability : Row->AutoAbilityPool)
        {
            if (Ability && !Taken.Contains(Ability.Get()))
            {
                Candidates.Add(Ability);
            }
        }
        if (Candidates.Num() == 0)
        {
            Candidates = Row->AutoAbilityPool;
        }
        FTreeAutoAbilityPick& Pick = TreeAutoAbilityPicks.AddDefaulted_GetRef();
        Pick.TeamId = TeamId;
        Pick.NodeId = RowName;
        Pick.UnitTag = Row->UnitTag;
        Pick.Ability = Candidates[FMath::RandRange(0, Candidates.Num() - 1)];
        Taken.Add(Pick.Ability.Get());
        ++Drawn;
        UE_LOG(LogTemp, Log, TEXT("[AutoAbility] Team %d: tree node %s draws %s."), TeamId, *RowName.ToString(), *GetNameSafe(Pick.Ability.Get()));
    }
    if (Drawn > 0)
    {
        AutoAbilitiesChanged();
    }
}

bool AUpgradeGameState::ApplyTreeAutoAbilityNode(int32 TeamId, FName NodeId)
{
    const FTreeAutoAbilityPick* Pick = FindTreeAutoAbilityPick(TeamId, NodeId);
    if (!HasAuthority() || !Pick || !Pick->Ability)
    {
        return false;
    }
    GrantTeamAutoAbility(TeamId, Pick->UnitTag, Pick->Ability, /*bFromCard=*/false);
    return true;
}

const UDataTable* AUpgradeGameState::FindTeamAttributeTreeTable(int32 TeamId) const
{
    const UWorld* Welt = GetWorld();
    if (!Welt)
    {
        return nullptr;
    }
    for (TActorIterator<ALevelUnit> It(const_cast<UWorld*>(Welt)); It; ++It)
    {
        const ALevelUnit* Unit = *It;
        if (IsValid(Unit) && Unit->TeamId == TeamId && Unit->AttributeTreeDataTable)
        {
            return Unit->AttributeTreeDataTable;
        }
    }
    return nullptr;
}

bool AUpgradeGameState::IsTeamAttributeTreeNodeUnlocked(int32 TeamId, FName NodeId) const
{
    const UDataTable* Table = FindTeamAttributeTreeTable(TeamId);
    if (!Table)
    {
        return false;
    }

    const FAttributeTreeNodeRow* Row = Table->FindRow<FAttributeTreeNodeRow>(
        NodeId, TEXT("IsTeamAttributeTreeNodeUnlocked"), /*bWarnIfMissing=*/false);
    if (!Row)
    {
        return false;
    }
    if (Row->PrevId.IsNone())
    {
        return true; // Wurzelknoten
    }

    const FAttributeTreeNodeRow* Parent = Table->FindRow<FAttributeTreeNodeRow>(
        Row->PrevId, TEXT("IsTeamAttributeTreeNodeUnlocked"), /*bWarnIfMissing=*/false);
    if (!Parent)
    {
        return false;
    }
    return GetTeamAttributeTreeNodePoints(TeamId, Row->PrevId) >= FMath::Max(1, Parent->MaxPoints);
}
