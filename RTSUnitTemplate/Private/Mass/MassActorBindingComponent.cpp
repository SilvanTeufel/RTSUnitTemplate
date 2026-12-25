// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/MassActorBindingComponent.h"
#include "Core/RTSLog.h"


// --- REQUIRED MASS INCLUDES ---
#include "MassSpawnerSubsystem.h"
#include "MassEntityManager.h"
#include "MassArchetypeTypes.h"
#include "MassCommonFragments.h"
#include "MassMovementFragments.h"
#include "MassNavigationFragments.h"
#include "Mass/UnitMassTag.h" // Include your custom tag definition (Adjust path)
#include "MassEntityUtils.h"
#include "Mass/MassUnitVisualFragments.h"

#include "Characters/Unit/TransportUnit.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "MassRepresentationSubsystem.h"  
#include "MassRepresentationTypes.h"
// -----------------------------
#include "MassEntitySubsystem.h"
#include "MassRepresentationFragments.h"
#include "MassActorSubsystem.h"           // Potentially useful, good to know about
#include "GameFramework/Actor.h"
#include "Mass/UnitNavigationFragments.h"
#include "MassCommands.h"  
#include "MassEntityTemplateRegistry.h" 
#include "Steering/MassSteeringFragments.h"
#include "Avoidance/MassAvoidanceFragments.h"
#include "MassEntitySubsystem.h"
#include "MassSignalSubsystem.h"
#include "Actors/Waypoint.h"
#include "Characters/Unit/UnitBase.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Characters/Unit/PerformanceUnit.h"
#include "Characters/Unit/BuildingBase.h"
#include "Actors/EffectArea.h"
#include "Actors/AreaDecalComponent.h"
#include "GameModes/RTSGameModeBase.h"
#include "System/UnitVisualManager.h"
#include "System/ResourceVisualManager.h"
#include "Mass/Abilities/EffectAreaVisualManager.h"
#include "Mass/Replication/UnitReplicationCacheSubsystem.h"
#include "MassReplicationFragments.h"
#include "MassReplicationSubsystem.h"
#include "Iris/ReplicationSystem/ReplicationFragment.h"
#include "MassReplicationTypes.h" 
#include "Mass/Signals/MassUnitSpawnerSubsystem.h"
#include "Mass/Signals/MySignals.h"
#include "Mass/Traits/UnitReplicationFragments.h"
#include "MassCommandBuffer.h"
#include "Mass/Replication/ReplicationSettings.h"
#include "Mass/Replication/RTSWorldCacheSubsystem.h"
#include "Mass/Replication/UnitRegistryReplicator.h"
#include "Mass/Replication/UnitClientBubbleInfo.h"
#include "EngineUtils.h"
#include "Mass/Replication/MassUnitReplicatorBase.h"
#include "Mass/Replication/ReplicationBootstrap.h"
#include "Animations/UnitAnimationProcessor.h"
#include "GameStates/ResourceGameState.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "System/PlayerTeamSubsystem.h"
#include "Engine/GameInstance.h"
#include "Core/RTSLineOfSight.h"

// CVAR for startup freeze
static TAutoConsoleVariable<int32> CVarRTS_StartupFreeze_Enable(
	TEXT("net.RTS.StartupFreeze.Enable"),
	1,
	TEXT("When 1, units are frozen with FMassStateStopMovementTag until registration and loading phase are complete."),
	ECVF_Default);

static void ApplyInitialStartupFreeze(AActor* Owner, FMassEntityManager& EM, FMassEntityHandle Entity)
{
	UWorld* World = Owner ? Owner->GetWorld() : nullptr;
	if (!World || World->GetNetMode() == NM_Client || CVarRTS_StartupFreeze_Enable.GetValueOnGameThread() == 0)
	{
		return;
	}

	bool bShouldFreeze = false;
	AResourceGameState* GS = World->GetGameState<AResourceGameState>();
	
	if (GS)
	{
		// If match already started/released, do not freeze new units.
		if (GS->bStartupFreezeReleased)
		{
			return;
		}

		// If MatchStartTime is set, freeze until reached.
		if (GS->MatchStartTime > 0.f && World->GetTimeSeconds() < GS->MatchStartTime)
		{
			bShouldFreeze = true;
		}
	}
	else
	{
		// No GameState yet? Definitely freeze as we are very early in the startup.
		bShouldFreeze = true;
	}

	if (!bShouldFreeze)
	{
		// Registration not complete? 
		// In Standalone or Singleplayer, we don't wait for registration once time is reached (or if no time set).
		const bool bIsMultiplayer = (World->GetNetMode() == NM_DedicatedServer || World->GetNumPlayerControllers() > 1);
		if (bIsMultiplayer)
		{
			if (AUnitRegistryReplicator* Reg = AUnitRegistryReplicator::GetOrSpawn(*World))
			{
				if (!Reg->AreAllUnitsRegistered())
				{
					bShouldFreeze = true;
				}
			}
		}
	}

	if (bShouldFreeze)
	{
		// FIX: Use Defer().AddTag<T>
		EM.Defer().AddTag<FMassStateFrozenTag>(Entity);
		if (ACharacter* Character = Cast<ACharacter>(Owner))
		{
			if (UCharacterMovementComponent* MoveComp = Character->GetCharacterMovement())
			{
				MoveComp->SetMovementMode(MOVE_None);
			}
		}
	}
}


UMassActorBindingComponent::UMassActorBindingComponent()
{
	PrimaryComponentTick.bCanEverTick = true;
	SetComponentTickInterval(0.5);
	SetIsReplicatedByDefault(true);
}

void UMassActorBindingComponent::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);

	DOREPLIFETIME(UMassActorBindingComponent, SightRadius);
	DOREPLIFETIME(UMassActorBindingComponent, LoseSightRadius);
	DOREPLIFETIME(UMassActorBindingComponent, CanMoveWhileAttacking);
	DOREPLIFETIME(UMassActorBindingComponent, FollowRadius);
	DOREPLIFETIME(UMassActorBindingComponent, FollowOffset);
}

// Called when the game starts
void UMassActorBindingComponent::BeginPlay()
{
	Super::BeginPlay();
}

void UMassActorBindingComponent::SetupMassOnActor()
{
	switch (BindingType)
	{
	case EMassBindingType::Unit:
		SetupMassOnUnit();
		break;
	case EMassBindingType::Building:
		SetupMassOnBuilding();
		break;
	case EMassBindingType::EffectArea:
		SetupMassOnEffectArea();
		break;
	}
}

FMassEntityHandle UMassActorBindingComponent::CreateAndLinkOwnerToMassEntity()
{
	UWorld* World = GetWorld();
	
	// Do not create or register Mass for dead units
	AActor* Owner = GetOwner();
	if (AUnitBase* UnitBaseLocal = Cast<AUnitBase>(Owner))
	{
		if (UnitBaseLocal->UnitState == UnitData::Dead)
		{
			return {};
		}
	}
	
	if (MassEntityHandle.IsValid())
	{
		//UE_LOG(LogRTSMass, Warning, TEXT("Already created for %s"), *GetOwner()->GetName());
		return MassEntityHandle;
	}
	
	MassEntitySubsystemCache = World->GetSubsystem<UMassEntitySubsystem>();
	
	if (!MassEntitySubsystemCache)
	{
		UE_LOG(LogRTSMass, Error, TEXT("MassEntitySubsystem not found"));
		return {};
	}

	FMassEntityManager& EM = MassEntitySubsystemCache->GetMutableEntityManager();
	FMassEntityHandle NewMassEntityHandle;
	
	//if (!EM.IsProcessing())
	{
		
		FMassArchetypeHandle Archetype;
		FMassArchetypeSharedFragmentValues SharedValues;
		if (!BuildArchetypeAndSharedValues(Archetype, SharedValues))
		{
			return {};
		}
		
		NewMassEntityHandle = EM.CreateEntity(Archetype, SharedValues);
		if (NewMassEntityHandle.IsValid())
		{
			// Perform synchronous initializations
			MassEntityHandle = NewMassEntityHandle;
			ApplyInitialStartupFreeze(MyOwner, EM, NewMassEntityHandle);
			InitTransform(EM, NewMassEntityHandle);
			InitMovementFragments(EM, NewMassEntityHandle);
			InitAIFragments(EM, NewMassEntityHandle);
			InitRepresentation(EM, NewMassEntityHandle);

			// Always stop separation on creation to prevent an explosion.
			// Removed later when movement starts or StartupFreeze ends.
			EM.Defer().AddTag<FMassStateStopSeparationTag>(NewMassEntityHandle);
			EM.Defer().AddTag<FMassStateNeedsInitialKickTag>(NewMassEntityHandle);

			// Opt-in from the spawn table: only tagged units are brought back from standstill to patrol by
			// UPreventIdlingProcessor.
			if (const AUnitBase* OwningUnit = Cast<AUnitBase>(MyOwner))
			{
				if (OwningUnit->bPreventIdling)
				{
					EM.Defer().AddTag<FMassPreventIdlingTag>(NewMassEntityHandle);
				}
			}

			if (StopSeparation || Cast<AConstructionUnit>(MyOwner))
			{
				if (Cast<AConstructionUnit>(MyOwner))
				{
					EM.Defer().AddTag<FMassDisableAvoidanceTag>(NewMassEntityHandle);
					EM.Defer().AddTag<FMassStateDisableObstacleTag>(NewMassEntityHandle);
				}
			}
			
			bNeedsMassUnitSetup = false;
			if (AMassUnitBase* MassUnit = Cast<AMassUnitBase>(MyOwner))
			{
				MassUnit->bIsMassUnit = true;
				// Do NOT arm it. Measured on 14.09.2026 on the client:
				//
				//   V0 (running)      prediction: off          path target = real target
				//   V1 (not running)  prediction: ON, speed=0  path target = spawn point
				//
				// Here an armed "stay here" prediction to the own spawn point was created.
				// It overrides the server target in UnitMovementProcessor, its speed 0 is raised to 100
				// there, and the path is searched for the spawn point - so the unit
				// runs back instead of setting off.
				//
				// A prediction is only deleted when the unit has reached BOTH points:
				// its Pred.Location AND the server target. At spawn it stands on Pred.Location,
				// so it only depends on whether the server target has already arrived. If it was still
				// the spawn point, the prediction dissolves at once; if the patrol target was
				// already there, the condition can never be met again and it lives forever. Exactly that
				// is the race behind "the first unit works, the second does not".
				//
				// Location and speed are still pre-filled so the fragment does not sit at zero.
				MassUnit->UpdatePredictionFragment(MassUnit->GetMassActorLocation(), 0, /*bScharfstellen=*/false);
				MassUnit->SyncTranslation();

				if (MassUnit->RegisterVisualsToMass() && MassUnit->RegisterAdditionalVisualsToMass())
				{
					MassUnit->bMassVisualsRegistered = true;
					MassUnit->RemoveAdditionalISMInstances();
				}
				MassUnit->NotifyMassRegistrationFinished();
			}
			
			// Client: Clear stale cache for any NetID this actor might have had previously 
			// or might be about to receive. Better yet, the ClientReplicationProcessor 
			// handles the actual NetID assignment from registry.
			
			// Server: assign NetID and update authoritative registry so clients can reconcile
			if (UWorld* WorldPtr = GetWorld())
			{
				if (WorldPtr->GetNetMode() != NM_Client)
				{
					if (FMassNetworkIDFragment* NetFrag = EM.GetFragmentDataPtr<FMassNetworkIDFragment>(NewMassEntityHandle))
					{
							// Skip registration if the owning unit is dead
							AMassUnitBase* MassUnit2 = Cast<AMassUnitBase>(MyOwner);
							AUnitBase* UnitBaseLocal2 = Cast<AUnitBase>(MyOwner);
							if (UnitBaseLocal2 && UnitBaseLocal2->UnitState == UnitData::Dead)
							{
								// Do not assign NetID or add to registry for dead units
							}
							else if (AUnitRegistryReplicator* Reg = AUnitRegistryReplicator::GetOrSpawn(*WorldPtr))
							{
								// Ensure the unit has a valid unique UnitIndex before entering the registry.
								int32 UnitIndex = UnitBaseLocal2 ? UnitBaseLocal2->UnitIndex : INDEX_NONE;
								if (UnitBaseLocal2 && UnitIndex <= 0)
								{
									if (ARTSGameModeBase* GM = WorldPtr->GetAuthGameMode<ARTSGameModeBase>())
									{
										GM->AddUnitIndexAndAssignToAllUnitsArrayWithIndex(UnitBaseLocal2, INDEX_NONE, FUnitSpawnParameter());
										UnitIndex = UnitBaseLocal2->UnitIndex;
									}
								}
								if (UnitIndex <= 0)
								{
									// Cannot safely register without a stable UnitIndex.
									// (Should not happen in normal flow; runtime-spawn paths must assign UnitIndex.)
									return NewMassEntityHandle;
								}

								const uint32 NewID = Reg->GetNextNetID();
								NetFrag->NetID = FMassNetworkID(NewID);
								const FName OwnerName = MyOwner ? MyOwner->GetFName() : NAME_None;
								FUnitRegistryItem* Existing = Reg->Registry.FindByUnitIndex(UnitIndex);
							
								if (Existing)
								{
									Existing->OwnerName = OwnerName;
									Existing->UnitIndex = UnitIndex;
								Existing->NetID = NetFrag->NetID;
								Reg->Registry.MarkItemDirty(*Existing);
							}
							else
							{
								const int32 NewIdx2 = Reg->Registry.Items.AddDefaulted();
								Reg->Registry.Items[NewIdx2].OwnerName = OwnerName;
								Reg->Registry.Items[NewIdx2].UnitIndex = UnitIndex;
								Reg->Registry.Items[NewIdx2].NetID = NetFrag->NetID;
								Reg->Registry.MarkItemDirty(Reg->Registry.Items[NewIdx2]);
							}
								Reg->Registry.MarkArrayDirty();
								Reg->ForceNetUpdate();
							}
					}
				}
			}
		}
    }
	
	return NewMassEntityHandle;
}



FMassEntityHandle UMassActorBindingComponent::CreateAndLinkBuildingToMassEntity()
{
	//return CreateAndLinkOwnerToMassEntity();


	UWorld* World = GetWorld();
	
	if (MassEntityHandle.IsValid())
	{
		//UE_LOG(LogRTSMass, Warning, TEXT("Already created for %s"), *GetOwner()->GetName());
		return MassEntityHandle;
	}

	MassEntitySubsystemCache = World->GetSubsystem<UMassEntitySubsystem>();
	
	if (!MassEntitySubsystemCache)
	{
		UE_LOG(LogRTSMass, Error, TEXT("MassEntitySubsystem not found"));
		return {};
	}

	FMassEntityManager& EM = MassEntitySubsystemCache->GetMutableEntityManager();
	FMassEntityHandle NewMassEntityHandle;
	
	//if (!EM.IsProcessing())
	{
		FMassArchetypeHandle Archetype;
		FMassArchetypeSharedFragmentValues SharedValues;
		if (!BuildArchetypeAndSharedValuesForBuilding(Archetype, SharedValues))
		{
			return {};
		}

		NewMassEntityHandle = EM.CreateEntity(Archetype, SharedValues);

		if (NewMassEntityHandle.IsValid())
		{
			MassEntityHandle = NewMassEntityHandle;
			ApplyInitialStartupFreeze(MyOwner, EM, NewMassEntityHandle);
			InitTransform(EM, NewMassEntityHandle);

			if (AUnitBase* Unit = Cast<AUnitBase>(MyOwner))
				if (Unit->CanMove)
					InitMovementFragments(EM, NewMassEntityHandle);
			
			InitAIFragments(EM, NewMassEntityHandle);
			InitRepresentation(EM, NewMassEntityHandle);
			InitStats(EM, NewMassEntityHandle, MyOwner);

			if (StopSeparation || Cast<AConstructionUnit>(MyOwner))
			{
				EM.Defer().AddTag<FMassStateStopSeparationTag>(NewMassEntityHandle);

				if (Cast<AConstructionUnit>(MyOwner))
				{
					EM.Defer().AddTag<FMassDisableAvoidanceTag>(NewMassEntityHandle);
					EM.Defer().AddTag<FMassStateDisableObstacleTag>(NewMassEntityHandle);
				}
			}
			
			bNeedsMassBuildingSetup = false;
			if (AMassUnitBase* MassUnit = Cast<AMassUnitBase>(MyOwner))
			{
				MassUnit->bIsMassUnit = true;

				if (MassUnit->RegisterVisualsToMass() && MassUnit->RegisterAdditionalVisualsToMass())
				{
					MassUnit->bMassVisualsRegistered = true;
					MassUnit->RemoveAdditionalISMInstances();
				}
				MassUnit->NotifyMassRegistrationFinished();
			}
			// Server: assign NetID and update authoritative registry for buildings as well
			if (UWorld* WorldPtr = GetWorld())
			{
				if (WorldPtr->GetNetMode() != NM_Client)
				{
					if (FMassNetworkIDFragment* NetFrag = EM.GetFragmentDataPtr<FMassNetworkIDFragment>(NewMassEntityHandle))
					{
						AUnitBase* UnitBaseLocal = Cast<AUnitBase>(MyOwner);
						if (UnitBaseLocal && UnitBaseLocal->UnitState != UnitData::Dead)
						{
							if (AUnitRegistryReplicator* Reg = AUnitRegistryReplicator::GetOrSpawn(*WorldPtr))
							{
								// Ensure stable UnitIndex before entering registry
								int32 UnitIdxVal = UnitBaseLocal->UnitIndex;
								if (UnitIdxVal <= 0)
								{
									if (ARTSGameModeBase* GM = WorldPtr->GetAuthGameMode<ARTSGameModeBase>())
									{
										GM->AddUnitIndexAndAssignToAllUnitsArrayWithIndex(UnitBaseLocal, INDEX_NONE, FUnitSpawnParameter());
										UnitIdxVal = UnitBaseLocal->UnitIndex;
									}
								}
								if (UnitIdxVal <= 0)
								{
									return NewMassEntityHandle;
								}

								const uint32 NewID = Reg->GetNextNetID();
								NetFrag->NetID = FMassNetworkID(NewID);
								const FName OwnerName = MyOwner ? MyOwner->GetFName() : NAME_None;
								FUnitRegistryItem* Existing = nullptr;
								Existing = Reg->Registry.FindByUnitIndex(UnitIdxVal);
								
								if (Existing)
								{
									Existing->OwnerName = OwnerName;
									Existing->UnitIndex = UnitIdxVal;
									Existing->NetID = NetFrag->NetID;
									Reg->Registry.MarkItemDirty(*Existing);
								}
								else
								{
									const int32 NewIdx2 = Reg->Registry.Items.AddDefaulted();
									Reg->Registry.Items[NewIdx2].OwnerName = OwnerName;
									Reg->Registry.Items[NewIdx2].UnitIndex = UnitIdxVal;
									Reg->Registry.Items[NewIdx2].NetID = NetFrag->NetID;
									Reg->Registry.MarkItemDirty(Reg->Registry.Items[NewIdx2]);
								}
								Reg->Registry.MarkArrayDirty();
								Reg->ForceNetUpdate();
							}
						}
					}
				}
			}
		}
	}
	
	return NewMassEntityHandle;
	
}
// --- END ADDED ---


// --- MODIFIED: EndPlay implementation now calls the helper ---
/** Called when the component is being destroyed. */
void UMassActorBindingComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    // Call our dedicated cleanup function
    CleanupMassEntity();

    // IMPORTANT: Call the base class implementation LAST.
    Super::EndPlay(EndPlayReason);
}

void UMassActorBindingComponent::OnComponentDestroyed(bool bDestroyingHierarchy)
{
	// CleanupMassEntity();
	Super::OnComponentDestroyed(bDestroyingHierarchy);
}