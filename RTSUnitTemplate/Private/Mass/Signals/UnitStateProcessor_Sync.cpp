// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// UUnitStateProcessor: actor <-> fragment synchronisation (split from UnitStateProcessor.cpp, 22.12.2026 - no logic change).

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


// Diagnostic: set `RTS.WorkerMineLog 1` in the console to trace why an idle worker does/doesn't
// switch to GoToResourceExtraction. Logs once per SynchronizeUnitState worker pass.
static TAutoConsoleVariable<int32> CVarRTS_WorkerMineLog(
	TEXT("RTS.WorkerMineLog"),
	0,
	TEXT("Log idle-worker auto-mining gating in UUnitStateProcessor::SynchronizeUnitState (0=off, 1=on)."),
	ECVF_Default);

void UUnitStateProcessor::SyncUnitBase(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
	// Go through all entities passed with the signal
       		
	for (const FMassEntityHandle& Entity : Entities)
	{
		// Call the function that does the actual work for a single entity
		// The internal checks (subsystem, validity etc.) are contained in the helper function.
		SynchronizeStatsFromActorToFragment(Entity);
		SynchronizeUnitState(Entity);
	}
}

void UUnitStateProcessor::SynchronizeStatsFromActorToFragment(FMassEntityHandle Entity)
{
    // --- Pre-checks outside the AsyncTask ---
    if (!EntitySubsystem)
    {
        //UE_LOG(LogRTSMass, Error, TEXT("SynchronizeStatsFromActorToFragment: EntitySubsystem ist null!"));
        return;
    }

    // Const EntityManager for read-only checks before the task
    const FMassEntityManager& EntityManager = EntitySubsystem->GetEntityManager();

    if (!EntityManager.IsEntityValid(Entity))
    {
        //UE_LOG(LogRTSMass, Warning, TEXT("SynchronizeStatsFromActorToFragment: Entity %d:%d ist ungültig."), Entity.Index, Entity.SerialNumber);
        return;
    }

    // Fetch the associated actor (read-only access suffices here)
    const FMassActorFragment* ActorFrag = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
    const AActor* Actor = ActorFrag ? ActorFrag->Get() : nullptr;
    const AUnitBase* UnitActor = Cast<AUnitBase>(Actor); // Const cast suffices

    if (!IsValid(UnitActor) || !UnitActor->Attributes)
    {
        //UE_LOG(LogRTSMass, Warning, TEXT("SynchronizeStatsFromActorToFragment: Konnte keinen gültigen AUnitBase Actor oder Attributes für Entity %d:%d finden."), Entity.Index, Entity.SerialNumber);
        return;
    }


    TWeakObjectPtr<UUnitStateProcessor> WeakThis(this);
    TWeakObjectPtr<AUnitBase> WeakUnitActor(const_cast<AUnitBase*>(UnitActor));
    FMassEntityHandle CapturedEntity = Entity; // Copy handle by value

    // --- Send AsyncTask to the GameThread ---
    AsyncTask(ENamedThreads::GameThread, [this, WeakThis, WeakUnitActor, CapturedEntity]() mutable
    {
        if (!WeakThis.IsValid() || bIsShuttingDown)
        {
            return;
        }

        // --- Code in this lambda now runs on the GameThread ---
        AUnitBase* StrongUnitActor = WeakUnitActor.Get();

        // Check subsystem validity on the GameThread
        if (!EntitySubsystem)
        {
            //UE_LOG(LogRTSMass, Error, TEXT("SynchronizeStatsFromActorToFragment (GameThread): EntitySubsystem wurde null!"));
            return;
        }

        // Check if world is tearing down
        UWorld* GTWorld = EntitySubsystem->GetWorld();
        if (!GTWorld || GTWorld->bIsTearingDown)
        {
            return;
        }

        // Get mutable EntityManager to be able to write fragments
        FMassEntityManager& GTEntityManager = EntitySubsystem->GetMutableEntityManager();

        // Check actor and entity validity again on the GameThread
        if (StrongUnitActor && GTEntityManager.IsEntityValid(CapturedEntity))
        {
            // Get the MUTABLE combat stats fragment
            FMassCombatStatsFragment* CombatStatsFrag = GTEntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(CapturedEntity);
			FMassWorkerStatsFragment* WorkerStats = GTEntityManager.GetFragmentDataPtr<FMassWorkerStatsFragment>(CapturedEntity);
			FMassAIStateFragment* AIStateFragment = GTEntityManager.GetFragmentDataPtr<FMassAIStateFragment>(CapturedEntity);
        	FMassAgentCharacteristicsFragment* CharFragment = GTEntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(CapturedEntity);

            UAttributeSetBase* AttributeSet = StrongUnitActor->Attributes;
        	
        	if (StrongUnitActor && AIStateFragment && CharFragment)
        	{
        		// AIStateFragment->CanMove = StrongUnitActor->CanMove; // Synchronized locally via UUnitActorToFragmentSyncProcessor
        		bool bHasDeadTag = DoesEntityHaveTag(GTEntityManager,CapturedEntity, FMassStateDeadTag::StaticStruct());
        		
        		if (DoesEntityHaveTag(GTEntityManager,CapturedEntity, FMassStateDisableNavManipulationTag::StaticStruct()) || bHasDeadTag)
        		{
        			if (StrongUnitActor->HasAuthority() && StrongUnitActor->NavObstacleProxy) StrongUnitActor->Multicast_UnregisterObstacle();
        		} else if (StrongUnitActor->CanMove && !bHasDeadTag)
        		{
        			GTEntityManager.Defer().RemoveTag<FMassStateStopMovementTag>(CapturedEntity);
        			if (StrongUnitActor->HasAuthority() && StrongUnitActor->NavObstacleProxy) StrongUnitActor->Multicast_UnregisterObstacle();
        		} else if(!StrongUnitActor->CanMove && !bHasDeadTag)
        		{
        			GTEntityManager.Defer().AddTag<FMassStateStopMovementTag>(CapturedEntity);

        			if (CharFragment->CanManipulateNavMesh)
        			{
        				// Set dirty flag to trigger the correcting run of the PlacementProcessor
        				CharFragment->bTransformDirty = true;
                    
        				if (StrongUnitActor->HasAuthority() && !StrongUnitActor->NavObstacleProxy) StrongUnitActor->Multicast_RegisterBuildingAsObstacle();
        			}
        		}
        	}
        	
            if (CombatStatsFrag && AttributeSet)
            {
            	if (StrongUnitActor && StrongUnitActor->IsWorker) // Use config from Actor if available
            	{
            		if (ResourceGameMode && !StrongUnitActor->Base)
            		{
            			StrongUnitActor->Base = ResourceGameMode->GetClosestBaseFromArray(StrongUnitActor, ResourceGameMode->WorkAreaGroups.BaseAreas);
            		}
            		
            		if (StrongUnitActor->Base && StrongUnitActor->Base->GetUnitState() != UnitData::Dead)
            			WorkerStats->BaseAvailable = true;
            		else
            			WorkerStats->BaseAvailable = false;
            			
            		if (StrongUnitActor->Base)
            		{
            			FVector WorkerLoc = StrongUnitActor->GetMassActorLocation();
            			FVector BaseLoc = StrongUnitActor->Base->GetActorLocation();

            			// 2D direction from base to worker
            			FVector DirToWorker = (WorkerLoc - BaseLoc);
            			DirToWorker.Z = 0.f;
            			DirToWorker = DirToWorker.GetSafeNormal();

            			float BaseRadius = StrongUnitActor->Base->GetCollisionRadiusInDirection(DirToWorker);
            			float AgentRadius = CharFragment ? CharFragment->GetRadiusInDirection(-DirToWorker, StrongUnitActor->GetMassActorRotation()) : 0.f;

            			// Extrapolate position at the edge of the base
            			FVector TargetXY = BaseLoc + DirToWorker * (BaseRadius + AgentRadius);
            			TargetXY = ProjectLocationToNavMeshOnEdge(StrongUnitActor->GetWorld(), BaseLoc, TargetXY, BaseRadius + AgentRadius);

            			// Correct Z height (trace at the new point)
            			WorkerStats->BasePosition = FindGroundLocationAtPosition(this, TargetXY, {StrongUnitActor, StrongUnitActor->Base});
            			WorkerStats->BaseArrivalDistance = ArrivalDistanceMultiplier * StrongUnitActor->MovementAcceptanceRadius;
            		}

            		WorkerStats->BuildingAreaAvailable = (StrongUnitActor->BuildArea && IsValid(StrongUnitActor->BuildArea)) ? true : false;
            		if (StrongUnitActor->BuildArea)
            		{
            			FVector WorkerLoc = StrongUnitActor->GetMassActorLocation();
            			FVector AreaLoc = StrongUnitActor->BuildArea->GetActorLocation();
            			FVector DirToWorker = (WorkerLoc - AreaLoc);
            			DirToWorker.Z = 0.f;
            			DirToWorker = DirToWorker.GetSafeNormal();

            			float AreaRadius = StrongUnitActor->BuildArea->GetCollisionRadiusInDirection(DirToWorker);
            			float AgentRadius = CharFragment ? CharFragment->GetRadiusInDirection(-DirToWorker, StrongUnitActor->GetMassActorRotation()) : 0.f;
            			
            			FVector TargetXY = AreaLoc + DirToWorker * (AreaRadius + AgentRadius);
            			TargetXY = ProjectLocationToNavMeshOnEdge(StrongUnitActor->GetWorld(), AreaLoc, TargetXY, AreaRadius + AgentRadius);
            			
            			WorkerStats->BuildAreaRadius = AreaRadius;
            			WorkerStats->BuildAreaArrivalDistance = ArrivalDistanceMultiplier * StrongUnitActor->MovementAcceptanceRadius; // Use consistent distance
            			// A finished area (bFinalBuildingSpawned) counts as built: with DestroyAfterBuild, Building stays empty and
            			// GoToBase sent the other workers back to build until the area died (09.12.2026).
            			WorkerStats->BuildingAvailable = StrongUnitActor->BuildArea->Building || StrongUnitActor->BuildArea->bFinalBuildingSpawned;
            			WorkerStats->BuildAreaPosition = FindGroundLocationAtPosition(this, TargetXY, {StrongUnitActor, StrongUnitActor->BuildArea});
						WorkerStats->BuildTime = StrongUnitActor->BuildArea->BuildTime;
            		}

            		WorkerStats->ResourceAvailable = StrongUnitActor->ResourcePlace? true : false;
					if (StrongUnitActor->ResourcePlace && StrongUnitActor->ResourcePlace->AvailableResourceAmount <= 0.f)
					{
						WorkerStats->ResourceAvailable = false;
					}
            		
            		if (StrongUnitActor->ResourcePlace)
            		{
            			FVector WorkerLoc = StrongUnitActor->GetMassActorLocation();
            			FVector AreaLoc = StrongUnitActor->ResourcePlace->GetActorLocation();
            			FVector DirToWorker = (WorkerLoc - AreaLoc);
            			DirToWorker.Z = 0.f;
            			DirToWorker = DirToWorker.GetSafeNormal();

            			float AreaRadius = StrongUnitActor->ResourcePlace->GetCollisionRadiusInDirection(DirToWorker);
            			float AgentRadius = CharFragment ? CharFragment->GetRadiusInDirection(-DirToWorker, StrongUnitActor->GetMassActorRotation()) : 0.f;

            			FVector TargetXY = AreaLoc + DirToWorker * (AreaRadius + AgentRadius);
            			TargetXY = ProjectLocationToNavMeshOnEdge(StrongUnitActor->GetWorld(), AreaLoc, TargetXY, AreaRadius + AgentRadius);

            			WorkerStats->ResourceRadius = AreaRadius;
            			WorkerStats->ResourceArrivalDistance = ArrivalDistanceMultiplier * StrongUnitActor->MovementAcceptanceRadius; // Use consistent distance
            			WorkerStats->ResourcePosition = FindGroundLocationAtPosition(this, TargetXY, {StrongUnitActor, StrongUnitActor->ResourcePlace});
            		}
            		
            		WorkerStats->ResourceExtractionTime = StrongUnitActor->ResourceExtractionTime;
            		if (const AWorkingUnitBase* WorkerActor = Cast<AWorkingUnitBase>(StrongUnitActor))
            		{
            			WorkerStats->RepairDistance = WorkerActor->RepairDistance;
            		}
            		
            		if (WorkerStats->BaseAvailable && WorkerStats->ResourceAvailable)
            		{
            			WorkerStats->AutoMining	= StrongUnitActor->AutoMining;
            		}
		            else
		            {
		            	WorkerStats->AutoMining	= false;
		            }
            	}
            }
        }
    }); 
}

void UUnitStateProcessor::SynchronizeUnitState(FMassEntityHandle Entity)
{
    if (!EntitySubsystem)
    {
        UE_LOG(LogRTSMass, Error, TEXT("SynchronizeUnitState: EntitySubsystem ist null!"));
        return;
    }

    const FMassEntityManager& EntityManager = EntitySubsystem->GetEntityManager(); // For read-only checks

    if (!EntityManager.IsEntityValid(Entity))
    {
        return;
    }

    const FMassActorFragment* ActorFrag = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
    const AActor* Actor = ActorFrag ? ActorFrag->Get() : nullptr;
    const AUnitBase* UnitActor = Cast<AUnitBase>(Actor);


    if (!IsValid(UnitActor))
    {
        return;
    }
	
    TWeakObjectPtr<UUnitStateProcessor> WeakThis(this);
    TWeakObjectPtr<AUnitBase> WeakUnitActor(const_cast<AUnitBase*>(UnitActor));
    FMassEntityHandle CapturedEntity = Entity;
	
    AsyncTask(ENamedThreads::GameThread, [this, WeakThis, WeakUnitActor, CapturedEntity]() mutable
    {
        if (!WeakThis.IsValid() || bIsShuttingDown)
        {
            return;
        }

        AUnitBase* StrongUnitActor = WeakUnitActor.Get();

    	if (!StrongUnitActor) return;

        // Check subsystem validity on the GameThread
        if (!EntitySubsystem)
        {
            return;
        }

        // Check if world is tearing down
        UWorld* GTWorld = EntitySubsystem->GetWorld();
        if (!GTWorld || GTWorld->bIsTearingDown)
        {
            return;
        }

    	FMassEntityManager& GTEntityManager = EntitySubsystem->GetMutableEntityManager();
    	
    	
    	if( StrongUnitActor->GetUnitState() == UnitData::PatrolRandom && !DoesEntityHaveTag(GTEntityManager,CapturedEntity, FMassStatePatrolRandomTag::StaticStruct())){
    		SwitchState(UnitSignals::PatrolRandom, CapturedEntity, GTEntityManager);
		}
    	
    	UpdateUnitArrayMovement(CapturedEntity , StrongUnitActor);


    	if(StrongUnitActor->GetUnitState() == UnitData::Casting && !DoesEntityHaveTag(GTEntityManager,CapturedEntity, FMassStateCastingTag::StaticStruct())){
						SwitchState(UnitSignals::Casting, CapturedEntity, GTEntityManager);
		}

    	if(StrongUnitActor->GetUnitState() == UnitData::Idle && DoesEntityHaveTag(GTEntityManager,CapturedEntity, FMassStateRunTag::StaticStruct())){
    		if (FMassAIStateFragment* StateFrag = GTEntityManager.GetFragmentDataPtr<FMassAIStateFragment>(CapturedEntity))
    		{
    			StateFrag->SyncIdleCount++;
    			if (StateFrag->SyncIdleCount >= 3)
    			{
    				//SwitchState(UnitSignals::Idle, CapturedEntity, GTEntityManager);
    				StateFrag->SyncIdleCount = 0;
    			}
    		}
    	}
    	else
    	{
    		if (FMassAIStateFragment* StateFrag = GTEntityManager.GetFragmentDataPtr<FMassAIStateFragment>(CapturedEntity))
    		{
    			StateFrag->SyncIdleCount = 0;
    		}
    	}
    	
    	if (!StrongUnitActor->IsWorker) return;
    		
        if (!EntitySubsystem)
        {
            //UE_LOG(LogRTSMass, Error, TEXT("SynchronizeUnitState (GameThread): EntitySubsystem wurde null!"));
            return;
        }
        
    	FMassAIStateFragment* State = GTEntityManager.GetFragmentDataPtr<FMassAIStateFragment>(CapturedEntity);
    	FMassWorkerStatsFragment* WorkerStats = GTEntityManager.GetFragmentDataPtr<FMassWorkerStatsFragment>(CapturedEntity);

				TArray<FMassEntityHandle> CapturedEntitys;
				CapturedEntitys.Emplace(CapturedEntity);

    	if (CVarRTS_WorkerMineLog.GetValueOnGameThread() != 0)
    	{
    		const bool bIdleTag = DoesEntityHaveTag(GTEntityManager, CapturedEntity, FMassStateIdleTag::StaticStruct());
    		const bool bPatrolIdleTag = DoesEntityHaveTag(GTEntityManager, CapturedEntity, FMassStatePatrolIdleTag::StaticStruct());
    		const bool bRunTag = DoesEntityHaveTag(GTEntityManager, CapturedEntity, FMassStateRunTag::StaticStruct());
    		const UEnum* UnitStateEnum = StaticEnum<UnitData::EState>();
    		const FString StateName = UnitStateEnum ? UnitStateEnum->GetNameStringByValue((int64)StrongUnitActor->GetUnitState()) : FString::FromInt((int32)StrongUnitActor->GetUnitState());
    	}

    	// --- AutoMining strand recovery (server-only) ---
    	// A worker whose ResourcePlace got depleted/destroyed (HandleGetResource nulls it) has its
    	// WorkerStats->AutoMining force-gated to false in SynchronizeStatsFromActorToFragment
    	// (BaseAvailable && ResourceAvailable). The idle->GoToResourceExtraction trigger below requires
    	// that gated flag, so it can never re-fire and the worker is stranded in Idle forever.
    	// Re-scan for a fresh base/resource area in place. Needs the auth GameMode (null on clients).
    	{
    		const bool bWorkerIdleLike =
    			(DoesEntityHaveTag(GTEntityManager, CapturedEntity, FMassStateIdleTag::StaticStruct())
    			 && StrongUnitActor->GetUnitState() == UnitData::Idle)
    			|| DoesEntityHaveTag(GTEntityManager, CapturedEntity, FMassStatePatrolIdleTag::StaticStruct());

    		const bool bHasUsableResource =
    			StrongUnitActor->ResourcePlace && StrongUnitActor->ResourcePlace->AvailableResourceAmount > 0.f;

    		if (State && StrongUnitActor->AutoMining && bWorkerIdleLike && !bHasUsableResource
    			&& !StrongUnitActor->FollowUnit && !StrongUnitActor->bHoldPosition)
    		{
    			{
    				if (!ResourceGameMode)
    					ResourceGameMode = Cast<AResourceGameMode>(GTWorld->GetAuthGameMode());

    				if (ResourceGameMode)
    				{
    					// Ensure a living base to scan from.
    					if (!StrongUnitActor->Base || StrongUnitActor->Base->GetUnitState() == UnitData::Dead)
    					{
    						StrongUnitActor->Base = ResourceGameMode->GetClosestBaseFromArray(StrongUnitActor, ResourceGameMode->WorkAreaGroups.BaseAreas);
    					}

    					if (IsValid(StrongUnitActor->Base) && !StrongUnitActor->Base->IsFlying)
    					{
    						bool CanAffordConstruction = false;
    						if (StrongUnitActor->BuildArea && StrongUnitActor->BuildArea->IsPaid)
    							CanAffordConstruction = true;
    						else if (StrongUnitActor->BuildArea)
    							CanAffordConstruction = ResourceGameMode->CanAffordConstruction(StrongUnitActor->BuildArea->ConstructionCost, StrongUnitActor->TeamId);

    						// In-place rescan: assigns a fresh ResourcePlace/Base and switches the actor state.
    						// The state-mirror block + UpdateUnitMovement tail below propagate it to Mass tags
    						// and kick movement; next SyncUnitBase re-arms WorkerStats->AutoMining.
    						StrongUnitActor->Base->HandleBaseArea(StrongUnitActor, ResourceGameMode, CanAffordConstruction);
    					}
    				}
    			}
    		}
    	}

    			// Key off the ACTOR flag (source of truth), NOT the gated WorkerStats->AutoMining fragment.
    			// Requires an already-assigned, live deposit; the no-resource case is handled by the
    			// rescan block above (which calls HandleBaseArea to acquire one).
    			if (StrongUnitActor->AutoMining
						   && IsValid(StrongUnitActor->Base) && !StrongUnitActor->Base->IsFlying
						   && IsValid(StrongUnitActor->ResourcePlace) && StrongUnitActor->ResourcePlace->AvailableResourceAmount > 0.f
						   && !StrongUnitActor->FollowUnit
						   && !StrongUnitActor->bHoldPosition
						   && ((DoesEntityHaveTag(GTEntityManager,CapturedEntity, FMassStateIdleTag::StaticStruct())
						   && StrongUnitActor->GetUnitState() == UnitData::Idle) || (DoesEntityHaveTag(GTEntityManager,CapturedEntity, FMassStatePatrolIdleTag::StaticStruct())))){
    				//StrongUnitActor->SetUnitState(UnitData::GoToResourceExtraction);
    				SwitchState(UnitSignals::GoToResourceExtraction, CapturedEntity, GTEntityManager);
				}
    	
   				UpdateUnitMovement(CapturedEntity , StrongUnitActor); 
   	}); // End AsyncTask lambda
}
