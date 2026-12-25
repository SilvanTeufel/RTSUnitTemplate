// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AUnitBase: spawning units from data sets (split from UnitBase.cpp, 22.12.2026 - no logic change).

#include "Characters/Unit/UnitBase.h"
#include "Core/RTSLog.h"
#include "System/DeathVFXBudgetSubsystem.h"
#include "Actors/LevelVFXSettingsActor.h"
#include "NiagaraFunctionLibrary.h"
#include "NiagaraSystem.h"
#include "Components/DecalComponent.h"
#include "Core/RTSSupplyMeasurement.h"
#include "GameModes/ResourceGameMode.h"
#include "Actors/EffectArea.h"
#include "Actors/AreaDecalComponent.h"
#include "Characters/Unit/BuildingBase.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "Actors/Waypoint.h"
#include "GAS/AttributeSetBase.h"
#include "AbilitySystemComponent.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "AIController.h"
#include "NavCollision.h"
#include "Widgets/UnitBaseHealthBar.h"
#include "Components/CapsuleComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Actors/Projectile.h"
#include "Hud/HUDBase.h"
#include "Kismet/GameplayStatics.h"
#include "Components/SkeletalMeshComponent.h"
#include "Controller/PlayerController/ControllerBase.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameModes/RTSGameModeBase.h"
#include "NavFilters/NavigationQueryFilter.h"
#include "System/LogisticsSubsystem.h"
#include "Navigation/CrowdAgentInterface.h"
#include "Navigation/CrowdManager.h"
#include "NavModifierComponent.h"
#include "NavAreas/NavArea_Obstacle.h"
#include "NavMesh/RecastNavMesh.h"
#include "System/RTSBuildingGapSubsystem.h"
#include "Components/BoxComponent.h"
#include "Core/CollisionUtils.h"
#include "Net/UnrealNetwork.h"
#include "Widgets/UnitTimerWidget.h"
#include "Mass/Replication/UnitRegistryReplicator.h"
#include "Widgets/SquadHealthBar.h"
#include "EngineUtils.h"
#include "System/PlayerTeamSubsystem.h"
#include "Components/AudioComponent.h"
#include "NiagaraComponent.h"
#include <climits>
#include "Mass/Projectile/ProjectileVisualManager.h"
#include "MassCommonFragments.h"
#include "MassEntitySubsystem.h"
#include "MassEntityManager.h"
#include "Mass/UnitMassTag.h"
#include "Core/RTSDeathBlast.h"
#include "Mass/MassActorBindingComponent.h"
#include "MassSignalSubsystem.h"
#include "Mass/Signals/MySignals.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Characters/Unit/GASUnit.h"
#include "Mass/MassUnitVisualFragments.h"
#include "Mass/Replication/ReplicationSettings.h"
#include "MassReplicationFragments.h"
#include "System/AutoAbilitySubsystem.h"


// ------------------------------------------------------------------------------------------------
// Switch for the spawn safeguard. 1 = on (default), 0 = off as before 29.08.2026.
//
// Only for re-measuring: without a comparison value "no unit outside the navmesh" says nothing,
// because it may have been zero before too. With the switch the same build can be measured
// both ways without rebuilding. Pass it to a match: -dpcvars=rts.spawn.navsicherung=0
// ------------------------------------------------------------------------------------------------
static TAutoConsoleVariable<int32> CVarRTSSpawnNavBackup(
	TEXT("rts.spawn.navsicherung"),
	1,
	TEXT("1 = Spawnstellen auf das Navigationsnetz ziehen (Vorgabe), 0 = alter Stand ohne Absicherung."),
	ECVF_Default);


TArray<AUnitBase*> AUnitBase::SpawnUnitsFromParameters(
TSubclassOf<class AUnitBase> UnitBaseClass, UMaterialInstance* Material, USkeletalMesh* CharacterMesh, FRotator HostMeshRotation, FVector Location,
TEnumAsByte<UnitData::EState> UState,
TEnumAsByte<UnitData::EState> UStatePlaceholder,
int NewTeamId, FBuildingCost UsedConstructionCost, AWaypoint* Waypoint, int UnitCount, bool SummonContinuously, bool SpawnAsSquad, bool UseSummonDataSet, bool bSelectable,
bool bDoGroundTrace, float WaypointDirectionOffset, FVector OffsetLocation)
{
	TArray<AUnitBase*> SpawnedUnits;

	if (!IsValid(this))
	{
		return SpawnedUnits;
	}

	FVector BaseSpawnLocation = Location + OffsetLocation;

	// --------------------------------------------------------------------------------------------
	// Spawn direction: the offset away from the spawner was so far ONLY set when a valid
	// waypoint existed. But the AI builds without a waypoint - GA_BuildUnit_Parent passes 0 there -,
	// so the offset never applied for it and the unit appeared practically on the building.
	// Exactly there the building punches a hole in the navmesh: the unit stands outside
	// the walkable area, every path search fails, and the recovery helper
	// (UUnitSoftAvoidanceProcessor) does not apply because its own projection in the middle of the hole
	// fails too - there it only removes the marker and sets no force.
	// The result was a worker getting stuck at the building right after spawning.
	//
	// There is now always a direction: the waypoint if present, otherwise the spawner's view
	// direction, as a last resort +X. So the offset can never drop out.
	// --------------------------------------------------------------------------------------------
	const bool bSpawnGuard = CVarRTSSpawnNavBackup.GetValueOnAnyThread() != 0;

	if (WaypointDirectionOffset > 0.f && (bSpawnGuard || (Waypoint && IsValid(Waypoint))))
	{
		FVector Direction = FVector::ZeroVector;
		if (Waypoint && IsValid(Waypoint))
		{
			Direction = (Waypoint->GetActorLocation() - Location).GetSafeNormal2D();
		}
		if (Direction.IsNearlyZero())
		{
			Direction = GetActorForwardVector().GetSafeNormal2D();
		}
		if (Direction.IsNearlyZero())
		{
			Direction = FVector(1.f, 0.f, 0.f);
		}
		const float SpawnerRadius = GetCapsuleComponent() ? GetCapsuleComponent()->GetScaledCapsuleRadius() : 0.f;
		BaseSpawnLocation += Direction * (SpawnerRadius + WaypointDirectionOffset);
	}

	FUnitSpawnParameter SpawnParameter;
	SpawnParameter.UnitBaseClass = UnitBaseClass;
	SpawnParameter.UnitOffset = FVector3d(0.f,0.f,0.f);
	SpawnParameter.ServerMeshRotation = HostMeshRotation;
	// A rotation from the caller overrides the unit's own ServerMeshRotation. (0,0,0) is the unset Blueprint pin and
	// means "keep the class default", as for placed units - overriding with it turned every summoned unit with the
	// usual -90 mesh yaw sideways (the Kraken boss's small krakens walked sideways).
	SpawnParameter.bOverrideServerMeshRotation = !HostMeshRotation.IsNearlyZero();
	SpawnParameter.State = UState;
	SpawnParameter.StatePlaceholder = UStatePlaceholder;
	SpawnParameter.Material = Material;
	SpawnParameter.CharacterMesh = CharacterMesh;
	SpawnParameter.ConstructionCost = UsedConstructionCost;
	// Waypointspawn
	
	if (!SpawnParameter.UnitBaseClass) return SpawnedUnits;
		
	ARTSGameModeBase* GameMode = Cast<ARTSGameModeBase>(GetWorld()->GetAuthGameMode());
	
	if(!GameMode) return SpawnedUnits;

	int32 SharedSquadId = 0;
	if (SpawnAsSquad)
	{
		GameMode->HighestSquadId++;
		SharedSquadId = GameMode->HighestSquadId;
	}

	// Spawn distance: the capsule radius of the class to spawn, doubled, plus 10.
	//
	// Before, `FinalSpawnLocation` did NOT depend on `i` - `UnitOffset` is (0,0,0) and
	// was never changed in the loop. So all units of a batch appeared exactly
	// on the same point. The distance was not too small, it was zero. Only
	// `AdjustIfPossibleButAlwaysSpawn` and separation then pushed them apart - exactly the
	// observed repulsion. That can also push units onto adjacent geometry, which
	// matches the finding from #111 (workers 330-481 units above the walkable surface).
	float SpawnSpacing = 100.f;
	if (UnitBaseClass)
	{
		if (const AUnitBase* DefaultUnit = UnitBaseClass->GetDefaultObject<AUnitBase>())
		{
			if (const UCapsuleComponent* Capsule = DefaultUnit->GetCapsuleComponent())
			{
				SpawnSpacing = Capsule->GetScaledCapsuleRadius() * 2.f + 10.f;
			}
		}
	}

	// Ring-shaped distribution: the first unit in the center, then rings with 6*Ring
	// slots at distance Ring*SpawnSpacing. This way every neighbor - within the ring
	// as well as between two rings - is at least SpawnSpacing away, and the group grows
	// compactly outward instead of in a long row.
	auto RingOffset = [SpawnSpacing](int32 Index) -> FVector
	{
		if (Index <= 0) return FVector::ZeroVector;
		int32 Ring = 1;
		int32 First = 1;              // first index of this ring
		while (Index >= First + 6 * Ring)
		{
			First += 6 * Ring;
			++Ring;
		}
		const int32 SlotInRing = Index - First;
		const int32 SlotsInRing = 6 * Ring;
		const float AngleValue = (2.f * PI * SlotInRing) / SlotsInRing;
		const float Radius = Ring * SpawnSpacing;
		return FVector(FMath::Cos(AngleValue) * Radius, FMath::Sin(AngleValue) * Radius, 0.f);
	};

	// --------------------------------------------------------------------------------------------
	// Safeguard for each individual spawn spot: the point must lie on the navmesh.
	//
	// So far the computed spot was used unchecked. But it can lie in the hole a
	// building punches in the navmesh - for ring slot 0 even inevitably when no offset applied.
	// A unit standing there finds no path and is not caught by the recovery helper.
	//
	// Procedure: first project at the desired point; if that fails or the projection lands in
	// a blocked area (NavArea_Obstacle, e.g. building footprint), keep searching outward in rings.
	// If nothing is found at all, the desired point stays - spawning always happens,
	// a unit must not be lost just because the map is unclear at that spot.
	// --------------------------------------------------------------------------------------------
	UNavigationSystemV1* SpawnNavSystem = UNavigationSystemV1::GetCurrent(GetWorld());

	auto IsWalkable = [](UNavigationSystemV1* Nav, const FNavLocation& CandidateEntry) -> bool
	{
		if (!Nav) return false;
		if (const ARecastNavMesh* Recast = Cast<ARecastNavMesh>(Nav->GetNavDataForProps(FNavAgentProperties())))
		{
			const uint32 AreaID = Recast->GetPolyAreaID(CandidateEntry.NodeRef);
			const UClass* AreaClass = Recast->GetAreaClass(AreaID);
			if (AreaClass && AreaClass->IsChildOf(UNavArea_Obstacle::StaticClass()))
			{
				return false;
			}
		}
		return true;
	};

	auto SnapToWalkableGround = [&](const FVector& Desired, bool& bWasFound) -> FVector
	{
		bWasFound = false;
		if (!SpawnNavSystem) return Desired;
		if (CVarRTSSpawnNavBackup.GetValueOnAnyThread() == 0) return Desired;   // Vergleichsmessung

		const float Width = FMath::Max(200.f, SpawnSpacing * 2.f);
		const FVector SearchBox(Width, Width, 500.f);

		FNavLocation TraceHit;
		if (SpawnNavSystem->ProjectPointToNavigation(Desired, TraceHit, SearchBox) && IsWalkable(SpawnNavSystem, TraceHit))
		{
			bWasFound = true;
			return TraceHit.Location;
		}

		// Ring-shaped outward: the radii also cover large main buildings.
		static const float Radii[] = { 200.f, 400.f, 800.f, 1600.f };
		static const int32 Segments = 12;
		for (float R : Radii)
		{
			for (int32 Segment = 0; Segment < Segments; ++Segment)
			{
				const float AngleValue = (2.f * PI * Segment) / Segments;
				const FVector CandidateEntry = Desired + FVector(FMath::Cos(AngleValue) * R, FMath::Sin(AngleValue) * R, 0.f);
				FNavLocation CandidateNav;
				if (SpawnNavSystem->ProjectPointToNavigation(CandidateEntry, CandidateNav, SearchBox) && IsWalkable(SpawnNavSystem, CandidateNav))
				{
					bWasFound = true;
					return CandidateNav.Location;
				}
			}
		}
		return Desired;
	};

	for(int i = 0; i < UnitCount; i++)
	{
		FTransform UnitTransform;

		FVector FinalSpawnLocation = BaseSpawnLocation + (FVector)SpawnParameter.UnitOffset + RingOffset(i);

		// First pull onto walkable ground, then determine the height.
		bool bOnNavMesh = false;
		const FVector DesiredSpot = FinalSpawnLocation;
		FinalSpawnLocation = SnapToWalkableGround(FinalSpawnLocation, bOnNavMesh);
		const float NavHeight = FinalSpawnLocation.Z;

		// Proof line for the safeguard. Every correction over a few units is a
		// unit that would previously have landed beside the walkable area - exactly the case
		// in which a worker got stuck at the building. "no navmesh" means: the
		// ring search found nothing either, a residual risk remains there.
		{
			const float Correction = FVector::Dist2D(DesiredSpot, FinalSpawnLocation);
			// Only report if the safeguard should run at all. With
			// rts.spawn.navsicherung switched off the lambda returns immediately - then "no
			// walkable point" would only mean "not searched", and the line would mislead.
			if (!bOnNavMesh && bSpawnGuard)
			{
			}
			else if (Correction > 25.f)
			{
			}
		}

		if (bDoGroundTrace)
		{
			FHitResult HitResult;
			// Start closely above the safeguarded spot instead of 1000 above it: from far above the
			// ray hits a building roof in densely built bases and the unit appears on it.
			FVector TraceStart = FinalSpawnLocation + FVector(0.f, 0.f, 500.f);
			FVector TraceEnd = FinalSpawnLocation - FVector(0.f, 0.f, 1000.f);
			FCollisionQueryParams TraceParams(FName(TEXT("SpawnTrace")), true, this);

			if (GetWorld()->LineTraceSingleByChannel(HitResult, TraceStart, TraceEnd, ECC_Visibility, TraceParams))
			{
				float CapsuleHalfHeight = 0.f;
				if (UnitBaseClass)
				{
					if (AUnitBase* DefaultUnit = UnitBaseClass->GetDefaultObject<AUnitBase>())
					{
						if (UCapsuleComponent* Capsule = DefaultUnit->GetCapsuleComponent())
						{
							CapsuleHalfHeight = Capsule->GetScaledCapsuleHalfHeight();
						}
					}
				}
				const float TraceHeight = HitResult.Location.Z + CapsuleHalfHeight + OffsetLocation.Z;

				// If the ground hit deviates strongly from the navmesh height, it hit something other than the
				// ground (roof, annex). Then the navmesh height applies - there the unit is
				// demonstrably able to walk.
				if (bOnNavMesh && FMath::Abs(TraceHeight - (NavHeight + CapsuleHalfHeight)) > 300.f)
				{
					FinalSpawnLocation.Z = NavHeight + CapsuleHalfHeight + OffsetLocation.Z;
				}
				else
				{
					FinalSpawnLocation.Z = TraceHeight;
				}
			}
			else if (bOnNavMesh)
			{
				// No ground hit: the navmesh height is the more reliable value.
				float CapsuleHalfHeight = 0.f;
				if (UnitBaseClass)
				{
					if (AUnitBase* DefaultUnit = UnitBaseClass->GetDefaultObject<AUnitBase>())
					{
						if (UCapsuleComponent* Capsule = DefaultUnit->GetCapsuleComponent())
						{
							CapsuleHalfHeight = Capsule->GetScaledCapsuleHalfHeight();
						}
					}
				}
				FinalSpawnLocation.Z = NavHeight + CapsuleHalfHeight + OffsetLocation.Z;
			}
		}

		UnitTransform.SetLocation(FinalSpawnLocation);
		
		const auto UnitBase = Cast<AUnitBase>
			(UGameplayStatics::BeginDeferredActorSpawnFromClass
			(this, *SpawnParameter.UnitBaseClass, UnitTransform, ESpawnActorCollisionHandlingMethod::AdjustIfPossibleButAlwaysSpawn));
	
		if (UnitBase != nullptr)
		{

			if (SpawnParameter.CharacterMesh)
			{
				UnitBase->MeshAssetPath = SpawnParameter.CharacterMesh->GetPathName();
			}
		
			if (SpawnParameter.Material)
			{
				UnitBase->MeshMaterialPath = SpawnParameter.Material->GetPathName();
			}
		
			if(NewTeamId)
			{
				UnitBase->TeamId = NewTeamId;
			}

			// Rows only dictate the mesh rotation when they say so; otherwise the unit's own
			// class default stands, exactly as it does for hand-placed units.
			if (SpawnParameter.bOverrideServerMeshRotation)
			{
				UnitBase->ServerMeshRotation = SpawnParameter.ServerMeshRotation;
			}
			
			UnitBase->OnRep_MeshAssetPath();
			UnitBase->OnRep_MeshMaterialPath();
			
			UnitBase->SetMeshRotationServer();
		
			UnitBase->UnitState = SpawnParameter.State;
			UnitBase->StoredUnitState = SpawnParameter.State;
			UnitBase->UnitStatePlaceholder = SpawnParameter.StatePlaceholder;
			UnitBase->ConstructionCost = UsedConstructionCost;

			// Record what the production ability actually billed as supply, so the unit hands back
			// exactly that on death.
			//
			// Before this, the charge came from the ability's cost and the refund from the unit's
			// own UnitSpaceNeeded - two numbers that nobody keeps in step. A unit whose ability
			// charges no supply but whose Blueprint says UnitSpaceNeeded=1 refunded one point it
			// had never paid, and the used amount walked into the negative: "-55/70".
			if (AResourceGameMode* SupplyGameMode = Cast<AResourceGameMode>(GameMode))
			{
				int32 BilledSupply = 0;
				if (SupplyGameMode->IsSupplyLikeResource(EResourceType::Primary))   BilledSupply += UsedConstructionCost.PrimaryCost;
				if (SupplyGameMode->IsSupplyLikeResource(EResourceType::Secondary)) BilledSupply += UsedConstructionCost.SecondaryCost;
				if (SupplyGameMode->IsSupplyLikeResource(EResourceType::Tertiary))  BilledSupply += UsedConstructionCost.TertiaryCost;
				if (SupplyGameMode->IsSupplyLikeResource(EResourceType::Rare))      BilledSupply += UsedConstructionCost.RareCost;
				if (SupplyGameMode->IsSupplyLikeResource(EResourceType::Epic))      BilledSupply += UsedConstructionCost.EpicCost;
				if (SupplyGameMode->IsSupplyLikeResource(EResourceType::Legendary)) BilledSupply += UsedConstructionCost.LegendaryCost;

				// SPLIT across the units of this call. Payment happens ONCE per activation
				// (the Blueprint calls ModifyResourceCCost once and checks the return value),
				// but UnitCount units are spawned. Stamping the full amount onto each of them
				// returns a multiple on death - exactly that drove consumption
				// below zero. The remainder goes to the first units so that the sum
				// over the batch matches the amount paid exactly.
				const int32 GrandTotal = FMath::Max(1, UnitCount);
				const int32 PerUnit = FMath::Max(0, BilledSupply) / GrandTotal;
				const int32 Rest = FMath::Max(0, BilledSupply) % GrandTotal;
				UnitBase->ChargedSupplyAmount = PerUnit + ((i < Rest) ? 1 : 0);
				UnitBase->bSupplyAmountKnown = true;

				// From here on the unit carries the supply. Tell the producing ability that
				// it must NOT refund anymore on a later abort - otherwise the same
				// amount comes back twice (here and on the unit's death).
				//
				// Deliberately here and not in the Blueprint: this way the rule applies to every
				// production ability, including future ones, without anyone being able to forget a
				// node. ActivatedAbilityInstance is the running ability of THIS
				// producer (AGASUnit::ActivatedAbilityInstance).
				if (UGameplayAbilityBase* CreatingAbility = ActivatedAbilityInstance)
				{
					CreatingAbility->MarkSupplyHandedOverToUnit();
				}

				// MEASUREMENT (25.09.2026): whether the handover arrives at all.
				//
				// Without this line "no suppressed refund" could not be told apart from
				// ActivatedAbilityInstance being empty and the lock never arming - i.e.
				// from a fix that does nothing at all. Exactly this confusion has already
				// cost time twice today.
				if (AResourceGameMode* MessGameMode = Cast<AResourceGameMode>(GameMode))
				{
					const float Consumed = MessGameMode->GetResource(UnitBase->TeamId, EResourceType::Rare);
					RTSSupplyMeasurement::Book(GetWorld(), TEXT("Uebergabe"), UnitBase->TeamId,
						(int32)EResourceType::Rare, 0.f, Consumed, Consumed,
						MessGameMode->GetMaxResource(EResourceType::Rare, UnitBase->TeamId),
						FString::Printf(TEXT("Einheit=%s Betrag=%d Ability=%s"),
							*UnitBase->GetName(), UnitBase->ChargedSupplyAmount,
							ActivatedAbilityInstance ? *ActivatedAbilityInstance->GetName() : TEXT("KEINE")));
				}
			}

			if(UnitToChase && IsValid(UnitToChase))
			{
				UnitBase->UnitToChase = UnitToChase;
				UnitBase->SetUnitState(UnitData::Chase);
			}
		
			UGameplayStatics::FinishSpawningActor(
			 Cast<AActor>(UnitBase), 
			 UnitTransform
			);
			UnitBase->ForceNetUpdate();

			UnitBase->InitializeAttributes();
			UnitBase->SquadId = (SpawnAsSquad ? SharedSquadId : 0);
			// Ensure squad healthbar setup on server right after SquadId assignment
			UnitBase->EnsureSquadHealthbarState();
			
			if(Waypoint && IsValid(Waypoint))
				UnitBase->SetWaypoint(Waypoint);

			UnitBase->ScheduleDelayedNavigationUpdate();
			// Apply selectability flag from params
			UnitBase->CanBeSelected = bSelectable;
			// Optionally set follow target to this spawner
			
			{
				int UIndex = GameMode->AddUnitIndexAndAssignToAllUnitsArray(UnitBase);
				// Only use SummonedUnitsDataSet when explicitly requested and not summoning continuously
				if (UseSummonDataSet && !SummonContinuously)
				{
					FUnitSpawnData UnitSpawnDataSet;
					UnitSpawnDataSet.Id = SpawnParameter.Id;
					UnitSpawnDataSet.UnitBase = UnitBase;
					UnitSpawnDataSet.SpawnParameter = SpawnParameter;
					SummonedUnitsDataSet.Add(UnitSpawnDataSet);
					// Remove dead entries after each spawn
					GetAliveUnitsInDataSet();
				}
			}
			
			SpawnedUnits.Add(UnitBase);
		}
	}
	
	return SpawnedUnits;
}

void AUnitBase::ApplyFollowTarget(AUnitBase* NewFollowTarget)
{
	// Delegate implementation to MassUnit base helper so logic lives in parent class
	ApplyFollowTargetForUnit(this, NewFollowTarget);
}

bool AUnitBase::IsSpawnedUnitDead(int UIndex)
{

	for (int32 i = SummonedUnitsDataSet.Num() - 1; i >= 0; --i)
	{
		FUnitSpawnData& UnitData = SummonedUnitsDataSet[i];
		// Assuming that UnitBase has a member variable UnitIndex to match with UnitIndex
		if (UnitData.UnitBase && UnitData.UnitBase->UnitIndex == UIndex)
		{
			// Assuming AUnitBase has a method or property named IsDead to check if the unit is dead
			return (UnitData.UnitBase->GetUnitState() == UnitData::Dead);
		}
	}
	
	// If no unit matches the UnitIndex, you can either return false, 
	// or handle it based on how you want to treat units that are not found
	return true;
}

void AUnitBase::SetUnitBase(int UIndex, AUnitBase* NewUnit)
{

	for (int32 i = SummonedUnitsDataSet.Num() - 1; i >= 0; --i)
	{
		FUnitSpawnData& UnitData = SummonedUnitsDataSet[i];
		// Assuming that UnitBase has a member variable UnitIndex to match with UnitIndex
		if (UnitData.UnitBase && UnitData.UnitBase->UnitIndex == UIndex)
		{
			UnitData.UnitBase->SaveAbilityAndLevelData(FString::FromInt(UnitData.UnitBase->UnitIndex));
			UnitData.UnitBase->Destroy(true);
			UnitData.UnitBase = NewUnit;
			UnitData.UnitBase->LoadAbilityAndLevelData(FString::FromInt(UnitData.UnitBase->UnitIndex));
		}
	}

	// If no unit matches the UnitIndex, you can either return false, 
	// or handle it based on how you want to treat units that are not found
}



int32 AUnitBase::GetAliveUnitsInDataSet()
{
	int32 AliveCount = 0;
	// Remove invalid or dead units
	for (int32 i = SummonedUnitsDataSet.Num() - 1; i >= 0; --i)
	{
		FUnitSpawnData& Data = SummonedUnitsDataSet[i];
		if (!IsValid(Data.UnitBase) || Data.UnitBase->GetUnitState() == UnitData::Dead)
		{
			SummonedUnitsDataSet.RemoveAt(i);
		}
	}
	// Count alive
	for (const FUnitSpawnData& Data : SummonedUnitsDataSet)
	{
		if (IsValid(Data.UnitBase) && Data.UnitBase->GetUnitState() != UnitData::Dead)
		{
			++AliveCount;
		}
	}
	return AliveCount;
}
