// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// UStartLoadoutComponent: bonuses, reinforcements, autobattler waves (split from StartLoadoutComponent.cpp, 22.12.2026 - no logic change).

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


// Test helper: every offered set gets this bonus row (name in UStartLoadoutComponent::Bonuses). Empty = drawn at random.
static TAutoConsoleVariable<FString> CVarStartLoadoutForceBonus(TEXT("RTS.StartLoadout.ForceBonus"), TEXT(""),
	TEXT("Start loadout test: name of a bonus row every offered set gets (empty = random)."));

void UStartLoadoutComponent::DrawBonuses(TArray<FStartLoadoutSetRow>& Rows) const
{
	if (!Bonuses || Bonuses->GetRowStruct() != FStartLoadoutBonusRow::StaticStruct())
	{
		return;
	}
	TArray<const FStartLoadoutBonusRow*> Pool;
	for (const TPair<FName, uint8*>& Pair : Bonuses->GetRowMap())
	{
		const FStartLoadoutBonusRow* Row = reinterpret_cast<const FStartLoadoutBonusRow*>(Pair.Value);
		if (Row && Row->Weight > 0.f && !Row->Bonus.IsEmpty())
		{
			Pool.Add(Row);
		}
	}
	const FString Forced = CVarStartLoadoutForceBonus.GetValueOnGameThread();
	const FStartLoadoutBonusRow* ForcedRow = Forced.IsEmpty() ? nullptr : Bonuses->FindRow<FStartLoadoutBonusRow>(FName(*Forced), TEXT("StartLoadout"), false);
	// Weighted, and no bonus twice on one offer while the pool lasts. A pure cooldown card stays as it is.
	for (FStartLoadoutSetRow& Set : Rows)
	{
		if (!Set.Bonus.IsEmpty() || (Set.bResetCooldowns && !Set.Army.UnitClass) || Set.AutoAbility.IsSet())
		{
			continue;
		}
		if (ForcedRow)
		{
			Set.Bonus = ForcedRow->Bonus;
			continue;
		}
		if (Pool.Num() == 0)
		{
			continue;
		}
		float Total = 0.f;
		for (const FStartLoadoutBonusRow* Row : Pool)
		{
			Total += Row->Weight;
		}
		float Roll = FMath::FRandRange(0.f, Total);
		int32 Pick = Pool.Num() - 1;
		for (int32 i = 0; i < Pool.Num(); ++i)
		{
			Roll -= Pool[i]->Weight;
			if (Roll <= 0.f)
			{
				Pick = i;
				break;
			}
		}
		Set.Bonus = Pool[Pick]->Bonus;
		Pool.RemoveAt(Pick);
	}
}

// ---------------------------------------------------------------------------------------------------------------
// Effects
// ---------------------------------------------------------------------------------------------------------------

void UStartLoadoutComponent::ApplyBonus(AUnitBase* Unit, const FStartLoadoutBonus& Bonus, bool bFresh) const
{
	UAttributeSetBase* A = Unit ? Unit->Attributes : nullptr;
	if (!A || Bonus.IsEmpty())
	{
		return;
	}
	// Like an investment: the healthbars must not take the attribute changes for damage or healing.
	++Unit->ActiveInvestments;
	ON_SCOPE_EXIT { --Unit->ActiveInvestments; };

	const float HealthShare = A->GetMaxHealth() > 0.f ? FMath::Clamp(A->GetHealth() / A->GetMaxHealth(), 0.f, 1.f) : 1.f;
	const float ShieldBefore = A->GetShield();
	const float MaxShieldBefore = A->GetMaxShield();

	if (Bonus.Levels > 0)
	{
		Unit->RaiseToLevel(Unit->LevelData.CharacterLevel + Bonus.Levels);
	}
	const int32 Cap = Unit->LevelUpData.MaxTalentsPerStat;
	for (const FStartLoadoutStatPoints& Points : Bonus.StatPoints)
	{
		TSubclassOf<UGameplayEffect> Effect;
		FGameplayAttribute Attribute;
		switch (Points.Stat)
		{
		case EAttributeTreeStat::Stamina: Effect = Unit->StaminaInvestmentEffect; Attribute = UAttributeSetBase::GetStaminaAttribute(); break;
		case EAttributeTreeStat::AttackPower: Effect = Unit->AttackPowerInvestmentEffect; Attribute = UAttributeSetBase::GetAttackPowerAttribute(); break;
		case EAttributeTreeStat::Willpower: Effect = Unit->WillpowerInvestmentEffect; Attribute = UAttributeSetBase::GetWillpowerAttribute(); break;
		case EAttributeTreeStat::Haste: Effect = Unit->HasteInvestmentEffect; Attribute = UAttributeSetBase::GetHasteAttribute(); break;
		case EAttributeTreeStat::Armor: Effect = Unit->ArmorInvestmentEffect; Attribute = UAttributeSetBase::GetArmorAttribute(); break;
		default: Effect = Unit->MagicResistanceInvestmentEffect; Attribute = UAttributeSetBase::GetMagicResistanceAttribute(); break;
		}
		for (int32 i = 0; Effect && i < Points.Points && Attribute.GetNumericValue(A) < Cap; ++i)
		{
			Unit->ApplyInvestmentEffect(Effect);
		}
	}
	if (Bonus.HealthPercent != 0.f)
	{
		const float Add = A->GetMaxHealth() * Bonus.HealthPercent / 100.f;
		A->SetMaxHealth(A->GetMaxHealth() + Add);
		A->SetBaseHealth(A->GetBaseHealth() + Add);
	}
	if (Bonus.ShieldPercent != 0.f)
	{
		A->SetMaxShield(A->GetMaxShield() + A->GetMaxHealth() * Bonus.ShieldPercent / 100.f);
	}
	if (Bonus.HealthRegenPercent != 0.f)
	{
		A->SetHealthRegeneration(A->GetHealthRegeneration() + A->GetMaxHealth() * Bonus.HealthRegenPercent / 100.f);
	}
	if (Bonus.ShieldRegenPercent != 0.f)
	{
		A->SetShieldRegeneration(A->GetShieldRegeneration() + A->GetMaxShield() * Bonus.ShieldRegenPercent / 100.f);
	}
	if (Bonus.DamagePercent != 0.f)
	{
		const float Factor = 1.f + Bonus.DamagePercent / 100.f;
		A->SetAttackDamage(A->GetAttackDamage() * Factor);
		A->SetBaseAttackDamage(A->GetBaseAttackDamage() * Factor);
	}
	if (Bonus.SpeedPercent != 0.f)
	{
		const float Factor = 1.f + Bonus.SpeedPercent / 100.f;
		A->SetRunSpeed(A->GetRunSpeed() * Factor);
		A->SetBaseRunSpeed(A->GetBaseRunSpeed() * Factor);
	}
	if (Bonus.RangePercent != 0.f)
	{
		A->SetRange(A->GetRange() * (1.f + Bonus.RangePercent / 100.f));
	}
	if (bFresh)
	{
		// A fresh unit: full health and shield (a level-up keeps the old health, see bFullHealOnLevelUp).
		A->SetHealth(A->GetMaxHealth());
		A->SetShield(A->GetMaxShield());
	}
	else
	{
		// A unit in the fight keeps its share of health; new shield comes on top.
		A->SetHealth(FMath::Max(1.f, A->GetMaxHealth() * HealthShare));
		A->SetShield(FMath::Clamp(ShieldBefore + (A->GetMaxShield() - MaxShieldBefore), 0.f, A->GetMaxShield()));
	}
}

void UStartLoadoutComponent::ApplyBonusToSpawned(const TArray<AUnitBase*>& Units, const FStartLoadoutBonus& Bonus, int32 TeamId) const
{
	if (Bonus.IsEmpty())
	{
		return;
	}
	// After the Mass setup, which resets the attributes once more (AUnitBase::RunAfterAttributeInit).
	for (AUnitBase* Unit : Units)
	{
		TWeakObjectPtr<AUnitBase> WeakUnit(Unit);
		TWeakObjectPtr<const UStartLoadoutComponent> WeakThis(this);
		const bool bLog = Unit == Units.Last();
		Unit->RunAfterAttributeInit([WeakUnit, WeakThis, Bonus, bLog, TeamId]()
		{
			AUnitBase* U = WeakUnit.Get();
			if (!U || !WeakThis.IsValid())
			{
				return;
			}
			WeakThis->ApplyBonus(U, Bonus, true);
			if (bLog && U->Attributes)
			{
				const UAttributeSetBase* A = U->Attributes;
			}
		});
	}
}

void UStartLoadoutComponent::ResetTeamCooldowns(int32 TeamId)
{
	int32 Removed = 0;
	int32 UnitsTouched = 0;
	for (TActorIterator<AUnitBase> It(GetWorld()); It; ++It)
	{
		AUnitBase* Unit = *It;
		UAbilitySystemComponent* ASC = IsValid(Unit) && Unit->TeamId == TeamId ? Unit->GetAbilitySystemComponent() : nullptr;
		if (!ASC)
		{
			continue;
		}
		const int32 Before = Removed;
		for (const FGameplayAbilitySpec& Spec : ASC->GetActivatableAbilities())
		{
			const UGameplayAbility* Ability = Spec.GetPrimaryInstance() ? Spec.GetPrimaryInstance() : Spec.Ability.Get();
			if (!Ability)
			{
				continue;
			}
			if (const FGameplayTagContainer* Tags = Ability->GetCooldownTags(); Tags && Tags->Num() > 0)
			{
				Removed += ASC->RemoveActiveEffectsWithGrantedTags(*Tags);
			}
			if (const UGameplayEffect* Cooldown = Ability->GetCooldownGameplayEffect())
			{
				FGameplayEffectQuery Query;
				Query.EffectDefinition = Cooldown->GetClass();
				Removed += ASC->RemoveActiveEffects(Query);
			}
		}
		UnitsTouched += Removed > Before ? 1 : 0;
	}
}

void UStartLoadoutComponent::ChargeSupply(AUnitBase* Unit) const
{
	AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(GetOwner());
	if (!bChargeSupply || !Unit || !ResourceGameMode || Unit->bIsBuilding || Unit->bIsConstructionUnit)
	{
		return;
	}
	// Like a level-placed unit (AUnitBase::ApplyStartupSupplyCost): billed now, handed back by ReleaseUnitSupply at death.
	const int32 Amount = Unit->StartupSupplyCost > 0 ? Unit->StartupSupplyCost : Unit->UnitSpaceNeeded;
	if (Amount <= 0)
	{
		return;
	}
	static const EResourceType AllTypes[] = {
		EResourceType::Primary, EResourceType::Secondary, EResourceType::Tertiary,
		EResourceType::Rare, EResourceType::Epic, EResourceType::Legendary };
	for (const EResourceType Type : AllTypes)
	{
		if (ResourceGameMode->IsSupplyLikeResource(Type))
		{
			ResourceGameMode->ModifyResource(Type, Unit->TeamId, -(float)Amount);
		}
	}
	Unit->ChargedSupplyAmount = Amount;
	Unit->bSupplyAmountKnown = true;
}

void UStartLoadoutComponent::ApplyReinforcements(int32 TeamId, const FStartLoadoutSetRow& Set)
{
	FVector Centre, Forward;
	float Radius = 300.f;
	if (!FindTeamAnchor(TeamId, Centre, Radius, Forward))
	{
		return;
	}
	const FVector Side(-Forward.Y, Forward.X, 0.f);
	TArray<AUnitBase*> NewUnits;
	PlaceUnits(Set.Workers, Centre + Side * (Radius + 350.f) - Forward * 300.f, Forward, TeamId, NewUnits);
	// The army goes to the player's production rally point and waits there (PatrolIdle). Before 12.12.2026 it kept the
	// class's own state and SpawnSingleUnit's untagged level waypoint - the units flew off across the map.
	const FVector ArmyAnchor = Centre + Forward * (Radius + 500.f);
	FSpawnOptions ArmyOptions;
	ArmyOptions.Waypoint = GetReinforcementWaypoint(TeamId, Centre, ArmyAnchor);
	ArmyOptions.State = ArmyOptions.Waypoint ? UnitData::PatrolIdle : UnitData::None;
	PlaceUnits(Set.Army, ArmyAnchor, Forward, TeamId, NewUnits, ArmyOptions);
	PlaceExtraArmy(Set, ArmyAnchor, Forward, TeamId, NewUnits, ArmyOptions);
	if (Set.bResetCooldowns)
	{
		ResetTeamCooldowns(TeamId);
	}
	ApplyBonusToSpawned(NewUnits, Set.Bonus, TeamId);
	if (!Set.Bonus.IsEmpty() && Active.bBonusForAllUnits)
	{
		// The whole army on the field (not buildings, not the dead).
		int32 Count = 0;
		for (TActorIterator<AUnitBase> It(GetWorld()); It; ++It)
		{
			AUnitBase* Unit = *It;
			if (!IsValid(Unit) || Unit->TeamId != TeamId || Unit->bIsBuilding || Unit->bIsConstructionUnit || Unit->IsA<ABuildingBase>()
				|| NewUnits.Contains(Unit) || Unit->GetUnitState() == UnitData::Dead || !Unit->Attributes || Unit->Attributes->GetHealth() <= 0.f)
			{
				continue;
			}
			ApplyBonus(Unit, Set.Bonus, false);
			++Count;
		}
	}
}

AWaypoint* UStartLoadoutComponent::GetReinforcementWaypoint(int32 TeamId, const FVector& Centre, const FVector& Fallback)
{
	// The player's rally point: the main base's, else the production building's closest to the base.
	AWaypoint* Best = nullptr;
	float BestDistSq = TNumericLimits<float>::Max();
	for (TActorIterator<ABuildingBase> It(GetWorld()); It; ++It)
	{
		ABuildingBase* Building = *It;
		if (!IsValid(Building) || Building->TeamId != TeamId || !Building->HasWaypoint || !IsValid(Building->NextWaypoint)
			|| Building->GetUnitState() == UnitData::Dead)
		{
			continue;
		}
		const float DistSq = Building->IsBase ? -1.f : FVector::DistSquared2D(Building->GetActorLocation(), Centre);
		if (DistSq < BestDistSq)
		{
			BestDistSq = DistSq;
			Best = Building->NextWaypoint;
		}
	}
	if (Best)
	{
		return Best;
	}

	// No rally point set: a small waypoint where the army appears, so it waits at the base.
	if (const TObjectPtr<AWaypoint>* Found = ReinforcementWaypoints.Find(TeamId); Found && IsValid(*Found))
	{
		return *Found;
	}
	FVector Ground = Fallback;
	ProjectToNav(Fallback, Ground);
	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	AWaypoint* Waypoint = GetWorld()->SpawnActor<AWaypoint>(AWaypoint::StaticClass(), FTransform(Ground + FVector(0, 0, 50.f)), Params);
	if (Waypoint)
	{
		Waypoint->PatrolCloseOffset = FVector2D(400.f, 400.f);
		ReinforcementWaypoints.Add(TeamId, Waypoint);
	}
	return Waypoint;
}

AWaypoint* UStartLoadoutComponent::GetEnemyWaypoint(int32 TeamId)
{
	if (const TObjectPtr<AWaypoint>* Found = EnemyWaypoints.Find(TeamId); Found && IsValid(*Found))
	{
		return *Found;
	}
	// The other teams' starts (their bases, if they have some).
	FVector Enemy = FVector::ZeroVector;
	int32 Count = 0;
	for (TActorIterator<APlayerStartBase> It(GetWorld()); It; ++It)
	{
		if (It->SelectableTeamId != TeamId && FindFactionForTeam(It->SelectableTeamId))
		{
			Enemy += It->GetActorLocation();
			++Count;
		}
	}
	if (Count == 0)
	{
		return nullptr;
	}
	Enemy /= Count;
	FVector Nav;
	if (ProjectToNav(Enemy, Nav))
	{
		Enemy = Nav;
	}
	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	AWaypoint* Waypoint = GetWorld()->SpawnActor<AWaypoint>(AWaypoint::StaticClass(), FTransform(Enemy + FVector(0, 0, 50.f)), Params);
	EnemyWaypoints.Add(TeamId, Waypoint);
	return Waypoint;
}

void UStartLoadoutComponent::SpawnAutobattlerWave()
{
	CollectObstacles();
	for (const TPair<int32, TArray<FStartLoadoutSetRow>>& Pair : Collected)
	{
		const int32 TeamId = Pair.Key;
		FVector Centre, Forward;
		float Radius = 300.f;
		if (!FindTeamAnchor(TeamId, Centre, Radius, Forward))
		{
			continue;
		}
		const FVector Side(-Forward.Y, Forward.X, 0.f);
		FSpawnOptions Options;
		Options.Waypoint = GetEnemyWaypoint(TeamId);
		Options.bSelectable = bAutobattlerUnitsSelectable;
		Options.State = AutobattlerUnitState;
		int32 Total = 0;
		for (int32 k = 0; k < Pair.Value.Num(); ++k)
		{
			// Every card its own block beside the others.
			const float Lane = (k % 2 == 0 ? 1.f : -1.f) * ((k + 1) / 2) * 900.f;
			TArray<AUnitBase*> Units;
			PlaceUnits(Pair.Value[k].Army, Centre + Forward * (Radius + 400.f) + Side * Lane, Forward, TeamId, Units, Options);
			PlaceExtraArmy(Pair.Value[k], Centre + Forward * (Radius + 400.f) + Side * Lane, Forward, TeamId, Units, Options);
			ApplyBonusToSpawned(Units, Pair.Value[k].Bonus, TeamId);
			Total += Units.Num();
		}
	}
}
