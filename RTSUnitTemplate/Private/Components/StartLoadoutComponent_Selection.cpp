// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// UStartLoadoutComponent: card selection flow and difficulty (split from StartLoadoutComponent.cpp, 22.12.2026 - no logic change).

#include "Components/StartLoadoutComponent.h"
#include "Core/RTSLog.h"
#include "GameModes/RTSGameModeBase.h"
#include "GameModes/ResourceGameMode.h"
#include "Components/StartLoadoutPlayerComponent.h"
#include "Widgets/StartLoadoutWidget.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "Characters/Unit/BuildingBase.h"
#include "Characters/Unit/UnitBase.h"
#include "PlayerStart/PlayerStartBase.h"
#include "Actors/WorkArea.h"
#include "Actors/Waypoint.h"
#include "AbilitySystemComponent.h"
#include "Abilities/GameplayAbility.h"
#include "Components/CapsuleComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/DataTable.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GAS/AttributeSetBase.h"
#include "HAL/IConsoleManager.h"
#include "NavigationSystem.h"
#include "TimerManager.h"
#include "GameStates/UpgradeGameState.h"
#include "GAS/AutoAbility.h"


namespace
{
	// The music (cassette) keeps playing in the selection pause - the game stands, the music does not.
	void SetSelectionPauseMusic(UWorld* World, bool bKeepPlaying)
	{
		if (!World)
		{
			return;
		}
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			if (ACameraControllerBase* PC = Cast<ACameraControllerBase>(It->Get()))
			{
				PC->Client_SetPauseMusicKeepsPlaying(bKeepPlaying);
			}
		}
	}
}

// ---------------------------------------------------------------------------------------------------------------
// Selections
// ---------------------------------------------------------------------------------------------------------------

void UStartLoadoutComponent::BeginSelection()
{
	UWorld* World = GetWorld();
	if (!bEnabled || bStarted || !World || !GetOwner()->HasAuthority())
	{
		return;
	}
	if (!bGathered)
	{
		bBeginPending = true;   // the teams are not known yet - OnControllersGathered starts it
		return;
	}
	// First the difficulty (the host chooses), then the cards.
	if (Mode == EStartLoadoutMode::StartLoadout && Difficulties.Num() > 0 && ChosenDifficulty == INDEX_NONE)
	{
		if (!bChoosingDifficulty)
		{
			OpenDifficultySelection();
		}
		return;
	}
	bStarted = true;
	if (Mode == EStartLoadoutMode::Autobattler)
	{
		OpenAutobattlerRound();
		return;
	}
	// The later rounds count from now - the match start (game time: a pause holds them back).
	for (int32 i = 0; i < ExtraRounds.Num(); ++i)
	{
		FTimerHandle Handle;
		World->GetTimerManager().SetTimer(Handle, FTimerDelegate::CreateUObject(this, &UStartLoadoutComponent::OpenExtraRound, i),
			FMath::Max(0.1f, ExtraRounds[i].AtSeconds), false);
	}
	FSelection Selection;
	Selection.Kind = ESelectionKind::Start;
	Selection.Table = CardSets;
	Selection.Offered = OfferedSets;
	Selection.Seconds = SelectionSeconds;
	Selection.Header = NSLOCTEXT("StartLoadout", "Header", "Choose your start");
	OpenSelection(Selection);
}

void UStartLoadoutComponent::OpenExtraRound(int32 Index)
{
	if (!ExtraRounds.IsValidIndex(Index))
	{
		return;
	}
	if (bSelecting)
	{
		QueuedExtraRounds.Add(Index);   // one selection at a time
		return;
	}
	const FStartLoadoutRound& Round = ExtraRounds[Index];
	FSelection Selection;
	Selection.Kind = ESelectionKind::Extra;
	Selection.Table = Round.CardSets ? Round.CardSets.Get() : CardSets.Get();
	Selection.Offered = Round.OfferedSets;
	Selection.Seconds = Round.SelectionSeconds;
	Selection.bBonusForAllUnits = Round.bBonusForAllUnits;
	Selection.Header = Round.Header;
	OpenSelection(Selection);
}

void UStartLoadoutComponent::OpenAutoAbilityRound()
{
	if (!AutoAbilityCardSets)
	{
		return;
	}
	if (bSelecting)
	{
		if (UWorld* World = GetWorld())
		{
			World->GetTimerManager().SetTimerForNextTick(FTimerDelegate::CreateUObject(this, &UStartLoadoutComponent::OpenAutoAbilityRound));
		}
		return;
	}
	FSelection Selection;
	Selection.Kind = ESelectionKind::AutoAbility;
	Selection.Table = AutoAbilityCardSets;
	Selection.Offered = AutoAbilityOfferedSets;
	Selection.Seconds = AutoAbilitySelectionSeconds;
	Selection.Header = AutoAbilityHeader;
	Selection.Hint = AutoAbilityHint;
	OpenSelection(Selection);
}

void UStartLoadoutComponent::ApplyAutoAbilityCard(int32 TeamId, const FStartLoadoutSetRow& Set)
{
	AUpgradeGameState* GameState = GetWorld() ? GetWorld()->GetGameState<AUpgradeGameState>() : nullptr;
	if (!GameState || !Set.AutoAbility.IsSet())
	{
		return;
	}
	GameState->GrantTeamAutoAbility(TeamId, Set.AutoAbility.UnitTag, Set.AutoAbility.Ability, /*bFromCard=*/true);
}

void UStartLoadoutComponent::OpenAutobattlerRound()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	if (bSelecting)
	{
		World->GetTimerManager().SetTimer(RoundTimer, this, &UStartLoadoutComponent::OpenAutobattlerRound, 1.f, false);
		return;
	}
	++AutoRound;
	FSelection Selection;
	Selection.Kind = ESelectionKind::Autobattler;
	Selection.Table = CardSets;
	Selection.Offered = OfferedSets;
	Selection.Seconds = AutobattlerSelectionSeconds;
	Selection.Header = FText::Format(NSLOCTEXT("StartLoadout", "AutobattlerHeader", "Round {0} - choose a card"), FText::AsNumber(AutoRound));
	OpenSelection(Selection);
}

void UStartLoadoutComponent::OpenSelection(const FSelection& Selection)
{
	UWorld* World = GetWorld();
	Active = Selection;
	Choices.Reset();
	LastOfferRenewed.Reset();
	Waiting.Reset();
	Offered.Reset();
	OfferedRows.Reset();
	TeamPicks.Reset();
	if (!World || !Selection.Table || Selection.Table->GetRowStruct() != FStartLoadoutSetRow::StaticStruct())
	{
		return;
	}

	// The match is decided (lost or won): no more cards on top of the end screen.
	if (const ARTSGameModeBase* GameMode = World->GetAuthGameMode<ARTSGameModeBase>(); GameMode && GameMode->IsWinLoseTriggered())
	{
		return;
	}
	{
		bool bAnyHumanStillPlaying = false;
		bool bAnyHuman = false;
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			const ACameraControllerBase* PC = Cast<ACameraControllerBase>(It->Get());
			if (PC && !PC->bIsAi)
			{
				bAnyHuman = true;
				// Out = decided, or (after the start) nothing left alive: the defeat check runs on a timer and a card
				// round opening in between paused the game on top of a lost match (19.11.2026).
				const ARTSGameModeBase* GM = World->GetAuthGameMode<ARTSGameModeBase>();
				const bool bWipedOut = Selection.Kind != ESelectionKind::Start && GM && GM->CountAliveUnitsForTeam(PC->SelectableTeamId) == 0;
				bAnyHumanStillPlaying |= !PC->bWinLoseResolved && !bWipedOut;
			}
		}
		if (bAnyHuman && !bAnyHumanStillPlaying)
		{
			return;
		}
	}

	// Alone there is no one to wait for: no countdown (bTimeLimitOnlyInMultiplayer).
	int32 Humans = 0;
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		const ACameraControllerBase* PC = Cast<ACameraControllerBase>(It->Get());
		Humans += PC && !PC->bIsAi && FindFactionForTeam(PC->SelectableTeamId) ? 1 : 0;
	}
	if (bTimeLimitOnlyInMultiplayer && Humans <= 1)
	{
		Active.Seconds = 0.f;
	}

	APlayerController* FirstHuman = nullptr;
	TSet<int32> TeamsWithPlayers;
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		ACameraControllerBase* PC = Cast<ACameraControllerBase>(It->Get());
		if (!PC)
		{
			continue;
		}
		const FStartLoadoutFaction* Faction = FindFactionForTeam(PC->SelectableTeamId);
		if (!Faction)
		{
			continue;
		}
		TeamsWithPlayers.Add(PC->SelectableTeamId);
		TArray<FName> Names;
		TArray<FStartLoadoutSetRow> Rows;
		DrawOffer(Faction->Faction, Names, Rows);
		if (Names.Num() == 0)
		{
			continue;
		}
		if (Selection.Kind == ESelectionKind::AutoAbility)
		{
			// The card text from the ability's values - halved cooldown when the team has it from the tree already.
			const AUpgradeGameState* GameState = World->GetGameState<AUpgradeGameState>();
			for (FStartLoadoutSetRow& Row : Rows)
			{
				const UAutoAbility* Ability = Row.AutoAbility.Ability ? Row.AutoAbility.Ability->GetDefaultObject<UAutoAbility>() : nullptr;
				if (Ability && Row.Description.IsEmpty())
				{
					const bool bTree = GameState && GameState->HasAutoAbilityFrom(PC->SelectableTeamId, Row.AutoAbility.Ability, false);
					Row.Description = Ability->GetAutoDescription(bTree ? 0.5f : 1.f);
				}
				if (Ability && Row.Title.IsEmpty())
				{
					Row.Title = Ability->GetAutoName();
				}
			}
		}
		Offered.Add(PC, Names);
		OfferedRows.Add(PC, Rows);
		if (PC->bIsAi)
		{
			const FName Pick = Names[FMath::RandRange(0, Names.Num() - 1)];
			Choices.Add(PC, Pick);
			continue;
		}
		UStartLoadoutPlayerComponent* Line = UStartLoadoutPlayerComponent::FindOrAdd(PC);
		if (!Line)
		{
			continue;
		}
		Waiting.Add(PC);
		FirstHuman = FirstHuman ? FirstHuman : PC;
		// The fixed main base card only belongs to the start selection.
		FStartLoadoutFaction Shown = *Faction;
		if (Selection.Kind != ESelectionKind::Start)
		{
			Shown.MainBase = FStartLoadoutCard();
		}
		Line->Client_OfferLoadout(WidgetClass, Shown, Names, Rows, Active.Seconds, Selection.Header, Selection.Hint);
	}

	// Autobattler teams nobody plays still take part - with a random card.
	if (Selection.Kind == ESelectionKind::Autobattler && bFillEmptyTeams)
	{
		for (const FStartLoadoutFaction& Faction : Factions)
		{
			for (const int32 TeamId : Faction.TeamIds)
			{
				if (TeamsWithPlayers.Contains(TeamId) || TeamPicks.Contains(TeamId))
				{
					continue;
				}
				TArray<FName> Names;
				TArray<FStartLoadoutSetRow> Rows;
				DrawOffer(Faction.Faction, Names, Rows);
				if (Rows.Num() > 0)
				{
					const int32 Pick = FMath::RandRange(0, Rows.Num() - 1);
					TeamPicks.Add(TeamId, Rows[Pick]);
				}
			}
		}
	}

	if (Waiting.Num() == 0)
	{
		FinishSelection(TEXT("nobody has to choose"));
		return;
	}
	bSelecting = true;
	EndTime = Active.Seconds > 0.f ? FPlatformTime::Seconds() + Active.Seconds : 0.0;
	AGameModeBase* GameMode = World->GetAuthGameMode();
	if (bPauseWhileChoosing && GameMode && FirstHuman && !World->IsPaused() && GameMode->AllowPausing(FirstHuman))
	{
		SetSelectionPauseMusic(World, true);
		bPaused = GameMode->SetPause(FirstHuman, FCanUnpause::CreateUObject(this, &UStartLoadoutComponent::CanUnpause));
	}
	// Real time: the world may stand still.
	Ticker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateWeakLambda(this, [this](float DeltaTime) { return TickSelection(DeltaTime); }), 0.25f);
}

bool UStartLoadoutComponent::CanUnpause() const
{
	return !bSelecting && !bChoosingDifficulty;
}

// ---------------------------------------------------------------------------------------------------------------
// Difficulty
// ---------------------------------------------------------------------------------------------------------------

void UStartLoadoutComponent::OpenDifficultySelection()
{
	UWorld* World = GetWorld();
	const int32 Default = Difficulties.IsValidIndex(DefaultDifficulty) ? DefaultDifficulty : Difficulties.Num() - 1;
	// The host chooses: the first human player (a listen server's own player comes first).
	ACameraControllerBase* Chooser = nullptr;
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It && !Chooser; ++It)
	{
		ACameraControllerBase* PC = Cast<ACameraControllerBase>(It->Get());
		if (PC && !PC->bIsAi && FindFactionForTeam(PC->SelectableTeamId))
		{
			Chooser = PC;
		}
	}
	UStartLoadoutPlayerComponent* Line = Chooser ? UStartLoadoutPlayerComponent::FindOrAdd(Chooser) : nullptr;
	if (!Line)
	{
		SetDifficulty(Default);
		BeginSelection();
		return;
	}
	bChoosingDifficulty = true;
	DifficultyChooser = Chooser;
	AGameModeBase* GameMode = World->GetAuthGameMode();
	if (bPauseWhileChoosing && GameMode && !World->IsPaused() && GameMode->AllowPausing(Chooser))
	{
		SetSelectionPauseMusic(World, true);
		bPaused = GameMode->SetPause(Chooser, FCanUnpause::CreateUObject(this, &UStartLoadoutComponent::CanUnpause));
	}
	const FStartLoadoutFaction* ChooserFaction = FindFactionForTeam(Chooser->SelectableTeamId);
	Line->Client_OfferDifficulty(Difficulties, Default, DifficultyHeader, ChooserFaction ? ChooserFaction->CardMaterial.Get() : nullptr);
}

void UStartLoadoutComponent::ReceiveDifficulty(APlayerController* PC, int32 Index)
{
	if (!bChoosingDifficulty || !PC || PC != DifficultyChooser.Get() || !Difficulties.IsValidIndex(Index))
	{
		return;
	}
	bChoosingDifficulty = false;
	SetDifficulty(Index);
	if (UStartLoadoutPlayerComponent* Line = PC->FindComponentByClass<UStartLoadoutPlayerComponent>())
	{
		Line->Client_EndDifficulty();
	}
	// The pause stays for the card selection; lifted here when there is no card selection after all.
	BeginSelection();
	UWorld* World = GetWorld();
	if (!bSelecting && bPaused && World && World->GetAuthGameMode())
	{
		World->GetAuthGameMode()->ClearPause();
		bPaused = false;
		SetSelectionPauseMusic(World, false);
	}
}

void UStartLoadoutComponent::SetDifficulty(int32 Index)
{
	ChosenDifficulty = Index;
	UWorld* World = GetWorld();
	HumanTeams.Reset();
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		const ACameraControllerBase* PC = Cast<ACameraControllerBase>(It->Get());
		if (PC && !PC->bIsAi)
		{
			HumanTeams.Add(PC->SelectableTeamId);
		}
	}
	const FStartLoadoutDifficulty& Level = Difficulties[Index];
	int32 Count = 0;
	for (TActorIterator<AUnitBase> It(World); It; ++It)
	{
		if (IsValid(*It) && !HumanTeams.Contains(It->TeamId))
		{
			ApplyDifficultyTo(*It);
			++Count;
		}
	}
}

float UStartLoadoutComponent::GetEnemyCountMultiplier(int32 TeamId) const
{
	if (!Difficulties.IsValidIndex(ChosenDifficulty) || HumanTeams.Contains(TeamId))
	{
		return 1.f;
	}
	return FMath::Max(0.05f, Difficulties[ChosenDifficulty].EnemyCountMultiplier);
}

bool UStartLoadoutComponent::ShouldHoldEnemyWave(int32 TeamId, int32 SpawnRowId, float LoopTime) const
{
	const UWorld* World = GetWorld();
	if (!World || !Difficulties.IsValidIndex(ChosenDifficulty) || HumanTeams.Contains(TeamId))
	{
		return false;
	}
	const FStartLoadoutDifficulty& Level = Difficulties[ChosenDifficulty];
	const float Now = World->GetTimeSeconds();
	if (Level.EnemyGraceSeconds > 0.f && SelectionEndTime >= 0.f && Now - SelectionEndTime < Level.EnemyGraceSeconds)
	{
		return true;
	}
	if (Level.EnemyWaveIntervalMultiplier > 1.f && LoopTime > 0.f)
	{
		// A small tolerance: the row's timer fires every LoopTime, so 1.5 lets every second wave through on average.
		if (const float* Last = LastEnemyWaveTime.Find(SpawnRowId))
		{
			if (Now - *Last < LoopTime * Level.EnemyWaveIntervalMultiplier - 0.05f * LoopTime)
			{
				return true;
			}
		}
	}
	LastEnemyWaveTime.Add(SpawnRowId, Now);
	return false;
}

void UStartLoadoutComponent::ApplyDifficultyTo(AUnitBase* Unit)
{
	if (!Difficulties.IsValidIndex(ChosenDifficulty) || !IsValid(Unit) || HumanTeams.Contains(Unit->TeamId) || DifficultyScaled.Contains(Unit))
	{
		return;
	}
	const FStartLoadoutDifficulty& Level = Difficulties[ChosenDifficulty];
	if (FMath::IsNearlyEqual(Level.EnemyHealthMultiplier, 1.f) && FMath::IsNearlyEqual(Level.EnemyDamageMultiplier, 1.f) && !Level.EnemyEffect)
	{
		return;
	}
	DifficultyScaled.Add(Unit);
	// After the Mass setup, which resets the attributes once more (like the start bonuses).
	TWeakObjectPtr<AUnitBase> WeakUnit(Unit);
	TWeakObjectPtr<const UStartLoadoutComponent> WeakThis(this);
	Unit->RunAfterAttributeInit([WeakUnit, WeakThis]()
	{
		if (WeakUnit.IsValid() && WeakThis.IsValid())
		{
			WeakThis->ScaleForDifficulty(WeakUnit.Get());
		}
	});
}

void UStartLoadoutComponent::ScaleForDifficulty(AUnitBase* Unit) const
{
	UAttributeSetBase* A = Unit->Attributes;
	if (!A || !Difficulties.IsValidIndex(ChosenDifficulty))
	{
		return;
	}
	const FStartLoadoutDifficulty& Level = Difficulties[ChosenDifficulty];
	// Like an investment: the healthbars must not take the attribute changes for damage or healing.
	++Unit->ActiveInvestments;
	ON_SCOPE_EXIT { --Unit->ActiveInvestments; };

	const float HealthShare = A->GetMaxHealth() > 0.f ? FMath::Clamp(A->GetHealth() / A->GetMaxHealth(), 0.f, 1.f) : 1.f;
	const float H = Level.EnemyHealthMultiplier;
	const float D = Level.EnemyDamageMultiplier;
	A->SetMaxHealth(A->GetMaxHealth() * H);
	A->SetBaseHealth(A->GetBaseHealth() * H);
	A->SetHealth(FMath::Max(1.f, A->GetMaxHealth() * HealthShare));
	A->SetAttackDamage(A->GetAttackDamage() * D);
	A->SetBaseAttackDamage(A->GetBaseAttackDamage() * D);
	if (Level.EnemyEffect)
	{
		if (UAbilitySystemComponent* ASC = Unit->GetAbilitySystemComponent())
		{
			FGameplayEffectContextHandle Context = ASC->MakeEffectContext();
			Context.AddSourceObject(Unit);
			const FGameplayEffectSpecHandle Spec = ASC->MakeOutgoingSpec(Level.EnemyEffect, 1.f, Context);
			if (Spec.IsValid())
			{
				ASC->ApplyGameplayEffectSpecToSelf(*Spec.Data.Get());
			}
		}
	}
}

void UStartLoadoutComponent::ReceiveChoice(APlayerController* PC, FName RowName)
{
	if (!bSelecting || !PC || !Waiting.Contains(PC))
	{
		return;
	}
	const TArray<FName>* Allowed = Offered.Find(PC);
	if (!Allowed || !Allowed->Contains(RowName))
	{
		return;
	}
	Choices.Add(PC, RowName);
	Waiting.Remove(PC);
	if (Waiting.Num() == 0)
	{
		FinishSelection(TEXT("everyone has chosen"));
	}
}

bool UStartLoadoutComponent::TickSelection(float DeltaTime)
{
	if (!bSelecting)
	{
		Ticker.Reset();
		return false;
	}
	// Players who left do not hold the others up.
	Waiting.RemoveAll([](const TObjectPtr<APlayerController>& PC) { return !IsValid(PC); });
	if (Waiting.Num() == 0)
	{
		Ticker.Reset();
		FinishSelection(TEXT("everyone has chosen"));
		return false;
	}
	if (EndTime > 0.0 && FPlatformTime::Seconds() >= EndTime)
	{
		Ticker.Reset();
		FinishSelection(TEXT("time is up"));
		return false;
	}
	return true;
}

void UStartLoadoutComponent::FinishSelection(const TCHAR* Reason)
{
	UWorld* World = GetWorld();
	if (Ticker.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(Ticker);
		Ticker.Reset();
	}
	// Who has not chosen gets one of his sets at random.
	for (const TObjectPtr<APlayerController>& PC : Waiting)
	{
		const TArray<FName>* Allowed = Offered.Find(PC);
		if (Allowed && Allowed->Num() > 0)
		{
			Choices.Add(PC, (*Allowed)[FMath::RandRange(0, Allowed->Num() - 1)]);
		}
	}
	Waiting.Reset();
	bSelecting = false;
	if (World && SelectionEndTime < 0.f)
	{
		SelectionEndTime = World->GetTimeSeconds();
	}
	if (bPaused && World && World->GetAuthGameMode())
	{
		World->GetAuthGameMode()->ClearPause();
		SetSelectionPauseMusic(World, false);
	}
	bPaused = false;

	CollectObstacles();
	for (const TPair<TObjectPtr<APlayerController>, FName>& Choice : Choices)
	{
		ACameraControllerBase* PC = Cast<ACameraControllerBase>(Choice.Key);
		if (!IsValid(PC))
		{
			continue;
		}
		const FStartLoadoutFaction* Faction = FindFactionForTeam(PC->SelectableTeamId);
		const FStartLoadoutSetRow* Row = FindOfferedRow(PC, Choice.Value);
		if (Faction && Row)
		{
			switch (Active.Kind)
			{
			case ESelectionKind::Start: ApplyLoadout(PC, *Faction, *Row); break;
			case ESelectionKind::Extra: ApplyReinforcements(PC->SelectableTeamId, *Row); break;
			case ESelectionKind::Autobattler: Collected.FindOrAdd(PC->SelectableTeamId).Add(*Row); break;
			case ESelectionKind::AutoAbility: ApplyAutoAbilityCard(PC->SelectableTeamId, *Row); break;
			}
		}
		if (UStartLoadoutPlayerComponent* Line = PC->bIsAi ? nullptr : PC->FindComponentByClass<UStartLoadoutPlayerComponent>())
		{
			Line->Client_EndSelection(Choice.Value);
		}
	}
	for (const TPair<int32, FStartLoadoutSetRow>& Pick : TeamPicks)
	{
		Collected.FindOrAdd(Pick.Key).Add(Pick.Value);
	}
	Choices.Reset();
	Offered.Reset();
	OfferedRows.Reset();
	TeamPicks.Reset();

	if (Active.Kind == ESelectionKind::Autobattler && World)
	{
		SpawnAutobattlerWave();
		World->GetTimerManager().SetTimer(RoundTimer, this, &UStartLoadoutComponent::OpenAutobattlerRound, AutobattlerRoundSeconds, false);
	}
	// After the start cards and after every reinforcement round: the auto ability cards. The queued rounds wait
	// for them (OpenAutoAbilityRound's own FinishSelection opens the next one).
	const bool bAutoAbilityNext = (Active.Kind == ESelectionKind::Start || Active.Kind == ESelectionKind::Extra) && AutoAbilityCardSets && World;
	if (bAutoAbilityNext)
	{
		World->GetTimerManager().SetTimerForNextTick(FTimerDelegate::CreateUObject(this, &UStartLoadoutComponent::OpenAutoAbilityRound));
	}
	else if (QueuedExtraRounds.Num() > 0 && World)
	{
		const int32 Next = QueuedExtraRounds[0];
		QueuedExtraRounds.RemoveAt(0);
		World->GetTimerManager().SetTimerForNextTick(FTimerDelegate::CreateUObject(this, &UStartLoadoutComponent::OpenExtraRound, Next));
	}
}

const FStartLoadoutSetRow* UStartLoadoutComponent::FindOfferedRow(APlayerController* PC, FName RowName) const
{
	const TArray<FName>* Names = Offered.Find(PC);
	const TArray<FStartLoadoutSetRow>* Rows = OfferedRows.Find(PC);
	const int32 Index = Names ? Names->IndexOfByKey(RowName) : INDEX_NONE;
	if (Rows && Rows->IsValidIndex(Index))
	{
		return &(*Rows)[Index];
	}
	return Active.Table ? Active.Table->FindRow<FStartLoadoutSetRow>(RowName, TEXT("StartLoadout"), false) : nullptr;
}
