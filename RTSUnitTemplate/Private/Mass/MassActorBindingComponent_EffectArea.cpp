// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// UMassActorBindingComponent: effect area entities (split from MassActorBindingComponent.cpp, 22.12.2026 - no logic change).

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
