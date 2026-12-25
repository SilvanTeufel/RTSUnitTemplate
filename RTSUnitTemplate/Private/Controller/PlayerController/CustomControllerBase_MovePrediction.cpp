// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// ACustomControllerBase: client move prediction and batch-move notification (split from CustomControllerBase.cpp, 22.12.2026 - no logic change).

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


void ACustomControllerBase::NotifyClientsOfBatchMove(
	const TArray<AUnitBase*>& Units,
	const TArray<FVector>& UsedTargets,
	const TArray<float>& DesiredSpeeds,
	const TArray<float>& AcceptanceRadii,
	bool AttackT,
	bool bResetHoldPosition,
	bool bResetFollowTarget,
	bool bOriginatorPredictsLocally)
{
	UWorld* PCWorld = GetWorld();
	if (!PCWorld || Units.Num() == 0)
	{
		return;
	}

	// One RPC for the whole order. ClientPredictMaxPerRPC = 0 means unlimited; there used to be
	// a fixed split at 200 here that needlessly spread one order over several packets.
	const int32 MaxPerRPC = (ClientPredictMaxPerRPC > 0) ? ClientPredictMaxPerRPC : Units.Num();

	for (int32 i = 0; i < Units.Num(); i += MaxPerRPC)
	{
		const int32 CurrentBatchNum = FMath::Min(MaxPerRPC, Units.Num() - i);

		// Replicated UnitIndices instead of actor pointers: object references in RPCs can become null on the
		// receiver if their NetGUID is not resolved there (the "stuck
		// unit in combat" bug). Clients resolve the units locally via the binding cache.
		TArray<int32> BatchIndices;
		TArray<FVector> BatchLocations;
		TArray<float> BatchSpeeds;
		TArray<float> BatchRadii;

		BatchIndices.Reserve(CurrentBatchNum);
		BatchLocations.Reserve(CurrentBatchNum);
		BatchSpeeds.Reserve(CurrentBatchNum);
		BatchRadii.Reserve(CurrentBatchNum);

		for (int32 j = 0; j < CurrentBatchNum; ++j)
		{
			const int32 GlobalIdx = i + j;
			const AUnitBase* U = Units[GlobalIdx];
			// INDEX_NONE keeps the rows aligned; the client skips these entries.
			BatchIndices.Add(U ? U->UnitIndex : INDEX_NONE);
			BatchLocations.Add(UsedTargets.IsValidIndex(GlobalIdx) ? UsedTargets[GlobalIdx] : FVector::ZeroVector);
			BatchSpeeds.Add(DesiredSpeeds.IsValidIndex(GlobalIdx) ? DesiredSpeeds[GlobalIdx] : 0.f);
			BatchRadii.Add(AcceptanceRadii.IsValidIndex(GlobalIdx) ? AcceptanceRadii[GlobalIdx] : 0.f);
		}

		for (FConstPlayerControllerIterator It = PCWorld->GetPlayerControllerIterator(); It; ++It)
		{
			if (ACustomControllerBase* PC = Cast<ACustomControllerBase>(It->Get()))
			{
				// Spare the detour via the sender if it has already predicted locally -
				// otherwise it gets applied twice for it.
				if (bOriginatorPredictsLocally && PC == this)
				{
					continue;
				}
				PC->Client_Predict_Batch_CorrectSetUnitMoveTargets(nullptr, BatchIndices, BatchLocations, BatchSpeeds, BatchRadii, AttackT, bResetHoldPosition, bResetFollowTarget);
			}
		}
	}
}

void ACustomControllerBase::Batch_KickUnits(const TArray<AUnitBase*>& Units)
{
	UWorld* World = GetWorld();
	if (!World) return;

	UMassEntitySubsystem* MassSubsystem = World->GetSubsystem<UMassEntitySubsystem>();
	if (!MassSubsystem) return;

	FMassEntityManager& EntityManager = MassSubsystem->GetMutableEntityManager();
	UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(World);

	for (AUnitBase* Unit : Units)
	{
		if (!Unit) continue;

		// A running cast must NOT be touched by the kick.
		//
		// Further down the kick unconditionally removes FMassStateCastingTag (and for movable
		// units additionally sets Run + a new MoveTarget). It is meant to nudge freshly replicated
		// or frozen units - a unit in the middle of a cast is neither one nor the
		// other. Measured on 16.08.2026: casts on BP_BuildingBase_Singularian_DataCenter_C_1
		// ended in series after 0.86-1.75 s with cancelled=1 and state already 0/6, without any
		// EndCast ever arriving - the cast never reached its CastTime and no unit was created.
		//
		// Aggravating: in UServerReplicationKickProcessor the line
		// RemoveTag<FMassStateNeedsInitialKickTag> in the InitialKickQuery is commented out, so the tag stays and the
		// affected unit keeps being kicked permanently at ExecutionInterval 0.1 s.
		if (Unit->GetUnitState() == UnitData::Casting)
		{
			continue;
		}

		// On Client, we might be called before IsInitialized is true, but we still want to unfreeze.
		// However, we MUST have a valid mass entity.
		FMassEntityHandle EntityHandle = Unit->MassActorBindingComponent ? Unit->MassActorBindingComponent->GetMassEntityHandle() : FMassEntityHandle();
		if (!EntityManager.IsEntityActive(EntityHandle)) continue;

		FVector CurrentLocation = Unit->GetMassActorLocation();
		FVector ProjectLocation = CurrentLocation;

		// Ensure vertical alignment and movement state for mobile units
		if (Unit->CanMove)
		{
			if (NavSys)
			{
				FNavLocation NavLoc;
				// Using a larger Z-extent (500.f) to ensure units spawned above the grid are correctly snapped down.
				if (NavSys->ProjectPointToNavigation(CurrentLocation, NavLoc, FVector(200.f, 200.f, 500.f)))
				{
					ProjectLocation = NavLoc.Location;
				}
			}

			if (FMassMoveTargetFragment* MoveTarget = EntityManager.GetFragmentDataPtr<FMassMoveTargetFragment>(EntityHandle))
			{
				// Refined to work like Batch_CorrectSetUnitMoveTargets:
				// Use UpdateMoveTarget instead of StopMovement to trigger "Move" action
				UpdateMoveTarget(*MoveTarget, ProjectLocation, Unit->Attributes->GetRunSpeed(), World);
				MoveTarget->DistanceToGoal = 0.f;
				MoveTarget->SlackRadius = 50.f;
			}
			
			// Re-add Run tag as it's done in Batch_CorrectSetUnitMoveTargets
			EntityManager.Defer().AddTag<FMassStateRunTag>(EntityHandle);
		}

		// Tags Manipulation: Synchronize state between Server and Client
		EntityManager.Defer().AddTag<FMassStateDetectTag>(EntityHandle);
		
		EntityManager.Defer().RemoveTag<FMassStateIdleTag>(EntityHandle);
		EntityManager.Defer().RemoveTag<FMassStateFrozenTag>(EntityHandle);
		EntityManager.Defer().RemoveTag<FMassStateNeedsInitialKickTag>(EntityHandle);

		// Comprehensive tag removal to match Batch_CorrectSetUnitMoveTargets
		EntityManager.Defer().RemoveTag<FMassStateChaseTag>(EntityHandle);
		EntityManager.Defer().RemoveTag<FMassStateAttackTag>(EntityHandle);
		EntityManager.Defer().RemoveTag<FMassStatePauseTag>(EntityHandle);
		EntityManager.Defer().RemoveTag<FMassStatePatrolRandomTag>(EntityHandle);
		EntityManager.Defer().RemoveTag<FMassStatePatrolIdleTag>(EntityHandle);
		EntityManager.Defer().RemoveTag<FMassStateCastingTag>(EntityHandle);
		EntityManager.Defer().RemoveTag<FMassStateIsAttackedTag>(EntityHandle);
		EntityManager.Defer().RemoveTag<FMassStateGoToBaseTag>(EntityHandle);
		EntityManager.Defer().RemoveTag<FMassStateGoToBuildTag>(EntityHandle);
		EntityManager.Defer().RemoveTag<FMassStateBuildTag>(EntityHandle);
		EntityManager.Defer().RemoveTag<FMassStateRepairTag>(EntityHandle);
		EntityManager.Defer().RemoveTag<FMassStateGoToRepairTag>(EntityHandle);
		EntityManager.Defer().RemoveTag<FMassStateGoToResourceExtractionTag>(EntityHandle);
		EntityManager.Defer().RemoveTag<FMassStateResourceExtractionTag>(EntityHandle);

		if (Unit->MassActorBindingComponent && !Unit->MassActorBindingComponent->StopSeparation && !Cast<AConstructionUnit>(Unit))
		{
			EntityManager.Defer().RemoveTag<FMassStateStopSeparationTag>(EntityHandle);
		}
	}
    
	// Crucial: Flush commands so tags are applied immediately for the next simulation tick
	EntityManager.FlushCommands();
}

FMassEntityHandle ACustomControllerBase::ApplyMovePredictionToUnit(
	FMassEntityManager& EntityManager,
	UWorld* World,
	AUnitBase* Unit,
	const FVector& NewTargetLocation,
	float DesiredSpeed,
	float AcceptanceRadius,
	bool AttackT,
	bool bResetHoldPosition,
	bool bResetFollowTarget)
{
	if (!Unit || !World)
	{
		return FMassEntityHandle();
	}
	if (!Unit->IsInitialized)
	{
		return FMassEntityHandle();
	}
	if (!Unit->CanMove)
	{
		return FMassEntityHandle();
	}
	if (Unit->UnitState == UnitData::Dead)
	{
		return FMassEntityHandle();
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

	// Worker move-command prediction: clear job + AutoMining on client to match server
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

	FMassEntityHandle MassEntityHandle = Unit->MassActorBindingComponent ? Unit->MassActorBindingComponent->GetMassEntityHandle() : FMassEntityHandle();

	if (!EntityManager.IsEntityValid(MassEntityHandle))
	{
		return FMassEntityHandle();
	}

	FMassCombatStatsFragment* CombatStatsPtr = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(MassEntityHandle);

	FMassAIStateFragment* AiStatePtr = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(MassEntityHandle);
	if (!AiStatePtr)
	{
		return FMassEntityHandle();
	}

	// Crucial: reset switching state so the move command is processed immediately by client processors.
	// SwitchingStateClient must also be cleared: several client state processors early-out
	// (`if (SwitchingStateClient) continue;`) while it is latched true (e.g. from a worker arrival
	// transition), which would make them skip the freshly commanded unit for a tick.
	AiStatePtr->SwitchingState = false;
	AiStatePtr->SwitchingStateClient = false;
	AiStatePtr->StateTimer = 0.f;

	AiStatePtr->StoredLocation = NewTargetLocation;

	bool bIsAttackingOrPausing = DoesEntityHaveTag(EntityManager, MassEntityHandle, FMassStateAttackTag::StaticStruct()) || DoesEntityHaveTag(EntityManager, MassEntityHandle, FMassStatePauseTag::StaticStruct());
	bool bIsMovingWhileAttacking = CombatStatsPtr && CombatStatsPtr->bCanMoveWhileAttacking && bIsAttackingOrPausing;


	if (!bIsMovingWhileAttacking)
	{
		AiStatePtr->PlaceholderSignal = UnitSignals::Run;
	}

	// Add Run tag so client processors include this entity immediately
	if (!bIsMovingWhileAttacking)
	{
		Unit->SetUnitState(UnitData::Run);
		EntityManager.Defer().AddTag<FMassStateRunTag>(MassEntityHandle);
	}
	// Tagging and prediction
	if (FMassClientPredictionFragment* PredFrag = EntityManager.GetFragmentDataPtr<FMassClientPredictionFragment>(MassEntityHandle))
	{
		PredFrag->Location = NewTargetLocation;
		PredFrag->PredDesiredSpeed = DesiredSpeed;
		PredFrag->PredAcceptanceRadius = AcceptanceRadius;
		PredFrag->bHasData = true;
		PredFrag->PredSource = 6; // [PredDiag]
		// New order: the "server is standing" hold of the distance brake stems from the STANDSTILL before and
		// must not hold back the new move. Measured 07.10.2026: units set off only late
		// or not at all, because after the 0.6 s free run the hold was still engaged before the
		// first server movement (5 Hz bubble) arrived.
		PredFrag->AuthStillStreak = 0;
		PredFrag->bAuthStillHalt = false;
		// Stamp the command time so ApplyReplicatedTagBits can let this predicted Run beat the
		// stale replicated worker bits for a bounded grace window (see bSuppressWorkerStomp).
		PredFrag->CommandPredictTime = World->GetTimeSeconds();
	}

	// Update path fragment for client-side visualization/logic if Shift is held
	if (this->IsShiftPressed && Unit->bIsMassUnit)
	{
		if (FMassUnitPathFragment* PathFrag = EntityManager.GetFragmentDataPtr<FMassUnitPathFragment>(MassEntityHandle))
		{
			if (PathFrag->Waypoints.Num() < 10)
			{
				PathFrag->Waypoints.Add(NewTargetLocation);
				PathFrag->bAttackMoveDuringPath = AttackT;
				PathFrag->bAttackToggled = AttackT;
				PathFrag->bIgnoreEnemiesDuringPath = !AttackT;
			}
		}
	}
	else if (!this->IsShiftPressed && Unit->bIsMassUnit)
	{
		if (FMassUnitPathFragment* PathFrag = EntityManager.GetFragmentDataPtr<FMassUnitPathFragment>(MassEntityHandle))
		{
			PathFrag->Waypoints.Reset();
			PathFrag->CurrentIndex = 0;
			PathFrag->bIgnoreEnemiesDuringPath = false;
			PathFrag->bAttackMoveDuringPath = false;
		}
	}
	// Ensure client won't skip movement this tick
	AiStatePtr->CanMove = true;
	if (bResetHoldPosition)
	{
		AiStatePtr->HoldPosition = false;
	}

	// Reset local path state to avoid stale path following from previous order
	if (FUnitNavigationPathFragment* PathFrag = EntityManager.GetFragmentDataPtr<FUnitNavigationPathFragment>(MassEntityHandle))
	{
		PathFrag->ResetPath();
		PathFrag->bIsPathfindingInProgress = false;
	}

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

	// Strip other mutually exclusive state tags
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

	// Whoever keeps fighting on the move does not march - no formation group.
	return bIsMovingWhileAttacking ? FMassEntityHandle() : MassEntityHandle;
}

void ACustomControllerBase::Client_Predict_Batch_CorrectSetUnitMoveTargets_Implementation(
	UObject* WorldContextObject,
	const TArray<int32>& UnitIndices,
	const TArray<FVector>& NewTargetLocations,
	const TArray<float>& DesiredSpeeds,
	const TArray<float>& AcceptanceRadii,
	bool AttackT,
	bool bResetHoldPosition,
	bool bResetFollowTarget)
{
	//UE_LOG(LogRTSController, Warning, TEXT("[Client][Prediction] Received batch prediction request: Units=%d"), Units.Num());
	// Run prediction only on non-authority (clients). Avoid double-applying on listen servers.

	if (HasAuthority())
	{
		//UE_LOG(LogRTSController, Warning, TEXT("[Client][Prediction] Early return: HasAuthority()==true. Skipping client prediction."));
		return;
	}

	UWorld* World = nullptr;
	if (WorldContextObject)
	{
		World = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::LogAndReturnNull);
	}
	if (!World)
	{
		World = GetWorld();
	}
	if (!World)
	{
		//UE_LOG(LogRTSController, Warning, TEXT("[Client][Prediction] Early return: World is null (WorldContextObject=%s)."), *GetNameSafe(WorldContextObject));
		return;
	}

	UMassEntitySubsystem* MassSubsystem = World->GetSubsystem<UMassEntitySubsystem>();
	if (!MassSubsystem)
	{
		//UE_LOG(LogRTSController, Warning, TEXT("[Client][Prediction] Early return: MassEntitySubsystem is null for world %s."), *GetNameSafe(World));
		return;
	}
	FMassEntityManager& EntityManager = MassSubsystem->GetMutableEntityManager();

	const int32 Count = FMath::Min3(UnitIndices.Num(), NewTargetLocations.Num(), DesiredSpeeds.Num());

	// Resolve units locally from their replicated UnitIndex via the shared binding cache.
	// Refresh once up front (throttled); if a commanded unit is missing (recent spawn) we force a
	// single rescan below and retry, so freshly-spawned units aren't silently dropped.
	URTSWorldCacheSubsystem* CacheSub = World->GetSubsystem<URTSWorldCacheSubsystem>();
	if (CacheSub)
	{
		CacheSub->RebuildBindingCacheIfNeeded();
	}
	bool bForcedCacheRebuild = false;

	UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(World);
	if (NavSys && NewTargetLocations.Num() > 0)
	{
		FNavLocation NavLoc;
		if (!NavSys->ProjectPointToNavigation(NewTargetLocations[0], NavLoc, NavMeshProjectionExtent))
		{
			//UE_LOG(LogRTSController, Warning, TEXT("[Client][Prediction] Early return: Target location %s is not on NavMesh."), *NewTargetLocations[0].ToString());
			return;
		}
	}

	//UE_LOG(LogRTSController, Warning, TEXT("[Client][Prediction] Begin batch: Units=%d Targets=%d Speeds=%d Count=%d World=%s"), Units.Num(), NewTargetLocations.Num(), DesiredSpeeds.Num(), Count, *GetNameSafe(World));
	// Formation: form the same group as on the server - from the same (server-checked)
	// targets. So the client computes the same speed/side regulation instead of running against the
	// server (that was the heavy stutter: client full speed, server regulated).
	TArray<FMassEntityHandle> FormationEntities;
	TArray<FVector> FormationTargets;
	for (int32 Index = 0; Index < Count; ++Index)
	{
		const int32 UnitIndex = UnitIndices[Index];
		if (UnitIndex == INDEX_NONE)
		{
			//UE_LOG(LogRTSController, Warning, TEXT("[BatchMove][Client][%d] UnitIndex == INDEX_NONE. Skipping."), Index);
			continue;
		}

		// UnitIndex -> binding component -> owning actor. Resolved locally, so it survives even when
		// an actor-pointer RPC arg would have arrived null (unmapped NetGUID under relevance churn).
		UMassActorBindingComponent* Bind = CacheSub ? CacheSub->FindBindingByUnitIndex(UnitIndex) : nullptr;
		if (!Bind && CacheSub && !bForcedCacheRebuild)
		{
			// Commanded unit not cached yet (recent spawn): force one rescan this batch and retry.
			CacheSub->RebuildBindingCacheIfNeeded(0.f);
			bForcedCacheRebuild = true;
			Bind = CacheSub->FindBindingByUnitIndex(UnitIndex);
		}
		AUnitBase* Unit = Bind ? Cast<AUnitBase>(Bind->GetOwner()) : nullptr;
		if (!Unit)
		{
			//UE_LOG(LogRTSController, Warning, TEXT("[BatchMove][Client][%d] No unit for UnitIndex=%d. Skipping."), Index, UnitIndex);
			continue;
		}

		// Apply the shared prediction logic for this resolved unit. Skips (not initialized / can't move /
		// dead / invalid entity) are handled inside the helper. Flush happens once after the loop.
		const FMassEntityHandle Marching = ApplyMovePredictionToUnit(EntityManager, World, Unit, NewTargetLocations[Index], DesiredSpeeds[Index], AcceptanceRadii[Index], AttackT, bResetHoldPosition, bResetFollowTarget);
		if (Marching.IsSet())
		{
			FormationEntities.Add(Marching);
			FormationTargets.Add(NewTargetLocations[Index]);
		}
	}
	ApplyFormationGroup(EntityManager, World, FormationEntities, FormationTargets, Count, /*bRespectShift=*/false);
	// Ensure deferred commands (tags added/removed) are applied immediately so prediction is visible to processors
	EntityManager.FlushCommands();
	//UE_LOG(LogRTSController, Warning, TEXT("[Client][Prediction] Flushed deferred Mass commands for batch (%d units)"), Count);
	
}
