// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// UMassActorBindingComponent: entity stats initialisation from the owner (split from MassActorBindingComponent.cpp, 22.12.2026 - no logic change).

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


void UMassActorBindingComponent::InitializeMassEntityStatsFromOwner(FMassEntityManager& EntityManager,
	FMassEntityHandle EntityHandle, AActor* OwnerActor)
{
	if (BindingType == EMassBindingType::EffectArea)
	{
		InitializeEffectAreaStatsFromOwner(EntityManager, EntityHandle, OwnerActor);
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
    	InitializeCharacteristicsFromOwner(EntityManager, EntityHandle, OwnerActor, *CharFrag, UnitOwner, UnitAttributes);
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
			float ColliderRadius = UnitOwner->GetCapsuleComponent()->GetScaledCapsuleRadius();

			// For BUILDINGS the capsule radius is the wrong measure.
			//
			// Buildings derive from AUnitBase and so far get their avoidance collider from the capsule -
			// but it is clearly smaller than the building itself (measured on the BioIntegrator: capsule
			// 102 against 248 actual half width). Other units then avoid a circle that is
			// half inside the building, walk up to the real wall and get stuck there - especially
			// workers that have to get between buildings and other units.
			//
			// The visible mesh sits in the ISM component; its extent times scale is the
			// measure the extension placement uses too. The larger of the two values wins
			// so that a building without ISM loses nothing.
			if (UnitOwner->IsA(ABuildingBase::StaticClass()))
			{
				if (const AMassUnitBase* MassUnit = Cast<AMassUnitBase>(UnitOwner))
				{
					if (MassUnit->ISMComponent && MassUnit->ISMComponent->GetStaticMesh())
					{
						const FBoxSphereBounds MeshBounds = MassUnit->ISMComponent->GetStaticMesh()->GetBounds();
						const FVector Scaling = MassUnit->ISMComponent->GetComponentScale();
						const float HalfX = MeshBounds.BoxExtent.X * FMath::Abs(Scaling.X);
						const float HalfY = MeshBounds.BoxExtent.Y * FMath::Abs(Scaling.Y);
						ColliderRadius = FMath::Max(ColliderRadius, FMath::Max(HalfX, HalfY));
					}
				}
			}

			// Make sure collider type matches expectations (Circle assumed here)
			*AvoidanceFrag = FMassAvoidanceColliderFragment(FMassCircleCollider(ColliderRadius + AdditionalCapsuleRadius));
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

// InitializeMassEntityStatsFromOwner step (22.12.2026, moved out unchanged): an EffectArea owner fills its own fragments.
void UMassActorBindingComponent::InitializeEffectAreaStatsFromOwner(FMassEntityManager& EntityManager, FMassEntityHandle EntityHandle, AActor* OwnerActor)
{
	AEffectArea* EffectArea = Cast<AEffectArea>(OwnerActor);
	if (EffectArea)
	{
		if (FMassCombatStatsFragment* CombatStatsFrag = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(EntityHandle))
		{
			CombatStatsFrag->TeamId = EffectArea->TeamId;
			CombatStatsFrag->SightRadius = SightRadius;
			CombatStatsFrag->LoseSightRadius = LoseSightRadius;
			CombatStatsFrag->LoseSightRadiusFactor = LoseSightRadiusFactor;
			CombatStatsFrag->LoseSightRadiusFactorTimer = LoseSightRadiusFactorTimer;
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

// InitializeMassEntityStatsFromOwner step (22.12.2026, moved out unchanged): FMassAgentCharacteristicsFragment of a unit.
void UMassActorBindingComponent::InitializeCharacteristicsFromOwner(FMassEntityManager& EntityManager, FMassEntityHandle EntityHandle, AActor* OwnerActor,
	FMassAgentCharacteristicsFragment& CharFragRef, AUnitBase* UnitOwner, UAttributeSetBase* UnitAttributes)
{
	FMassAgentCharacteristicsFragment* CharFrag = &CharFragRef;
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

			// Capture the visible top edge once - see FMassAgentCharacteristicsFragment::VisualTopOffset.
			// ComputeVisualBounds already filters out widgets and empty ISMs and runs here after
			// FinishSpawning, so the ISM instance exists.
			{
				const FBox VisualBox = AConstructionUnit::ComputeVisualBounds(UnitOwner);
				if (VisualBox.IsValid)
				{
					const float ActorZ = UnitOwner->GetActorLocation().Z;
					CharFrag->VisualTopOffset = VisualBox.Max.Z - ActorZ;

					// Capture the bottom edge and reference scale too - see
					// FMassAgentCharacteristicsFragment::VisualBottomOffset/VisualCaptureScaleZ.
					// Both offsets stay in world units so existing readers keep working unchanged;
					// VisualCaptureScaleZ lets hover later convert to a
					// changed scale.
					CharFrag->VisualBottomOffset = VisualBox.Min.Z - ActorZ;
					CharFrag->VisualCaptureScaleZ = UnitOwner->GetActorScale3D().Z;
				}
			}

			UBoxComponent* TargetedBox = UnitOwner->BoxCollisionComponent;

			if (TargetedBox) {
				CharFrag->bUseBoxComponent = true;
				// Capture SCALED (24.09.2026), like CapsuleRadius and CapsuleHeight next to it.
				// GetRadiusInDirection computes with BoxExtent raw and applies no
				// scale anywhere - for a box unit with scale != 1 the horizontal
				// radius was therefore off by exactly the scale factor, while the capsule radius
				// next to it was right. The only readers are the hover processor and
				// GetRadiusInDirection, both want the visible size.
				CharFrag->BoxExtent = TargetedBox->GetScaledBoxExtent();
			} else {
				CharFrag->bUseBoxComponent = false;
				CharFrag->BoxExtent = FVector::ZeroVector;
			}

			// CAPTURE HOVER SHAPES (01.10.2026) - see FMassAgentCharacteristicsFragment::bHoverShapesCaptured.
			//
			// Three separate shapes, each only from its OWN dimensions: the real capsule (without
			// AdditionalCapsuleRadius - that enlarges ranges, not the image), the real
			// BoxCollision box and the mesh box. All in the actor frame (actor location + actor rotation,
			// scale 1) so the hover can rotate the shapes with the entity rotation.
			// Plus an enclosing cylinder as a cheap pre-filter.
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

					// (1) Capsule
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

					// (2) BoxCollision box - same source as BoxExtent above.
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

					// (3) Mesh box - same measurement as VisualTopOffset, only in the actor frame.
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
                    // The ground is computed back from the OWN pose, not set to the
                    // actor center.
                    //
                    // Before, ActorLoc.Z was here. Directly below, however,
                    // FinalLoc.Z = LastGroundLocation + CapsuleHeight (or + FlyHeight)
                    // is computed - so on a failure the building jumped up by a full
                    // capsule height, and UMassUnitHoverProcessor builds its
                    // hit capsule segment from the same value. Exactly that is the reported
                    // hover dropout. Computed this way the fallback is a no-op: the
                    // unit stays where it is.
                    const float HeightOffset = CharFrag->bIsFlying ? CharFrag->FlyHeight
                                                                   : CharFrag->CapsuleHeight;
                    CharFrag->LastGroundLocation = ActorLoc.Z - HeightOffset;

                    // DIAGNOSTIC (20.09.2026): open is WHEN the trace fails.
                    // PCG volumes and floors on WorldDynamic are the suspects.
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

