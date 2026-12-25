// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// UUnitStateProcessor: start/end of death (split from UnitStateProcessor.cpp, 22.12.2026 - no logic change).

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



void UUnitStateProcessor::HandleStartDead(FName SignalName, TArray<FMassEntityHandle>& Entities)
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
        // **Code inside this lambda now runs on the Game Thread**
        UWorld* GTWorld = nullptr;
        if (!CanRunGameThreadTask(WeakThis, GTWorld))
        {
        	return;
        }

        FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
    	
    	
        for (const FMassEntityHandle& Entity : EntitiesCopy) // Iterate the captured copy
        {
            // Check entity validity *on the game thread*
            if (!EntityManager.IsEntityActive(Entity))
            {
                continue;
            }

            // Get fragments and actors *on the game thread*
            FMassActorFragment* ActorFragPtr = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
        	FMassAgentCharacteristicsFragment* CharFragPtr = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(Entity);
        	if (ActorFragPtr)
            {
                AActor* Actor = ActorFragPtr->GetMutable(); 
                if (IsValid(Actor)) 
                {
                    AUnitBase* UnitBase = Cast<AUnitBase>(Actor);
                    if (UnitBase)
                    {
                        if (ABuildingBase* BuildingBase = Cast<ABuildingBase>(UnitBase))
                        {
                            // A dead extension frees its host's extension build ability (server, from the state).
                            BuildingBase->NotifyOriginExtensionGone();
                            for (AEnergyWall* Wall : BuildingBase->EnergyWallArray)
                            {
                                if (IsValid(Wall))
                                {
                                    Wall->StartDespawn(BuildingBase);
                                    if (BuildingBase->Origin) BuildingBase->Origin->EnergyWallArray.Remove(Wall);
                                    if (BuildingBase->Extension) BuildingBase->Extension->EnergyWallArray.Remove(Wall);

                                    // Also remove it at the tower on the other end: a tower may have built two
                                    // towers (Extension only remembers one) or be connected by
                                    // snapping. Otherwise the dead wall kept counting there.
                                    ABuildingBase* Opposite = Wall->GetBuildingA() == BuildingBase ? Wall->GetBuildingB() : Wall->GetBuildingA();
                                    if (IsValid(Opposite) && Opposite != BuildingBase)
                                    {
                                        Opposite->EnergyWallArray.Remove(Wall);
                                        Opposite->RefreshEnergyWallBuildAbility();
                                    }
                                }
                            }
                            BuildingBase->EnergyWallArray.Empty();
                        }

                    	if (UnitBase->HasAuthority() && UnitBase->NavObstacleProxy) UnitBase->Multicast_UnregisterObstacle();
                    	UnitBase->KillLoadedUnits();
                    	UnitBase->CanActivateAbilities = false;
                    	UnitBase->GetMesh()->SetCollisionEnabled(ECollisionEnabled::NoCollision);

                    	if (UnitBase->WorkResource)
                    	{
                    		UnitBase->WorkResource->Destroy(true,true);
                    		UnitBase->WorkResource = nullptr;
                    	}


                    	ARTSGameModeBase* RTSGameMode = Cast<ARTSGameModeBase>(GetWorld()->GetAuthGameMode());
						

							if(RTSGameMode)
							{
								RTSGameMode->AllUnits.Remove(UnitBase);
							}
	
                    	UnitBase->SpawnPickupsArray();
                        
                        if (AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(UnitBase))
                        {
                            if (Worker->BuildArea)
                            {
                                Worker->BuildArea->RemoveWorkerFromArray(Worker);
                                if (Worker->BuildArea->Workers.Num() == 0 && !Worker->BuildArea->StartedBuilding)
                                {
                                    Worker->BuildArea->PlannedBuilding = false;
                                    Worker->BuildArea->ControlTimer = 0.f;
                                }
                                Worker->BuildArea = nullptr;
                            }

                            // Release the mining slot on death too. Only BuildArea was freed here; the
                            // deposit was left occupied until AWorkingUnitBase::Destroyed() ran - which
                            // never happens for a Blueprint with DestroyAfterDeath = false, so its
                            // corpse kept a slot (and a phantom "N/Max") for the rest of the match.
                            Worker->ReleaseResourcePlace();
                        }
                    }
                    else if (AEffectArea* Area = Cast<AEffectArea>(Actor))
                    {
                        Area->HandleDeath(Area->ComputeLocalVisibility());
                    }
                }
            }
        } // End For loop
    }); // End AsyncTask Lambda
}

void UUnitStateProcessor::HandleEndDead(FName SignalName, TArray<FMassEntityHandle>& Entities)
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
        // **Code inside this lambda now runs on the Game Thread**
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
            
            // Get fragments and actors *on the game thread*
            FMassActorFragment* ActorFragPtr = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
        	if (ActorFragPtr)
            {
                AActor* Actor = ActorFragPtr->GetMutable(); 
                if (IsValid(Actor)) 
                {
                    if (AUnitBase* UnitBase = Cast<AUnitBase>(Actor))
                    {
                    	
                    		if (UnitBase->DestroyAfterDeath)
                    		{
                    			UnitBase->Destroy(true, false);
							}
                    }
                    else if (AEffectArea* EffectArea = Cast<AEffectArea>(Actor))
                    {
                        EffectArea->Destroy();
                    }
                }
            }
        } // End For loop
    }); // End AsyncTask Lambda
}
