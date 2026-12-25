// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// UUnitStateProcessor: state switching, idle/patrol switcher, placeholder state (split from UnitStateProcessor.cpp, 22.12.2026 - no logic change).

#include "Mass/Signals/UnitStateProcessor.h"
#include "Core/RTSLog.h"
#include "AIController.h"
#include "CanvasTypes.h"
#include "MassSignalSubsystem.h"
#include "MassEntitySubsystem.h"
#include "MassEntityManager.h"
#include "MassActorSubsystem.h"
#include "MassNavigationSubsystem.h"
#include "Characters/Unit/UnitBase.h" // Include your AUnitBase header
#include "Mass/Signals/MySignals.h" // Include your signal definition header
#include "Characters/Unit/MassUnitBase.h"
#include "Mass/MassUnitVisualFragments.h"
#include "Widgets/UnitBaseHealthBar.h"
#include "MassMovementFragments.h"
#include "MassCommonFragments.h"
#include "Mass/UnitMassTag.h"
#include "Math/Vector2D.h"
#include "MassExecutionContext.h"
#include "MassNavigationFragments.h"
#include "Characters/Unit/BuildingBase.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "Core/RTSFileMeasurement.h"
#include "Components/StaticMeshComponent.h"
#include "Actors/WorkArea.h"
#include "Actors/Waypoint.h"
#include "Actors/EnergyWall.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "GameModes/ResourceGameMode.h"
#include "System/ResourceVisualManager.h"
#include "GameModes/RTSGameModeBase.h"
#include "Engine/CanvasRenderTarget2D.h"
#include "Engine/Canvas.h"
#include "Engine/TextureRenderTarget2D.h"
#include "CanvasItem.h"
#include "CanvasTypes.h"
#include "NavModifierComponent.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "Engine/World.h"
#include "Engine/EngineTypes.h"
#include "Kismet/KismetRenderingLibrary.h"
#include "Engine/GameViewportClient.h"
#include "Mass/States/ChaseStateProcessor.h"
#include "Async/Async.h"
#include "NavigationSystem.h"
#include "Mass/Projectile/ProjectileVisualManager.h"
#include "NiagaraFunctionLibrary.h"
#include "Kismet/GameplayStatics.h"
#include "Characters/Unit/UnitBase.h"
#include "StructUtils/InstancedStruct.h"
#include "Mass/Signals/MySignals.h"
#include "Actors/Projectile.h"
#include "Actors/EffectArea.h"
#include "NavAreas/NavArea_Obstacle.h"
#include "EngineUtils.h"
#include "MassReplicationFragments.h"
#include "Mass/Replication/UnitClientBubbleInfo.h"
#include "Mass/Replication/UnitRegistryReplicator.h"
#include "Mass/Replication/ReplicationSettings.h"
#include "Characters/Unit/PerformanceUnit.h"
#include "Characters/Unit/TransportUnit.h"
#include "Characters/Unit/BuildingBase.h"
#include "Components/CapsuleComponent.h"
#include "Core/CollisionUtils.h"
#include "Core/RTSUnitUtils.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "System/AutoAbilitySubsystem.h"
using namespace RTSUnitUtils;


void UUnitStateProcessor::SwitchState(FName SignalName, FMassEntityHandle& Entity, const FMassEntityManager& EntityManager)
{
	
	        // Check entity validity *on the game thread*
            if (!EntityManager.IsEntityActive(Entity)) 
            {
                return;
            }
            // Get fragments and actors *on the game thread*
            FMassActorFragment* ActorFragPtr = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
			FMassAIStateFragment* StateFragment = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity);

	
			//FMassCombatStatsFragment* CombatStatsFrag = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(Entity);
			//if (CombatStatsFrag->TeamId == 3)
			//UE_LOG(LogRTSMass, Error, TEXT("SwitchState! %s"), *SignalName.ToString());
	
	
            if (ActorFragPtr)
            {
                if (StateFragment)
                {
                    StateFragment->SwitchingStateClient = false;
                }
                AActor* Actor = ActorFragPtr->GetMutable(); 
                if (IsValid(Actor)) 
                {
                    AUnitBase* UnitBase = Cast<AUnitBase>(Actor);
                    AEffectArea* EffectArea = Cast<AEffectArea>(Actor);
            
                    if (UnitBase)
                    {
                        // *** Mass Tag Modifications MUST be inside the Game Thread Task ***
                        // --- Remove old tags ---
                        // Note: Using EntityManager directly here, NOT a separate command buffer object usually.
                        if (SignalName != UnitSignals::Idle)EntityManager.Defer().RemoveTag<FMassStateIdleTag>(Entity);
                        if (SignalName != UnitSignals::Chase)EntityManager.Defer().RemoveTag<FMassStateChaseTag>(Entity);
                        if (SignalName != UnitSignals::Attack)EntityManager.Defer().RemoveTag<FMassStateAttackTag>(Entity);
                        if (SignalName != UnitSignals::Pause)EntityManager.Defer().RemoveTag<FMassStatePauseTag>(Entity);
                        //if (SignalName != UnitSignals::Dead)EntityManager.Defer().RemoveTag<FMassStateDeadTag>(Entity); 
                        if (SignalName != UnitSignals::Run)EntityManager.Defer().RemoveTag<FMassStateRunTag>(Entity);
                        if (SignalName != UnitSignals::PatrolRandom)EntityManager.Defer().RemoveTag<FMassStatePatrolRandomTag>(Entity);
                        if (SignalName != UnitSignals::PatrolIdle)EntityManager.Defer().RemoveTag<FMassStatePatrolIdleTag>(Entity);
                        if (SignalName != UnitSignals::Casting)EntityManager.Defer().RemoveTag<FMassStateCastingTag>(Entity);
                    	if (SignalName != UnitSignals::IsAttacked)EntityManager.Defer().RemoveTag<FMassStateIsAttackedTag>(Entity);

                    	if (SignalName != UnitSignals::GoToBase) EntityManager.Defer().RemoveTag<FMassStateGoToBaseTag>(Entity);
                    	if (SignalName != UnitSignals::GoToBuild) EntityManager.Defer().RemoveTag<FMassStateGoToBuildTag>(Entity);
						if (SignalName != UnitSignals::Build) EntityManager.Defer().RemoveTag<FMassStateBuildTag>(Entity);if (SignalName != UnitSignals::GoToResourceExtraction) EntityManager.Defer().RemoveTag<FMassStateGoToResourceExtractionTag>(Entity);
						if (SignalName != UnitSignals::ResourceExtraction) EntityManager.Defer().RemoveTag<FMassStateResourceExtractionTag>(Entity);
                        
						// Repair-specific
						if (SignalName != UnitSignals::GoToRepair) EntityManager.Defer().RemoveTag<FMassStateGoToRepairTag>(Entity);
						if (SignalName != UnitSignals::Repair) EntityManager.Defer().RemoveTag<FMassStateRepairTag>(Entity);
                        	
                     // --- Add new tag ---
                    	if (SignalName == UnitSignals::Idle)
                    	{
                    		if (StateFragment->CanAttack && StateFragment->IsInitialized)
                    		{
                    			EntityManager.Defer().AddTag<FMassStateDetectTag>(Entity);
                    		}
                    		
                    		EntityManager.Defer().AddTag<FMassStateIdleTag>(Entity);
                    		StateFragment->PlaceholderSignal = UnitSignals::Idle;
                    		UnitBase->UnitStatePlaceholder = UnitData::Idle;
         
                    	}
                        else if (SignalName == UnitSignals::Chase)
                        {
                        	if (StateFragment->CanAttack && StateFragment->IsInitialized) EntityManager.Defer().AddTag<FMassStateDetectTag>(Entity);

                        	// New chase, new yardstick: otherwise the stall watchdog keeps counting the
                        	// best distance of an EARLIER hunt and reports standstill right away.
                        	StateFragment->BestTargetDistance = TNumericLimits<float>::Max();
                        	StateFragment->BestTargetRefDestination = FVector::ZeroVector;
                        	StateFragment->NoProgressTimer = 0.f;

	                        EntityManager.Defer().AddTag<FMassStateChaseTag>(Entity);
                        }
                        else if (SignalName == UnitSignals::Attack)
                        {
                        	if (StateFragment->CanAttack && StateFragment->IsInitialized) EntityManager.Defer().AddTag<FMassStateDetectTag>(Entity);
                        	
	                        EntityManager.Defer().AddTag<FMassStateAttackTag>(Entity);
                        }
                        else if (SignalName == UnitSignals::Dead)
                        {
                        	StateFragment->DeathTime  = World->GetTimeSeconds();
	                        EntityManager.Defer().AddTag<FMassStateDeadTag>(Entity);

                            // If a ConstructionUnit dies: destroy its WorkArea and send its Worker back to placeholder
                            if (AConstructionUnit* CU = Cast<AConstructionUnit>(UnitBase))
                            {
                            	if (World && !World->IsNetMode(NM_Client))
                            	{
                         					// Destroy an orphaned rally waypoint the site carried but never handed off:
                         					// the site died before a building was spawned, so the waypoint was never
                         					// registered on a building and its AssignedUnitCount stays 0. The <=0 guard
                         					// protects a waypoint already handed to a finished building (count 1). The
                         					// success handoff destroys the CU via CU->Destroy, not this Dead signal.
                         					if (IsValid(CU->NextWaypoint) && CU->NextWaypoint->GetAssignedUnitCount() <= 0)
                         					{
                         						CU->NextWaypoint->Destroy(true, true);
                         					}
                         					CU->NextWaypoint = nullptr;
                         					if (CU->WorkArea)
                         					{
                         						// Clear back-reference and destroy the area
                         						if (CU->WorkArea->ConstructionUnit == CU)
                         						{
                         							CU->WorkArea->ConstructionUnit = nullptr;
                         						}
                         						CU->WorkArea->Destroy(false, true);
                         						CU->WorkArea = nullptr;
                         					}
                         					if (ABuildingBase* Host = Cast<ABuildingBase>(CU->Worker))
                         					{
                         						// A dead extension site frees its host again (the Blueprint IsDead unlock reads
                         						// the WorkArea/BuildArea pointers cleared right here).
                         						Host->RefreshExtensionBuildAbility();
                         					}
                         					if (CU->Worker)
                         					{
                         						// Optionally clear the worker's BuildArea to avoid dangling refs
                         						CU->Worker->BuildArea = nullptr;
                         						FMassEntityManager* WorkerMgr = nullptr;
                         						FMassEntityHandle WorkerEntity;
                         						if (CU->Worker->GetMassEntityData(WorkerMgr, WorkerEntity))
                         						{
                         							if (SignalSubsystem)
                         							{
                         								if (WorkerMgr && WorkerMgr->IsEntityValid(WorkerEntity))
                         								{
                         									// Split call to avoid macro parsing issues
                         									UMassSignalSubsystem* LocalSignalSubsystem = SignalSubsystem;
                         									LocalSignalSubsystem->SignalEntity(UnitSignals::SetUnitStatePlaceholder, WorkerEntity);
                         								}
                         							}
                         						}
                         					}
                            	}
                            }
                        }
                        else if (SignalName == UnitSignals::PatrolIdle)
                        {
                        	if (StateFragment->CanAttack && StateFragment->IsInitialized) EntityManager.Defer().AddTag<FMassStateDetectTag>(Entity);
                        	
	                        EntityManager.Defer().AddTag<FMassStatePatrolIdleTag>(Entity);
                        	StateFragment->PlaceholderSignal = UnitSignals::PatrolIdle;
                        	UnitBase->UnitStatePlaceholder = UnitData::PatrolIdle;
                        }
                       	else if (SignalName == UnitSignals::PatrolRandom)
                       	{
                       		if (StateFragment->CanAttack && StateFragment->IsInitialized)
                       		{
                       			EntityManager.Defer().AddTag<FMassStateDetectTag>(Entity);
                       		}

                        	EntityManager.Defer().AddTag<FMassStatePatrolRandomTag>(Entity);
                        	StateFragment->PlaceholderSignal = UnitSignals::PatrolRandom;
                        	UnitBase->UnitStatePlaceholder = UnitData::PatrolRandom;
                        }
                        else if (SignalName == UnitSignals::Pause)
                        {
                        	//if (!UnitBase->bUseSkeletalMovement) return;
                        	
                        	if (StateFragment->CanAttack && StateFragment->IsInitialized) EntityManager.Defer().AddTag<FMassStateDetectTag>(Entity);

                        	EntityManager.Defer().AddTag<FMassStatePauseTag>(Entity);
                        }
                        else if (SignalName == UnitSignals::Run)
                        {
                        	// New move command, new yardstick for the stall watchdog - otherwise
                        	// the best distance of an EARLIER target keeps counting and it reports
                        	// standstill right away.
                        	StateFragment->BestTargetDistance = TNumericLimits<float>::Max();
                        	StateFragment->BestTargetRefDestination = FVector::ZeroVector;
                        	StateFragment->NoProgressTimer = 0.f;

	                        EntityManager.Defer().AddTag<FMassStateRunTag>(Entity);
                        	StateFragment->PlaceholderSignal = UnitSignals::Run;
                        	UnitBase->UnitStatePlaceholder = UnitData::Run;
                        }
                        else if (SignalName == UnitSignals::Casting) { EntityManager.Defer().AddTag<FMassStateCastingTag>(Entity); }
                        else if (SignalName == UnitSignals::GoToRepair)
                        {
                            EntityManager.Defer().AddTag<FMassStateGoToRepairTag>(Entity);
                            StateFragment->PlaceholderSignal = UnitSignals::GoToRepair;
                            UnitBase->UnitStatePlaceholder = UnitData::GoToRepair;
                        }
                        else if (SignalName == UnitSignals::Repair)
                        {
                            EntityManager.Defer().AddTag<FMassStateRepairTag>(Entity);
                            StateFragment->PlaceholderSignal = UnitSignals::Repair;
                            UnitBase->UnitStatePlaceholder = UnitData::Repair;
                        }
                        else if (SignalName == UnitSignals::IsAttacked)
                        {
                        	if (StateFragment->CanAttack && StateFragment->IsInitialized) EntityManager.Defer().AddTag<FMassStateDetectTag>(Entity);

                        	EntityManager.Defer().AddTag<FMassStateIsAttackedTag>(Entity);
                        }else if (SignalName == UnitSignals::GoToBase)
                        {
                        	EntityManager.Defer().AddTag<FMassStateGoToBaseTag>(Entity);
                        	StateFragment->PlaceholderSignal = UnitSignals::GoToBase;
                        	UnitBase->UnitStatePlaceholder = UnitData::GoToBase;
                        }else if (SignalName == UnitSignals::GoToBuild)
                        {
                        	// Add worker to BuildArea worker list when starting to go build
                        	bool SetTag = false;
                        	if (UnitBase && UnitBase->IsWorker)
                        	{
                        		if (AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(UnitBase))
                        		{
                        			if (Worker->BuildArea && Worker->BuildArea->Workers.Num() > Worker->BuildArea->MaxWorkerCount)
                        			{
                        				EntityManager.Defer().AddTag<FMassStateGoToBaseTag>(Entity);
                        				Worker->BuildArea->RemoveWorkerFromArray(Worker);
                        				Worker->BuildArea = nullptr;
                        				SetTag = true;
                        			}
                        		}
                        	}

                        	if (!SetTag)
                        	{
                        		EntityManager.Defer().AddTag<FMassStateGoToBuildTag>(Entity);
                        		// Job memory for the way back after a fight (ResolvePlaceholderAfterCombat).
                        		StateFragment->PlaceholderSignal = UnitSignals::GoToBuild;
                        		UnitBase->UnitStatePlaceholder = UnitData::GoToBuild;
                        	}
                        	
                        }else if (SignalName == UnitSignals::Build)
                        {
                        	UnitBase->StartBuild();
                        	EntityManager.Defer().AddTag<FMassStateBuildTag>(Entity);
                        	// Job memory: after a fight walk back to the site first (GoToBuild), see ResolvePlaceholderAfterCombat.
                        	StateFragment->PlaceholderSignal = UnitSignals::GoToBuild;
                        	UnitBase->UnitStatePlaceholder = UnitData::GoToBuild;
                        	// Ensure worker is registered with the BuildArea while building
                        	
                        	if (UnitBase && UnitBase->IsWorker)
                        	{
                        		if (AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(UnitBase))
                        		{
                        			if (Worker->BuildArea)
                        			{
                        				Worker->BuildArea->AddWorkerToArray(Worker);
                        				// Build start as replicated state (02.10.2026). So far only
                        				// AWorkArea::HandleBuildArea set StartedBuilding - and that path never fires in the
                        				// Mass build flow. Here, at the same moment as StartBuild(), on the
                        				// server; the clients get it via OnRep_StartedBuilding.
                        				Worker->BuildArea->SetStartedBuilding(true);
                        			}
                        		}
                        	}
                        }else if (SignalName == UnitSignals::GoToResourceExtraction)
                        {
                        	EntityManager.Defer().AddTag<FMassStateGoToResourceExtractionTag>(Entity);
                        	StateFragment->PlaceholderSignal = UnitSignals::GoToResourceExtraction;
                        	UnitBase->UnitStatePlaceholder = UnitData::GoToResourceExtraction;
                        }else if (SignalName == UnitSignals::ResourceExtraction)
                        {
                        	// Per-resource worker cap: an overflow worker is reassigned to a nearby same-type
                        	// resource (or idled) here instead of entering ResourceExtraction.
                        	bool bMayMine = true;
                        	// State to re-signal AFTER this command-buffer window closes. Anything we add
                        	// via Defer().AddTag here would be undone by the RemoveTag<...> calls queued at
                        	// the top of this function, leaving the entity with NO state tag - a worker that
                        	// simply freezes where it stands. Re-signalling gets a fresh buffer.
                        	FName OverflowFollowUpSignal = NAME_None;
                        	if (AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(UnitBase))
                        	{
                        		if (IsValid(Worker->ResourcePlace))
                        		{
                        			// Permission gate BEFORE the capacity gate: this is the live Mass entry into
                        			// ResourceExtraction and it does not pass through
                        			// AWorkArea::HandleResourceExtractionArea, so the check has to happen here too.
                        			// Drop a deposit this worker may not gather and idle out - SynchronizeUnitState's
                        			// rescan then re-assigns from the permission-filtered candidate list.
                        			if (!Worker->CanMineWorkArea(Worker->ResourcePlace))
                        			{
                        				Worker->ReleaseResourcePlace();
                        				Worker->SetUnitState(UnitData::Idle);
                        				OverflowFollowUpSignal = UnitSignals::Idle;
                        				bMayMine = false;
                        			}
                        			else
                        			{
                        				// Let the reserve call REPORT the state it wants instead of applying it,
                        				// for the same reason (see OverflowFollowUpSignal above).
                        				bMayMine = Worker->ResourcePlace->ReserveMiningSlotOrReassign(Worker, &OverflowFollowUpSignal);
                        			}
                        		}
                        	}
                        	if (bMayMine)
                        	{
                        		EntityManager.Defer().AddTag<FMassStateResourceExtractionTag>(Entity);
                        		TArray<FMassEntityHandle> CapturedEntitys;
                        		CapturedEntitys.Emplace(Entity);
                        		HandleGetClosestBaseArea(UnitSignals::GetClosestBase, CapturedEntitys);
                        	}
                        	else if (!OverflowFollowUpSignal.IsNone() && SignalSubsystem)
                        	{
                        		// Fresh buffer next signal pass -> the tag actually sticks.
                        		SignalSubsystem->SignalEntity(OverflowFollowUpSignal, Entity);
                        	}
                        }
                    	
						if (SignalName == UnitSignals::GoToBase)
                        {
                        	UpdateUnitMovement(Entity , UnitBase);
                        }
                    	else if (SignalName == UnitSignals::GoToBuild )
                    	{
                    		bool SetTag = false;
                    		if (UnitBase && UnitBase->IsWorker)
                    		{
                    			if (AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(UnitBase))
                    			{
                    				if (Worker->BuildArea && Worker->BuildArea->Workers.Num() > Worker->BuildArea->MaxWorkerCount)
                    				{
                    					UpdateUnitMovement(Entity , UnitBase);
                    					EntityManager.Defer().AddTag<FMassStateGoToBaseTag>(Entity);
                    					Worker->BuildArea->RemoveWorkerFromArray(Worker);
                    					Worker->BuildArea = nullptr;
                    					SetTag = true;
                    				}
                    			}
                    		}

                    		if (!SetTag)
                    		{
                    			UpdateUnitMovement(Entity , UnitBase);
                    		}
                    	}
                    	else if (SignalName == UnitSignals::GoToResourceExtraction)
                    	{
                    		UpdateUnitMovement(Entity , UnitBase);
                    	}
                  		else if (SignalName == UnitSignals::GoToRepair)
                  		{
                  			UpdateUnitMovement(Entity , UnitBase);
                  		}


                    }
                    else if (EffectArea)
                    {
                        if (SignalName == UnitSignals::Dead)
                        {
                            if (FMassVisibilityFragment* Visibility = EntityManager.GetFragmentDataPtr<FMassVisibilityFragment>(Entity))
                            {
                                bool bIsVisible = !Visibility->bAffectedByFogOfWar || Visibility->bIsMyTeam || Visibility->bIsVisibleEnemy;
                                EffectArea->HandleDeath(bIsVisible);
                            }
                            EntityManager.Defer().AddTag<FMassStateDeadTag>(Entity);
                        }
                    }

                }

            }

	//if (CombatStatsFrag->TeamId == 3)UE_LOG(LogRTSMass, Error, TEXT("Set StateFragment->SwitchingState to FALSE!"));
	StateFragment->StateTimer = 0.f;
	StateFragment->SwitchingState = false;
}

void UUnitStateProcessor::IdlePatrolSwitcher(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
    // Pre-check outside the task
    if (!EntitySubsystem)
    {
        return;
    }

    // Copy of the entities for safe asynchronous processing
    TArray<FMassEntityHandle> EntitiesCopy = Entities;

    TWeakObjectPtr<UUnitStateProcessor> WeakThis(this);
    // Send to the game thread since NavSys is used
    AsyncTask(ENamedThreads::GameThread, [this, WeakThis, EntitiesCopy]() mutable
    {
        // Processor alive, EntitySubsystem present, world not tearing down (CanRunGameThreadTask).
        // --- This code is guaranteed to run on the game thread ---
        UWorld* GTWorld = nullptr;
        if (!CanRunGameThreadTask(WeakThis, GTWorld))
        {
        	return;
        }

        FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager(); // Mutable for fragment access
        UWorld* World = EntitySubsystem->GetWorld();
        if (!World) { return; }

        // Fetch subsystems safely on the game thread
        UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(World);
        if (!NavSys) { return; }
        UMassSignalSubsystem* SignalSubsystem = World->GetSubsystem<UMassSignalSubsystem>();
        if (!SignalSubsystem) { return; }

        for (const FMassEntityHandle& Entity : EntitiesCopy)
        {
            if (!EntityManager.IsEntityActive(Entity))
            {
                continue;
            }

            // --- Fetch required fragments for THIS entity ---
            FMassAIStateFragment* StateFragPtr = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity);
            FMassPatrolFragment* PatrolFragPtr = EntityManager.GetFragmentDataPtr<FMassPatrolFragment>(Entity);
            FMassMoveTargetFragment* MoveTargetPtr = EntityManager.GetFragmentDataPtr<FMassMoveTargetFragment>(Entity);
            const FMassCombatStatsFragment* StatsFragPtr = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(Entity);

            // Check whether all necessary fragments exist
            if (!StateFragPtr || !PatrolFragPtr || !MoveTargetPtr || !StatsFragPtr)
            {
                continue;
            }

            // Dereference pointers for easier access
            FMassAIStateFragment& StateFrag = *StateFragPtr;
            FMassPatrolFragment& PatrolFrag = *PatrolFragPtr; // Mutable reference
            FMassMoveTargetFragment& MoveTarget = *MoveTargetPtr; // Mutable reference
            const FMassCombatStatsFragment& StatsFrag = *StatsFragPtr;

        	
                    SetNewRandomPatrolTarget(PatrolFrag, MoveTarget, StateFragPtr, NavSys, World, StatsFrag.RunSpeed, Entity);
            // Forward the rolled point to the clients. UPatrolRandomStateProcessor
            // runs with `Server | Standalone`, so nobody processes the
            // PatrolRandom tag on the client - only this target is missing there, otherwise everything is present.
            // Rolling still happens here ALONE, otherwise server and client would
            // diverge. The point is in StoredLocation after the call.
                    // Forward the rolled point to the clients. UPatrolRandomStateProcessor
                    // runs with `Server | Standalone`, so nobody processes the
                    // PatrolRandom tag on the client - only this target is missing there, otherwise everything is present.
                    // Rolling still happens here ALONE, otherwise server and client would
                    // diverge. The point is in StoredLocation after the call.
                    SignalSubsystem->SignalEntity(UnitSignals::PatrolRandom, Entity);
                    StateFrag.StateTimer = 0.f;
        } // End for each entity
    }); // End AsyncTask lambda
}

void UUnitStateProcessor::ChangeUnitState(FName SignalName, TArray<FMassEntityHandle>& Entities)
{

    if (!EntitySubsystem)
    {
        // UE_LOG(LogRTSMass, Error, TEXT("ChangeUnitState called but EntitySubsystem is null!"));
        return;
    }


    TArray<FMassEntityHandle> EntitiesCopy = Entities; 

    TWeakObjectPtr<UUnitStateProcessor> WeakThis(this);
    AsyncTask(ENamedThreads::GameThread, [this, WeakThis, SignalName, EntitiesCopy]() mutable // mutable if you modify captures (not needed here)
    {
        if (!WeakThis.IsValid() || bIsShuttingDown)
        {
            return;
        }

        // Re-check EntitySubsystem just in case? Usually fine if 'this' is valid.
        if (!EntitySubsystem) 
        {
             // UE_LOG(LogRTSMass, Error, TEXT("ChangeUnitState (GameThread): EntitySubsystem became null!"));
             return;
        }

        // Check if world is tearing down
        UWorld* GTWorld = EntitySubsystem->GetWorld();
        if (!GTWorld || GTWorld->bIsTearingDown)
        {
            return;
        }

        const FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

        for (FMassEntityHandle& Entity : EntitiesCopy) // Iterate the captured copy
        {
        	
            // Check entity validity *on the game thread*
            if (!EntityManager.IsEntityValid(Entity)) 
            {
                continue;
            }

        	SwitchState(SignalName, Entity, EntityManager);

        	FMassAIStateFragment* State = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity);
       
        	if (!DoesEntityHaveTag(EntityManager,Entity, FMassStateDeadTag::StaticStruct()))
        		State->StateTimer = 0.f;
        } // End For loop
    }); // End AsyncTask Lambda
}


 void UUnitStateProcessor::SetToUnitStatePlaceholder(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
	// **Keep initial checks outside AsyncTask if possible and thread-safe**
	if (!EntitySubsystem)
	{
		// Log error - This check itself is generally safe
		return;
	}
    
	TArray<FMassEntityHandle> EntitiesCopy = Entities; 
    
    TWeakObjectPtr<UUnitStateProcessor> WeakThis(this);
	AsyncTask(ENamedThreads::GameThread, [this, WeakThis, SignalName, EntitiesCopy]() mutable // mutable if you modify captures (not needed here)
	{
        // Processor alive, EntitySubsystem present, world not tearing down (CanRunGameThreadTask).
        UWorld* GTWorld = nullptr;
        if (!CanRunGameThreadTask(WeakThis, GTWorld))
        {
        	return;
        }
    
		FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
    
		for (FMassEntityHandle& Entity : EntitiesCopy) // Iterate the captured copy
		{
			// Check entity validity *on the game thread*
			if (!EntityManager.IsEntityValid(Entity)) 
			{
				continue;
			}
			// 4. Call the target method. This is now safe because:
			//    - We are on the Game Thread.
			//    - We have validated Worker and Worker->ResourcePlace pointers.
			FMassActorFragment* ActorFragPtr = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
			FMassAIStateFragment* StateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity);
			if (ActorFragPtr)
			{
				AActor* Actor = ActorFragPtr->GetMutable(); 
				if (IsValid(Actor))
				{
					AUnitBase* UnitBase = Cast<AUnitBase>(Actor);
					if (UnitBase )
					{
						StateFrag->StateTimer = 0.f;
						UnitBase->UnitControlTimer = 0.f;
						
						SwitchState(StateFrag->PlaceholderSignal, Entity, EntityManager);
					}
				}
			}
		}
	});
}
