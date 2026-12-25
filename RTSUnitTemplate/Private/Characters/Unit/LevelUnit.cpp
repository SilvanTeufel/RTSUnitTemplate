// Copyright 2023 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Characters/Unit/LevelUnit.h"
#include "Core/RTSLog.h"
#include "GameStates/UpgradeGameState.h"

#include "Core/TalentSaveGame.h"
#include "Kismet/GameplayStatics.h"
#include "Net/UnrealNetwork.h"
#include "Misc/ScopeExit.h"   // ON_SCOPE_EXIT in ApplyInvestmentEffect
#include "GameplayEffect.h"
#include "GAS/AttributeSetBase.h"

void ALevelUnit::Tick(float DeltaTime)
{
	Super::Tick(DeltaTime);

	RegenerationTimer += DeltaTime;

	if(RegenerationTimer >= RegenerationDelayTime)
	{
		RegenerationTimer = 0.f; // Always reset timer to prevent spam

		// ONLY regenerate on the server
		if(HasAuthority() && Attributes && Attributes->GetHealth() > 0)
		{
			Attributes->SetAttributeHealth(Attributes->GetHealth()+Attributes->GetHealthRegeneration());
			Attributes->SetAttributeShield(Attributes->GetShield()+Attributes->GetShieldRegeneration());
		
			if(AutoLeveling) AutoLevelUp();
		}
		//UE_LOG(LogRTSUnit, Log, TEXT("ALevelUnit LevelData.CharacterLevel: %d"), LevelData.CharacterLevel);
	}
	
}

void ALevelUnit::BeginPlay()
{
	Super::BeginPlay();
	UpdateCachedLevelString();

	// Catch-up: what the team bought long ago also applies to a unit that only joins
	// in the middle of the match. Via the timer, because the team number is often not
	// set yet here.
	if (HasAuthority())
	{
		GetWorldTimerManager().SetTimer(AttributeTreeSyncTimer, this,
			&ALevelUnit::RetrySyncAttributeTreeFromTeam, 0.5f, /*bLoop=*/true, /*FirstDelay=*/0.25f);
	}
}

void ALevelUnit::RetrySyncAttributeTreeFromTeam()
{
	--AttributeTreeSyncAttemptsLeft;

	const bool bGiveUp = (AttributeTreeSyncAttemptsLeft <= 0);
	if (TeamId >= 1 || bGiveUp)
	{
		GetWorldTimerManager().ClearTimer(AttributeTreeSyncTimer);
		if (TeamId >= 1)
		{
			SyncAttributeTreeFromTeam();
		}
		else
		{
		}
	}
}

void ALevelUnit::GetLifetimeReplicatedProps(TArray< FLifetimeProperty > & OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	
	DOREPLIFETIME(ALevelUnit, LevelData);
	DOREPLIFETIME(ALevelUnit, LevelUpData);
	DOREPLIFETIME(ALevelUnit, StaminaInvestmentEffect);
	DOREPLIFETIME(ALevelUnit, AttackPowerInvestmentEffect);
	DOREPLIFETIME(ALevelUnit, WillpowerInvestmentEffect);
	DOREPLIFETIME(ALevelUnit, HasteInvestmentEffect);
	DOREPLIFETIME(ALevelUnit, ArmorInvestmentEffect);
	DOREPLIFETIME(ALevelUnit, MagicResistanceInvestmentEffect);
	DOREPLIFETIME(ALevelUnit, CustomEffects);
	DOREPLIFETIME(ALevelUnit, UnitIndex);
	DOREPLIFETIME(ALevelUnit, AttributeTreeNodes);
}


void ALevelUnit::OnRep_LevelData(const FLevelData& OldLevelData)
{
	UpdateCachedLevelString();
	if (LevelData.CharacterLevel > OldLevelData.CharacterLevel)
	{
		LevelVisibilityCheck();
	}
}

void ALevelUnit::LevelVisibilityCheck()
{
	UpdateLevelUpTimestamp();
}

void ALevelUnit::SetUnitIndex(int32 NewIndex)
{
	UnitIndex = NewIndex;
}


void ALevelUnit::LevelUp_Implementation()
{
	//UE_LOG(LogRTSUnit, Log, TEXT("Before Level Up: Level %d, Experience %d"), LevelData.CharacterLevel, LevelData.Experience);

	if(LevelData.CharacterLevel < LevelUpData.MaxCharacterLevel && LevelData.Experience > LevelUpData.ExperiencePerLevel*LevelData.CharacterLevel)
	{
		LevelData.CharacterLevel++;
		LevelData.TalentPoints += LevelUpData.TalentPointsPerLevel; // Define TalentPointsPerLevel as appropriate
		LevelData.Experience -= LevelUpData.ExperiencePerLevel*LevelData.CharacterLevel;
		UpdateCachedLevelString();

		// The single level-up also keeps the health level - OnLevelUp is a
		// Blueprint event and can heal there too.
		const float HealthBeforeSingleLevelUp = (Attributes && !bFullHealOnLevelUp) ? Attributes->GetHealth() : -1.f;

		OnLevelUp(LevelData.CharacterLevel);
		// Trigger any additional level-up effects or logic here
		LevelVisibilityCheck();

		RestoreHealthAfterLevelUp(HealthBeforeSingleLevelUp);
	}

	//UE_LOG(LogRTSUnit, Log, TEXT("After Level Up: Level %d, Experience %d"), LevelData.CharacterLevel, LevelData.Experience);
}

void ALevelUnit::RaiseToLevel(int32 TargetLevel)
{
	if (!HasAuthority())
	{
		return;
	}
	// LevelUp() only rises with enough experience and takes it off again, so top it up before every step.
	int32 Steps = 0;
	while (LevelData.CharacterLevel < TargetLevel && Steps < 500)
	{
		LevelData.Experience = LevelUpData.ExperiencePerLevel * (LevelData.CharacterLevel + 1) + 1;
		const int32 Before = LevelData.CharacterLevel;
		AutoLevelUp();
		if (LevelData.CharacterLevel == Before)
		{
			// MaxCharacterLevel reached.
			break;
		}
		++Steps;
	}
}

void ALevelUnit::AutoLevelUp()
{
	// See bFullHealOnLevelUp: the health level is kept over the WHOLE level-up,
	// not only over LevelUp() - the attribute investments below it raise MaxHealth, and
	// the refill hangs exactly on that.
	const float HealthBeforeLevelUp = (Attributes && !bFullHealOnLevelUp) ? Attributes->GetHealth() : -1.f;

	LevelUp();

	for(int i = 0; i < AutolevelConfig[0]; i++)
		InvestPointIntoStamina();
	
	for(int i = 0; i < AutolevelConfig[1]; i++)
		InvestPointIntoAttackPower();
	
	for(int i = 0; i < AutolevelConfig[2]; i++)
		InvestPointIntoWillPower();
	
	for(int i = 0; i < AutolevelConfig[3]; i++)
		InvestPointIntoHaste();
	
	for(int i = 0; i < AutolevelConfig[4]; i++)
		InvestPointIntoArmor();

	for(int i = 0; i < AutolevelConfig[5]; i++)
		InvestPointIntoMagicResistance();

	RestoreHealthAfterLevelUp(HealthBeforeLevelUp);
}

void ALevelUnit::RestoreHealthAfterLevelUp(float HealthBeforeLevelUp)
{
	// Negative means: nothing to do (refill is allowed or there were no attributes).
	if (HealthBeforeLevelUp < 0.f || !Attributes)
	{
		return;
	}

	const float Restored = FMath::Min(HealthBeforeLevelUp, Attributes->GetMaxHealth());
	if (!FMath::IsNearlyEqual(Attributes->GetHealth(), Restored))
	{
		Attributes->SetAttributeHealth(Restored);
	}
}

void ALevelUnit::SetLevel(int32 CharLevel)
{
	if (CharLevel < 1) 
	{
		CharLevel = 1;  // Ensures level is not set to below 1
	}

	// Calculate the difference in levels
	int32 LevelDifference = CharLevel - LevelData.CharacterLevel;

	if (LevelDifference > 0) 
	{
		// Loop over the LevelUp function for each level gained
		for (int32 i = 0; i < LevelDifference; ++i)
		{
			LevelUp();
		}
	}
}

void ALevelUnit::InvestPointIntoStamina()
{
	if (LevelData.TalentPoints > 0 && StaminaInvestmentEffect && Attributes->GetStamina() < LevelUpData.MaxTalentsPerStat)
	{
		ApplyInvestmentEffect(StaminaInvestmentEffect);
		--LevelData.TalentPoints; // Deduct a talent point
		LevelData.UsedTalentPoints++;
	}
	
}

void ALevelUnit::InvestPointIntoAttackPower()
{
	if (LevelData.TalentPoints > 0 && AttackPowerInvestmentEffect && Attributes->GetAttackPower() < LevelUpData.MaxTalentsPerStat)
	{
		ApplyInvestmentEffect(AttackPowerInvestmentEffect);
		--LevelData.TalentPoints; // Deduct a talent point
		LevelData.UsedTalentPoints++;
	}
}


void ALevelUnit::InvestPointIntoWillPower()
{
	if (LevelData.TalentPoints > 0 && WillpowerInvestmentEffect && Attributes->GetWillpower() < LevelUpData.MaxTalentsPerStat)
	{
		ApplyInvestmentEffect(WillpowerInvestmentEffect);
		--LevelData.TalentPoints; // Deduct a talent point
		LevelData.UsedTalentPoints++;
	}
}

void ALevelUnit::InvestPointIntoHaste()
{
	if (LevelData.TalentPoints > 0 && HasteInvestmentEffect && Attributes->GetHaste() < LevelUpData.MaxTalentsPerStat)
	{
		ApplyInvestmentEffect(HasteInvestmentEffect);
		--LevelData.TalentPoints; // Deduct a talent point
		LevelData.UsedTalentPoints++;
	}
}

void ALevelUnit::InvestPointIntoArmor()
{
	if (LevelData.TalentPoints > 0 && ArmorInvestmentEffect && Attributes->GetArmor() < LevelUpData.MaxTalentsPerStat)
	{
		ApplyInvestmentEffect(ArmorInvestmentEffect);
		--LevelData.TalentPoints; // Deduct a talent point
		LevelData.UsedTalentPoints++;
	}
}

void ALevelUnit::InvestPointIntoMagicResistance()
{
	if (LevelData.TalentPoints > 0 && MagicResistanceInvestmentEffect && Attributes->GetMagicResistance() < LevelUpData.MaxTalentsPerStat)
	{
		ApplyInvestmentEffect(MagicResistanceInvestmentEffect);
		--LevelData.TalentPoints; // Deduct a talent point
		LevelData.UsedTalentPoints++;
	}
}


void ALevelUnit::ResetTalents()
{
	LevelData.TalentPoints = LevelData.TalentPoints+LevelData.UsedTalentPoints;
	LevelData.UsedTalentPoints = 0;
	//InitializeAttributes();
	
	Attributes->SetStamina(0);
	Attributes->SetMaxHealth(Attributes->GetBaseHealth());
	Attributes->SetAttackPower(0);
	Attributes->SetAttackDamage(Attributes->GetBaseAttackDamage());
	Attributes->SetWillpower(0);
	Attributes->SetHaste(0);
	Attributes->SetRunSpeed(Attributes->GetBaseRunSpeed());
	Attributes->SetArmor(0);
	Attributes->SetMagicResistance(0);

	Attributes->SetHealthRegeneration(0);
	Attributes->SetShieldRegeneration(0);
}

// ---------------------------------------------------------------------------
//  Radial Attribute Tree
// ---------------------------------------------------------------------------


int32 ALevelUnit::GetAttributeTreeNodePoints(FName NodeId) const
{
	for (const FAttributeTreeNodeState& State : AttributeTreeNodes)
	{
		if (State.NodeId == NodeId)
		{
			return State.Points;
		}
	}
	return 0;
}

const FAttributeTreeNodeRow* ALevelUnit::FindAttributeTreeRow(FName NodeId) const
{
	if (!AttributeTreeDataTable || NodeId.IsNone())
	{
		return nullptr;
	}
	return AttributeTreeDataTable->FindRow<FAttributeTreeNodeRow>(NodeId, TEXT("AttributeTree"), /*bWarnIfMissing=*/false);
}

bool ALevelUnit::DoesAttributeTreeNodeMatchUnit(const FAttributeTreeNodeRow& Row) const
{
	if (!Row.UnitTag.IsValid())
	{
		return true; // untagged node -> applies to every unit
	}
	// TalentTag / UnitTags are inherited from ASpawnerUnit and identify the unit's type.
	if (TalentTag == Row.UnitTag)
	{
		return true;
	}
	return UnitTags.HasTag(Row.UnitTag);
}

bool ALevelUnit::IsAttributeTreeNodeUnlocked(FName NodeId) const
{
	const FAttributeTreeNodeRow* Row = FindAttributeTreeRow(NodeId);
	if (!Row)
	{
		return false;
	}
	if (Row->PrevId.IsNone())
	{
		return true; // root node
	}
	const FAttributeTreeNodeRow* Parent = FindAttributeTreeRow(Row->PrevId);
	if (!Parent)
	{
		return true; // dangling parent reference -> don't hard-block the node
	}
	if (!DoesAttributeTreeNodeMatchUnit(*Parent))
	{
		return true; // parent belongs to a different unit type -> it can't gate this unit's node
	}
	return GetAttributeTreeNodePoints(Row->PrevId) >= FMath::Max(1, Parent->MaxPoints);
}

bool ALevelUnit::CanInvestInAttributeTreeNode(FName NodeId) const
{
	const FAttributeTreeNodeRow* Row = FindAttributeTreeRow(NodeId);
	if (!Row)
	{
		return false;
	}
	if (!DoesAttributeTreeNodeMatchUnit(*Row))
	{
		return false; // node belongs to a different unit type
	}
	if (GetAttributeTreeNodePoints(NodeId) >= FMath::Max(1, Row->MaxPoints))
	{
		return false;
	}
	if (!IsAttributeTreeNodeUnlocked(NodeId))
	{
		return false;
	}
	// NO stock check anymore: whether it can be paid is decided by the team pot in
	// AUpgradeGameState. This function only answers "does the node fit THIS
	// unit and is it not full yet".
	return true;
}

bool ALevelUnit::HasInvestableAttributeTreeNode() const
{
	if (!AttributeTreeDataTable)
	{
		return false;
	}

	// CanInvestInAttributeTreeNode checks tag membership, node cap, unlock
	// and stock in one - so the first hit suffices here.
	for (const FName& NodeId : AttributeTreeDataTable->GetRowNames())
	{
		if (CanInvestInAttributeTreeNode(NodeId))
		{
			return true;
		}
	}
	return false;
}

bool ALevelUnit::ApplyAttributeTreeStat(EAttributeTreeStat Stat)
{
	switch (Stat)
	{
	case EAttributeTreeStat::Stamina:         InvestPointIntoStamina();         break;
	case EAttributeTreeStat::AttackPower:     InvestPointIntoAttackPower();     break;
	case EAttributeTreeStat::Willpower:       InvestPointIntoWillPower();       break;
	case EAttributeTreeStat::Haste:           InvestPointIntoHaste();           break;
	case EAttributeTreeStat::Armor:           InvestPointIntoArmor();           break;
	case EAttributeTreeStat::MagicResistance: InvestPointIntoMagicResistance(); break;
	default: return false;
	}
	return true;
}

bool ALevelUnit::ApplyAttributeTreeEffectOnly(EAttributeTreeStat Stat)
{
	if (!Attributes)
	{
		return false;
	}

	const int32 Cap = LevelUpData.MaxTalentsPerStat;

	switch (Stat)
	{
	case EAttributeTreeStat::Stamina:
		if (StaminaInvestmentEffect && Attributes->GetStamina() < Cap)
		{
			ApplyInvestmentEffect(StaminaInvestmentEffect);
			return true;
		}
		break;
	case EAttributeTreeStat::AttackPower:
		if (AttackPowerInvestmentEffect && Attributes->GetAttackPower() < Cap)
		{
			ApplyInvestmentEffect(AttackPowerInvestmentEffect);
			return true;
		}
		break;
	case EAttributeTreeStat::Willpower:
		if (WillpowerInvestmentEffect && Attributes->GetWillpower() < Cap)
		{
			ApplyInvestmentEffect(WillpowerInvestmentEffect);
			return true;
		}
		break;
	case EAttributeTreeStat::Haste:
		if (HasteInvestmentEffect && Attributes->GetHaste() < Cap)
		{
			ApplyInvestmentEffect(HasteInvestmentEffect);
			return true;
		}
		break;
	case EAttributeTreeStat::Armor:
		if (ArmorInvestmentEffect && Attributes->GetArmor() < Cap)
		{
			ApplyInvestmentEffect(ArmorInvestmentEffect);
			return true;
		}
		break;
	case EAttributeTreeStat::MagicResistance:
		if (MagicResistanceInvestmentEffect && Attributes->GetMagicResistance() < Cap)
		{
			ApplyInvestmentEffect(MagicResistanceInvestmentEffect);
			return true;
		}
		break;
	default:
		break;
	}

	return false;
}

// REMOVED on 20.09.2026: ALevelUnit::InvestInAttributeTreeNode.
//
// Investment now only happens via the team - AExtendedCameraBase::Server_InvestTeamAttributeTreeNode
// books in AUpgradeGameState and then calls ApplyAttributeTreeNodeFromTeam on every matching
// unit. A second investment path with its own stock would diverge again.
bool ALevelUnit::ApplyAttributeTreeNodeFromTeam(FName NodeId)
{
	if (!AttributeTreeDataTable || NodeId.IsNone())
	{
		return false;
	}

	const FAttributeTreeNodeRow* Row = AttributeTreeDataTable->FindRow<FAttributeTreeNodeRow>(
		NodeId, TEXT("ApplyAttributeTreeNodeFromTeam"), /*bWarnIfMissing=*/false);
	if (!Row || Row->bAutoAbilitySlot)
	{
		// An auto ability node has no attribute - the team's auto abilities (UAutoAbilitySubsystem) carry it.
		return false;
	}

	// The tag decides WHO gets the upgrade - a node without a tag applies to all.
	if (!DoesAttributeTreeNodeMatchUnit(*Row))
	{
		return false;
	}

	// Unlock is NOT checked here: the team has already paid for the node, and the
	// precondition applies to the team's tree, not to this unit. Checking again
	// here would lock out newly spawned units whose own tree is still empty.
	ApplyAttributeTreeEffectOnly(Row->Attribute);

	for (FAttributeTreeNodeState& State : AttributeTreeNodes)
	{
		if (State.NodeId == NodeId)
		{
			State.Points++;
			return true;
		}
	}

	FAttributeTreeNodeState NewState;
	NewState.NodeId = NodeId;
	NewState.Points = 1;
	AttributeTreeNodes.Add(NewState);
	return true;
}

void ALevelUnit::SyncAttributeTreeFromTeam()
{
	if (!HasAuthority() || !AttributeTreeDataTable)
	{
		return;
	}

	const UWorld* WorldPtr = GetWorld();
	AUpgradeGameState* GameStateRef = WorldPtr ? WorldPtr->GetGameState<AUpgradeGameState>() : nullptr;
	if (!GameStateRef)
	{
		return;
	}

	int32 CaughtUp = 0;
	const TArray<FAttributeTreeNodeState> TeamNodes = GameStateRef->GetTeamAttributeTreeNodes(TeamId);
	for (const FAttributeTreeNodeState& TeamNode : TeamNodes)
	{
		const int32 Missing = TeamNode.Points - GetAttributeTreeNodePoints(TeamNode.NodeId);
		for (int32 i = 0; i < Missing; ++i)
		{
			if (!ApplyAttributeTreeNodeFromTeam(TeamNode.NodeId))
			{
				break; // Tag doesn't match - neither do the remaining levels of the same node.
			}
			++CaughtUp;
		}
	}

}

void ALevelUnit::ResetAttributeTree()
{
	AttributeTreeNodes.Empty();

	// The refund lies with the team (AUpgradeGameState::ResetTeamAttributeTree) - here only
	// the effect on THIS unit is deleted.

	// ResetTalents sets the ATTRIBUTES to zero and refunds the talent points. Both belong
	// together: tree and TalentChooser write into the same attributes without it being recorded anywhere
	// which point provided which share. Whoever empties the attributes must therefore also
	// refund the talent points, otherwise they would be lost without replacement.
	ResetTalents();
}

void ALevelUnit::ResetLevel()
{
	LevelData.CharacterLevel = 1;
	UpdateCachedLevelString();
	LevelData.TalentPoints = 0;
	LevelData.UsedTalentPoints = 0;
	LevelData.Experience = 0;
	//InitializeAttributes();
	Attributes->SetStamina(0);
	Attributes->SetMaxHealth(Attributes->GetBaseHealth());
	Attributes->SetAttackPower(0);
	Attributes->SetAttackDamage(Attributes->GetBaseAttackDamage());
	Attributes->SetWillpower(0);
	Attributes->SetHaste(0);
	Attributes->SetRunSpeed(Attributes->GetBaseRunSpeed());
	Attributes->SetArmor(0);
	Attributes->SetMagicResistance(0);

	Attributes->SetHealthRegeneration(0);
	Attributes->SetShieldRegeneration(0);
}

void ALevelUnit::ApplyInvestmentEffect(const TSubclassOf<UGameplayEffect>& InvestmentEffect)
{
	if (AbilitySystemComponent && InvestmentEffect)
	{
		// See ActiveInvestments: marks the change as intended, so the health bars
		// don't react to it. The counter drops back at the end of the scope,
		// even if the effect triggers something on the way that jumps back in here.
		++ActiveInvestments;
		ON_SCOPE_EXIT { --ActiveInvestments; };

		//UE_LOG(LogRTSUnit, Warning, TEXT("ApplyTalentPointInvestmentEffect!2"));
		AbilitySystemComponent->ApplyGameplayEffectToSelf(InvestmentEffect.GetDefaultObject(), 1, AbilitySystemComponent->MakeEffectContext());

	}
}

void ALevelUnit::ApplyDamageAsEffect(float Amount)
{
	if (!AbilitySystemComponent || !HasAuthority() || Amount <= 0.f)
	{
		return;
	}
	// Same instant effect a GE_DmgEffect_* asset carries: EffectDamage is a meta attribute, negative = damage.
	// UAttributeSetBase::PostGameplayEffectExecute takes it from shield, then health, and spawns the indicator.
	UGameplayEffect* Effect = NewObject<UGameplayEffect>(GetTransientPackage(), NAME_None, RF_Transient);
	Effect->DurationPolicy = EGameplayEffectDurationType::Instant;
	FGameplayModifierInfo Modifier;
	Modifier.Attribute = UAttributeSetBase::GetEffectDamageAttribute();
	Modifier.ModifierOp = EGameplayModOp::Additive;
	Modifier.ModifierMagnitude = FScalableFloat(-Amount);
	Effect->Modifiers.Add(Modifier);
	AbilitySystemComponent->ApplyGameplayEffectToSelf(Effect, 1.f, AbilitySystemComponent->MakeEffectContext());
}


void ALevelUnit::SaveLevelDataAndAttributes(const FString& SlotName)
{
	UTalentSaveGame* SaveGameInstance = Cast<UTalentSaveGame>(UGameplayStatics::CreateSaveGameObject(UTalentSaveGame::StaticClass()));

	if (SaveGameInstance)
	{
		SaveGameInstance->LevelData = LevelData;
		SaveGameInstance->LevelUpData = LevelUpData;
		SaveGameInstance->PopulateAttributeSaveData(Attributes);
		UGameplayStatics::SaveGameToSlot(SaveGameInstance, SlotName, 0);
	}
}

void ALevelUnit::LoadLevelDataAndAttributes(const FString& SlotName)
{
	
	UTalentSaveGame* SaveGameInstance = Cast<UTalentSaveGame>(UGameplayStatics::LoadGameFromSlot(SlotName, 0));

	if (SaveGameInstance)
	{
		LevelData = SaveGameInstance->LevelData;
		UpdateCachedLevelString();
		LevelUpData = SaveGameInstance->LevelUpData;
		
		Attributes->UpdateAttributes(SaveGameInstance->AttributeSaveData);
	}
	
}

void ALevelUnit::UpdateCachedLevelString()
{
	CachedLevelString = FString::FromInt(LevelData.CharacterLevel);
}
