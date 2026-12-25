// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// UMassActorBindingComponent: client link/unlink and cleanup (split from MassActorBindingComponent.cpp, 22.12.2026 - no logic change).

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

		// Initial freeze for the client (optional, controlled in the processor)
		if (World->GetNetMode() == NM_Client)
		{
			// SetVisualFreeze(true); // Disabled at the user's request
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

	// 1. Registry check: has the server already assigned us a NetID?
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

		// If it is a duplicated area, wait for the ID (if MaxDuplicationCount > 0 is set in the BP)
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
		// NEW: for EffectAreas we allow continuing without a registry entry,
		// since they get their data from the actor and need no Mass replication.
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

	// 2. Bubble check: is the actual replication data (transform, tags) there?
	AUnitClientBubbleInfo* Bubble = CacheSub->GetBubble(false);
	if (!Bubble)
	{
		return false;
	}

	// If the item is in the bubble list, initial data is present
	bool bInBubble = RegItem && Bubble->Agents.FindItemByNetID(RegItem->NetID) != nullptr;
	if (!bInBubble)
	{
		// NEW: for EffectAreas we ignore the bubble check,
		// since they already have everything important via the actor channel.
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

	// Only if explicitly wanted by the user. Currently disabled.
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
