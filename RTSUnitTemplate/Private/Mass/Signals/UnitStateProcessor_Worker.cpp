// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// UUnitStateProcessor: worker resource/base handling and worker movement (split from UnitStateProcessor.cpp, 22.12.2026 - no logic change).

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



void UUnitStateProcessor::HandleGetResource(FName SignalName, TArray<FMassEntityHandle>& Entities)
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

		//HandleGetClosestBaseArea(UnitSignals::GetClosestBase,  EntitiesCopy);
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
			if (ActorFragPtr)
			{
				AActor* Actor = ActorFragPtr->GetMutable(); 
				if (IsValid(Actor))
				{
					AUnitBase* UnitBase = Cast<AUnitBase>(Actor);
					if (UnitBase && UnitBase->ResourcePlace && IsValid(UnitBase->ResourcePlace) && UnitBase->ResourcePlace->WorkResourceClass)
					{
						WorkAreaData::WorkAreaType PlaceType = UnitBase->ResourcePlace->Type;
						EResourceType CorrectResourceType = ConvertToResourceType(PlaceType);
						UnitBase->ExtractingWorkResourceType = CorrectResourceType;
						// SpawnWorkResource(CorrectResourceType, UnitBase->GetActorLocation(), UnitBase->ResourcePlace->WorkResourceClass, UnitBase);
						
						if (UResourceVisualManager* VisualManager = World->GetSubsystem<UResourceVisualManager>())
						{
							VisualManager->AssignResource(Entity, CorrectResourceType, UnitBase->ResourcePlace->WorkResourceClass);
						}

						if (AWorkingUnitBase* WorkingUnit = Cast<AWorkingUnitBase>(UnitBase))
						{
							WorkingUnit->CarryingResourceType = CorrectResourceType;
						}
						
						// Resource Depletion Logic (moved from SpawnWorkResource)
						float AmountTaken = 10.0f;
						if (UnitBase->ResourcePlace->WorkResourceClass)
						{
							if (AWorkResource* WRDefault = UnitBase->ResourcePlace->WorkResourceClass->GetDefaultObject<AWorkResource>())
							{
								AmountTaken = WRDefault->Amount;
							}
						}

						FMassCarriedResourceFragment* CarriedFrag = EntityManager.GetFragmentDataPtr<FMassCarriedResourceFragment>(Entity);
						if (CarriedFrag)
						{
							CarriedFrag->ResourceType = CorrectResourceType;
							CarriedFrag->MinedAmount = AmountTaken;
							CarriedFrag->bIsCarrying = true;
						}
						
						float& Remaining = UnitBase->ResourcePlace->AvailableResourceAmount;
						const float MaxRemain = UnitBase->ResourcePlace->MaxAvailableResourceAmount;
						Remaining = FMath::Max(0.f, Remaining - AmountTaken);
						
						if (Remaining <= KINDA_SMALL_NUMBER)
						{
							// Release this worker's slot before the node dies so counts stay symmetric.
							if (AWorkingUnitBase* DepletingWorker = Cast<AWorkingUnitBase>(UnitBase))
							{
								UnitBase->ResourcePlace->RemoveWorkerFromArray(DepletingWorker);
							}
							// Destroyed - or, if it grows back, hidden until it has grown.
							UnitBase->ResourcePlace->HandleDepleted();
							UnitBase->ResourcePlace = nullptr;
						}
 					else
						{
							// Scale update is handled by ResourceExtractionStateProcessor signal
						}
						
						SwitchState(UnitSignals::GoToBase, Entity, EntityManager);
					}
				}
			}
		}
    }); 
}

void UUnitStateProcessor::HandleReachedBase(FName SignalName, TArray<FMassEntityHandle>& Entities)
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
					
						if (UnitBase && UnitBase->IsWorker)
						{
							if (!ResourceGameMode)
								ResourceGameMode = Cast<AResourceGameMode>(GetWorld()->GetAuthGameMode());

							FMassCarriedResourceFragment* CarriedFrag = EntityManager.GetFragmentDataPtr<FMassCarriedResourceFragment>(Entity);
							if (CarriedFrag && CarriedFrag->bIsCarrying && ResourceGameMode)
							{
								// The base we arrived at may refuse this cargo (ABuildingBase::AcceptsResourceType).
								// Then do NOT credit it here - look for a base of our team that does take it and
								// walk on, still carrying. If none exists anywhere (e.g. the player re-configured
								// the bases while this worker was already loaded), fall through and credit as
								// before, so a full worker can never get stuck in an endless delivery loop.
								// A CollectOnly base with a full store refuses too - the worker then tries a base
								// that still has room, exactly like a base that rejects the type.
								const bool bBaseAcceptsCargo =
									IsValid(UnitBase->Base) && UnitBase->Base->AcceptsResourceType(CarriedFrag->ResourceType)
									&& !UnitBase->Base->IsStorageFull();

								if (!bBaseAcceptsCargo)
								{
									ABuildingBase* AcceptingBase =
										ResourceGameMode->GetClosestBaseFromArray(UnitBase, ResourceGameMode->WorkAreaGroups.BaseAreas);

									if (IsValid(AcceptingBase) && AcceptingBase != UnitBase->Base)
									{
										UnitBase->Base = AcceptingBase;
										UnitBase->SetUEPathfinding = true;
										UnitBase->SetUnitState(UnitData::GoToBase);
										UnitBase->SwitchEntityTagByState(UnitData::GoToBase, UnitBase->UnitStatePlaceholder);
										if (StateFrag)
										{
											StateFrag->SwitchingState = false;
										}
										continue;
									}
								}

								// Through the base, which credits the team or - for a CollectOnly base - keeps it
								// in storage for the logistics units. bForce: if we got here, no other base can
								// take it, and the load must never be lost or leave the worker stuck.
								if (IsValid(UnitBase->Base))
								{
									UnitBase->Base->ReceiveResource(CarriedFrag->ResourceType, CarriedFrag->MinedAmount, UnitBase->TeamId, /*bForce=*/true);
								}
								else
								{
									ResourceGameMode->ModifyResource(CarriedFrag->ResourceType, UnitBase->TeamId, CarriedFrag->MinedAmount);
								}
								// Income for the spawn pressure: counted here, where it is mined, not where
								// logistics later moves it on (that would count it twice).
								ResourceGameMode->NoteGatheredResources(UnitBase->TeamId, CarriedFrag->MinedAmount);
								CarriedFrag->bIsCarrying = false;
								CarriedFrag->MinedAmount = 0.f;
							}

							if (UResourceVisualManager* VisualManager = World->GetSubsystem<UResourceVisualManager>())
							{
								VisualManager->RemoveResource(Entity);
							}

							if (AWorkingUnitBase* WorkingUnit = Cast<AWorkingUnitBase>(UnitBase))
							{
								WorkingUnit->CarryingResourceType = EResourceType::MAX;
							}

						bool CanAffordConstruction = false;

						if(UnitBase->BuildArea && UnitBase->BuildArea->IsPaid)
							CanAffordConstruction = true;
						else	
							CanAffordConstruction = UnitBase->BuildArea? ResourceGameMode->CanAffordConstruction(UnitBase->BuildArea->ConstructionCost, UnitBase->TeamId) : false; //Worker->BuildArea->CanAffordConstruction(Worker->TeamId, ResourceGameMode->NumberOfTeams,ResourceGameMode->TeamResources) : false;

						// Base can legitimately be null here (no base of this team is registered, or the
						// only ones left reject this worker) - the two dereferences below used to assume
						// otherwise. Idle out instead of crashing.
						if (!IsValid(UnitBase->Base))
						{
							UnitBase->SwitchEntityTagByState(UnitData::Idle, UnitData::Idle);
							if (StateFrag)
							{
								StateFrag->SwitchingState = false;
							}
							continue;
						}

						if (UnitBase->Base->IsFlying)
						{
							UnitBase->Multicast_SwitchToIdle();
							// 'continue', not 'return': this loop body handles ONE entity of the signal batch.
							// Returning here aborted the whole AsyncTask, so every worker later in the same
							// ReachedBase batch was silently never credited nor re-dispatched.
							continue;
						}

						if (ResourceGameMode)
							UnitBase->Base->HandleBaseArea(UnitBase, ResourceGameMode, CanAffordConstruction);

						
						if (!UnitBase->ResourcePlace && !UnitBase->BuildArea)
						{
							UnitBase->SwitchEntityTagByState(UnitData::Idle, UnitData::Idle);
							if (StateFrag)
							{
								StateFrag->SwitchingState = false;
							}
							// See above: 'continue' so the rest of the batch is still processed. With the
							// per-worker resource permissions this branch is reached more often (a worker whose
							// only candidates were filtered out ends up here), which made the old 'return'
							// starve the remaining workers of the batch.
							continue;
						}

						if (UnitBase->WorkResource)
						{
							UnitBase->WorkResource = nullptr;
						}
						
						UpdateUnitMovement(Entity , UnitBase);
						//SwitchState( UnitSignals::GoToBase, Entity, EntityManager);
						UnitBase->SwitchEntityTagByState(UnitBase->UnitState, UnitBase->UnitStatePlaceholder);
						StateFrag->SwitchingState = false;
						
						
					}
				}
			}
		}
	}); 
}

void UUnitStateProcessor::HandleGetClosestBaseArea(FName SignalName, TArray<FMassEntityHandle>& Entities)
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

		for (const FMassEntityHandle& Entity : EntitiesCopy) // Iterate the captured copy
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
					if (UnitBase && ResourceGameMode)
					{
						UnitBase->Base = ResourceGameMode->GetClosestBaseFromArray(UnitBase, ResourceGameMode->WorkAreaGroups.BaseAreas);
						StateFrag->SwitchingState = false;
					}
				}
			}
		}
	}); 
}

void UUnitStateProcessor::UpdateWorkerMovement(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
	// Helper to always send signals on the next GameThread tick to avoid re-entrancy in MassSignals
	auto SendSignalSafe = [this](const FName InSignal, const FMassEntityHandle InEntity)
	{
		TWeakObjectPtr<UMassSignalSubsystem> WeakSignal = SignalSubsystem;
		AsyncTask(ENamedThreads::GameThread, [WeakSignal, InSignal, InEntity]()
		{
			if (UMassSignalSubsystem* Strong = WeakSignal.Get())
			{
				Strong->SignalEntity(InSignal, InEntity);
			}
		});
	};

	// **Keep initial checks outside AsyncTask if possible and thread-safe**
	if (!EntitySubsystem)
	{
		// Log error - This check itself is generally safe
		return;
	}
    
	TArray<FMassEntityHandle> EntitiesCopy = Entities; 
    
	//AsyncTask(ENamedThreads::GameThread, [this, SignalName, EntitiesCopy]() mutable // mutable if you modify captures (not needed here)
	//{
		if (!EntitySubsystem) 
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
			
			
			SynchronizeStatsFromActorToFragment(Entity);
			// 4. Call the target method. This is now safe because:
			//    - We are on the Game Thread.
			//    - We have validated Worker and Worker->ResourcePlace pointers.
			FMassActorFragment* ActorFragPtr = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
			if (ActorFragPtr)
			{
				AActor* Actor = ActorFragPtr->GetMutable(); 
				if (IsValid(Actor))
				{
					AUnitBase* UnitBase = Cast<AUnitBase>(Actor);
					if (UnitBase && UnitBase->IsWorker)
					{
						FMassWorkerStatsFragment* WorkerStatsFrag = EntityManager.GetFragmentDataPtr<FMassWorkerStatsFragment>(Entity);
						FMassMoveTargetFragment* MoveTargetPtr = EntityManager.GetFragmentDataPtr<FMassMoveTargetFragment>(Entity);
						FMassAIStateFragment* StateFragPtr = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity);
						const FMassCombatStatsFragment* StatsFragPtr = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(Entity);

						if (!WorkerStatsFrag || !MoveTargetPtr || !StatsFragPtr || !StateFragPtr) return;
						
						FMassMoveTargetFragment& MoveTarget = *MoveTargetPtr;
						FMassAIStateFragment& StateFrag = *StateFragPtr;
						const FMassCombatStatsFragment& StatsFrag = *StatsFragPtr;
				
						if (UnitBase->UnitState == UnitData::GoToResourceExtraction)
						{
							StateFrag.StoredLocation = WorkerStatsFrag->ResourcePosition;
							UpdateMoveTarget(MoveTarget, StateFrag.StoredLocation, StatsFrag.RunSpeed, World);
						}
						else if (UnitBase->UnitState == UnitData::GoToBase)
						{
							TArray<FMassEntityHandle> CapturedEntitys;
							CapturedEntitys.Emplace(Entity);
							HandleGetClosestBaseArea(UnitSignals::GetClosestBase, CapturedEntitys);
							
							if (UnitBase->WorkResource)
							{
								StateFrag.StoredLocation = WorkerStatsFrag->BasePosition;
								UpdateMoveTarget(MoveTarget, StateFrag.StoredLocation, StatsFrag.RunSpeed, World);
							}
						}
						else if (UnitBase->UnitState == UnitData::GoToBuild)
						{
							StateFrag.StoredLocation = WorkerStatsFrag->BuildAreaPosition;
							UpdateMoveTarget(MoveTarget, StateFrag.StoredLocation, StatsFrag.RunSpeed, World);
						}
					}
				}
			}
		}
	//});
}


void UUnitStateProcessor::UpdateUnitArrayMovement(FMassEntityHandle& Entity, AUnitBase* UnitBase)
{
	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

	if (!EntityManager.IsEntityValid(Entity) || !UnitBase)
	{
		return;
	}

	// Early exit if the unit is not in an idle or running state, preventing waypoint updates during combat or other actions.
	if (!DoesEntityHaveTag(EntityManager, Entity, FMassStateIdleTag::StaticStruct()) &&
		!DoesEntityHaveTag(EntityManager, Entity, FMassStateRunTag::StaticStruct()))
	{
		return;
	}

	// Read queued path from fragment
	FMassUnitPathFragment* PathFrag = EntityManager.GetFragmentDataPtr<FMassUnitPathFragment>(Entity);
	if (!PathFrag)
	{
		return; // no queued waypoints fragment present
	}

	const int32 NumWPs = PathFrag->Waypoints.Num();
	if (NumWPs <= 0 || PathFrag->CurrentIndex >= NumWPs)
	{
		return; // nothing queued
	}

	// Get the required fragments from the entity
	const FTransformFragment* TransformFrag = EntityManager.GetFragmentDataPtr<FTransformFragment>(Entity);
	FMassMoveTargetFragment* MoveTargetFrag = EntityManager.GetFragmentDataPtr<FMassMoveTargetFragment>(Entity);
	const FMassCombatStatsFragment* StatsFrag = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(Entity);
	FMassAIStateFragment* StateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity);
	const FMassAgentCharacteristicsFragment* CharFrag = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(Entity);
	const FAgentRadiusFragment* RadiusFrag = EntityManager.GetFragmentDataPtr<FAgentRadiusFragment>(Entity);

	if (!TransformFrag || !MoveTargetFrag || !StatsFrag || !StateFrag)
	{
		return;
	}

	const bool bFlying = CharFrag && CharFrag->bIsFlying;
	const float AgentR = RadiusFrag ? RadiusFrag->Radius : 0.f;

	// Unified acceptance (consistent with SlackRadius and reach check)
	const float Acceptance = FMath::Max3(UnitBase->MovementAcceptanceRadius, AgentR + 20.f, 10.f);

	FVector TargetWP = PathFrag->Waypoints[PathFrag->CurrentIndex];
	if (bFlying)
	{
		// Normalize target Z for flying units to cruise height
		const float GroundZ = CharFrag ? CharFrag->LastGroundLocation : TargetWP.Z;
		TargetWP.Z = GroundZ + (CharFrag ? CharFrag->FlyHeight : 0.f);
	}

	// Detect tag enforcement based on path flags while waypoints remain
	if (PathFrag->bIgnoreEnemiesDuringPath)
	{
		EntityManager.Defer().RemoveTag<FMassStateDetectTag>(Entity);
	}
	else if (PathFrag->bAttackMoveDuringPath)
	{
		EntityManager.Defer().AddTag<FMassStateDetectTag>(Entity);
	}

	const FVector CurrentLocation = TransformFrag->GetTransform().GetLocation();
	float DistLeft = FVector::Dist2D(CurrentLocation, TargetWP);

	// Arrival FIRST, before the kickoff below. The run state does not only stop exactly inside the acceptance
	// radius: near the goal it also goes Idle when the unit no longer closes in (crowd settle / velocity near
	// zero - always the case in a formation, where the units push each other). The unit then stood just
	// outside Acceptance, the kickoff sent it back to Run, Run stopped it again at once - an endless
	// Run/Idle loop at the first waypoint, the path never advanced. A unit the run state stopped on THIS
	// waypoint (StoredLocation) close to it has arrived.
	const bool bStoppedOnThisWaypoint = DoesEntityHaveTag(EntityManager, Entity, FMassStateIdleTag::StaticStruct())
		&& FVector::DistSquared2D(StateFrag->StoredLocation, TargetWP) <= FMath::Square(1.f);
	const float SettleRadius = FMath::Max(Acceptance * 3.f, 300.f);
	const bool bReached = DistLeft <= Acceptance || (bStoppedOnThisWaypoint && DistLeft <= SettleRadius);

	// Kickoff or retarget guard: only (re)assign if not already pursuing this WP
	const bool bCenterMatches = FVector::DistSquared2D(MoveTargetFrag->Center, TargetWP) <= 1.0f; 
	if (!bReached && (MoveTargetFrag->GetCurrentAction() != EMassMovementAction::Move || !bCenterMatches))
	{
		StateFrag->StoredLocation = TargetWP;
		UpdateMoveTarget(*MoveTargetFrag, TargetWP, StatsFrag->RunSpeed, GetWorld());
		MoveTargetFrag->SlackRadius = Acceptance;
		SwitchState(UnitSignals::Run, Entity, EntityManager);
		return; // evaluate progress on next tick
	}

	if (bReached)
	{
		
		PathFrag->CurrentIndex++;
		PathFrag->StuckTimer = 0.f; // Reset timer when waypoint reached

		if (PathFrag->CurrentIndex < PathFrag->Waypoints.Num())
		{
			FVector NextWP = PathFrag->Waypoints[PathFrag->CurrentIndex];
			if (bFlying)
			{
				const float GroundZ = CharFrag ? CharFrag->LastGroundLocation : NextWP.Z;
				NextWP.Z = GroundZ + (CharFrag ? CharFrag->FlyHeight : 0.f);
			}
			StateFrag->StoredLocation = NextWP;
			UpdateMoveTarget(*MoveTargetFrag, NextWP, StatsFrag->RunSpeed, GetWorld());
			MoveTargetFrag->SlackRadius = Acceptance;
			SwitchState(UnitSignals::Run, Entity, EntityManager);
		}
		else
		{
			StopMovement(*MoveTargetFrag, GetWorld());
			SwitchState(UnitSignals::Idle, Entity, EntityManager);
			
			// Clear path flags when done
			PathFrag->bIgnoreEnemiesDuringPath = false;
			PathFrag->bAttackMoveDuringPath = false;
			PathFrag->bAttackToggled = false;
		}
	}
	else
	{
		// Fallback for stuck units: if we are moving but haven't progressed for a while
		const float MoveDistSq = FVector::DistSquared(CurrentLocation, PathFrag->LastLocation);
		
		// If moving very slowly or stuck
		if (MoveDistSq < FMath::Square(1.0f)) // Moved less than 1cm
		{
			PathFrag->StuckTimer += GetWorld()->GetDeltaSeconds();
		}
		else
		{
			PathFrag->StuckTimer = 0.f;
		}
		PathFrag->LastLocation = CurrentLocation;

		// Evidence line for the stuck measurement: exactly ONCE per getting stuck, namely in the
		// tick in which the threshold is exceeded. So each line counts one event and
		// not the duration - a unit stuck for a long time would otherwise write a hundred
		// lines and pull the statistics upward.

		if (PathFrag->StuckTimer > 2.0f)
		{
			
			UNavigationSystemV1* NavSys = FNavigationSystem::GetCurrent<UNavigationSystemV1>(GetWorld());
			if (NavSys && !bFlying) // Only project ground units
			{
				FNavLocation ProjectedLocation;
				// Try a larger radius for projection if stuck
				if (NavSys->ProjectPointToNavigation(TargetWP, ProjectedLocation, FVector(500.f, 500.f, 500.f)))
				{
					TargetWP = ProjectedLocation.Location;
					// Save the projected location back to the fragment so it persists
					PathFrag->Waypoints[PathFrag->CurrentIndex] = TargetWP;
					
				}
			}

			// FORCE a new action to kickstart movement, even if center matches
			MoveTargetFrag->CreateNewAction(EMassMovementAction::Move, *GetWorld());
			StateFrag->StoredLocation = TargetWP;
			UpdateMoveTarget(*MoveTargetFrag, TargetWP, StatsFrag->RunSpeed, GetWorld());
			MoveTargetFrag->SlackRadius = Acceptance;
			SwitchState(UnitSignals::Run, Entity, EntityManager);
			
			PathFrag->StuckTimer = 0.f; // Reset timer after nudge
		}

		if (Debug)
		{
			// Periodic verbose log
		}
	}
}


void UUnitStateProcessor::UpdateUnitMovement(FMassEntityHandle& Entity, AUnitBase* UnitBase)
{
	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

	// Helper to route Mass signals to the Game Thread to avoid MTAccessDetector re-entrancy
	auto SendSignalSafe = [this](const FName InSignal, const FMassEntityHandle InEntity)
	{
		TWeakObjectPtr<UMassSignalSubsystem> WeakSignal = SignalSubsystem;
		AsyncTask(ENamedThreads::GameThread, [WeakSignal, InSignal, InEntity]()
		{
			if (UMassSignalSubsystem* Strong = WeakSignal.Get())
			{
				Strong->SignalEntity(InSignal, InEntity);
			}
		});
	};

	if (!EntityManager.IsEntityValid(Entity) || !UnitBase)
	{
		if (World && UnitBase)
		{
			if (World->IsNetMode(NM_Client))
			{
			//UE_LOG(LogRTSMass, Warning, TEXT("[RTS.Replication] UpdateUnitMovement: Invalid Mass entity or UnitBase for %s on client. Destroying local actor to clean up zombie."), *UnitBase->GetName());
			TWeakObjectPtr<AUnitBase> WeakUnit(UnitBase);
			AsyncTask(ENamedThreads::GameThread, [WeakUnit]()
			{
				if (AUnitBase* Strong = WeakUnit.Get())
				{
					Strong->Destroy();
				}
			});
			}
		}
		return;
	}
	
	if (UnitBase->IsWorker)
	{
		FMassWorkerStatsFragment* WorkerStatsFrag = EntityManager.GetFragmentDataPtr<FMassWorkerStatsFragment>(Entity);
		FMassMoveTargetFragment* MoveTargetPtr = EntityManager.GetFragmentDataPtr<FMassMoveTargetFragment>(Entity);
		FMassAIStateFragment* StateFraggPtr = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity);
		const FMassCombatStatsFragment* StatsFragPtr = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(Entity);

		if (!WorkerStatsFrag || !MoveTargetPtr || !StatsFragPtr) return;

		SynchronizeStatsFromActorToFragment(Entity);
		
		FMassMoveTargetFragment& MoveTarget = *MoveTargetPtr;
		const FMassCombatStatsFragment& StatsFrag = *StatsFragPtr;
				
		if (UnitBase->UnitState == UnitData::GoToResourceExtraction) // DoesEntityHaveTag(EntityManager,Entity, FMassStateGoToResourceExtractionTag::StaticStruct()) - UnitBase->UnitState == UnitData::GoToResourceExtraction
		{
			StateFraggPtr->StoredLocation = WorkerStatsFrag->ResourcePosition;
			UpdateMoveTarget(MoveTarget, WorkerStatsFrag->ResourcePosition, StatsFrag.RunSpeed, World);
			// Remember the same value that GoToResourceExtractionStateProcessor checks against.
			// Without this it wrongly considers the freshly set command outdated and sets
			// it again immediately - a superfluous CreateNewAction right at the start.
			StateFraggPtr->LastCommandedResourcePosition = WorkerStatsFrag->ResourcePosition;
		}
		else if (UnitBase->UnitState == UnitData::GoToBase)
		{
			StateFraggPtr->StoredLocation = WorkerStatsFrag->BasePosition;
			UpdateMoveTarget(MoveTarget, WorkerStatsFrag->BasePosition, StatsFrag.RunSpeed, World);
		}
		else if (UnitBase->UnitState == UnitData::GoToBuild)
		{
			StateFraggPtr->StoredLocation = WorkerStatsFrag->BuildAreaPosition;
			UpdateMoveTarget(MoveTarget, WorkerStatsFrag->BuildAreaPosition, StatsFrag.RunSpeed, World);
		}
		else if (UnitBase->UnitState == UnitData::GoToRepair)
		{
			// Move towards the friendly repair target if available; otherwise use last known friendly location
			if (const FMassAITargetFragment* TargetFrag = EntityManager.GetFragmentDataPtr<FMassAITargetFragment>(Entity))
			{
				FVector Goal = TargetFrag->LastKnownFriendlyLocation;
				if (EntityManager.IsEntityValid(TargetFrag->FriendlyTargetEntity))
				{
					if (const FTransformFragment* FriendlyXform = EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetFrag->FriendlyTargetEntity))
					{
						Goal = FriendlyXform->GetTransform().GetLocation();
					}
					
					if (const FMassAgentCharacteristicsFragment* TargetCharFrag = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(TargetFrag->FriendlyTargetEntity))
					{
						Goal.Z = TargetCharFrag->LastGroundLocation;
					}
				}
				StateFraggPtr->StoredLocation = Goal;
				UpdateMoveTarget(MoveTarget, Goal, StatsFrag.RunSpeed, World);
			}
		}
		/*else if (UnitBase->UnitState == UnitData::Idle)
		{
			StopMovement(MoveTarget, World);
		}*/
	}
}
