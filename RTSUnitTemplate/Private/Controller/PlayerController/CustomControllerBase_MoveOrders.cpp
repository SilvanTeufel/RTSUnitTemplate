// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// ACustomControllerBase: move/attack-move orders, batch moves, client move prediction, waypoints, hold position (split from CustomControllerBase.cpp, 22.12.2026 - no logic change).

#include "Controller/PlayerController/CustomControllerBase.h"
#include "Core/RTSLog.h"
#include "GameModes/RTSGameModeBase.h"
#include "System/AbilityTemplateSubsystem.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "EngineUtils.h"
#include "Landscape.h"
#include "Core/RTSGround.h"
#include "Characters/Camera/ExtendedCameraBase.h"
#include "AI/RLAgent.h"
#include "MassEntitySubsystem.h"     // Needed for FMassEntityManager, UMassEntitySubsystem
#include "MassNavigationFragments.h"
#include "ProfilingDebugging/CsvProfiler.h" // Needed for the engine's FMassMoveTargetFragment
#include "MassMovementFragments.h"  // Needed for EMassMovementAction, FMassVelocityFragment
#include "MassEntityManager.h"  // For FMassEntityManager::FlushCommands
#include "MassExecutor.h"          // Provides Defer() method context typically
#include "MassCommandBuffer.h"      // Needed for FMassDeferredSetCommand, AddFragmentInstance, PushCommand
#include "MassCommonFragments.h"
#include "Mass/UnitNavigationFragments.h"  // For FUnitNavigationPathFragment reset on client prediction
#include "Core/RTSUnitUtils.h"      // IsEntityUsable - guards the fragment access in RunUnitsAndSetWaypointsMass
#include "MassReplicationFragments.h" // For FMassNetworkIDFragment
#include "Mass/Replication/RTSWorldCacheSubsystem.h" // For MarkSkipMoveForNetID
#include "NavModifierVolume.h"
#include "Actors/FogActor.h"
#include "Engine/World.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/GameViewportClient.h" // UGameViewportClient, for the drag-release focus check
#include "UnrealClient.h"              // FViewport::HasFocus
#include "Mass/Signals/MySignals.h"
#include "Mass/UnitMassTag.h"
#include "Mass/Formation/UnitFormationSubsystem.h"
#include "Actors/MinimapActor.h"
#include "Actors/EffectArea.h"
#include "Characters/Unit/BuildingBase.h"
#include "NavigationSystem.h"
#include "NavFilters/NavigationQueryFilter.h"
#include "NavAreas/NavArea_Null.h"
#include "NavAreas/NavArea_Obstacle.h"
#include "NavMesh/RecastNavMesh.h"
#include "System/PlayerTeamSubsystem.h"
#include "System/LogisticsSubsystem.h"
#include "TimerManager.h"
#include "Templates/Function.h"
#include "GAS/GameplayAbilityBase.h"
#include "AbilitySystemComponent.h"
#include "Characters/Unit/UnitBase.h"
#include "Characters/Unit/SpeakingUnit.h"
#include "System/UnitVisualManager.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "GameplayTagContainer.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "Characters/Unit/GASUnit.h"
#include "Actors/WorkArea.h"
#include "GAS/AttributeSetBase.h"
#include "Blueprint/UserWidget.h"
#include "Framework/Application/SlateApplication.h" // real modifier state for HealStaleModifierFlags
#include "Misc/App.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "HAL/FileManager.h"
#include "Widgets/UnitStatsTooltipWidget.h"
#include "Blueprint/WidgetLayoutLibrary.h"
#include "Blueprint/SlateBlueprintLibrary.h"
#include "Blueprint/GameViewportSubsystem.h"
#include "Widgets/TaggedUnitSelector.h"



void ACustomControllerBase::CorrectSetUnitMoveTarget_Implementation(UObject* WorldContextObject, AUnitBase* Unit, const FVector& NewTargetLocation, float DesiredSpeed, float AcceptanceRadius, bool AttackT)
{
	if (IsSpectatorController() && Unit != CameraUnitWithTag) return; // Spectators may select, not command; the camera unit still moves.
	if (!Unit) { return; }
		
	if (!Unit->IsInitialized) { return; }

	// A dropship locked on the ground (LandAndHold) takes off for the order instead of dropping it.
	ATransportUnit::ReleaseLandedForMoveOrder(Unit);

	if (!Unit->CanMove) { return; }
		
	// Do not accept move orders for dead units
	if (Unit->UnitState == UnitData::Dead) { return; }
		
	if (Unit->CurrentSnapshot.AbilityClass)
	{
		// ============================================================================================
		// LUX-ANPASSUNG (16.08.2026) — shooting while running.
		// Until now EVERY move command cancelled the running ability (or, with
		// AbilityCanBeCanceled == false, was discarded entirely). The WASD direct control sends an update every
		// UnitDirectMoveUpdateInterval (0.03 s) - so the sustained fire shot was
		// cancelled ~33x per second and never happened.
		//
		// The EXCEPTION is deliberately narrow (Silvan's requirement: changes in RTSUnitTemplate only
		// for the CameraUnit with MouseFollow == false):
		//   - only this controller is an ACameraControllerBase in direct control,
		//   - only for exactly its CameraUnitWithTag,
		//   - and only if the running ability explicitly allows movement.
		// The latter comes, for the weapon, from FWeaponData::bCanFireWhileMoving, which
		// UShootAbility::ActivateAbility transfers to bStopMovementOnActivation of the INSTANCE -
		// hence the instance is read in preference to the CDO. All other units and the
		// mouse-follow mode keep running unchanged through the original branch.
		//
		// Original:
		//   UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
		//   if (AbilityCDO && !AbilityCDO->AbilityCanBeCanceled) return;
		//   CancelCurrentAbility(Unit);
		// ============================================================================================
		bool bLuxKeepAbilityWhileMoving = false;
		if (const ACameraControllerBase* LuxDirectPC = Cast<ACameraControllerBase>(this))
		{
			if (LuxDirectPC->bUnitDirectControl && !LuxDirectPC->CameraUnitMouseFollow
				&& LuxDirectPC->CameraUnitWithTag == Unit)
			{
				const UGameplayAbilityBase* RunningAbility = Unit->ActivatedAbilityInstance
					? Unit->ActivatedAbilityInstance
					: Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>();

				bLuxKeepAbilityWhileMoving = RunningAbility && !RunningAbility->bStopMovementOnActivation;
			}
		}

		if (!bLuxKeepAbilityWhileMoving)
		{
			UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>();

			if (AbilityCDO && !AbilityCDO->AbilityCanBeCanceled) return;

			CancelCurrentAbility(Unit);
		}
		// ===================== ENDE LUX-ANPASSUNG ===================================================
	}

	Unit->bHoldPosition = false;
	// Bridge race: mark owner-name skip immediately to cover NetID==0 or pending
	
    UWorld* World = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::LogAndReturnNull);
    if (!World)
    {
        UE_LOG(LogRTSController, Error, TEXT("SetUnitMoveTarget: WorldContextObject is invalid or could not provide World."));
        return;
    }

    UMassEntitySubsystem* MassSubsystem = World->GetSubsystem<UMassEntitySubsystem>();
    if (!MassSubsystem)
    {
        UE_LOG(LogRTSController, Error, TEXT("SetUnitMoveTarget: MassEntitySubsystem not found. Is Mass enabled?"));
        return;
    }

    FMassEntityManager& EntityManager = MassSubsystem->GetMutableEntityManager();

	// Start with a mutable final target copy (param may be const)
	FVector FinalTargetLocation = NewTargetLocation;

	UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(World);
	// Fliers need no navmesh below the target (plateau, wall, building) - see AdjustBatchTargetsForNav.
	if (NavSys && !(Unit && Unit->IsFlying))
	{
		FNavLocation NavLoc;
		const bool bOnNav = NavSys->ProjectPointToNavigation(FinalTargetLocation, NavLoc, NavMeshProjectionExtent);
		bool bDirty = false;
		if (bOnNav)
		{
			const ANavigationData* NavData = NavSys->GetNavDataForProps(FNavAgentProperties());
			if (const ARecastNavMesh* Recast = Cast<ARecastNavMesh>(NavData))
			{
				const uint32 PolyAreaID = Recast->GetPolyAreaID(NavLoc.NodeRef);
				const UClass* PolyAreaClass = Recast->GetAreaClass(PolyAreaID);
				bDirty = PolyAreaClass && PolyAreaClass->IsChildOf(UNavArea_Obstacle::StaticClass());
			}
		}
		if (!bOnNav || bDirty)
		{
			// Adjust using formation-style validation for a single unit
			TArray<AUnitBase*> Single;
			Single.Add(Unit);
			TArray<FVector> OutOffsets;
			float UsedSpacing = 0.f;
			FVector Center = FinalTargetLocation;
			ValidateAndAdjustGridLocation(Single, Center, OutOffsets, UsedSpacing);
			FinalTargetLocation = (OutOffsets.Num() > 0) ? Center + OutOffsets[0] : Center;
		}
	}

	if (!Unit->MassActorBindingComponent)
	{
		return;
	}

	FMassEntityHandle MassEntityHandle = Unit->MassActorBindingComponent->GetMassEntityHandle();

	if (AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(Unit))
	{
		if (IsValid(Worker->BuildArea))
		{
			Worker->BuildArea->SetStartedBuilding(false);
			Worker->BuildArea->PlannedBuilding = false;
			Worker->BuildArea->RemoveWorkerFromArray(Worker);
			Worker->BuildArea = nullptr;
		}
		if (IsValid(Worker->ResourcePlace))
		{
			Worker->ResourcePlace->RemoveWorkerFromArray(Worker);
			Worker->ResourcePlace = nullptr;
		}
	}

	if (!EntityManager.IsEntityActive(MassEntityHandle))
	{
		return;
	}
    if (DoesEntityHaveTag(EntityManager, MassEntityHandle, FMassStateDeadTag::StaticStruct()))
    {
        return;
    }

    // --- Access the PER-ENTITY fragment ---
    FMassMoveTargetFragment* MoveTargetFragmentPtr = EntityManager.GetFragmentDataPtr<FMassMoveTargetFragment>(MassEntityHandle);
	FMassAIStateFragment* AiStatePtr = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(MassEntityHandle);
	FMassCombatStatsFragment* CombatStatsPtr = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(MassEntityHandle);
	
    if (!MoveTargetFragmentPtr || !AiStatePtr)
    {
        UE_LOG(LogRTSController, Error, TEXT("SetUnitMoveTarget: Entity %s does not have an FMassMoveTargetFragment."), *MassEntityHandle.DebugGetDescription());
        return;
    }
	
	AiStatePtr->StoredLocation = FinalTargetLocation;
	
	bool bIsAttackingOrPausing = DoesEntityHaveTag(EntityManager, MassEntityHandle, FMassStateAttackTag::StaticStruct()) || DoesEntityHaveTag(EntityManager, MassEntityHandle, FMassStatePauseTag::StaticStruct());
	bool bIsMovingWhileAttacking = CombatStatsPtr && CombatStatsPtr->bCanMoveWhileAttacking && bIsAttackingOrPausing;
	
	AiStatePtr->PlaceholderSignal = UnitSignals::Run;
	
	UpdateMoveTarget(*MoveTargetFragmentPtr, FinalTargetLocation, DesiredSpeed, World);
	MoveTargetFragmentPtr->SlackRadius = AcceptanceRadius;
	
	if (!bIsMovingWhileAttacking) EntityManager.Defer().AddTag<FMassStateRunTag>(MassEntityHandle);
	
	if (AttackT || (CombatStatsPtr && CombatStatsPtr->bCanMoveWhileAttacking))
	{
		if (AiStatePtr->CanAttack && AiStatePtr->IsInitialized) EntityManager.Defer().AddTag<FMassStateDetectTag>(MassEntityHandle);
	}else
	{
		EntityManager.Defer().RemoveTag<FMassStateDetectTag>(MassEntityHandle);
	}

	EntityManager.Defer().RemoveTag<FMassStateIdleTag>(MassEntityHandle);
	EntityManager.Defer().RemoveTag<FMassStateChaseTag>(MassEntityHandle);
	
	if (!bIsMovingWhileAttacking)
	{
		EntityManager.Defer().RemoveTag<FMassStateAttackTag>(MassEntityHandle);
		EntityManager.Defer().RemoveTag<FMassStatePauseTag>(MassEntityHandle);
	}
	
	//EntityManager.Defer().RemoveTag<FMassStateDeadTag>(MassEntityHandle); 
	EntityManager.Defer().RemoveTag<FMassStatePatrolRandomTag>(MassEntityHandle);
	EntityManager.Defer().RemoveTag<FMassStatePatrolIdleTag>(MassEntityHandle);
	EntityManager.Defer().RemoveTag<FMassStateCastingTag>(MassEntityHandle);
	EntityManager.Defer().RemoveTag<FMassStateIsAttackedTag>(MassEntityHandle);

	EntityManager.Defer().RemoveTag<FMassStateGoToBaseTag>(MassEntityHandle);
	EntityManager.Defer().RemoveTag<FMassStateGoToBuildTag>(MassEntityHandle);
	EntityManager.Defer().RemoveTag<FMassStateBuildTag>(MassEntityHandle);
	EntityManager.Defer().RemoveTag<FMassStateGoToResourceExtractionTag>(MassEntityHandle);
	EntityManager.Defer().RemoveTag<FMassStateResourceExtractionTag>(MassEntityHandle);
	// Ensure movement is not blocked by a lingering stop movement tag
	EntityManager.Defer().RemoveTag<FMassStateStopMovementTag>(MassEntityHandle);

	// Inform every client to predict locally for this single unit
	if (UWorld* PCWorld = GetWorld())
	{
		TArray<int32> IndicesArr;
		TArray<FVector> LocationsArr;
		TArray<float> SpeedsArr;
		TArray<float> RadiiArr;
		IndicesArr.Add(Unit ? Unit->UnitIndex : INDEX_NONE);
		LocationsArr.Add(FinalTargetLocation);
		SpeedsArr.Add(DesiredSpeed);
		RadiiArr.Add(AcceptanceRadius);
		for (FConstPlayerControllerIterator It = PCWorld->GetPlayerControllerIterator(); It; ++It)
		{
			if (ACustomControllerBase* PC = Cast<ACustomControllerBase>(It->Get()))
			{
				PC->Client_Predict_Batch_CorrectSetUnitMoveTargets(nullptr, IndicesArr, LocationsArr, SpeedsArr, RadiiArr, AttackT, true, true);
			}
		}
	}
}

TArray<FVector> ACustomControllerBase::AdjustBatchTargetsForNav(const TArray<AUnitBase*>& Units, const TArray<FVector>& InTargets)
{
	TArray<FVector> Result = InTargets;

	UWorld* World = GetWorld();
	if (!World) return Result;
	UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(World);
	if (!NavSys || InTargets.Num() == 0) return Result;

	// WHY (10.11.2026): fliers got stuck at cliffs and energy walls, or only got through via ramps.
	// A click on a plateau without navmesh, into a wall or onto a building was shifted here for the WHOLE
	// group to the nearest clean navmesh - foot of the cliff or outside of the wall. Fliers steer
	// straight to the target without a path; they keep their click point.
	const bool bAllFly = !Units.ContainsByPredicate([](const AUnitBase* U) { return U && !U->IsFlying; });
	if (bAllFly)
	{
		return Result;
	}

	// Trigger the (relatively expensive) re-projection only when at least one target is off-navmesh or
	// in a dirty (UNavArea_Obstacle) area. The common case (all points valid) returns the input unchanged.
	bool bNeedsFormationAdjust = false;
	FVector FormationCenter = InTargets[0];

	// ONCE before the loop, not per point: GetNavDataForProps searches the list of
	// navigation data and the cast costs a type check. With 510 targets both ran 510 times
	// although the result is the same for all points.
	const ANavigationData* NavDataOnce = NavSys->GetNavDataForProps(FNavAgentProperties());
	const ARecastNavMesh* RecastOnce = Cast<ARecastNavMesh>(NavDataOnce);

	for (const FVector& Loc : InTargets)
	{
		FNavLocation NavLoc;
		const bool bOnNav = NavSys->ProjectPointToNavigation(Loc, NavLoc, NavMeshProjectionExtent);
		bool bDirty = false;
		if (bOnNav)
		{
			if (const ARecastNavMesh* Recast = RecastOnce)
			{
				const uint32 PolyAreaID = Recast->GetPolyAreaID(NavLoc.NodeRef);
				const UClass* PolyAreaClass = Recast->GetAreaClass(PolyAreaID);
				bDirty = PolyAreaClass && PolyAreaClass->IsChildOf(UNavArea_Obstacle::StaticClass());
			}
		}
		if (!bOnNav || bDirty)
		{
			bNeedsFormationAdjust = true;
			break;
		}
	}
	if (!bNeedsFormationAdjust) return Result;

	// ValidateAndAdjustGridLocation snaps the whole grid (shift first, per-point fallback) onto valid,
	// non-dirty navmesh and returns per-slot offsets. It sorts its LocalUnits by radius, so match the
	// offsets back to the input order via the same stable sort.
	TArray<FVector> OutOffsets;
	float UsedSpacing = 0.f;
	ValidateAndAdjustGridLocation(Units, FormationCenter, OutOffsets, UsedSpacing);

	TArray<AUnitBase*> SortedUnits = Units;
	SortedUnits.Sort([](const AUnitBase& A, const AUnitBase& B) {
		float RA = 50.0f;
		if (A.GetCapsuleComponent()) RA = A.GetCapsuleComponent()->GetScaledCapsuleRadius();
		float RB = 50.0f;
		if (B.GetCapsuleComponent()) RB = B.GetCapsuleComponent()->GetScaledCapsuleRadius();
		if (FMath::IsNearlyEqual(RA, RB)) return A.GetName() > B.GetName();
		return RA > RB;
	});

	TMap<AUnitBase*, FVector> TempOffsets;
	for (int32 i = 0; i < SortedUnits.Num(); ++i)
	{
		if (OutOffsets.IsValidIndex(i))
		{
			TempOffsets.Add(SortedUnits[i], OutOffsets[i]);
		}
	}

	for (int32 i = 0; i < Result.Num(); ++i)
	{
		if (Units.IsValidIndex(i) && Units[i])
		{
			// Mixed group: fliers keep their original slot (see above).
			Result[i] = Units[i]->IsFlying ? InTargets[i] : FormationCenter + TempOffsets.FindRef(Units[i]);
		}
	}

	return Result;
}

/**
 * Entry point for every batched move order.
 *
 * Distributes the targets in ONE pass. A batching built in here earlier (100 units
 * per half second) has been removed again: measured on 17.09.2026 on LevelSix, the command
 * itself cost only 0.26 ms per 100 units, i.e. about 1.5 ms for 510. The noticeable click hitch came
 * from RecalculateFormation (the cubic assignment in SolveHungarian, ~238 ms) and had nothing to do
 * with this command. So the batching bought nothing but cost a
 * one-second lag and split the result into several network packets.
 */
void ACustomControllerBase::Batch_CorrectSetUnitMoveTargets(UObject* WorldContextObject,
	const TArray<AUnitBase*>& Units,
	const TArray<FVector>& NewTargetLocations,
	const TArray<float>& DesiredSpeeds,
	const TArray<float>& AcceptanceRadii,
	bool AttackT,
	bool bResetHoldPosition,
	bool bResetFollowTarget)
{
	ExecuteBatchMove(WorldContextObject, Units, NewTargetLocations, DesiredSpeeds, AcceptanceRadii,
		AttackT, bResetHoldPosition, bResetFollowTarget, /*bTargetsAlreadyValidated=*/false);
}

void ACustomControllerBase::ExecuteBatchMove(UObject* WorldContextObject,
	const TArray<AUnitBase*>& Units,
	const TArray<FVector>& NewTargetLocations,
	const TArray<float>& DesiredSpeeds,
	const TArray<float>& AcceptanceRadii,
	bool AttackT,
	bool bResetHoldPosition,
	bool bResetFollowTarget,
	bool bTargetsAlreadyValidated)
{

	UWorld* World = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::LogAndReturnNull);
	if (!World)
	{
		UE_LOG(LogRTSController, Error, TEXT("[BatchMove] Invalid WorldContextObject (World == nullptr)."));
		return;
	}

	const TArray<AUnitBase*>& UnitList = Units;
	
	UMassEntitySubsystem* MassSubsystem = World->GetSubsystem<UMassEntitySubsystem>();
	if (!MassSubsystem)
	{
		UE_LOG(LogRTSController, Error, TEXT("[BatchMove] MassEntitySubsystem not found. Is Mass enabled?"));
		return;
	}
	FMassEntityManager& EntityManager = MassSubsystem->GetMutableEntityManager();

	UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(World);

	// Nav-validate the per-unit targets via the shared single-source-of-truth helper. When the commanding
	// client already adjusted (right-click move) these are already valid -> no-op here; other callers
	// (attack-move/transporter/path) get validated here. Server_Batch_... forwards these same UsedTargets
	// to every client, so the server and all clients steer toward identical destinations (the off-nav /
	// dirty-area divergence that left client units stuck while the server moved them).
	// The check is the most expensive single item of the command: one projection onto the
	// navmesh per target. Whoever has already done it passes bTargetsAlreadyValidated - otherwise it ran TWICE
	// over all targets in the server path (once here, once at the caller).
	const TArray<FVector> UsedTargets = bTargetsAlreadyValidated
		? NewTargetLocations
		: AdjustBatchTargetsForNav(UnitList, NewTargetLocations);


	const int32 Count = FMath::Min(UnitList.Num(), FMath::Min3(NewTargetLocations.Num(), DesiredSpeeds.Num(), AcceptanceRadii.Num()));

	// Keep formation while marching: all units that get a new target here form
	// a group (see UUnitFormationSubsystem). The FINAL target after the
	// navmesh correction is collected, so that the formation offset matches the point actually headed for.
	TArray<FMassEntityHandle> FormationEntities;
	TArray<FVector> FormationTargets;
	FormationEntities.Reserve(Count);
	FormationTargets.Reserve(Count);

	for (int32 Index = 0; Index < Count; ++Index)
	{
		AUnitBase* Unit = UnitList[Index];
		FVector UseLocation = UsedTargets.IsValidIndex(Index) ? UsedTargets[Index] : NewTargetLocations[Index];
		const float DesiredSpeed = DesiredSpeeds[Index];
		const float AcceptanceRadius = AcceptanceRadii[Index];

		if (!Unit)
		{
			continue;
		}
		
		if (!Unit->IsInitialized)
		{
			continue;
		}
		// A dropship locked on the ground (LandAndHold) takes off for the order instead of dropping it.
		ATransportUnit::ReleaseLandedForMoveOrder(Unit);
		if (!Unit->CanMove)
		{
			continue;
		}
		if (Unit->UnitState == UnitData::Dead)
		{
			continue;
		}

		if (Unit->CurrentSnapshot.AbilityClass)
		{
			UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
			const bool bCancelable = !(AbilityCDO && !AbilityCDO->AbilityCanBeCanceled);
			if (!bCancelable)
			{
				continue;
			}
			CancelCurrentAbility(Unit);
		}

		if (bResetHoldPosition)
		{
			Unit->bHoldPosition = false;
		}

		if (bResetFollowTarget)
		{
			Unit->ApplyFollowTarget(nullptr);
			if (!Unit->MassActorBindingComponent->CanMoveWhileAttacking) Unit->RemoveFocusEntityTarget();
			else Unit->RemoveFriendlyFocusEntityTarget();
		}

		// Worker move-command authority: a player move order must win. Clear the worker's job +
		// AutoMining so the server-side WorkerSyncProcessor (auto-mine trigger, auto-mine recovery
		// rescan, actor-state->tag mirror, and the periodic UpdateMoveTarget) cannot re-route a unit
		// the player just commanded. Mirrors the single-unit CorrectSetUnitMoveTarget reset (which the
		// batch path was missing), plus AutoMining=false (the recovery block keys off Unit->AutoMining
		// directly, so nulling ResourcePlace alone is not enough). Re-mining is a deliberate later
		// action (right-clicking a resource node re-assigns ResourcePlace + AutoMining).
		if (AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(Unit))
		{
			Worker->AutoMining = false;
			if (IsValid(Worker->BuildArea))
			{
				Worker->BuildArea->SetStartedBuilding(false);
				Worker->BuildArea->PlannedBuilding = false;
				Worker->BuildArea->RemoveWorkerFromArray(Worker);
				Worker->BuildArea = nullptr;
			}
			if (IsValid(Worker->ResourcePlace))
			{
				Worker->ResourcePlace->RemoveWorkerFromArray(Worker);
				Worker->ResourcePlace = nullptr;
			}
		}

		// Mass entity handle
		FMassEntityHandle MassEntityHandle = Unit->MassActorBindingComponent ? Unit->MassActorBindingComponent->GetMassEntityHandle() : FMassEntityHandle();
		
		if (!EntityManager.IsEntityActive(MassEntityHandle))
		{
			continue;
		}

		FMassCombatStatsFragment* CombatStatsPtr = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(MassEntityHandle);

		// Skip if Mass has Dead tag
		if (DoesEntityHaveTag(EntityManager, MassEntityHandle, FMassStateDeadTag::StaticStruct()))
		{
			continue;
		}

		// Unless queuing with Shift, clear any existing path waypoints for Mass units before issuing a fresh command
		FMassUnitPathFragment* PathFrag = EntityManager.GetFragmentDataPtr<FMassUnitPathFragment>(MassEntityHandle);
		if (!this->IsShiftPressed && Unit->bIsMassUnit)
		{
			if (PathFrag)
			{
				PathFrag->Waypoints.Reset();
				PathFrag->CurrentIndex = 0;
				PathFrag->bIgnoreEnemiesDuringPath = false;
				PathFrag->bAttackMoveDuringPath = false;
			}
		}

		if (this->IsShiftPressed && Unit->bIsMassUnit && PathFrag)
		{
			if (PathFrag->Waypoints.Num() < 10)
			{
				PathFrag->Waypoints.Add(UseLocation);
				PathFrag->bAttackMoveDuringPath = AttackT;
				PathFrag->bAttackToggled = AttackT;
				PathFrag->bIgnoreEnemiesDuringPath = !AttackT;

				if (PathFrag->Waypoints.Num() > 1)
				{
					// Already moving on a path, we just appended. The processor will handle the switch once the current WP is reached.
					if (AttackT || (CombatStatsPtr && CombatStatsPtr->bCanMoveWhileAttacking)) EntityManager.Defer().AddTag<FMassStateDetectTag>(MassEntityHandle);
					else EntityManager.Defer().RemoveTag<FMassStateDetectTag>(MassEntityHandle);

					continue; // Skip setting MoveTarget now; UpdateUnitArrayMovement will pick it up
				}
			}
			else
			{
				continue;
			}
		}

		FMassMoveTargetFragment* MoveTargetFragmentPtr = EntityManager.GetFragmentDataPtr<FMassMoveTargetFragment>(MassEntityHandle);
		FMassAIStateFragment* AiStatePtr = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(MassEntityHandle);
		if (!MoveTargetFragmentPtr || !AiStatePtr)
		{
			continue;
		}
		
		AiStatePtr->StoredLocation = UseLocation;

		bool bIsAttackingOrPausing = DoesEntityHaveTag(EntityManager, MassEntityHandle, FMassStateAttackTag::StaticStruct()) || DoesEntityHaveTag(EntityManager, MassEntityHandle, FMassStatePauseTag::StaticStruct());
		bool bIsMovingWhileAttacking = CombatStatsPtr && CombatStatsPtr->bCanMoveWhileAttacking && bIsAttackingOrPausing;

		if (!bIsMovingWhileAttacking)
		{
			AiStatePtr->PlaceholderSignal = UnitSignals::Run;
		}
		
		// Final check: if UseLocation is still invalid, do a last-resort snap.
		// Not for flyers: they steer straight at the target without the navmesh, so a point off the
		// navmesh (e.g. right at a building's edge) is perfectly reachable for them.
		if (NavSys && !Unit->IsFlying)
		{
			FNavLocation NavLoc;
			const bool bOnNav = NavSys->ProjectPointToNavigation(UseLocation, NavLoc, NavMeshProjectionExtent);
			bool bDirty = false;
			if (bOnNav)
			{
				const ANavigationData* NavData = NavSys->GetNavDataForProps(FNavAgentProperties());
				if (const ARecastNavMesh* Recast = Cast<ARecastNavMesh>(NavData))
				{
					const uint32 PolyAreaID = Recast->GetPolyAreaID(NavLoc.NodeRef);
					const UClass* PolyAreaClass = Recast->GetAreaClass(PolyAreaID);
					bDirty = PolyAreaClass && PolyAreaClass->IsChildOf(UNavArea_Obstacle::StaticClass());
				}
			}
			
			if (!bOnNav || bDirty)
			{
				// Radial search for nearest clean spot
				static const float Radii[] = {150.f, 300.f, 600.f};
				static const int32 Slices = 8;
				bool bFound = false;
				for (float R : Radii)
				{
					for (int32 s = 0; s < Slices; ++s)
					{
						const float Angle = (2 * PI) * (float(s) / float(Slices));
						const FVector Candidate = UseLocation + FVector(FMath::Cos(Angle), FMath::Sin(Angle), 0.f) * R;
						FNavLocation CandNav;
						if (NavSys->ProjectPointToNavigation(Candidate, CandNav, FVector(1000.f, 1000.f, 1000.f)))
						{
							if (const ARecastNavMesh* RM = Cast<ARecastNavMesh>(NavSys->GetNavDataForProps(FNavAgentProperties())))
							{
								const uint32 AID = RM->GetPolyAreaID(CandNav.NodeRef);
								const UClass* AC = RM->GetAreaClass(AID);
								if (!(AC && AC->IsChildOf(UNavArea_Obstacle::StaticClass())))
								{
									UseLocation = CandNav.Location;
									bFound = true;
									break;
								}
							}
						}
					}
					if (bFound) break;
				}
				if (!bFound && bOnNav) UseLocation = NavLoc.Location; // use dirty projected if nothing else
			}
		}

		UpdateMoveTarget(*MoveTargetFragmentPtr, UseLocation, DesiredSpeed, World);


		MoveTargetFragmentPtr->SlackRadius = AcceptanceRadius;

		// Whoever keeps fighting while moving stays outside the formation - it does not march.
		if (!bIsMovingWhileAttacking)
		{
			FormationEntities.Add(MassEntityHandle);
			FormationTargets.Add(UseLocation);
		}

		// Tags manipulation
		if (!bIsMovingWhileAttacking) EntityManager.Defer().AddTag<FMassStateRunTag>(MassEntityHandle);

		if (AttackT || (CombatStatsPtr && CombatStatsPtr->bCanMoveWhileAttacking))
		{
			if (AiStatePtr->CanAttack && AiStatePtr->IsInitialized)
			{
				EntityManager.Defer().AddTag<FMassStateDetectTag>(MassEntityHandle);
			}
		}
		else
		{
			EntityManager.Defer().RemoveTag<FMassStateDetectTag>(MassEntityHandle);
		}

		EntityManager.Defer().RemoveTag<FMassStateIdleTag>(MassEntityHandle);
		EntityManager.Defer().RemoveTag<FMassStateChaseTag>(MassEntityHandle);
		
		if (!bIsMovingWhileAttacking)
		{
			EntityManager.Defer().RemoveTag<FMassStateAttackTag>(MassEntityHandle);
			EntityManager.Defer().RemoveTag<FMassStatePauseTag>(MassEntityHandle);
		}
		
		EntityManager.Defer().RemoveTag<FMassStatePatrolRandomTag>(MassEntityHandle);
		EntityManager.Defer().RemoveTag<FMassStatePatrolIdleTag>(MassEntityHandle);
		EntityManager.Defer().RemoveTag<FMassStateCastingTag>(MassEntityHandle);
		EntityManager.Defer().RemoveTag<FMassStateIsAttackedTag>(MassEntityHandle);
		EntityManager.Defer().RemoveTag<FMassStateGoToBaseTag>(MassEntityHandle);
		EntityManager.Defer().RemoveTag<FMassStateGoToBuildTag>(MassEntityHandle);
		EntityManager.Defer().RemoveTag<FMassStateBuildTag>(MassEntityHandle);
		EntityManager.Defer().RemoveTag<FMassStateRepairTag>(MassEntityHandle);
		EntityManager.Defer().RemoveTag<FMassStateGoToRepairTag>(MassEntityHandle);
		EntityManager.Defer().RemoveTag<FMassStateGoToResourceExtractionTag>(MassEntityHandle);
		EntityManager.Defer().RemoveTag<FMassStateResourceExtractionTag>(MassEntityHandle);

	}

	// Create a group or detach the units from their old group. With Shift the targets are appended
	// as waypoints - there is no common formation target there. The clients form
	// the same group in their prediction (Client_Predict_Batch / local prediction).
	// A client landing here (should not happen) forms no group: its group
	// is created exclusively in the prediction, otherwise it would exist twice.
	if (World->GetNetMode() != NM_Client)
	{
		ApplyFormationGroup(EntityManager, World, FormationEntities, FormationTargets, Count, /*bRespectShift=*/true);
	}
}

void ACustomControllerBase::ApplyFormationGroup(FMassEntityManager& EntityManager, UWorld* World,
	const TArray<FMassEntityHandle>& Entities, const TArray<FVector>& Targets,
	int32 CommandCount, bool bRespectShift)
{
	UUnitFormationSubsystem* Formation = World ? World->GetSubsystem<UUnitFormationSubsystem>() : nullptr;
	if (!Formation || Entities.IsEmpty())
	{
		return;
	}

	const bool bShiftBlocks = bRespectShift && IsShiftPressed;
	const bool bFormGroup = !bShiftBlocks && UUnitFormationSubsystem::IsFormationEnabled()
		&& Entities.Num() >= UUnitFormationSubsystem::GetMinGroupSize();
	if (bFormGroup && Formation->RegisterGroup(Entities, Targets) != INDEX_NONE)
	{
		for (const FMassEntityHandle& Entity : Entities)
		{
			EntityManager.Defer().AddTag<FUnitFormationMemberTag>(Entity);
		}
		return;
	}


	Formation->UnregisterEntities(Entities);
	for (const FMassEntityHandle& Entity : Entities)
	{
		EntityManager.Defer().RemoveTag<FUnitFormationMemberTag>(Entity);
	}
}

void ACustomControllerBase::Server_Batch_CorrectSetUnitMoveTargets_Implementation(
	UObject* WorldContextObject,
	const TArray<AUnitBase*>& Units,
	const TArray<FVector>& NewTargetLocations,
	const TArray<float>& DesiredSpeeds,
	const TArray<float>& AcceptanceRadii,
	bool AttackT,
	bool bResetHoldPosition,
	bool bResetFollowTarget,
	bool bOriginatorPredictsLocally)
{
	if (IsSpectatorController()) return; // Spectators may select, not command (IsSpectatorController).
	// The navmesh check ONCE here, and the same result goes both into the authoritative
	// application and to the clients - so server and clients steer to the same point.
	// Previously it ran twice over all targets: once here and again right away in the executor.
	const TArray<FVector> ValidatedTargets = AdjustBatchTargetsForNav(Units, NewTargetLocations);

	ExecuteBatchMove(WorldContextObject, Units, ValidatedTargets, DesiredSpeeds, AcceptanceRadii,
		AttackT, bResetHoldPosition, bResetFollowTarget, /*bTargetsAlreadyValidated=*/true);

	NotifyClientsOfBatchMove(Units, ValidatedTargets, DesiredSpeeds, AcceptanceRadii,
		AttackT, bResetHoldPosition, bResetFollowTarget, bOriginatorPredictsLocally);
}

void ACustomControllerBase::CorrectSetUnitMoveTargetForAbility_Implementation(UObject* WorldContextObject, AUnitBase* Unit, const FVector& NewTargetLocation, float DesiredSpeed, float AcceptanceRadius, bool AttackT)
{
	if (!Unit) return;
	
	if (!Unit->IsInitialized) return;
	
	if (!Unit->CanMove) return;
	
	// Do not accept move orders for dead units (ability path)
	if (Unit->UnitState == UnitData::Dead) return;

    UWorld* World = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::LogAndReturnNull);
    if (!World)
    {
        UE_LOG(LogRTSController, Error, TEXT("SetUnitMoveTarget: WorldContextObject is invalid or could not provide World."));
        return;
    }
	
    UMassEntitySubsystem* MassSubsystem = World->GetSubsystem<UMassEntitySubsystem>();
    if (!MassSubsystem)
    {
        UE_LOG(LogRTSController, Error, TEXT("SetUnitMoveTarget: MassEntitySubsystem not found. Is Mass enabled?"));
        return;
    }

    FMassEntityManager& EntityManager = MassSubsystem->GetMutableEntityManager();

	UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(World);
	if (NavSys && !(Unit && Unit->IsFlying))
	{
		FNavLocation NavLoc;
		if (!NavSys->ProjectPointToNavigation(NewTargetLocation, NavLoc, NavMeshProjectionExtent) || IsLocationInDirtyArea(NavLoc.Location))
		{
			return;
		}
	}

	if (!Unit->MassActorBindingComponent)
	{
		return;
	}

	FMassEntityHandle MassEntityHandle = Unit->MassActorBindingComponent->GetMassEntityHandle();

	if (!EntityManager.IsEntityActive(MassEntityHandle))
	{
		return;
	}
   	FMassMoveTargetFragment* MoveTargetFragmentPtr = EntityManager.GetFragmentDataPtr<FMassMoveTargetFragment>(MassEntityHandle);
   	FMassAIStateFragment* AiStatePtr = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(MassEntityHandle);
	FMassCombatStatsFragment* CombatStatsPtr = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(MassEntityHandle);
	
   	if (!MoveTargetFragmentPtr || !AiStatePtr)
   	{
   		UE_LOG(LogRTSController, Error, TEXT("SetUnitMoveTarget: Entity %s does not have an FMassMoveTargetFragment."), *MassEntityHandle.DebugGetDescription());
   		return;
   	}
	
   	// DIAGNOSTICS (19.08.): who sets a target far outside the map?
   	//
   	// Measured: in one of four matches, team 2 units issue ~2800 path requests to points at
   	// X -16 000 to -17 300 - the NavMeshBoundsVolume ends at X=-12 455. The target point sits in
   	// StateFrag.StoredLocation, and that field is written in more than a dozen places; which
   	// one it is could not be decided by reading (one attempt even hit the wrong field via
   	// substring). The callstack says it directly - the same method that found the build site cap.
   	//
   	// Only the first three cases per controller, otherwise the log floods.
   	if (UWorld* WorldPtr = GetWorld())
   	{
   		if (UNavigationSystemV1* DiagNavSys = UNavigationSystemV1::GetCurrent(WorldPtr))
   		{
   			FNavLocation ProjectedPoint;
   			if (!DiagNavSys->ProjectPointToNavigation(NewTargetLocation, ProjectedPoint, FVector(500.f, 500.f, 1000.f))
   				&& TargetOutsideCounter < 3)
   			{
   				++TargetOutsideCounter;
   				UE_LOG(LogRTSController, Warning,
   					TEXT("[ZielAusserhalb] SetUnitMoveTarget auf (%.0f, %.0f, %.0f) - nicht auf dem Navigationsnetz (Fall %d)"),
   					NewTargetLocation.X, NewTargetLocation.Y, NewTargetLocation.Z, TargetOutsideCounter);
   				FDebug::DumpStackTraceToLog(TEXT("[ZielAusserhalb] Aufrufer:"), ELogVerbosity::Warning);
   			}
   		}
   	}

   	AiStatePtr->StoredLocation = NewTargetLocation;
	
	bool bIsAttackingOrPausing = DoesEntityHaveTag(EntityManager, MassEntityHandle, FMassStateAttackTag::StaticStruct()) || DoesEntityHaveTag(EntityManager, MassEntityHandle, FMassStatePauseTag::StaticStruct());
	bool bIsMovingWhileAttacking = CombatStatsPtr && CombatStatsPtr->bCanMoveWhileAttacking && bIsAttackingOrPausing;

	if (!bIsMovingWhileAttacking)
	{
		AiStatePtr->PlaceholderSignal = UnitSignals::Run;
	}
	
   	UpdateMoveTarget(*MoveTargetFragmentPtr, NewTargetLocation, DesiredSpeed, World);
	MoveTargetFragmentPtr->SlackRadius = AcceptanceRadius;
	
   	if (!bIsMovingWhileAttacking) EntityManager.Defer().AddTag<FMassStateRunTag>(MassEntityHandle);
	
   	if (AttackT || (CombatStatsPtr && CombatStatsPtr->bCanMoveWhileAttacking))
   	{
   		if (AiStatePtr->CanAttack && AiStatePtr->IsInitialized) EntityManager.Defer().AddTag<FMassStateDetectTag>(MassEntityHandle);
   	}else
   	{
   		EntityManager.Defer().RemoveTag<FMassStateDetectTag>(MassEntityHandle);
   	}
	
   	EntityManager.Defer().RemoveTag<FMassStateIdleTag>(MassEntityHandle);
   	EntityManager.Defer().RemoveTag<FMassStateChaseTag>(MassEntityHandle);

	if (!bIsMovingWhileAttacking)
	{
		EntityManager.Defer().RemoveTag<FMassStateAttackTag>(MassEntityHandle);
		EntityManager.Defer().RemoveTag<FMassStatePauseTag>(MassEntityHandle);
	}
	
   	//EntityManager.Defer().RemoveTag<FMassStateDeadTag>(MassEntityHandle); 
   	EntityManager.Defer().RemoveTag<FMassStatePatrolRandomTag>(MassEntityHandle);
   	EntityManager.Defer().RemoveTag<FMassStatePatrolIdleTag>(MassEntityHandle);
   	EntityManager.Defer().RemoveTag<FMassStateCastingTag>(MassEntityHandle);
   	EntityManager.Defer().RemoveTag<FMassStateIsAttackedTag>(MassEntityHandle);
	
   	EntityManager.Defer().RemoveTag<FMassStateGoToBaseTag>(MassEntityHandle);
   	EntityManager.Defer().RemoveTag<FMassStateGoToBuildTag>(MassEntityHandle);
   	EntityManager.Defer().RemoveTag<FMassStateBuildTag>(MassEntityHandle);
   	EntityManager.Defer().RemoveTag<FMassStateGoToResourceExtractionTag>(MassEntityHandle);
   	EntityManager.Defer().RemoveTag<FMassStateResourceExtractionTag>(MassEntityHandle);

	// Inform every client to predict locally for this single unit (ability path)
	if (UWorld* PCWorld = GetWorld())
	{
		TArray<int32> IndicesArr;
		TArray<FVector> LocationsArr;
		TArray<float> SpeedsArr;
		TArray<float> RadiiArr;
		IndicesArr.Add(Unit ? Unit->UnitIndex : INDEX_NONE);
		LocationsArr.Add(NewTargetLocation);
		SpeedsArr.Add(DesiredSpeed);
		RadiiArr.Add(AcceptanceRadius);
		for (FConstPlayerControllerIterator It = PCWorld->GetPlayerControllerIterator(); It; ++It)
		{
			if (ACustomControllerBase* PC = Cast<ACustomControllerBase>(It->Get()))
			{
				PC->Client_Predict_Batch_CorrectSetUnitMoveTargets(nullptr, IndicesArr, LocationsArr, SpeedsArr, RadiiArr, AttackT, true, true);
			}
		}
	}
	
}


void ACustomControllerBase::SetHoldPositionOnSelectedUnits()
{
	// Spectators may select but not command (see IsSpectatorController).
	if (IsSpectatorController()) return;

	for (AUnitBase* U : SelectedUnits)
	{
		if (!U) continue;

		SetHoldPositionOnUnit(U);
		SetHoldPositionOnUnit_Implementation(U);
	}
}

void ACustomControllerBase::SetHoldPositionOnUnit_Implementation(AUnitBase* Unit)
{
	// Spectators may select but not command (see IsSpectatorController).
	if (IsSpectatorController()) return;

	Unit->bHoldPosition = true;
}

void ACustomControllerBase::Server_ClearWaypointForManualOrder_Implementation(
	const TArray<AUnitBase*>& Units)
{
	// On a listen server the engine executes the call directly, nothing changes there.
	ClearWaypointForManualOrderInternal(Units);
}

void ACustomControllerBase::ClearWaypointForManualOrder(const TArray<AUnitBase*>& Units)
{
	// Guard for callers that should only take effect on the server.
	if (!HasAuthority())
	{
		return;
	}
	ClearWaypointForManualOrderInternal(Units);
}

void ACustomControllerBase::ClearWaypointForManualOrderInternal(const TArray<AUnitBase*>& Units)
{
	// DELIBERATELY without permission check: the commanding client predicts the movement locally
	// (see ApplyMovePredictionToUnit in RunUnitsAndSetWaypointsMass) and keeps its
	// OWN copy of NextWaypoint and FMassPatrolFragment. If that is not cleared as well, the
	// client's IdleStateProcessor sends the unit back home locally - even if the
	// server is long clean. That is why this function runs on BOTH sides.

	UMassEntitySubsystem* MassSubsystem = GetWorld() ? GetWorld()->GetSubsystem<UMassEntitySubsystem>() : nullptr;
	FMassEntityManager* EntityManager = MassSubsystem ? &MassSubsystem->GetMutableEntityManager() : nullptr;

	for (AUnitBase* Unit : Units)
	{
		if (!IsValid(Unit))
		{
			continue;
		}

		// Buildings and construction sites are excluded: their NextWaypoint is the RALLY POINT, not a
		// patrol target. Without this exception the march order deleted the rally point of the
		// currently selected building - and since a new one was created afterwards,
		// EVERY click produced an additional waypoint. Clearly visible in the log: first call "Vorhanden=None"
		// (freshly deleted) creates, the second moves correctly, the next click deletes again.
		if (Unit->bIsBuilding || Cast<AConstructionUnit>(Unit))
		{
			continue;
		}

		// The actor holds the waypoint, the fragment the position derived from it. BOTH must
		// go - the fragment is only filled from the actor at binding, so nulling the
		// actor alone later would have no effect.
		Unit->NextWaypoint = nullptr;

		if (!EntityManager || !Unit->MassActorBindingComponent)
		{
			continue;
		}

		const FMassEntityHandle Handle = Unit->MassActorBindingComponent->GetMassEntityHandle();
		if (!EntityManager->IsEntityValid(Handle))
		{
			continue;
		}

		if (FMassPatrolFragment* PatrolFrag = EntityManager->GetFragmentDataPtr<FMassPatrolFragment>(Handle))
		{
			PatrolFrag->TargetWaypointLocation = FVector::ZeroVector;
			PatrolFrag->CurrentWaypointIndex = INDEX_NONE;
		}
	}
}

void ACustomControllerBase::RunUnitsAndSetWaypointsMass(FHitResult Hit)
{
	
    // 1. Setup
    if (SelectedUnits.Num() == 0) return;


	// Detach from the waypoint BEFORE the order is issued - otherwise the next idle tick brings the
	// unit back home via StoredLocation.
	//
	// BOTH sides, and that is no mistake:
	//
	// The RPC cleans up the server - without it the server kept NextWaypoint and
	// TargetWaypointLocation, because this function runs on the commanding CLIENT and
	// ClearWaypointForManualOrder bails out on !HasAuthority().
	//
	// The local call cleans up the client. It predicts the movement itself right below
	// (ApplyMovePredictionToUnit) and keeps its own copy of the fragments for that. If that remains,
	// its own IdleStateProcessor sends the unit back home anyway -
	// exactly that was still visible after the first attempt.
	//
	// On a listen server the engine executes the RPC directly and HasAuthority() is true, so the
	// second call is skipped there.
	Server_ClearWaypointForManualOrder(SelectedUnits);
	if (!HasAuthority())
	{
		ClearWaypointForManualOrderInternal(SelectedUnits);
	}

	UMassEntitySubsystem* MassSubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>();
	if (!MassSubsystem) return;
	FMassEntityManager& EntityManager = MassSubsystem->GetMutableEntityManager();

	UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(GetWorld());
	FVector AdjustedLocation = Hit.Location;
	TArray<FVector> DummyOffsets;
	float UsedSpacing;
	
	ValidateAndAdjustGridLocation(SelectedUnits, AdjustedLocation, DummyOffsets, UsedSpacing);

    AWaypoint* BWaypoint = nullptr;
    bool PlayWaypoint = false, PlayRun = false;

    // 2. Formation check
    // We recalculate if selection changed OR if the target location was adjusted significantly
    if (ShouldRecalculateFormation() || !AdjustedLocation.Equals(Hit.Location, 1.0f))
    {
        RecalculateFormation(AdjustedLocation, UsedSpacing);
    }

    // 3. Assign final positions
    TMap<AUnitBase*, FVector> Finals;
    for (AUnitBase* U : SelectedUnits)
    {
    	if (!U) continue;
    	
		bool UnitIsValid = true;
    	
    	if (!U->IsInitialized) UnitIsValid = false;
    	
    	if (U->CurrentSnapshot.AbilityClass)
    	{

    		UGameplayAbilityBase* AbilityCDO = U->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
		
    		if (AbilityCDO && !AbilityCDO->AbilityCanBeCanceled) UnitIsValid = false;
			else
			{
				ABuildingBase* BuildingBase = U->bIsBuilding ? static_cast<ABuildingBase*>(U) : nullptr;
				if (!BuildingBase || (!BuildingBase->HasWaypoint && BuildingBase->CancelsAbilityOnRightClick))
					CancelCurrentAbility(U);
					
			}
    	}

    	if (UnitIsValid)
    	{
    		FVector FinalLoc;
    		if (U->bIsBuilding || U->bIsConstructionUnit)
    		{
    			// Buildings and construction sites (rally-waypoint owners) use the exact click.
    			FinalLoc = Hit.Location;
    		}
    		else
    		{
    			FVector Off = UnitFormationOffsets.FindRef(U);
    			FinalLoc = AdjustedLocation + Off;
    		}
    		Finals.Add(U, FinalLoc);
    	}
    }

    // 4. Issue moves & sounds
    TArray<AUnitBase*> BatchUnits;
    TArray<FVector>    BatchLocs;
    TArray<float>      BatchSpeeds;
    TArray<AUnitBase*> BuildingUnits;
    TArray<FVector>    BuildingLocs;

    for (auto& P : Finals)
    {
        auto* U = P.Key;
        FVector Loc = P.Value;
        if (!U || U == CameraUnitWithTag || U->UnitState == UnitData::Dead) continue;
    	
        bool bNavMod;
        Loc = TraceRunLocation(Loc, bNavMod);
        if (bNavMod) continue; 

    	// Not every selected unit has a live Mass entity: buildings, construction units and anything whose
    	// entity was destroyed between selection and this click hand back a default FMassEntityHandle.
    	// GetFragmentDataPtr on such a handle walks into a null archetype and trips the
    	// "Assertion failed: CurrentArchetype" in MassEntityManager - reproduced by a human player simply
    	// right-clicking a move order. Ask whether the entity is usable BEFORE touching it.
    	FMassEntityHandle MassEntityHandle = U->MassActorBindingComponent ? U->MassActorBindingComponent->GetMassEntityHandle() : FMassEntityHandle();
    	const bool bEntityUsable = RTSUnitUtils::IsEntityUsable(EntityManager, MassEntityHandle);
    	FMassCombatStatsFragment* CombatStatsPtr = bEntityUsable
    		? EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(MassEntityHandle)
    		: nullptr;
    	bool bIsAttackingOrPausing = bEntityUsable
    		&& (DoesEntityHaveTag(EntityManager, MassEntityHandle, FMassStateAttackTag::StaticStruct())
    		 || DoesEntityHaveTag(EntityManager, MassEntityHandle, FMassStatePauseTag::StaticStruct()));
    	bool bIsMovingWhileAttacking = CombatStatsPtr && CombatStatsPtr->bCanMoveWhileAttacking && bIsAttackingOrPausing;

        if (!bIsMovingWhileAttacking) U->RemoveFocusEntityTarget();

        U->SetRdyForTransport(false);

        float Speed = U->Attributes->GetRunSpeed();

        bool bSuccess = false;
        SetBuildingWaypoint(Loc, U, BWaypoint, PlayWaypoint, bSuccess);
        if (bSuccess)
        {
            PlayWaypoint = true;
            BuildingUnits.Add(U);
            BuildingLocs.Add(Loc);
        }
        else if (IsShiftPressed)
        {
            // The circle is drawn ONLY AFTER the target adjustment - see below at
            // AdjustBatchTargetsForNav. In the Shift branch the unit runs via
            // RightClickRunShift to the unchanged Loc, so this circle is right immediately.
            // A dropship held on the ground (CanMove = false) still takes the order - the server lifts it off.
            if (!U->IsInitialized || (!U->CanMove && !ATransportUnit::IsHeldOnGround(U))) continue;
            DrawCircleAtLocation(GetWorld(), Loc, FColor::Green);
            if (U->bIsMassUnit)
            {
                if (U->GetUnitState() != UnitData::Run)
                {
                    BatchUnits.Add(U);
                    BatchLocs.Add(Loc);
                    BatchSpeeds.Add(Speed);
                }
                RightClickRunShift(U, Loc);
                if (!bIsMovingWhileAttacking)
                {
                    SetUnitState_Replication(U, 1);
                }
            }
            PlayRun = true;
        }
        else
        {
            // A dropship held on the ground (CanMove = false) still takes the order - the server lifts it off.
            if (!U->IsInitialized || (!U->CanMove && !ATransportUnit::IsHeldOnGround(U))) continue;
            if (!U->bIsMassUnit)
            {
                // Non-Mass units run straight to the click point, their circle is right immediately.
                DrawCircleAtLocation(GetWorld(), Loc, FColor::Green);
            }
            if (U->bIsMassUnit)
            {
                BatchUnits.Add(U);
                BatchLocs.Add(Loc);
                BatchSpeeds.Add(Speed);
                if (!bIsMovingWhileAttacking)
                {
                    SetUnitState_Replication(U, 1);
                }
            }

            PlayRun = true;
        }
    }

    if (BuildingUnits.Num() > 0)
    {
       Server_Batch_SetBuildingWaypoints(BuildingLocs, BuildingUnits);
    }

    if (BatchUnits.Num() > 0)
    {
    	// Single source of truth: snap any off-nav / dirty-area formation slots to nearest valid points
    	// HERE, on the commanding client, so the SAME validated targets drive (a) the local prediction
    	// below and (b) the server (which re-validates to a no-op and forwards these to all clients).
    	// Previously the server adjusted independently while the client predicted to the raw off-nav point
    	// -> client units appeared stuck while the server moved them. RecalculateFormation does not
    	// nav-validate its per-slot offsets, so this step is what guarantees reachable predicted targets.
    	BatchLocs = AdjustBatchTargetsForNav(BatchUnits, BatchLocs);

    	// THE CIRCLES BELONG WHERE THE UNITS ACTUALLY RUN TO.
    	//
    	// Previously they were drawn above in the loop at the click point - i.e. BEFORE
    	// AdjustBatchTargetsForNav puts the targets on the navigation mesh and into the formation.
    	// With many units this adjustment shifts the targets considerably, and the circles
    	// were visibly somewhere other than where the units ran to.
    	for (const FVector& GoalLocation : BatchLocs)
    	{
    		DrawCircleAtLocation(GetWorld(), GoalLocation, FColor::Green);
    	}

    	TArray<float> BatchRadii;
    	for (AUnitBase* Unit : BatchUnits)
    	{
    		BatchRadii.Add(Unit->MovementAcceptanceRadius);
    	}
		// bOriginatorPredictsLocally = true: this client predicts locally just below, so the server
		// won't echo a redundant Client_Predict back to us.
		Server_Batch_CorrectSetUnitMoveTargets(GetWorld(), BatchUnits, BatchLocs, BatchSpeeds, BatchRadii, false, true, true, true);

		// Local immediate prediction on the commanding client: its own selected units react this frame
		// instead of waiting for the server round-trip Client_Predict RPC (which can drop units under
		// relevance churn). The server still applies authority and re-affirms to every client afterwards
		// (idempotent re-stamp). Listen-server hosts already move via the authoritative Batch_ path, so
		// only remote clients predict locally here; refs are the locally-selected units (always valid).
		if (!HasAuthority())
		{
			TArray<FMassEntityHandle> FormationEntities;
			TArray<FVector> FormationTargets;
			for (int32 i = 0; i < BatchUnits.Num(); ++i)
			{
				const FMassEntityHandle Marching = ApplyMovePredictionToUnit(EntityManager, GetWorld(), BatchUnits[i], BatchLocs[i], BatchSpeeds[i], BatchRadii[i], false, true, true);
				if (Marching.IsSet())
				{
					FormationEntities.Add(Marching);
					FormationTargets.Add(BatchLocs[i]);
				}
			}
			ApplyFormationGroup(EntityManager, GetWorld(), FormationEntities, FormationTargets, BatchUnits.Num(), /*bRespectShift=*/true);
			EntityManager.FlushCommands();
		}
    }

    if (WaypointSound && PlayWaypoint)
    {
        UGameplayStatics::PlaySound2D(this, WaypointSound, GetSoundMultiplier());
    }

    const bool bCanPlayRunSound = RunSound && PlayRun && (GetWorld()->GetTimeSeconds() - LastRunSoundTime >= RunSoundDelayTime);
    if (bCanPlayRunSound)
    {
        UGameplayStatics::PlaySound2D(this, RunSound, GetSoundMultiplier());
        LastRunSoundTime = GetWorld()->GetTimeSeconds();
    }
	

}

void ACustomControllerBase::LeftClickAttackMass_Implementation(const TArray<AUnitBase*>& Units, const TArray<FVector>& Locations, bool AttackT, AActor* CursorHitActor)
{
	if (IsSpectatorController()) return; // Spectators may select, not command (IsSpectatorController).
	const int32 Count = FMath::Min(Units.Num(), Locations.Num());
	
	if (Count <= 0)
	{
		return;
	}

	UMassEntitySubsystem* MassSubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>();
	if (!MassSubsystem) return;
	FMassEntityManager& EntityManager = MassSubsystem->GetMutableEntityManager();

	// If we clicked an enemy unit, set chase on all provided units
	AUnitBase* TargetUnitBase = CursorHitActor ? Cast<AUnitBase>(CursorHitActor) : nullptr;
	if (TargetUnitBase)
	{
		for (int32 i = 0; i < Count; ++i)
		{
			AUnitBase* Unit = Units[i];
			if (!Unit)
			{
				continue;
			}
			
			if (Unit->UnitState == UnitData::Dead)
			{
				continue;
			}

			// Validate whether this unit can attack the target based on capabilities and target traits
			if (!Unit->CanAttack)
			{
				continue;
			}
			// Invisible targets require detection capability
			if (TargetUnitBase->bIsInvisible)
			{
				continue;
			}

			// Unless queuing with Shift, clear any existing path waypoints before chasing
			if (!IsShiftPressed && Unit->bIsMassUnit)
			{
				Unit->ClearPathWaypoints();
			}

			// Respect ground/flying attack restrictions
			if (Unit->CanOnlyAttackGround && TargetUnitBase->IsFlying)
			{
				continue;
			}
			if (Unit->CanOnlyAttackFlying && !TargetUnitBase->IsFlying)
			{
				continue;
			}

			Unit->UnitToChase = TargetUnitBase;
			bool bSuccess = Unit->FocusEntityTarget(TargetUnitBase);
			Unit->SetRdyForTransport(false);
			// Unit->TransportId = 0;

			FMassEntityHandle MassEntityHandle = Unit->MassActorBindingComponent ? Unit->MassActorBindingComponent->GetMassEntityHandle() : FMassEntityHandle();
			FMassCombatStatsFragment* CombatStatsPtr = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(MassEntityHandle);
			bool bIsAttackingOrPausing = DoesEntityHaveTag(EntityManager, MassEntityHandle, FMassStateAttackTag::StaticStruct()) || DoesEntityHaveTag(EntityManager, MassEntityHandle, FMassStatePauseTag::StaticStruct());
			bool bIsMovingWhileAttacking = CombatStatsPtr && CombatStatsPtr->bCanMoveWhileAttacking && bIsAttackingOrPausing;

			if (!bIsMovingWhileAttacking)
			{
				SetUnitState_Replication(Unit, 3);
				Unit->SwitchEntityTagByState(UnitData::Chase, Unit->UnitStatePlaceholder);
			}
		}
		return;
	}

	if (UseUnrealEnginePathFinding)
	{
		// Delegate to UE pathfinding batched move
		LeftClickAMoveUEPFMass(Units, Locations, AttackT);
		for (int32 i = 0; i < Count; ++i)
		{
			if (Units[i])
			{
				Units[i]->RemoveFocusEntityTarget();
			}
		}
	}
	else
	{
		// Fallback: custom pathfinding per unit
		for (int32 i = 0; i < Count; ++i)
		{
			AUnitBase* Unit = Units[i];
			if (!Unit || Unit->UnitState == UnitData::Dead) continue;
			LeftClickAMove(Unit, Locations[i]);
			Unit->RemoveFocusEntityTarget();
		}
	}
}

void ACustomControllerBase::LeftClickAMoveUEPFMass_Implementation(const TArray<AUnitBase*>& Units, const TArray<FVector>& Locations, bool AttackT)
{
	if (IsSpectatorController()) return; // Spectators may select, not command (IsSpectatorController).
	const int32 Count = FMath::Min(Units.Num(), Locations.Num());
	if (Count <= 0) return;

	TArray<AUnitBase*> BatchUnits;
	TArray<FVector> BatchLocations;
	TArray<float> BatchSpeeds;

	UMassEntitySubsystem* MassSubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>();
	if (!MassSubsystem) return;
	FMassEntityManager& EntityManager = MassSubsystem->GetMutableEntityManager();

	for (int32 i = 0; i < Count; ++i)
	{
		AUnitBase* Unit = Units[i];
		if (!Unit) continue;
		if (!Unit->IsInitialized) continue;
		ATransportUnit::ReleaseLandedForMoveOrder(Unit); // a dropship held on the ground takes off for the order
		if (!Unit->CanMove) continue;

		if (Unit->CurrentSnapshot.AbilityClass)
		{
			UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
			if (AbilityCDO && !AbilityCDO->AbilityCanBeCanceled) continue;
			else CancelCurrentAbility(Unit);
		}

		FMassEntityHandle MassEntityHandle = Unit->MassActorBindingComponent ? Unit->MassActorBindingComponent->GetMassEntityHandle() : FMassEntityHandle();
		// #130: an unset or already unregistered handle runs into a null archetype
		// and triggers "Assertion failed: CurrentArchetype". Reproduced by the AI, which uses this
		// path via LeftClickAttackMass. Same safeguard as at the spot from #98.
		const bool bEntityValid = MassEntityHandle.IsSet() && EntityManager.IsEntityValid(MassEntityHandle);
		FMassCombatStatsFragment* CombatStatsPtr = bEntityValid
			? EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(MassEntityHandle)
			: nullptr;
		bool bIsAttackingOrPausing = bEntityValid && (DoesEntityHaveTag(EntityManager, MassEntityHandle, FMassStateAttackTag::StaticStruct()) || DoesEntityHaveTag(EntityManager, MassEntityHandle, FMassStatePauseTag::StaticStruct()));
		bool bIsMovingWhileAttacking = CombatStatsPtr && CombatStatsPtr->bCanMoveWhileAttacking && bIsAttackingOrPausing;

		// RunSpeed, NOT BaseRunSpeed - see below.
		//
		// There are two movement paths: the Mass processors read FMassCombatStatsFragment::RunSpeed
		// (fed from Attributes->GetRunSpeed()), the player commands read BaseRunSpeed until
		// 11.09.2026. So a haste point from the attribute tree sped up the AI movement,
		// but not what the player clicks. BaseRunSpeed is now purely a
		// restore point for ResetTalents/ResetLevel.
		float Speed = Unit->Attributes->GetRunSpeed();
		if (!bIsMovingWhileAttacking)
		{
			SetUnitState_Replication(Unit, 1);
		}
		Unit->SetRdyForTransport(false);

		if (Unit->bIsMassUnit)
		{
			BatchUnits.Add(Unit);
			BatchLocations.Add(Locations[i]);
			BatchSpeeds.Add(Speed);
		}
		else if (UseUnrealEnginePathFinding)
		{
			RightClickRunUEPF(Unit, Locations[i], true);
		}
	}

	if (BatchUnits.Num() > 0)
	{
		TArray<float> BatchRadii;
		for (AUnitBase* Unit : BatchUnits)
		{
			BatchRadii.Add(Unit->MovementAcceptanceRadius);
		}
  Server_Batch_CorrectSetUnitMoveTargets(GetWorld(), BatchUnits, BatchLocations, BatchSpeeds, BatchRadii, AttackT, true);
	}
}

TArray<FVector> ACustomControllerBase::DistributeAlongPath(const TArray<FVector>& Path, int32 NumPoints)
{
	TArray<FVector> Points;
	if (NumPoints <= 0 || Path.Num() == 0)
	{
		return Points;
	}
	if (Path.Num() == 1)
	{
		Points.Init(Path[0], NumPoints);
		return Points;
	}

	// Cumulative arc length, so spacing is even along the CURVE rather than along the chord.
	TArray<float> Cumulative;
	Cumulative.Reserve(Path.Num());
	Cumulative.Add(0.f);
	for (int32 i = 1; i < Path.Num(); ++i)
	{
		Cumulative.Add(Cumulative[i - 1] + FVector::Dist2D(Path[i - 1], Path[i]));
	}
	const float Total = Cumulative.Last();

	Points.Reserve(NumPoints);
	if (Total <= KINDA_SMALL_NUMBER)
	{
		Points.Init(Path[0], NumPoints);
		return Points;
	}

	int32 Segment = 0;
	for (int32 i = 0; i < NumPoints; ++i)
	{
		// Endpoints inclusive: the first and last unit stand on the ends of the drawn stroke.
		const float Target = (NumPoints == 1) ? (Total * 0.5f)
		                                      : (Total * static_cast<float>(i) / static_cast<float>(NumPoints - 1));

		while (Segment < Cumulative.Num() - 2 && Cumulative[Segment + 1] < Target)
		{
			++Segment;
		}

		const float SegLen = Cumulative[Segment + 1] - Cumulative[Segment];
		const float Alpha = (SegLen <= KINDA_SMALL_NUMBER) ? 0.f
		                                                   : FMath::Clamp((Target - Cumulative[Segment]) / SegLen, 0.f, 1.f);
		Points.Add(FMath::Lerp(Path[Segment], Path[Segment + 1], Alpha));
	}

	return Points;
}

void ACustomControllerBase::HandleAttackMovePressed()
{
    // 1) get world hit under cursor for ground and pawn
    	
    FHitResult HitPawn;
    // Same cascade as for selection: without it no building and no build site could be clicked
    // as target of an attack command (the pawn trace passes through both).
    GetSelectableHitUnderCursor(HitPawn);
    AUnitBase* TargetUnit = GetUnitFromHitResult(HitPawn);
    AActor* CursorHitActor = TargetUnit ? static_cast<AActor*>(TargetUnit) : (HitPawn.bBlockingHit ? HitPawn.GetActor() : nullptr);

    FHitResult Hit;
    GetHitResultUnderCursor(ECollisionChannel::ECC_Visibility, false, Hit);

    int32 NumUnits = SelectedUnits.Num();
    if (NumUnits == 0)
    {
        AttackToggled = false;
        return;
    }

	// As with the march order: an attack order detaches the unit from its waypoint.
	ClearWaypointForManualOrder(SelectedUnits);

    // Consistency: Sort units by radius so that formation validation and assignment match Move logic
    TArray<AUnitBase*> UnitsToProcess = SelectedUnits;
    UnitsToProcess.Sort([](const AUnitBase& A, const AUnitBase& B) {
        float RA = 50.0f;
        if (A.GetCapsuleComponent()) RA = A.GetCapsuleComponent()->GetScaledCapsuleRadius();
        float RB = 50.0f;
        if (B.GetCapsuleComponent()) RB = B.GetCapsuleComponent()->GetScaledCapsuleRadius();
        return RA > RB;
    });

    FVector AdjustedLocation = Hit.Location;
    TArray<FVector> Offsets;
    float UsedSpacing;
        
    // If we are not clicking directly on a pawn, validate and adjust the grid on the NavMesh
    if (!HitPawn.bBlockingHit)
    {
        ValidateAndAdjustGridLocation(UnitsToProcess, AdjustedLocation, Offsets, UsedSpacing);
    }
    else
    {
        UsedSpacing = GridSpacing;
        Offsets = ComputeSlotOffsetsDirectional(UnitsToProcess, UsedSpacing, ComputeApproachDirection(UnitsToProcess, AdjustedLocation));
    }

    AWaypoint* BWaypoint = nullptr;
    bool PlayWaypointSound = false;
    bool PlayAttackSound   = false;

    // 3) issue each unit (collect arrays for mass units)
    TArray<AUnitBase*> MassUnits;
    TArray<FVector>    MassLocations;
    TArray<AUnitBase*> BuildingUnits;
    TArray<FVector>    BuildingLocs;
    for (int32 i = 0; i < NumUnits; ++i)
    {
        AUnitBase* U = UnitsToProcess[i];
        if (U == nullptr || U == CameraUnitWithTag) continue;
        
        // OPTIMIZATION: Cast once per iteration using the flag
        ABuildingBase* B = U->bIsBuilding ? static_cast<ABuildingBase*>(U) : nullptr;

        // Buildings and construction sites (rally-waypoint owners) use the exact click location.
        FVector RunLocation = (U->bIsBuilding || U->bIsConstructionUnit) ? (FVector)Hit.Location : AdjustedLocation + Offsets[i];

        bool bNavMod;
        RunLocation = TraceRunLocation(RunLocation, bNavMod);
        if (bNavMod) continue; // || IsLocationInDirtyArea(RunLocation)
        
        bool bSuccess = false;

        // FIX: Check if building can attack and we have a valid target unit
        bool bIsBuildingFocus = (B && B->CanAttack && TargetUnit);

        if (!bIsBuildingFocus)
        {
            SetBuildingWaypoint(RunLocation, U, BWaypoint, PlayWaypointSound, bSuccess);
        }

        if (bSuccess)
        {
            // waypoint placed
            BuildingUnits.Add(U);
            BuildingLocs.Add(RunLocation);
        }
        else
        {
            DrawCircleAtLocation(GetWorld(), RunLocation, FColor::Red);
            if (U->bIsMassUnit)
            {
                MassUnits.Add(U);
                MassLocations.Add(RunLocation);
            }
            else
            {
                // TargetUnit comes from GetSelectableHitUnderCursor further above and thus carries
                // the hover fallback - the conversion no longer has to trace itself.
                LeftClickAttack(U, RunLocation, TargetUnit);
            }

            PlayAttackSound = true;
        }

        // still fire any dragged ability on each unit
        FireAbilityMouseHit(U, Hit);
    }

    if (BuildingUnits.Num() > 0)
    {
        Server_Batch_SetBuildingWaypoints(BuildingLocs, BuildingUnits);
    }

    if (MassUnits.Num() > 0)
    {
        LeftClickAttackMass(MassUnits, MassLocations, AttackToggled, CursorHitActor);
    }

    AttackToggled = false;

    // 4) play sounds
    if (WaypointSound && PlayWaypointSound)
    {
        UGameplayStatics::PlaySound2D(this, WaypointSound, GetSoundMultiplier());
    }
    if (AttackSound && PlayAttackSound)
    {
        UGameplayStatics::PlaySound2D(this, AttackSound, GetSoundMultiplier());
    }
}

void ACustomControllerBase::Batch_RemoveRotateToMouseTag()
{
	if (SelectedUnits.Num() > 0)
	{
		BatchSetRotateToMouseTagLocally(SelectedUnits, false);
		Server_BatchSetRotateToMouseTag(SelectedUnits, false);
	}
}
