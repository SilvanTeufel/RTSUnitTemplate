// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// UMassActorBindingComponent: unit entity creation and archetype (split from MassActorBindingComponent.cpp, 22.12.2026 - no logic change).

#include "Mass/MassActorBindingComponent.h"
#include "Core/RTSLog.h"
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


FOnMassArchetypeBuilding UMassActorBindingComponent::OnMassArchetypeBuilding;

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
				UE_LOG(LogRTSMass, Error, TEXT("MassActorBindingComponent on %s: UMassEntitySubsystem not ready yet. Will retry on Tick."), *MyOwner->GetName());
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
