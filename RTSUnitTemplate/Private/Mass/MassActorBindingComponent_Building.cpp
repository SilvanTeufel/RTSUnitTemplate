// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// UMassActorBindingComponent: building entity creation (split from MassActorBindingComponent.cpp, 22.12.2026 - no logic change).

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


bool UMassActorBindingComponent::BuildArchetypeAndSharedValuesForBuilding(FMassArchetypeHandle& OutArchetype,
                                                               FMassArchetypeSharedFragmentValues& OutSharedValues)
{
	return BuildArchetypeAndSharedValues(OutArchetype, OutSharedValues);
}
