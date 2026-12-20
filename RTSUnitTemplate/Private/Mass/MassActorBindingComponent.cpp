// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/MassActorBindingComponent.h"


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
#include "Subsystems/UnitVisualManager.h"
#include "Subsystems/ResourceVisualManager.h"
#include "Mass/Abilitys/EffectAreaVisualManager.h"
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

FOnMassArchetypeBuilding UMassActorBindingComponent::OnMassArchetypeBuilding;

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

void UMassActorBindingComponent::SetupMassOnUnit()
{
	BindingType = EMassBindingType::Unit;
	UWorld* World = GetWorld();
	MyOwner = GetOwner();
	AUnitBase* UnitBase = Cast<AUnitBase>(MyOwner);
	
	// Do not set up Mass or attempt registration for dead units
	if (UnitBase && UnitBase->UnitState == UnitData::Dead)
	{
		return;
	}
	

	if (World->GetNetMode() == NM_Client)
	{
		if (!IsReadyForClientMassLink())
		{
			FTimerHandle RetryTimer;
			World->GetTimerManager().SetTimer(RetryTimer, this, &UMassActorBindingComponent::SetupMassOnUnit, 0.2f, false);
			return;
		}
		RequestClientMassLink();
		return;
	}
	
	if(!MassEntitySubsystemCache)
	{
		if(World)
		{
			MassEntitySubsystemCache = World->GetSubsystem<UMassEntitySubsystem>();
			if (!MassEntitySubsystemCache)
			{
				// This is the log that will likely fire for placed actors on the first attempt.
				UE_LOG(LogTemp, Error, TEXT("MassActorBindingComponent on %s: UMassEntitySubsystem not ready yet. Will retry on Tick."), *MyOwner->GetName());
			}
		}
	}

	if (!MassEntityHandle.IsValid() && MassEntitySubsystemCache) // Only create if not already set/created
	{
		bNeedsMassUnitSetup = true;
	}

	if (UMassUnitSpawnerSubsystem* SpawnerSubsystem = World->GetSubsystem<UMassUnitSpawnerSubsystem>())
	{
		SpawnerSubsystem->RegisterUnitForMassCreation(UnitBase);
	}
}


void UMassActorBindingComponent::ConfigureNewEntity(FMassEntityManager& EntityManager, FMassEntityHandle Entity)
{
	if (!EntityManager.IsEntityValid(Entity))
	{
		return;
	}
	
	MassEntityHandle = Entity;
	InitTransform(EntityManager, Entity);
	InitMovementFragments(EntityManager, Entity);
	InitAIFragments(EntityManager, Entity);
	InitRepresentation(EntityManager, Entity);
	
	bNeedsMassUnitSetup = false;
	if (AMassUnitBase* MassUnit = Cast<AMassUnitBase>(MyOwner))
	{
		MassUnit->bIsMassUnit = true;
		MassUnit->NotifyMassRegistrationFinished();
	}

	if (AEffectArea* EffectArea = Cast<AEffectArea>(MyOwner))
	{
		EffectArea->OnMassRegistrationFinished();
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
		//UE_LOG(LogTemp, Warning, TEXT("Already created for %s"), *GetOwner()->GetName());
		return MassEntityHandle;
	}
	
	MassEntitySubsystemCache = World->GetSubsystem<UMassEntitySubsystem>();
	
	if (!MassEntitySubsystemCache)
	{
		UE_LOG(LogTemp, Error, TEXT("MassEntitySubsystem not found"));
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

			// Immer Separation stoppen beim Erstellen, um Explosion zu verhindern.
			// Wird später entfernt wenn Bewegung startet oder StartupFreeze endet.
			EM.Defer().AddTag<FMassStateStopSeparationTag>(NewMassEntityHandle);
			EM.Defer().AddTag<FMassStateNeedsInitialKickTag>(NewMassEntityHandle);

			// Opt-in aus der Spawn-Tabelle: nur getaggte Einheiten werden von
			// UPreventIdlingProcessor aus dem Stillstand zurueck auf Patrouille geholt.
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
				// NICHT scharfstellen. Gemessen am 14.09.2026 auf dem Client:
				//
				//   V0 (laeuft)        Vorhersage: aus         Pfadziel = echtes Ziel
				//   V1 (laeuft nicht)  Vorhersage: AN, Tempo=0 Pfadziel = Spawnpunkt
				//
				// Hier entstand eine scharfe "bleib hier"-Vorhersage auf den eigenen Spawnpunkt.
				// Sie ueberstimmt im UnitMovementProcessor das Serverziel, ihr Tempo 0 wird dort
				// auf 100 angehoben, und der Pfad wird fuer den Spawnpunkt gesucht - die Einheit
				// laeuft also zurueck statt los.
				//
				// Geloescht wird eine Vorhersage nur, wenn die Einheit BEIDE Punkte erreicht hat:
				// ihre Pred.Location UND das Serverziel. Beim Spawn steht sie auf Pred.Location,
				// also entscheidet allein, ob das Serverziel schon eingetroffen ist. War es noch
				// der Spawnpunkt, loest sich die Vorhersage sofort auf; lag das Patrouillenziel
				// schon an, ist die Bedingung nie wieder erfuellbar und sie lebt ewig. Genau das
				// ist der Wettlauf hinter "die erste Einheit klappt, die zweite nicht".
				//
				// Ort und Tempo werden weiter vorbelegt, damit das Fragment nicht auf Null steht.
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


bool UMassActorBindingComponent::BuildArchetypeAndSharedValues(FMassArchetypeHandle& OutArchetype,
                                                               FMassArchetypeSharedFragmentValues& OutSharedValues)
{
    AActor* Owner = GetOwner();
    if (!Owner) return false;

	if (BindingType == EMassBindingType::EffectArea)
	{
		AEffectArea* EffectArea = Cast<AEffectArea>(Owner);
		FMassEntityManager& EntityManager = MassEntitySubsystemCache->GetMutableEntityManager();
		TArray<const UScriptStruct*> FragmentsAndTags = {
			FTransformFragment::StaticStruct(),
			FMassActorFragment::StaticStruct(),
			FMassVisibilityFragment::StaticStruct(),
			FEffectAreaTag::StaticStruct(),
			FMassIsEffectAreaTag::StaticStruct(),
			FMassBeaconFragment::StaticStruct(),
			FMassSightFragment::StaticStruct(),
			FMassCombatStatsFragment::StaticStruct(),
			FMassAIStateFragment::StaticStruct(),
			FUnitAnimationFragment::StaticStruct(),
			FMassAgentCharacteristicsFragment::StaticStruct(),
			FMassVelocityFragment::StaticStruct(),
			FMassAllianceFragment::StaticStruct(),

			// NEW: Fragments required for Mass Replication
			FMassNetworkIDFragment::StaticStruct(),
			FMassReplicatedAgentFragment::StaticStruct(),
			FMassReplicationViewerInfoFragment::StaticStruct(),
			FMassReplicationLODFragment::StaticStruct(),
			FMassReplicationGridCellLocationFragment::StaticStruct(),
			FMassInReplicationGridTag::StaticStruct(),
			FUnitReplicatedTransformFragment::StaticStruct(),
			FMassClientPredictionFragment::StaticStruct(),
			FMassMoveTargetFragment::StaticStruct(),
			FMassVisualEffectFragment::StaticStruct(),
			FMassHoverFragment::StaticStruct()
		};

		OnMassArchetypeBuilding.Broadcast(Owner, FragmentsAndTags);

		if (EffectArea && EffectArea->Health <= 0.f)
		{
			FragmentsAndTags.Add(FMassStopUnitDetectionTag::StaticStruct());
		}

		if (EffectArea && EffectArea->FindComponentByClass<UAreaDecalComponent>())
		{
			FragmentsAndTags.Add(FMassGameplayEffectFragment::StaticStruct());
		}

		if (EffectArea && EffectArea->bUseEffectAreaImpactProcessor)
		{
			FragmentsAndTags.Add(FEffectAreaImpactFragment::StaticStruct());
			FragmentsAndTags.Add(FMassEffectAreaImpactTag::StaticStruct());
			FragmentsAndTags.Add(FEffectAreaVisualFragment::StaticStruct());
			FragmentsAndTags.Add(FMassEffectAreaActiveTag::StaticStruct());
		}

		if (EffectArea && EffectArea->DuplicationRadius > 10.f)
		{
			FragmentsAndTags.Add(FEffectAreaDuplicateFragment::StaticStruct());
			FragmentsAndTags.Add(FMassEffectAreaDuplicateTag::StaticStruct());
		}

		if (UWorld* World = Owner->GetWorld())
		{
			if (AResourceGameState* GS = World->GetGameState<AResourceGameState>())
			{
				if (GS->MatchStartTime > 0 && GS->GetServerWorldTimeSeconds() < GS->MatchStartTime)
				{
					FragmentsAndTags.Add(FMassEffectAreaLoadingTag::StaticStruct());
				}
			}
		}

		FMassArchetypeCreationParams Params;
		Params.ChunkMemorySize = 0;
		Params.DebugName = FName("UMassActorBindingComponent_EffectArea");
		OutArchetype = EntityManager.CreateArchetype(FragmentsAndTags, Params);
		OutSharedValues = FMassArchetypeSharedFragmentValues();
		return OutArchetype.IsValid();
	}

	AUnitBase* UnitBase = Cast<AUnitBase>(Owner);
	if (!UnitBase) return false;
	
    UWorld* World = Owner->GetWorld();
    if (!World) return false;

    FMassEntityManager& EntityManager = MassEntitySubsystemCache->GetMutableEntityManager();

    TArray<const UScriptStruct*> FragmentsAndTags = {

    	FMassNetworkIDFragment::StaticStruct(),
    	FMassReplicatedAgentFragment::StaticStruct(),
    	FMassReplicationViewerInfoFragment::StaticStruct(),
    	FMassReplicationLODFragment::StaticStruct(),
    	FMassReplicationGridCellLocationFragment::StaticStruct(),
    	FMassInReplicationGridTag::StaticStruct(),
    	FUnitReplicatedTransformFragment::StaticStruct(),

    	FTransformFragment::StaticStruct(),
		FMassVelocityFragment::StaticStruct(),          // Needed by Avoidance & Movement
		FMassForceFragment::StaticStruct(),             // Needed by Movement Processor
		FMassMoveTargetFragment::StaticStruct(),        // Input for your UnitMovementProcessor
		FAgentRadiusFragment::StaticStruct(),           // Often used by Avoidance/Movement
    	FMassClientPredictionFragment::StaticStruct(), 

		FMassSteeringFragment::StaticStruct(),          // ** REQUIRED: Output of UnitMovementProcessor, Input for Steer/Avoid/Move **
		FMassAvoidanceColliderFragment::StaticStruct(), // ** REQUIRED: Avoidance shape **
    	
		FMassGhostLocationFragment::StaticStruct(),
		FMassNavigationEdgesFragment::StaticStruct(),
		FUnitMassTag::StaticStruct(),                   // Your custom tag
		FMassBeaconFragment::StaticStruct(),
		FMassPatrolFragment::StaticStruct(), 
		FUnitNavigationPathFragment::StaticStruct(),    // ** REQUIRED: Used by your UnitMovementProcessor for path state **
    	FMassUnitPathFragment::StaticStruct(), 
    	
		FMassAIStateFragment::StaticStruct(),
		FUnitAnimationFragment::StaticStruct(),
    	FMassSightFragment::StaticStruct(),
		FMassAITargetFragment::StaticStruct(), 
		FMassCombatStatsFragment::StaticStruct(), 
		FMassAgentCharacteristicsFragment::StaticStruct(),
    	FMassChargeTimerFragment::StaticStruct(),
		FMassAllianceFragment::StaticStruct(),
		FMassVisibilityFragment::StaticStruct(),
		FMassUnitYawFollowFragment::StaticStruct(),

		FMassActorFragment::StaticStruct(),             // ** REQUIRED: Links Mass entity to Actor **
		FMassRepresentationFragment::StaticStruct(),    // Needed by representation system
		FMassRepresentationLODFragment::StaticStruct(),  // Needed by representation system
		FMassUnitVisualFragment::StaticStruct(),
		FMassVisualTweenFragment::StaticStruct(),
		FMassVisualEffectFragment::StaticStruct(),
		FMassHoverFragment::StaticStruct(),
    };

	OnMassArchetypeBuilding.Broadcast(Owner, FragmentsAndTags);
	
	if(UnitBase->AddEffectTargetFragement)
		FragmentsAndTags.Add(FMassGameplayEffectTargetFragment::StaticStruct());
	
	
	if(UnitBase->AddGameplayEffectFragement)
		FragmentsAndTags.Add(FMassGameplayEffectFragment::StaticStruct());

	if (ATransportUnit* TransportUnit = Cast<ATransportUnit>(Owner))
	{
		if (TransportUnit->IsATransporter)
		{
			FragmentsAndTags.Add(FMassTransportFragment::StaticStruct());
			FragmentsAndTags.Add(FMassTransportTag::StaticStruct());
		}
	}

	if (StopSeparation || Cast<AConstructionUnit>(Owner))
	{
		FragmentsAndTags.Add(FMassStateStopSeparationTag::StaticStruct());
		if (Cast<AConstructionUnit>(Owner))
		{
			FragmentsAndTags.Add(FMassDisableAvoidanceTag::StaticStruct());
			FragmentsAndTags.Add(FMassStateDisableObstacleTag::StaticStruct());
		}
	}

	if (UnitBase->IsWorker)
	{
		FragmentsAndTags.Add(FMassWorkerStatsFragment::StaticStruct());
	}
	// Flamethrower units (UFlamethrowerProcessor) - same on server and clients, the flame is drawn everywhere.
	if (UnitBase->Flamethrower.bEnabled)
	{
		FragmentsAndTags.Add(FMassFlamethrowerFragment::StaticStruct());
	}
	// Workers and logistics units show what they carry (WorkResourceVisuals, MassResourcePlacementProcessor).
	if (UnitBase->IsWorker || UnitBase->IsLogisticsUnit())
	{
		FragmentsAndTags.Add(FMassCarriedResourceFragment::StaticStruct());
	}
	
    FMassArchetypeCreationParams Params;
	Params.ChunkMemorySize=0;
	Params.DebugName=FName("UMassActorBindingComponent");

    OutArchetype = EntityManager.CreateArchetype(FragmentsAndTags, Params);
    if (!OutArchetype.IsValid()) return false;

	AUnitBase* MyUnit = Cast<AUnitBase>(MyOwner);
// --- Define and Package Shared Fragment Values --
	if (!MyUnit) return false;
	
	FMassMovementParameters MovementParamsInstance;
	MovementParamsInstance.MaxSpeed = 10000.0f; //MyUnit->Attributes->GetRunSpeed()*20; //500.0f;     // Set desired value
	MovementParamsInstance.MaxAcceleration = MaxAcceleration; // Set desired value
	MovementParamsInstance.DefaultDesiredSpeed = MyUnit->Attributes->GetRunSpeed(); //400.0f; // Example: Default speed slightly less than max
	MovementParamsInstance.DefaultDesiredSpeedVariance = 0.00f; // Example: +/- 5% variance is 0.05
	MovementParamsInstance.HeightSmoothingTime = 0.0f; // 0.2f 

	FConstSharedStruct MovementParamSharedFragment = EntityManager.GetOrCreateConstSharedFragment(MovementParamsInstance); // Use instance directly
	
	// Package the shared fragments
	FMassArchetypeSharedFragmentValues SharedValues;
	SharedValues.Add(MovementParamSharedFragment);

	FMassMovingSteeringParameters MovingSteeringParamsInstance;
	
	MovingSteeringParamsInstance.ReactionTime = 0.05f; // Faster reaction (Default 0.3) // 0.05f;
	MovingSteeringParamsInstance.LookAheadTime = 0.25f; // Look less far ahead (Default 1.0) - might make turns sharper but potentially start sooner

	FConstSharedStruct MovingSteeringParamSharedFragment = EntityManager.GetOrCreateConstSharedFragment(MovingSteeringParamsInstance);
	SharedValues.Add(MovingSteeringParamSharedFragment);

	FMassStandingSteeringParameters StandingSteeringParamsInstance;

	FConstSharedStruct StandingSteeringParamSharedFragment = EntityManager.GetOrCreateConstSharedFragment(StandingSteeringParamsInstance);
	SharedValues.Add(StandingSteeringParamSharedFragment);
	

	FMassMovingAvoidanceParameters MovingAvoidanceParamsInstance;

	MovingAvoidanceParamsInstance.ObstacleDetectionDistance    = 400.f;  // How far agents see each other

	MovingAvoidanceParamsInstance.ObstacleSeparationDistance   = AvoidanceDistance;  //75.f // How close they can get before repelling
	MovingAvoidanceParamsInstance.EnvironmentSeparationDistance= AvoidanceDistance;   // Wall‐avoidance distance

	MovingAvoidanceParamsInstance.PredictiveAvoidanceTime      = 2.5f;  // How far ahead in seconds
	MovingAvoidanceParamsInstance.PredictiveAvoidanceDistance  = AvoidanceDistance;   // Look-ahead distance in cm
	
	MovingAvoidanceParamsInstance.ObstacleSeparationDistance   = AvoidanceDistance + 50.f; // Or a fixed larger value like 100.f or 125.f
	MovingAvoidanceParamsInstance.ObstacleSeparationStiffness  = ObstacleSeparationStiffness; // Significantly increase this for a stronger push
	
	MovingAvoidanceParamsInstance.EnvironmentSeparationStiffness = 500.f;
	MovingAvoidanceParamsInstance.ObstaclePredictiveAvoidanceStiffness = 700.f;
	MovingAvoidanceParamsInstance.EnvironmentPredictiveAvoidanceStiffness = 200.f;

	
	// Validate and create the shared fragment
	FConstSharedStruct MovingAvoidanceParamSharedFragment =
		EntityManager.GetOrCreateConstSharedFragment(MovingAvoidanceParamsInstance.GetValidated());
	SharedValues.Add(MovingAvoidanceParamSharedFragment);

	// Standing avoidance (if you also use standing avoidance)
	FMassStandingAvoidanceParameters StandingAvoidanceParamsInstance;
	StandingAvoidanceParamsInstance.GhostObstacleDetectionDistance = 300.f;
	StandingAvoidanceParamsInstance.GhostSeparationDistance       = 20.f;
	StandingAvoidanceParamsInstance.GhostSeparationStiffness      = 200.f;
	// … any other Ghost* fields you want to override …
	FConstSharedStruct StandingAvoidanceParamSharedFragment =
	EntityManager.GetOrCreateConstSharedFragment(StandingAvoidanceParamsInstance.GetValidated());
	SharedValues.Add(StandingAvoidanceParamSharedFragment);
	SharedValues.Sort();
	
	OutSharedValues = SharedValues;

	return true;
}


void UMassActorBindingComponent::InitTransform(FMassEntityManager& EntityManager, const FMassEntityHandle& Handle)
{
    FTransformFragment& Frag = EntityManager.GetFragmentDataChecked<FTransformFragment>(Handle);
    Frag.SetTransform(GetOwner()->GetActorTransform());
}

void UMassActorBindingComponent::InitMovementFragments(FMassEntityManager& EntityManager, const FMassEntityHandle& Handle)
{
    // Velocity
    FMassVelocityFragment& Vel = EntityManager.GetFragmentDataChecked<FMassVelocityFragment>(Handle);
    Vel.Value = GetOwner()->GetVelocity();

	AUnitBase* Unit = Cast<AUnitBase>(MyOwner);
    // MoveTarget
	
    FMassMoveTargetFragment& MT = EntityManager.GetFragmentDataChecked<FMassMoveTargetFragment>(Handle);
    MT.Center = GetOwner()->GetActorLocation();

	if (Unit)
	{
		MT.SlackRadius = Unit->MovementAcceptanceRadius;
	}
    MT.DistanceToGoal = 0.f;
    MT.DesiredSpeed.Set(0.f);
    MT.IntentAtGoal = EMassMovementAction::Stand;
    MT.Forward = GetOwner()->GetActorForwardVector();
}

void UMassActorBindingComponent::InitAIFragments(FMassEntityManager& EntityManager, const FMassEntityHandle& Handle)
{
    // Stats, characteristics, patrol, etc.
    InitStats(EntityManager, Handle, GetOwner());
}

void UMassActorBindingComponent::InitRepresentation(FMassEntityManager& EntityManager, const FMassEntityHandle& Handle)
{
    FMassActorFragment& ActorFrag = EntityManager.GetFragmentDataChecked<FMassActorFragment>(Handle);
    ActorFrag.SetAndUpdateHandleMap(Handle, GetOwner(), false);

    FMassRepresentationLODFragment& LODFrag = EntityManager.GetFragmentDataChecked<FMassRepresentationLODFragment>(Handle);
    LODFrag.LOD = EMassLOD::High;
    LODFrag.PrevLOD = EMassLOD::Max;
}

void UMassActorBindingComponent::InitStats(FMassEntityManager& EntityManager,
                                         const FMassEntityHandle& Handle,
                                         AActor* OwnerActor)
{
	InitializeMassEntityStatsFromOwner(EntityManager, Handle, OwnerActor); // <<< CALL THE NEW FUNCTION
}


void UMassActorBindingComponent::SetupMassOnBuilding()
{
	BindingType = EMassBindingType::Building;
	UWorld* World = GetWorld();
	MyOwner = GetOwner();
	AUnitBase* UnitBase = Cast<AUnitBase>(MyOwner);

	if (!World)
	{
		return; // World might not be valid yet
	}
	
	if (World->GetNetMode() == NM_Client)
	{
		if (!IsReadyForClientMassLink())
		{
			FTimerHandle RetryTimer;
			World->GetTimerManager().SetTimer(RetryTimer, this, &UMassActorBindingComponent::SetupMassOnBuilding, 0.2f, false);
			return;
		}
		RequestClientMassLink();
		return;
	}
	
	// Cache subsystem if needed
	if(!MassEntitySubsystemCache)
	{
		MassEntitySubsystemCache = World->GetSubsystem<UMassEntitySubsystem>();
	}

	// Try to create immediately on the server to avoid early access with an unset handle
	if (!MassEntityHandle.IsValid() && MassEntitySubsystemCache)
	{
		FMassEntityManager& EM = MassEntitySubsystemCache->GetMutableEntityManager();
		const bool bSafeNow = (EM.IsProcessing() == false) && (World->GetTimeSeconds() > 0.01f);
		if (bSafeNow)
		{
			// Synchronous creation for buildings
			FMassEntityHandle NewHandle = CreateAndLinkBuildingToMassEntity();
			if (NewHandle.IsValid())
			{
				MassEntityHandle = NewHandle;
				bNeedsMassBuildingSetup = false;
				return; // Done
			}
		}
		// If we couldn't create now (e.g., during Mass processing), defer via spawner
		bNeedsMassBuildingSetup = true;
	}
	
	if (UMassUnitSpawnerSubsystem* SpawnerSubsystem = World->GetSubsystem<UMassUnitSpawnerSubsystem>())
	{
		SpawnerSubsystem->RegisterUnitForMassCreation(UnitBase);
	}
}



FMassEntityHandle UMassActorBindingComponent::CreateAndLinkBuildingToMassEntity()
{
	//return CreateAndLinkOwnerToMassEntity();


	UWorld* World = GetWorld();
	
	if (MassEntityHandle.IsValid())
	{
		//UE_LOG(LogTemp, Warning, TEXT("Already created for %s"), *GetOwner()->GetName());
		return MassEntityHandle;
	}

	MassEntitySubsystemCache = World->GetSubsystem<UMassEntitySubsystem>();
	
	if (!MassEntitySubsystemCache)
	{
		UE_LOG(LogTemp, Error, TEXT("MassEntitySubsystem not found"));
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


bool UMassActorBindingComponent::BuildArchetypeAndSharedValuesForBuilding(FMassArchetypeHandle& OutArchetype,
                                                               FMassArchetypeSharedFragmentValues& OutSharedValues)
{
	return BuildArchetypeAndSharedValues(OutArchetype, OutSharedValues);
}

void UMassActorBindingComponent::InitializeMassEntityStatsFromOwner(FMassEntityManager& EntityManager,
	FMassEntityHandle EntityHandle, AActor* OwnerActor)
{
	if (BindingType == EMassBindingType::EffectArea)
	{
		AEffectArea* EffectArea = Cast<AEffectArea>(OwnerActor);
		if (EffectArea)
		{
			if (FMassCombatStatsFragment* CombatStatsFrag = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(EntityHandle))
			{
				CombatStatsFrag->TeamId = EffectArea->TeamId;
				CombatStatsFrag->SightRadius = SightRadius;
				CombatStatsFrag->LoseSightRadius = LoseSightRadius;
				CombatStatsFrag->LoseSightRadiusFaktor = LoseSightRadiusFaktor;
				CombatStatsFrag->LoseSightRadiusFaktorTimer = LoseSightRadiusFaktorTimer;
				CombatStatsFrag->Health = EffectArea->Health;
				CombatStatsFrag->MaxHealth = EffectArea->Health;
			}
			if (FMassAgentCharacteristicsFragment* CharFrag = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(EntityHandle))
			{
				CharFrag->bCanBeInvisible = EffectArea->bCanBeInvisible;
				CharFrag->bIsInvisible = EffectArea->bIsInvisible;
				CharFrag->bCanDetectInvisible = false;
				CharFrag->CapsuleRadius = EffectArea->BaseRadius;
				CharFrag->CapsuleHeight = EffectArea->CapsuleHeight;
				CharFrag->LastGroundLocation = EffectArea->GetActorLocation().Z;
				CharFrag->bIsFlying = false;
				CharFrag->HideActorTime = HideActorTime;
				CharFrag->DespawnTime = DespawnTime;
			}
			if (FMassAIStateFragment* AIStateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(EntityHandle))
			{
				if (UWorld* World = EffectArea->GetWorld())
				{
					AIStateFrag->BirthTime = World->GetTimeSeconds();
				}
				AIStateFrag->CanAttack = false;
			}
			if (FMassVisibilityFragment* VisibilityFrag = EntityManager.GetFragmentDataPtr<FMassVisibilityFragment>(EntityHandle))
			{
				int32 LocalTeamId = 0;
				int64 LocalAllianceMask = 0;
				if (UWorld* World = EffectArea->GetWorld())
				{
					if (APlayerController* PC = World->GetFirstPlayerController())
					{
						if (ACustomControllerBase* CustomPC = Cast<ACustomControllerBase>(PC))
						{
							LocalTeamId = CustomPC->SelectableTeamId;
							LocalAllianceMask = CustomPC->AlliedTeamsMask;

							// Ensure local team is in mask
							if (LocalTeamId != 0 && (LocalAllianceMask & (1LL << LocalTeamId)) == 0)
							{
								if (UGameInstance* GI = World->GetGameInstance())
								{
									if (UPlayerTeamSubsystem* TeamSubsystem = GI->GetSubsystem<UPlayerTeamSubsystem>())
									{
										LocalAllianceMask = TeamSubsystem->GetAlliedTeamsMask(LocalTeamId);
									}
								}
								LocalAllianceMask |= (1LL << LocalTeamId);
							}
						}
					}
				}

				const bool bHasAlliance = (LocalAllianceMask & (1LL << EffectArea->TeamId)) != 0;
				VisibilityFrag->bIsMyTeam = bHasAlliance || LocalTeamId == 0;
				VisibilityFrag->bIsOnViewport = true;
				VisibilityFrag->bIsVisibleEnemy = false; // Initialize as false to prevent FOW blink
				VisibilityFrag->VisibilityOffset = EffectArea->VisibilityOffset;
				VisibilityFrag->bAffectedByFogOfWar = EffectArea->bAffectedByFogOfWar;

				// Initialize cached flags
				VisibilityFrag->bLastIsMyTeam = VisibilityFrag->bIsMyTeam;
				VisibilityFrag->bLastIsOnViewport = VisibilityFrag->bIsOnViewport;
				VisibilityFrag->bLastIsVisibleEnemy = VisibilityFrag->bIsVisibleEnemy;
			}

			if (EffectArea->bUseEffectAreaImpactProcessor)
			{
				if (FEffectAreaImpactFragment* ImpactFrag = EntityManager.GetFragmentDataPtr<FEffectAreaImpactFragment>(EntityHandle))
				{
					ImpactFrag->StartRadius = EffectArea->StartRadius;
					ImpactFrag->EndRadius = EffectArea->EndRadius;
					ImpactFrag->TimeToEndRadius = EffectArea->TimeToEndRadius;
					ImpactFrag->bScaleMesh = EffectArea->ScaleMesh;
					ImpactFrag->bIsRadiusScaling = EffectArea->bIsRadiusScaling;
					ImpactFrag->BaseRadius = EffectArea->BaseRadius;
					ImpactFrag->VerticalTolerance = EffectArea->ImpactVerticalTolerance;
					ImpactFrag->CurrentRadius = EffectArea->bIsRadiusScaling ? EffectArea->StartRadius : EffectArea->BaseRadius;
					ImpactFrag->ElapsedTime = ImpactFrag->ElapsedTime = (EffectArea->GetWorld()->GetNetMode() == NM_Client) 
											  ? EffectArea->GetGameTimeSinceCreation() 
											  : 0.f;
					ImpactFrag->TeamId = EffectArea->TeamId;
					ImpactFrag->IsHealing = EffectArea->IsHealing;
					ImpactFrag->BaseDamage = EffectArea->BaseDamage;
					ImpactFrag->AreaEffectOne = EffectArea->AreaEffectOne;
					ImpactFrag->AreaEffectTwo = EffectArea->AreaEffectTwo;
					ImpactFrag->AreaEffectThree = EffectArea->AreaEffectThree;
					ImpactFrag->HitCount = 0;

					ImpactFrag->MaxLifeTime = EffectArea->MaxLifeTime;
					ImpactFrag->bPulsate = EffectArea->bPulsate;
					ImpactFrag->bDestroyOnImpact = EffectArea->bDestroyOnImpact;
					ImpactFrag->bScaleOnImpact = EffectArea->bScaleOnImpact;
					ImpactFrag->bIsScalingAfterImpact = false;
					ImpactFrag->ImpactScalingElapsedTime = 0.f;
					ImpactFrag->RadiusAtImpactStart = 0.f;
					ImpactFrag->bImpactScaleTriggered = false;
					ImpactFrag->bImpactVFXTriggered = false;
					ImpactFrag->bSpawnEffectsTriggered = false;
					ImpactFrag->StartScaleTime = EffectArea->StartScaleTime;
					ImpactFrag->VisualRotationOffset = EffectArea->VisualRotationOffset;

					ImpactFrag->bPendingDestruction = false;
					ImpactFrag->PostImpactTimer = 0.f;
					ImpactFrag->HideActorTime = HideActorTime;
					ImpactFrag->DespawnTime = DespawnTime;
					ImpactFrag->EarlySpawnTime = EffectArea->EarlySpawnTime;
					// Copy random spawn offset range from actor
					ImpactFrag->SpawnRandomOffsetMin = EffectArea->SpawnRandomOffsetMin;
					ImpactFrag->SpawnRandomOffsetMax = EffectArea->SpawnRandomOffsetMax;
					ImpactFrag->bHasHiddenVisual = false;
					ImpactFrag->bHasSpawnedOnDestruction = false;
				}
			}

			if (FEffectAreaDuplicateFragment* DuplicateFrag = EntityManager.GetFragmentDataPtr<FEffectAreaDuplicateFragment>(EntityHandle))
			{
				DuplicateFrag->DuplicationRadius = EffectArea->DuplicationRadius;
				DuplicateFrag->DuplicationTime = EffectArea->DuplicationTime;
				DuplicateFrag->DuplicationTimer = 0.f;
				DuplicateFrag->RandomAngleRange = EffectArea->RandomAngleRange;
				DuplicateFrag->EffectAreaClass = EffectArea->GetClass();
				DuplicateFrag->SpawnedChild = nullptr;
				DuplicateFrag->ChildMassWaitTimer = 0.f;
				DuplicateFrag->TeamId = EffectArea->TeamId;
				DuplicateFrag->LastDirection = EffectArea->LastDuplicationDirection;
				DuplicateFrag->MaxDuplicationCount = EffectArea->MaxDuplicationCount;
				DuplicateFrag->DuplicationId = EffectArea->DuplicationId;

			}

			if (FMassBeaconFragment* BeaconFrag = EntityManager.GetFragmentDataPtr<FMassBeaconFragment>(EntityHandle))
			{
				BeaconFrag->BeaconRange = EffectArea->BeaconRange;
			}

			if (FMassGameplayEffectFragment* GameplayEffectFrag = EntityManager.GetFragmentDataPtr<FMassGameplayEffectFragment>(EntityHandle))
			{
				// Initial values for EffectArea caster
				GameplayEffectFrag->EffectRadius = EffectArea->BeaconRange;
				if (UAreaDecalComponent* DecalComp = EffectArea->FindComponentByClass<UAreaDecalComponent>())
				{
					GameplayEffectFrag->FriendlyEffect = DecalComp->GetFriendlyEffect();
					GameplayEffectFrag->EnemyEffect = DecalComp->GetEnemyEffect();
					GameplayEffectFrag->bAffectFlyingUnits = DecalComp->AffectsFlyingUnits();
				}
			}
		}
	}

	 // --- Get Owner References (Replace Placeholders) ---
    // We assume OwnerActor is valid as it's checked before calling this function
    AUnitBase* UnitOwner = Cast<AUnitBase>(OwnerActor); // <<< REPLACE AUnitBase
    UAttributeSetBase* UnitAttributes = nullptr; // <<< REPLACE UUnitAttributesComponent

    if (UnitOwner)
    {
    	UnitOwner->AbilitySystemComponent->InitAbilityActorInfo(UnitOwner, UnitOwner);
    	UnitOwner->InitializeAttributes();
    	// Health taken over at spawn (AUnitBase::ApplySpawnHealthFraction) - InitializeAttributes just reset it.
    	if (UnitOwner->PendingSpawnHealthFraction >= 0.f || UnitOwner->PendingSpawnShieldFraction >= 0.f)
    	{
    		const float HealthFraction = UnitOwner->PendingSpawnHealthFraction;
    		const float ShieldFraction = UnitOwner->PendingSpawnShieldFraction;
    		UnitOwner->PendingSpawnHealthFraction = -1.f;
    		UnitOwner->PendingSpawnShieldFraction = -1.f;
    		if (UnitOwner->Attributes)
    		{
    			if (HealthFraction >= 0.f)
    			{
    				UnitOwner->Attributes->SetAttributeHealth(FMath::Max(1.f, UnitOwner->Attributes->GetMaxHealth() * FMath::Min(HealthFraction, 1.f)));
    			}
    			if (ShieldFraction >= 0.f)
    			{
    				UnitOwner->Attributes->SetAttributeShield(UnitOwner->Attributes->GetMaxShield() * FMath::Min(ShieldFraction, 1.f));
    			}
    		}
    	}
    	// Waiting for this reset (AUnitBase::RunAfterAttributeInit), e.g. start loadout bonuses.
    	if (UnitOwner->PendingAfterAttributeInit.Num() > 0)
    	{
    		TArray<TFunction<void()>> Pending = MoveTemp(UnitOwner->PendingAfterAttributeInit);
    		UnitOwner->PendingAfterAttributeInit.Reset();
    		for (TFunction<void()>& Fn : Pending)
    		{
    			Fn();
    		}
    	}
    	UnitOwner->GiveAbilities();
    	UnitOwner->SetupAbilitySystemDelegates();
    	UnitOwner->GetAbilitiesArrays();
    	UnitOwner->AutoAbility();
        UnitAttributes = UnitOwner->Attributes; // <<< REPLACE UUnitAttributesComponent

    }
    // --- End: Get Owner References ---
	

    // --- INITIALIZE NEW FRAGMENTS ---

    // 1. Combat Stats Fragment
    if (FMassCombatStatsFragment* CombatStatsFrag = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(EntityHandle))
    {
        if (UnitOwner && UnitAttributes) // Use data from Actor/Attributes if available
        {
            // <<< REPLACE Getters with your actual function names >>>
            CombatStatsFrag->MaxHealth = UnitAttributes->GetMaxHealth();
            CombatStatsFrag->Health = FMath::Min(UnitAttributes->GetHealth(), CombatStatsFrag->MaxHealth); // Start as the attributes (full, or taken over at spawn)
            CombatStatsFrag->AttackRange = UnitAttributes->GetRange();
            CombatStatsFrag->AttackDamage = UnitAttributes->GetAttackDamage();
            //CombatStatsFrag->AttackSpeed = UnitAttributes->GetAttackSpeed();
            CombatStatsFrag->RunSpeed = UnitAttributes->GetRunSpeed();
            CombatStatsFrag->TeamId = UnitOwner->TeamId; // Assuming GetTeamId() is on AUnitBase
        	CombatStatsFrag->SquadId = UnitOwner->SquadId; // Assuming GetSquadId() is on AUnitBase
        	CombatStatsFrag->Armor = UnitAttributes->GetArmor();
            CombatStatsFrag->MagicResistance = UnitAttributes->GetMagicResistance();
            CombatStatsFrag->MaxShield = UnitAttributes->GetMaxShield();
            CombatStatsFrag->Shield = FMath::Min(UnitAttributes->GetShield(), CombatStatsFrag->MaxShield); // Start as the attributes
            //CombatStatsFrag->AgentRadius = UnitAttributes->GetAgentRadius(); // Get radius from stats
            //CombatStatsFrag->AcceptanceRadius = UnitAttributes->GetAcceptanceRadius();
            CombatStatsFrag->SightRadius = SightRadius;// We need to add this to Attributes i guess;
            CombatStatsFrag->LoseSightRadius = LoseSightRadius;// We need to add this to Attributes i guess;
            CombatStatsFrag->PauseDuration = UnitOwner->PauseDuration;// We need to add this to Attributes i guess;
        	CombatStatsFrag->AttackDuration = UnitOwner->AttackDuration;
        	CombatStatsFrag->bPlayRateRunTimeCalculation = UnitOwner->PlayRateRunTimeCalculation;
        	CombatStatsFrag->SpawnProjectileAtPercentage = UnitOwner->SpawnProjectileAtPercentage;
            CombatStatsFrag->bUseProjectile = UnitOwner->UseProjectile; // Assuming UsesProjectile() on Attributes
            CombatStatsFrag->bRequiresLineOfSight = URTSLineOfSightSubsystem::UnitRequiresLineOfSight(*UnitOwner, this);
        	CombatStatsFrag->bCanMoveWhileAttacking = CanMoveWhileAttacking;
        	CombatStatsFrag->bRotatesToMovementIfMoveWhileAttacking = RotatesToMovementIfMoveWhileAttacking;
        	CombatStatsFrag->IsAttackedDuration = IsAttackedDuration;
        	CombatStatsFrag->CastTime = UnitOwner->CastTime;
        	CombatStatsFrag->IsInitialized = UnitOwner->IsInitialized;
        	CombatStatsFrag->MinRange = MinRange;
            //CalculatedAgentRadius = CombatStatsFrag->AgentRadius; // Use the value from stats
        }
    	else if (AEffectArea* EffectArea = Cast<AEffectArea>(OwnerActor))
    	{
    		CombatStatsFrag->MaxHealth = EffectArea->Health;
    		CombatStatsFrag->Health = EffectArea->Health;
    		CombatStatsFrag->TeamId = EffectArea->TeamId;
    		CombatStatsFrag->IsInitialized = true;
    	}
        else // Use default values
        {
            *CombatStatsFrag = FMassCombatStatsFragment(); // Initialize with struct defaults
            CombatStatsFrag->TeamId = 0; // Sensible default team
        }
    }

    // 2. Agent Characteristics Fragment
    if (FMassAgentCharacteristicsFragment* CharFrag = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(EntityHandle))
    {
    	// Initialize with component values first (shared between Units and EffectAreas)
    	CharFrag->HideActorTime = HideActorTime;
    	CharFrag->DespawnTime = DespawnTime;
    	// Ruin-swap time. Only meaningful when enabled + configured. Force it into a valid window strictly
    	// AFTER HideActorTime (so the unit hides first AND HideUnit can never share a processor tick with
    	// SwitchToRuin and re-hide the ruin) and strictly BEFORE DespawnTime (so EndDead at DespawnTime+1
    	// never despawns the entity before the ruin is seen). 0 disables the stage — also when there is no
    	// valid window. Runs on both client and server (each builds its own entity), so both fire the signal.
    	{
    		const float RuinMin = HideActorTime + 0.25f;   // >= 2 death-processor ticks (0.1s) after the hide
    		const float RuinMax = DespawnTime - 0.25f;
    		CharFrag->SwitchToRuinMeshTime = (bSpawnRuinOnDeath && RuinMeshArray.Num() > 0 && RuinMax > RuinMin)
    			? FMath::Clamp(SwitchToRuinMeshTime, RuinMin, RuinMax)
    			: 0.f;
    	}
    	CharFrag->bRuinApplied = false;
    	// Corpse dissolve. Copy DissolveDuration as 0 unless a DissolveMaterial is set AND the duration is
    	// positive, so the death processor's "DissolveDuration > 0" test alone gates the whole feature (the
    	// material stays on the component and is read in the handler, like RuinMaterialOverride).
    	CharFrag->DissolveStartTime = FMath::Max(0.f, DissolveStartTime);
    	CharFrag->DissolveDuration  = (DissolveMaterial && DissolveDuration > KINDA_SMALL_NUMBER) ? DissolveDuration : 0.f;
    	CharFrag->bDissolveApplied  = false;
    	CharFrag->CanManipulateNavMesh = CanManipulateNavMesh;
    	CharFrag->RotatesToMovement = RotatesToMovement;
    	CharFrag->RotatesToEnemy = RotatesToEnemy;
    	CharFrag->RotationSpeed = RotationSpeed;
    	CharFrag->VerticalDeathRotationMultiplier = VerticalDeathRotationMultiplier;
    	CharFrag->GroundAlignment = GroundAlignment;
    	
        if (UnitOwner) // Use data from Actor if available
        {
            // <<< REPLACE Properties/Getters with your actual variable names/functions >>>
            CharFrag->bIsFlying = UnitOwner->IsFlying; // Assuming direct property access
            const ABuildingBase* KeepHeightBuilding = Cast<ABuildingBase>(UnitOwner);
            CharFrag->bKeepSpawnHeight = KeepHeightBuilding && KeepHeightBuilding->bKeepSpawnHeight;
            CharFrag->bIsBuilding = KeepHeightBuilding != nullptr;
        	CharFrag->FlyHeight = UnitOwner->FlyHeight;

            CharFrag->bCanOnlyAttackFlying = UnitOwner->CanOnlyAttackFlying;
            CharFrag->bCanOnlyAttackGround = UnitOwner->CanOnlyAttackGround;
            CharFrag->bIsInvisible = UnitOwner->bIsInvisible;
        	CharFrag->bCanBeInvisible = UnitOwner->bCanBeInvisible;
            CharFrag->bCanDetectInvisible = UnitOwner->CanDetectInvisible;
        	CharFrag->PositionedTransform = UnitOwner->GetActorTransform();
        	CharFrag->CapsuleHeight = UnitOwner->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
        	CharFrag->CapsuleRadius = UnitOwner->GetCapsuleComponent()->GetScaledCapsuleRadius()+AdditionalCapsuleRadius;
        	CharFrag->bResistPush = bResistPush;
        	CharFrag->PushWeight = PushWeight;

			// Sichtbare Oberkante einmalig erfassen - siehe FMassAgentCharacteristicsFragment::VisualTopOffset.
			// ComputeVisualBounds filtert Widgets und leere ISMs bereits heraus und laeuft hier nach
			// FinishSpawning, die ISM-Instanz steht also.
			{
				const FBox VisualBox = AConstructionUnit::ComputeVisualBounds(UnitOwner);
				if (VisualBox.IsValid)
				{
					const float ActorZ = UnitOwner->GetActorLocation().Z;
					CharFrag->VisualTopOffset = VisualBox.Max.Z - ActorZ;

					// Unterkante und Bezugsskalierung mit erfassen - siehe
					// FMassAgentCharacteristicsFragment::VisualBottomOffset/VisualCaptureScaleZ.
					// Beide Offsets bleiben in Welteinheiten, damit bestehende Leser unveraendert
					// funktionieren; VisualCaptureScaleZ erlaubt dem Hover, spaeter auf eine
					// geaenderte Skalierung umzurechnen.
					CharFrag->VisualBottomOffset = VisualBox.Min.Z - ActorZ;
					CharFrag->VisualCaptureScaleZ = UnitOwner->GetActorScale3D().Z;
				}
			}

			UBoxComponent* TargetedBox = UnitOwner->BoxCollisionComponent;

			if (TargetedBox) {
				CharFrag->bUseBoxComponent = true;
				// SKALIERT erfassen (24.09.2026), wie CapsuleRadius und CapsuleHeight daneben.
				// GetRadiusInDirection rechnet mit BoxExtent roh weiter und wendet nirgends eine
				// Skalierung an - bei einer Box-Einheit mit Skalierung != 1 war der waagerechte
				// Radius deshalb um genau den Skalierungsfaktor falsch, waehrend der Kapselradius
				// daneben stimmte. Leser sind ausschliesslich der Hover-Prozessor und
				// GetRadiusInDirection, beide wollen das sichtbare Mass.
				CharFrag->BoxExtent = TargetedBox->GetScaledBoxExtent();
			} else {
				CharFrag->bUseBoxComponent = false;
				CharFrag->BoxExtent = FVector::ZeroVector;
			}

			// HOVER-FORMEN ERFASSEN (01.10.2026) - siehe FMassAgentCharacteristicsFragment::bHoverShapesCaptured.
			//
			// Drei getrennte Formen, jede nur aus ihren EIGENEN Massen: die echte Kapsel (ohne
			// AdditionalCapsuleRadius - der vergroessert Reichweiten, nicht das Bild), die echte
			// BoxCollision-Box und die Mesh-Box. Alles im Aktorrahmen (Aktorort + Aktordrehung,
			// Skalierung 1), damit der Hover die Formen mit der Entitaetsdrehung mitdrehen kann.
			// Dazu ein umschliessender Zylinder als billiger Vorfilter.
			{
				CharFrag->bHoverShapesCaptured = false;
				CharFrag->bHoverHasBox = false;
				CharFrag->bHoverHasMesh = false;

				if (const UCapsuleComponent* HoverCapsule = UnitOwner->GetCapsuleComponent())
				{
					const FTransform ActorFrame(UnitOwner->GetActorQuat(), UnitOwner->GetActorLocation());

					float BroadRadius = 0.f;
					float BroadBottom = TNumericLimits<float>::Max();
					float BroadTop = -TNumericLimits<float>::Max();
					auto AddBroadPoint = [&BroadRadius, &BroadBottom, &BroadTop](const FVector& LocalPoint)
					{
						BroadRadius = FMath::Max(BroadRadius, (float)LocalPoint.Size2D());
						BroadBottom = FMath::Min(BroadBottom, (float)LocalPoint.Z);
						BroadTop = FMath::Max(BroadTop, (float)LocalPoint.Z);
					};
					auto AddBroadBox = [&AddBroadPoint](const FVector& Center, const FQuat& Rotation, const FVector& Extent)
					{
						for (int32 Corner = 0; Corner < 8; ++Corner)
						{
							const FVector Sign((Corner & 1) ? 1.f : -1.f, (Corner & 2) ? 1.f : -1.f, (Corner & 4) ? 1.f : -1.f);
							AddBroadPoint(Center + Rotation.RotateVector(Extent * Sign));
						}
					};

					// (1) Kapsel
					// Plus the unit's HoverExtraHeight (added on top) and HoverExtraRadius - see AUnitBase.
					const float HoverExtraHeight = FMath::Max(0.f, UnitOwner->HoverExtraHeight);
					const float CapsuleRadiusReal = HoverCapsule->GetScaledCapsuleRadius() + FMath::Max(0.f, UnitOwner->HoverExtraRadius);
					const float CapsuleHalfHeightReal = HoverCapsule->GetScaledCapsuleHalfHeight() + 0.5f * HoverExtraHeight;
					const FVector CapsuleCenterLocal = ActorFrame.InverseTransformPosition(HoverCapsule->GetComponentLocation())
						+ FVector(0.f, 0.f, 0.5f * HoverExtraHeight);
					CharFrag->HoverCapsuleRadius = CapsuleRadiusReal;
					CharFrag->HoverCapsuleHalfHeight = CapsuleHalfHeightReal;
					CharFrag->HoverCapsuleCenter = FVector3f(CapsuleCenterLocal);
					AddBroadBox(CapsuleCenterLocal, FQuat::Identity, FVector(CapsuleRadiusReal, CapsuleRadiusReal, CapsuleHalfHeightReal));

					// (2) BoxCollision-Box - dieselbe Quelle wie BoxExtent oben.
					if (TargetedBox)
					{
						const FVector BoxCenterLocal = ActorFrame.InverseTransformPosition(TargetedBox->GetComponentLocation());
						const FQuat BoxRotationLocal = UnitOwner->GetActorQuat().Inverse() * TargetedBox->GetComponentQuat();
						const FVector BoxExtentReal = TargetedBox->GetScaledBoxExtent();
						if (BoxExtentReal.X > KINDA_SMALL_NUMBER && BoxExtentReal.Y > KINDA_SMALL_NUMBER && BoxExtentReal.Z > KINDA_SMALL_NUMBER)
						{
							CharFrag->bHoverHasBox = true;
							CharFrag->HoverBoxCenter = FVector3f(BoxCenterLocal);
							CharFrag->HoverBoxRotation = FQuat4f(BoxRotationLocal);
							CharFrag->HoverBoxExtent = FVector3f(BoxExtentReal);
							AddBroadBox(BoxCenterLocal, BoxRotationLocal, BoxExtentReal);
						}
					}

					// (3) Mesh-Box - dieselbe Messung wie VisualTopOffset, nur im Aktorrahmen.
					const FBox MeshBoxLocal = AConstructionUnit::ComputeVisualBounds(UnitOwner, &ActorFrame);
					if (MeshBoxLocal.IsValid)
					{
						const FVector MeshExtent = MeshBoxLocal.GetExtent();
						if (MeshExtent.X > KINDA_SMALL_NUMBER && MeshExtent.Y > KINDA_SMALL_NUMBER && MeshExtent.Z > KINDA_SMALL_NUMBER)
						{
							CharFrag->bHoverHasMesh = true;
							CharFrag->HoverMeshCenter = FVector3f(MeshBoxLocal.GetCenter());
							CharFrag->HoverMeshExtent = FVector3f(MeshExtent);
							AddBroadBox(MeshBoxLocal.GetCenter(), FQuat::Identity, MeshExtent);
						}
					}

					CharFrag->HoverBroadRadius = BroadRadius;
					CharFrag->HoverBroadBottom = BroadBottom;
					CharFrag->HoverBroadTop = BroadTop;
					CharFrag->HoverCaptureScale = FVector3f(UnitOwner->GetActorScale3D());
					CharFrag->bHoverGroundAnchored = !UnitOwner->CanMove;
					CharFrag->bHoverShapesCaptured = true;
				}
			}

			// Construction sites: seed the HUD-ONLY indicator footprint from the replicated
			// values set before FinishSpawning, so the selection indicator matches the building
			// this site will become — identical on server and client, because both run this
			// capture against the same replicated actor properties. Deliberately does NOT touch
			// bUseBoxComponent/BoxExtent/CapsuleRadius: those also drive attack/repair reach
			// (GetCombinedRadii) and hover picking, which must keep the site's own collision.
			if (const AConstructionUnit* ConstructionSite = Cast<AConstructionUnit>(UnitOwner))
			{
				if (ConstructionSite->bIndicatorFootprintUseBox && !ConstructionSite->IndicatorFootprintBoxExtent.IsNearlyZero())
				{
					CharFrag->IndicatorFootprintOverride = FVector2D(
						ConstructionSite->IndicatorFootprintBoxExtent.X,
						ConstructionSite->IndicatorFootprintBoxExtent.Y);
				}
				else if (ConstructionSite->IndicatorFootprintCapsuleRadius > KINDA_SMALL_NUMBER)
				{
					CharFrag->IndicatorFootprintOverride = FVector2D(
						ConstructionSite->IndicatorFootprintCapsuleRadius,
						ConstructionSite->IndicatorFootprintCapsuleRadius);
				}
			}

            // Only for buildings! (units handle this in the movement processor)
            if (!UnitOwner->CanMove)
            {
                // Perform LineTrace to find the ground height at startup
                FHitResult Hit;
                FCollisionQueryParams Params;
                Params.AddIgnoredActor(UnitOwner);
                FCollisionObjectQueryParams ObjectParams(ECC_WorldStatic);

                FVector ActorLoc = UnitOwner->GetActorLocation();
                FVector TraceStart = ActorLoc + FVector(0.f, 0.f, 500.f);
                FVector TraceEnd = ActorLoc - FVector(0.f, 0.f, 2500.f);

                if (CharFrag->bKeepSpawnHeight)
                {
                    // Sits on another building: the spawn height is the ground.
                    CharFrag->LastGroundLocation = ActorLoc.Z - (CharFrag->bIsFlying ? CharFrag->FlyHeight : CharFrag->CapsuleHeight);
                }
                else if (UnitOwner->GetWorld()->LineTraceSingleByObjectType(Hit, TraceStart, TraceEnd, ObjectParams, Params))
                {
                    CharFrag->LastGroundLocation = Hit.ImpactPoint.Z;
                }
                else
                {
                    // Der Boden wird aus der EIGENEN Pose zurueckgerechnet, nicht auf die
                    // Aktormitte gesetzt.
                    //
                    // Vorher stand hier ActorLoc.Z. Direkt darunter wird aber
                    // FinalLoc.Z = LastGroundLocation + CapsuleHeight (bzw. + FlyHeight)
                    // gerechnet - das Gebaeude sprang beim Fehlschlag also um eine volle
                    // Kapselhoehe nach oben, und UMassUnitHoverProcessor baut sein
                    // Trefferkapsel-Segment aus demselben Wert. Genau das ist der gemeldete
                    // Hover-Aussetzer. So gerechnet ist der Rueckfall ein Nichtstun: die
                    // Einheit bleibt, wo sie steht.
                    const float HeightOffset = CharFrag->bIsFlying ? CharFrag->FlyHeight
                                                                   : CharFrag->CapsuleHeight;
                    CharFrag->LastGroundLocation = ActorLoc.Z - HeightOffset;

                    // DIAGNOSE (20.09.2026): offen ist, WANN der Trace fehlschlaegt.
                    // PCG-Volumen und Boeden auf WorldDynamic sind die Verdaechtigen.
                    UE_LOG(LogTemp, Warning,
                        TEXT("[Bodentrace] '%s' findet keinen Boden bei (%.0f, %.0f, %.0f) - Rueckfall auf die eigene Pose."),
                        *UnitOwner->GetName(), ActorLoc.X, ActorLoc.Y, ActorLoc.Z);
                }

                // FIX: Set visual position for buildings (static)
                FVector FinalLoc = UnitOwner->GetActorLocation();
                if (CharFrag->bIsFlying)
                {
                    FinalLoc.Z = CharFrag->LastGroundLocation + CharFrag->FlyHeight;
                }
                else
                {
                    FinalLoc.Z = CharFrag->LastGroundLocation + CharFrag->CapsuleHeight;
                }

                CharFrag->PositionedTransform.SetLocation(FinalLoc);
                CharFrag->bTransformDirty = true;

                // IMPORTANT: Update TransformFragment so the value replicates to the client
                if (FTransformFragment* TFrag = EntityManager.GetFragmentDataPtr<FTransformFragment>(EntityHandle))
                {
                    TFrag->GetMutableTransform().SetLocation(FinalLoc);
                }
            }
        }
    	else if (AEffectArea* EffectArea = Cast<AEffectArea>(OwnerActor))
    	{
    		CharFrag->PositionedTransform = EffectArea->GetActorTransform();
    		CharFrag->CapsuleHeight = EffectArea->CapsuleHeight;
    		CharFrag->LastGroundLocation = EffectArea->GetActorLocation().Z;
    		CharFrag->CapsuleRadius = 0.f;
    		CharFrag->bUseBoxComponent = false;
    		CharFrag->bIsInvisible = EffectArea->bIsInvisible;
    		CharFrag->bCanBeInvisible = EffectArea->bCanBeInvisible;
    	}
        else // Use default values
        {
             *CharFrag = FMassAgentCharacteristicsFragment(); // Initialize with struct defaults
        }
    }
	if (FMassAIStateFragment* StateFragment = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(EntityHandle))
	{
		if (UnitOwner) // Use data from Actor if available
		{
			StateFragment->CanMove = UnitOwner->CanMove;
			StateFragment->StateTimer = UnitOwner->UnitControlTimer;

			if (!UnitOwner->CanMove)
			{
				EntityManager.Defer().AddTag<FMassStateStopMovementTag>(EntityHandle);
			}
			
			TEnumAsByte<UnitData::EState> State = UnitOwner->GetUnitState();
			
			 // map every state to its FName signal
        switch (State)
        {
        case UnitData::Idle:
        	{
        		StateFragment->PlaceholderSignal = UnitSignals::Idle;
        		UnitOwner->UnitStatePlaceholder = UnitData::Idle;
        	}
        	break;
        case UnitData::Run:
        	{
        		StateFragment->PlaceholderSignal = UnitSignals::Run;
        		UnitOwner->UnitStatePlaceholder = UnitData::Run;
        	}
        	break;
        case UnitData::PatrolRandom:
        	{
        		StateFragment->PlaceholderSignal = UnitSignals::PatrolRandom;
        		UnitOwner->UnitStatePlaceholder = UnitData::PatrolRandom;
        	}
        	break;
        case UnitData::PatrolIdle:
        	{
        		StateFragment->PlaceholderSignal = UnitSignals::PatrolIdle;
        		UnitOwner->UnitStatePlaceholder = UnitData::PatrolIdle;
        	}
        	break;
        case UnitData::GoToBase:
        	{
        		StateFragment->PlaceholderSignal = UnitSignals::GoToBase;
        		UnitOwner->UnitStatePlaceholder = UnitData::GoToBase;
        	}
        	break;
        default:
        	{
        		StateFragment->PlaceholderSignal = UnitSignals::Idle;
        		UnitOwner->UnitStatePlaceholder = UnitData::Idle;
			}
            break;
        }
		}
		else
		{
			StateFragment->StateTimer = 0.f;
			StateFragment->PlaceholderSignal = UnitSignals::Idle;
		}
	}
	
    // 3. Patrol Fragment
    if (FMassPatrolFragment* PatrolFrag = EntityManager.GetFragmentDataPtr<FMassPatrolFragment>(EntityHandle))
    {
        if (UnitOwner && UnitOwner->NextWaypoint) // Use config from Actor if available
        {
            // <<< REPLACE Properties with your actual variable names >>>
            PatrolFrag->bLoopPatrol = UnitOwner->NextWaypoint->PatrolCloseToWaypoint; // Assuming direct property access
            PatrolFrag->RandomPatrolMinIdleTime = UnitOwner->NextWaypoint->PatrolCloseMinInterval;
            PatrolFrag->RandomPatrolMaxIdleTime = UnitOwner->NextWaypoint->PatrolCloseMaxInterval;
        	PatrolFrag->TargetWaypointLocation = UnitOwner->NextWaypoint->GetActorLocation();
        	PatrolFrag->RandomPatrolRadius = (UnitOwner->NextWaypoint->PatrolCloseOffset.X+UnitOwner->NextWaypoint->PatrolCloseOffset.Y)/2.f;
        	PatrolFrag->IdleChance = UnitOwner->NextWaypoint->PatrolCloseIdlePercentage;
        	PatrolFrag->bSetUnitsBackToPatrol = false;
        	PatrolFrag->SetUnitsBackToPatrolTime = 3.f;

        	// Adopt the anchor the GameMode picked near this waypoint. StoredLocation is what every
        	// return-to-post path targets, so seeding it here - rather than leaving it on the spawn
        	// position - is what stops units walking back to spawn after a fight.
        	if (!UnitOwner->SpawnStoredLocation.IsNearlyZero())
        	{
        		if (FMassAIStateFragment* AIStateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(EntityHandle))
        		{
        			AIStateFrag->StoredLocation = UnitOwner->SpawnStoredLocation;
        		}
        	}
        }
         else // Use default values
         {
             *PatrolFrag = FMassPatrolFragment(); // Initialize with struct defaults
         	PatrolFrag->CurrentWaypointIndex = INDEX_NONE;
         	PatrolFrag->TargetWaypointLocation = FVector::ZeroVector;
         }
    }

    // --- Initialize Radius/Avoidance Fragments USING the calculated AgentRadius ---
    // (Moved here as it depends on CombatStats)
    if(FAgentRadiusFragment* RadiusFrag = EntityManager.GetFragmentDataPtr<FAgentRadiusFragment>(EntityHandle))
    {
		if (UnitOwner)
		{
			RadiusFrag->Radius = UnitOwner->GetCapsuleComponent()->GetUnscaledCapsuleRadius() + AdditionalCapsuleRadius;
		}
		else
		{
			RadiusFrag->Radius = AdditionalCapsuleRadius;
		}
    }

    if(FMassAvoidanceColliderFragment* AvoidanceFrag = EntityManager.GetFragmentDataPtr<FMassAvoidanceColliderFragment>(EntityHandle))
    {
		if (UnitOwner)
		{
			float KolliderRadius = UnitOwner->GetCapsuleComponent()->GetScaledCapsuleRadius();

			// Bei GEBAEUDEN ist der Kapselradius das falsche Mass.
			//
			// Gebaeude erben von AUnitBase und bekommen ihren Ausweich-Kollider bisher aus der Kapsel -
			// die ist aber deutlich kleiner als das Gebaeude selbst (gemessen beim BioIntegrator: Kapsel
			// 102 gegen 248 tatsaechliche Halbbreite). Andere Einheiten weichen dann einem Kreis aus, der
			// halb im Gebaeude steckt, laufen bis an die echte Wand und bleiben dort haengen - besonders
			// Arbeiter, die zwischen Gebaeude und anderen Einheiten durch muessen.
			//
			// Das sichtbare Mesh sitzt in der ISM-Komponente; deren Ausdehnung mal Skalierung ist das
			// Mass, das auch die Extension-Platzierung verwendet. Groesserer der beiden Werte gewinnt,
			// damit ein Gebaeude ohne ISM nichts verliert.
			if (UnitOwner->IsA(ABuildingBase::StaticClass()))
			{
				if (const AMassUnitBase* MassUnit = Cast<AMassUnitBase>(UnitOwner))
				{
					if (MassUnit->ISMComponent && MassUnit->ISMComponent->GetStaticMesh())
					{
						const FBoxSphereBounds MeshBounds = MassUnit->ISMComponent->GetStaticMesh()->GetBounds();
						const FVector Skalierung = MassUnit->ISMComponent->GetComponentScale();
						const float HalbX = MeshBounds.BoxExtent.X * FMath::Abs(Skalierung.X);
						const float HalbY = MeshBounds.BoxExtent.Y * FMath::Abs(Skalierung.Y);
						KolliderRadius = FMath::Max(KolliderRadius, FMath::Max(HalbX, HalbY));
					}
				}
			}

			// Make sure collider type matches expectations (Circle assumed here)
			*AvoidanceFrag = FMassAvoidanceColliderFragment(FMassCircleCollider(KolliderRadius + AdditionalCapsuleRadius));
		}
    }

		if (FMassVisibilityFragment* VisibilityFrag = EntityManager.GetFragmentDataPtr<FMassVisibilityFragment>(EntityHandle))
		{
			int32 LocalTeamId = 0;
			int64 LocalAllianceMask = 0;
			if (UWorld* World = OwnerActor->GetWorld())
			{
				if (APlayerController* PC = World->GetFirstPlayerController())
				{
					if (ACustomControllerBase* CustomPC = Cast<ACustomControllerBase>(PC))
					{
						LocalTeamId = CustomPC->SelectableTeamId;
						LocalAllianceMask = CustomPC->AlliedTeamsMask;

						// Ensure local team is in mask
						if (LocalTeamId != 0 && (LocalAllianceMask & (1LL << LocalTeamId)) == 0)
						{
							if (UGameInstance* GI = World->GetGameInstance())
							{
								if (UPlayerTeamSubsystem* TeamSubsystem = GI->GetSubsystem<UPlayerTeamSubsystem>())
								{
									LocalAllianceMask = TeamSubsystem->GetAlliedTeamsMask(LocalTeamId);
								}
							}
							LocalAllianceMask |= (1LL << LocalTeamId);
						}
					}
				}
			}

			int32 OwnerTeamId = 0;
			if (UnitOwner)
			{
				OwnerTeamId = UnitOwner->TeamId;
			}
			else if (AEffectArea* EffectArea = Cast<AEffectArea>(OwnerActor))
			{
				OwnerTeamId = EffectArea->TeamId;
			}

			const bool bHasAlliance = (LocalAllianceMask & (1LL << OwnerTeamId)) != 0;
			VisibilityFrag->bIsMyTeam = bHasAlliance || LocalTeamId == 0;
			VisibilityFrag->bIsOnViewport = true;
			VisibilityFrag->bIsVisibleEnemy = false;

			if (APerformanceUnit* PerfUnit = Cast<APerformanceUnit>(UnitOwner))
			{
				VisibilityFrag->VisibilityOffset = PerfUnit->VisibilityOffset;
				VisibilityFrag->bAffectedByFogOfWar = true;
			}
			else
			{
				// Buildings, EffectAreas and other units
				VisibilityFrag->VisibilityOffset = 150.f; // Default for non-performance units
				VisibilityFrag->bAffectedByFogOfWar = true;
			}

			// Initialize cached flags
			VisibilityFrag->bLastIsMyTeam = VisibilityFrag->bIsMyTeam;
			VisibilityFrag->bLastIsOnViewport = VisibilityFrag->bIsOnViewport;
			VisibilityFrag->bLastIsVisibleEnemy = VisibilityFrag->bIsVisibleEnemy;
		}

	if(FMassAITargetFragment* TargetFrag = EntityManager.GetFragmentDataPtr<FMassAITargetFragment>(EntityHandle))
	{
		TargetFrag->FollowRadius = FollowRadius;
		TargetFrag->FollowOffset = FollowOffset;
	}

	if (FMassTransportFragment* TransportFrag = EntityManager.GetFragmentDataPtr<FMassTransportFragment>(EntityHandle))
	{
		if (ATransportUnit* TransportUnit = Cast<ATransportUnit>(OwnerActor))
		{
			TransportFrag->InstantLoadRange = TransportUnit->InstantLoadRange;
			TransportFrag->TransportId = TransportUnit->TransportId;
		}
	}

	if (FMassUnitYawFollowFragment* FollowFrag = EntityManager.GetFragmentDataPtr<FMassUnitYawFollowFragment>(EntityHandle))
	{
		FollowFrag->Duration = FMath::Max(RotateToTargetDuration, 0.001f);
		FollowFrag->EaseExp = FMath::Max(RotateToTargetExp, 0.001f);
		FollowFrag->OffsetDegrees = RotateToTargetYawOffset;
		
		if (UseRotateToTargetProcessor)
		{
			EntityManager.Defer().AddTag<FMassUnitYawFollowTag>(EntityHandle);
		}
	}

	if (UnitOwner && (UnitOwner->IsWorker || UnitOwner->IsLogisticsUnit()))
	{
		if (FMassCarriedResourceFragment* CarriedFrag = EntityManager.GetFragmentDataPtr<FMassCarriedResourceFragment>(EntityHandle))
		{
			CarriedFrag->bIsCarrying = false;
			CarriedFrag->InstanceIndex = INDEX_NONE;
		}
	}

	if (FMassUnitVisualFragment* VisualFrag = EntityManager.GetFragmentDataPtr<FMassUnitVisualFragment>(EntityHandle))
	{
		if (UnitOwner)
		{
			VisualFrag->bUseSkeletalMovement = UnitOwner->bUseSkeletalMovement;
			if (UnitOwner->bUseSkeletalMovement)
			{
				EntityManager.Defer().AddTag<FMassUseSkeletalMovementTag>(EntityHandle);
			}
		}
	}

	if (FUnitAnimationFragment* AnimFrag = EntityManager.GetFragmentDataPtr<FUnitAnimationFragment>(EntityHandle))
	{
		if (AMassUnitBase* MassUnit = Cast<AMassUnitBase>(OwnerActor))
		{
			AnimFrag->ISMAnimationDataTable = MassUnit->ISMAnimationDataTable;
		}
	}

	if (FMassBeaconFragment* BeaconFrag = EntityManager.GetFragmentDataPtr<FMassBeaconFragment>(EntityHandle))
	{
		if (ABuildingBase* Building = Cast<ABuildingBase>(OwnerActor))
		{
			BeaconFrag->BeaconRange = Building->BeaconRange;
		}
	}

	if (FMassAllianceFragment* AllianceFrag = EntityManager.GetFragmentDataPtr<FMassAllianceFragment>(EntityHandle))
	{
		if (AUnitBase* Unit = Cast<AUnitBase>(OwnerActor))
		{
			AllianceFrag->AlliedTeamsMask = Unit->AlliedTeamsMask;
		}
		else if (AEffectArea* EffectArea = Cast<AEffectArea>(OwnerActor))
		{
			AllianceFrag->AlliedTeamsMask = EffectArea->AlliedTeamsMask;
		}
	}
}

FMassEntityHandle UMassActorBindingComponent::CreateAndLinkEffectAreaToMassEntity()
{
	UWorld* World = GetWorld();
	if (!World) return {};
	
	if (MassEntityHandle.IsValid()) return MassEntityHandle;

	if (!MassEntitySubsystemCache) MassEntitySubsystemCache = World->GetSubsystem<UMassEntitySubsystem>();
	if (!MassEntitySubsystemCache) return {};

	FMassEntityManager& EM = MassEntitySubsystemCache->GetMutableEntityManager();
	
	FMassArchetypeHandle Archetype;
	FMassArchetypeSharedFragmentValues SharedValues;
	if (!BuildArchetypeAndSharedValues(Archetype, SharedValues)) return {};

	MassEntityHandle = EM.CreateEntity(Archetype, SharedValues);
	if (MassEntityHandle.IsValid())
	{
		InitTransform(EM, MassEntityHandle);
		InitStats(EM, MassEntityHandle, GetOwner());

		if (World->GetNetMode() == NM_Client)
		{
			if (FMassVisibilityFragment* VisFrag = EM.GetFragmentDataPtr<FMassVisibilityFragment>(MassEntityHandle))
			{
				VisFrag->bIsOnViewport = true;
				
				int32 LocalTeamId = 0;
				int64 LocalAllianceMask = 0;
				if (APlayerController* PC = World->GetFirstPlayerController())
				{
					if (ACustomControllerBase* CustomPC = Cast<ACustomControllerBase>(PC))
					{
						LocalTeamId = CustomPC->SelectableTeamId;
						LocalAllianceMask = CustomPC->AlliedTeamsMask;

						if (LocalTeamId != 0 && (LocalAllianceMask & (1LL << LocalTeamId)) == 0)
						{
							if (UGameInstance* GI = World->GetGameInstance())
							{
								if (UPlayerTeamSubsystem* TeamSubsystem = GI->GetSubsystem<UPlayerTeamSubsystem>())
								{
									LocalAllianceMask = TeamSubsystem->GetAlliedTeamsMask(LocalTeamId);
								}
							}
							LocalAllianceMask |= (1LL << LocalTeamId);
						}
					}
				}

				AEffectArea* EffectAreaActor = Cast<AEffectArea>(GetOwner());
				int32 OwnerTeamId = EffectAreaActor ? EffectAreaActor->TeamId : 0;
				const bool bHasAlliance = (LocalAllianceMask & (1LL << OwnerTeamId)) != 0;
				
				VisFrag->bIsMyTeam = bHasAlliance || LocalTeamId == 0; 
				VisFrag->bIsVisibleEnemy = false;
				VisFrag->LastVisibleTime = World->GetTimeSeconds();

				// Initialize cached flags
				VisFrag->bLastIsMyTeam = VisFrag->bIsMyTeam;
				VisFrag->bLastIsOnViewport = VisFrag->bIsOnViewport;
				VisFrag->bLastIsVisibleEnemy = VisFrag->bIsVisibleEnemy;
			}
		}
		
		FMassActorFragment& ActorFrag = EM.GetFragmentDataChecked<FMassActorFragment>(MassEntityHandle);
		ActorFrag.SetAndUpdateHandleMap(MassEntityHandle, GetOwner(), false);

		if (World->GetNetMode() != NM_Client)
		{
			if (FMassNetworkIDFragment* NetFrag = EM.GetFragmentDataPtr<FMassNetworkIDFragment>(MassEntityHandle))
			{
				if (AUnitRegistryReplicator* Reg = AUnitRegistryReplicator::GetOrSpawn(*World))
				{
					const uint32 NewID = Reg->GetNextNetID();
					NetFrag->NetID = FMassNetworkID(NewID);

					// Use OwnerName (stable) to register
					const FName OwnerName = GetOwner() ? GetOwner()->GetFName() : NAME_None;
					AEffectArea* EffectAreaActor = Cast<AEffectArea>(GetOwner());
					FUnitRegistryItem* Existing = nullptr;

					if (EffectAreaActor && EffectAreaActor->AreaIndex != INDEX_NONE)
					{
						Existing = Reg->Registry.FindByUnitIndex(EffectAreaActor->AreaIndex);
					}

					if (!Existing)
					{
						Existing = Reg->Registry.FindByOwner(OwnerName);
					}

					if (!Existing) {
						int32 NewIdx = Reg->Registry.Items.AddDefaulted();
						Existing = &Reg->Registry.Items[NewIdx];
					}
					Existing->OwnerName = OwnerName;
					Existing->NetID = NetFrag->NetID;

					if (EffectAreaActor)
					{
						Existing->UnitIndex = EffectAreaActor->AreaIndex;
					}

					Reg->Registry.MarkItemDirty(*Existing);
					Reg->Registry.MarkArrayDirty();
					Reg->ForceNetUpdate();
				}
			}
		}
		else
		{
			if (FMassNetworkIDFragment* NetFrag = EM.GetFragmentDataPtr<FMassNetworkIDFragment>(MassEntityHandle))
			{
				if (URTSWorldCacheSubsystem* CacheSub = World->GetSubsystem<URTSWorldCacheSubsystem>())
				{
					if (AUnitRegistryReplicator* Reg = CacheSub->GetRegistry(false))
					{
						if (AEffectArea* EffectAreaActor = Cast<AEffectArea>(GetOwner()))
						{
							if (EffectAreaActor->AreaIndex != INDEX_NONE)
							{
								if (const FUnitRegistryItem* Item = Reg->Registry.FindByUnitIndex(EffectAreaActor->AreaIndex))
								{
									NetFrag->NetID = Item->NetID;
								}
							}
						}
					}
				}
			}
		}

		if (AEffectArea* EffectAreaActor = Cast<AEffectArea>(GetOwner()))
		{
			if (UEffectAreaVisualManager* VisualManager = World->GetSubsystem<UEffectAreaVisualManager>())
			{
				VisualManager->AddVisualInstance(MassEntityHandle, EffectAreaActor);
			}
			EffectAreaActor->OnMassRegistrationFinished();
		}
	}
	return MassEntityHandle;
}

struct FMassSetupEffectAreaCommand : public FMassBatchedCommand
{
	FMassSetupEffectAreaCommand()
		: FMassBatchedCommand(EMassCommandOperationType::Create)
	{
	}

	void Add(UMassActorBindingComponent& InComponent)
	{
		Components.Add(&InComponent);
		bHasWork = true;
	}

	virtual void Run(FMassEntityManager& EntityManager) override
	{
		for (auto& ComponentPtr : Components)
		{
			if (ComponentPtr.IsValid())
			{
				ComponentPtr->CreateAndLinkEffectAreaToMassEntity();
			}
		}
	}

	virtual SIZE_T GetAllocatedSize() const override
	{
		return sizeof(*this) + Components.GetAllocatedSize();
	}

#if CSV_PROFILER_STATS || WITH_MASSENTITY_DEBUG
	virtual int32 GetNumOperationsStat() const override
	{
		return Components.Num();
	}
#endif

private:
	TArray<TWeakObjectPtr<UMassActorBindingComponent>> Components;
};

void UMassActorBindingComponent::SetupMassOnEffectArea()
{
	BindingType = EMassBindingType::EffectArea;
	UWorld* World = GetWorld();
	MyOwner = GetOwner();
	if (!World) return;

	if (World->GetNetMode() == NM_Client)
	{
		if (!IsReadyForClientMassLink())
		{
			FTimerHandle RetryTimer;
			World->GetTimerManager().SetTimer(RetryTimer, this, &UMassActorBindingComponent::SetupMassOnEffectArea, 0.2f, false);
			return;
		}
		RequestClientMassLink();
		return;
	}

	if (!MassEntitySubsystemCache) MassEntitySubsystemCache = World->GetSubsystem<UMassEntitySubsystem>();
	if (!MassEntityHandle.IsValid() && MassEntitySubsystemCache)
	{
		FMassEntityManager& EM = MassEntitySubsystemCache->GetMutableEntityManager();
		if (!EM.IsProcessing())
		{
			CreateAndLinkEffectAreaToMassEntity();
		}
		else
		{
			EM.Defer().PushCommand<FMassSetupEffectAreaCommand>(*this);
		}
	}
}

void UMassActorBindingComponent::RequestClientMassLink()
{
	UWorld* World = GetWorld();
	if (!World || MassEntityHandle.IsValid())
	{
		return;
	}

	AActor* OwnerActor = GetOwner();
	const FString OwnerName = OwnerActor ? OwnerActor->GetName() : TEXT("None");

	if (AUnitBase* UnitBase = Cast<AUnitBase>(OwnerActor))
	{
		// Do not (re)create or register Mass for dead units
		if (UnitBase->UnitState == UnitData::Dead)
		{
			return;
		}

		const bool bCanMove = UnitBase->CanMove;
		bNeedsMassUnitSetup = bCanMove;
		bNeedsMassBuildingSetup = !bCanMove;

		if (UMassUnitSpawnerSubsystem* SpawnerSubsystem = World->GetSubsystem<UMassUnitSpawnerSubsystem>())
		{
			SpawnerSubsystem->RegisterUnitForMassCreation(UnitBase);
		}

		// Initialer Freeze für den Client (Optional, wird im Processor gesteuert)
		if (World->GetNetMode() == NM_Client)
		{
			// SetVisualFreeze(true); // Deaktiviert auf Wunsch des Nutzers
		}
	}
	else if (AEffectArea* Area = Cast<AEffectArea>(OwnerActor))
	{
		BindingType = EMassBindingType::EffectArea;

		if (UMassUnitSpawnerSubsystem* SpawnerSubsystem = World->GetSubsystem<UMassUnitSpawnerSubsystem>())
		{
			SpawnerSubsystem->RegisterEffectAreaForMassCreation(Area);
		}
	}
	else
	{
	}
}

bool UMassActorBindingComponent::IsReadyForClientMassLink() const
{
	UWorld* MyWorld = GetWorld();
	if (!MyWorld || MyWorld->GetNetMode() != NM_Client)
	{
		return true;
	}

	AActor* OwnerActor = GetOwner();
	const FString OwnerName = OwnerActor ? OwnerActor->GetName() : TEXT("None");

	URTSWorldCacheSubsystem* CacheSub = MyWorld->GetSubsystem<URTSWorldCacheSubsystem>();
	if (!CacheSub)
	{
		return false;
	}

	// 1. Registry Check: Hat der Server uns bereits eine NetID zugewiesen?
	AUnitRegistryReplicator* Registry = CacheSub->GetRegistry(false);
	if (!Registry)
	{
		return false;
	}

	AUnitBase* Unit = Cast<AUnitBase>(OwnerActor);
	AEffectArea* Area = Cast<AEffectArea>(OwnerActor);

	if (Unit && Unit->UnitIndex == INDEX_NONE)
	{
		return false;
	}

	if (Area)
	{
		if (Area->AreaIndex == INDEX_NONE)
		{
			return false;
		}

		if (Area->BaseRadius <= 0.1f)
		{
			return false;
		}

		// Wenn es eine duplizierte Area ist, auf die ID warten (Falls im BP MaxDuplicationCount > 0 eingestellt ist)
		if (Area->MaxDuplicationCount > 0 && Area->DuplicationId == 0)
		{
			return false;
		}

		if (Area->GetActorLocation().IsNearlyZero())
		{
			return false;
		}
	}

	const FUnitRegistryItem* RegItem = nullptr;

	if (Unit && Unit->UnitIndex != INDEX_NONE)
	{
		RegItem = Registry->Registry.FindByUnitIndex(Unit->UnitIndex);
	}
	else if (Area && Area->AreaIndex != INDEX_NONE)
	{
		RegItem = Registry->Registry.FindByUnitIndex(Area->AreaIndex);
	}
	
	if (!RegItem && OwnerActor)
	{
		RegItem = Registry->Registry.FindByOwner(OwnerActor->GetFName());
	}

	if (!RegItem)
	{
		// NEU: Für EffectAreas erlauben wir das Fortfahren ohne Registry-Eintrag,
		// da sie ihre Daten vom Actor beziehen und keine Mass-Replikation benötigen.
		if (Area && Area->AreaIndex != INDEX_NONE)
		{
			return true; 
		}

		return false;
	}

	if (RegItem && !RegItem->NetID.IsValid())
	{
		return false;
	}

	// 2. Bubble Check: Sind die eigentlichen Replikationsdaten (Transform, Tags) da?
	AUnitClientBubbleInfo* Bubble = CacheSub->GetBubble(false);
	if (!Bubble)
	{
		return false;
	}

	// Wenn das Item in der Bubble-Liste ist, sind initiale Daten vorhanden
	bool bInBubble = RegItem && Bubble->Agents.FindItemByNetID(RegItem->NetID) != nullptr;
	if (!bInBubble)
	{
		// NEU: Für EffectAreas ignorieren wir den Bubble-Check, 
		// da sie über den Actor-Kanal bereits alles Wichtige haben.
		if (Area == nullptr) 
		{
			return false;
		}
	}

	return true;
}

void UMassActorBindingComponent::SetVisualFreeze(bool bFrozen)
{
	AActor* Owner = GetOwner();
	if (!Owner)
	{
		return;
	}

	// Nur wenn vom Nutzer explizit gewollt. Aktuell deaktiviert.
	// Owner->SetActorHiddenInGame(bFrozen);
	// Owner->SetActorTickEnabled(!bFrozen);
	// Owner->SetActorEnableCollision(!bFrozen);
}

void UMassActorBindingComponent::RequestClientMassUnlink()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	
	// Server-authoritative: server drives destruction via CleanupMassEntity
	if (World->GetNetMode() != NM_Client)
	{
		CleanupMassEntity();
		return;
	}

	// On clients, we allow forced unlinking (and entity destruction) if requested by reconciliation.
	// This ensures that 'ghost' entities are cleaned up even if the actor persists.
	if (MassEntityHandle.IsValid())
	{
		if (!MassEntitySubsystemCache)
		{
			MassEntitySubsystemCache = World->GetSubsystem<UMassEntitySubsystem>();
		}
		if (MassEntitySubsystemCache)
		{
			FMassEntityManager& EM = MassEntitySubsystemCache->GetMutableEntityManager();
			// Release the pooled visual BEFORE destroying the entity (mirror CleanupMassEntity): the
			// entity-gated RemoveUnitVisual can only run while the entity is still valid, and the Reset()
			// below would otherwise strand the pooled ISM instance as a visible orphan.
			if (EM.IsEntityValid(MassEntityHandle))
			{
				if (UUnitVisualManager* UV = World->GetSubsystem<UUnitVisualManager>())
				{
					UV->RemoveUnitVisual(MassEntityHandle);
				}
			}
			EM.Defer().DestroyEntity(MassEntityHandle);
		}
		MassEntityHandle.Reset();
	}
}

void UMassActorBindingComponent::CleanupMassEntity()
{
	AActor* Owner = GetOwner();
	UWorld* World = GetWorld();

	if (!World || World->bIsTearingDown)
	{
		MassEntityHandle.Reset();
		return;
	}

	// Server-authoritative: ensure this unit is removed from replication registry before entity/actor destruction
	if (World && World->GetNetMode() != NM_Client)
	{
		// 1. Remove from all client replication bubbles
		if (MassEntityHandle.IsValid() && MassEntitySubsystemCache)
		{
			const FMassEntityManager& EntityManager = MassEntitySubsystemCache->GetEntityManager();
			if (const FMassNetworkIDFragment* NetIDFrag = EntityManager.GetFragmentDataPtr<FMassNetworkIDFragment>(MassEntityHandle))
			{
				const FMassNetworkID NetID = NetIDFrag->NetID;
				for (TActorIterator<AUnitClientBubbleInfo> It(World); It; ++It)
				{
					if (AUnitClientBubbleInfo* Bubble = *It)
					{
						if (Bubble->Agents.RemoveItemByNetID(NetID))
						{
							Bubble->Agents.MarkArrayDirty();
							Bubble->ForceNetUpdate();
						}
					}
				}
			}
		}

		// 2. Remove from authoritative UnitRegistry
		if (AUnitRegistryReplicator* Reg = AUnitRegistryReplicator::GetOrSpawn(*World))
		{
			bool bRemoved = false;
			if (AUnitBase* UnitBase = Cast<AUnitBase>(Owner))
			{
				if (UnitBase->UnitIndex != INDEX_NONE)
				{
					// Resolve NetID if possible to quarantine it
					if (MassEntityHandle.IsValid())
					{
						if (const FMassNetworkIDFragment* NetIDFrag = MassEntitySubsystemCache->GetEntityManager().GetFragmentDataPtr<FMassNetworkIDFragment>(MassEntityHandle))
						{
							Reg->QuarantineNetID(NetIDFrag->NetID.GetValue());
						}
					}
					
					bRemoved |= Reg->Registry.RemoveByUnitIndex(UnitBase->UnitIndex);
				}
				bRemoved |= Reg->Registry.RemoveByOwner(Owner ? Owner->GetFName() : NAME_None);
			}
			else
			{
				bRemoved |= Reg->Registry.RemoveByOwner(Owner ? Owner->GetFName() : NAME_None);
			}
			if (bRemoved)
			{
				Reg->Registry.MarkArrayDirty();
				Reg->ForceNetUpdate();
			}
		}
	}

	if (MassEntityHandle.IsValid())
	{
		// Ensure our cached subsystem pointer is still valid
		if (!MassEntitySubsystemCache && World)
		{
			MassEntitySubsystemCache = World->GetSubsystem<UMassEntitySubsystem>();
		}
		if (MassEntitySubsystemCache)
		{
			FMassEntityManager& EntityManager = MassEntitySubsystemCache->GetMutableEntityManager();
			if (EntityManager.IsEntityValid(MassEntityHandle))
			{
				if (World) {
					if (UUnitVisualManager* UV = World->GetSubsystem<UUnitVisualManager>()) {
						UV->RemoveUnitVisual(MassEntityHandle);
					}
					if (UResourceVisualManager* RV = World->GetSubsystem<UResourceVisualManager>()) {
						RV->RemoveResource(MassEntityHandle);
					}
					if (UEffectAreaVisualManager* EV = World->GetSubsystem<UEffectAreaVisualManager>()) {
						EV->RemoveVisualInstance(MassEntityHandle);
					}
				}

				// Before destroying, clear any client-side cached replication data for this entity's NetID
				if (const FMassNetworkIDFragment* NetIDFrag = EntityManager.GetFragmentDataPtr<FMassNetworkIDFragment>(MassEntityHandle))
				{
					UnitReplicationCache::Remove(NetIDFrag->NetID);
				}
				// Queue the destruction command as normal.
				EntityManager.Defer().DestroyEntity(MassEntityHandle);
			}
		}
		MassEntityHandle.Reset();
	}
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