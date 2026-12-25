// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// UUnitStateProcessor: melee/ranged attacks, ranged abilities, chase target (split from UnitStateProcessor.cpp, 22.12.2026 - no logic change).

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


namespace
{
	FVector ComputeImpactSurfaceXY(const AActor* Attacker, const AActor* Target)
	{
		return FCollisionUtils::ComputeImpactSurfaceXY(Attacker, Target);
	}
}

void UUnitStateProcessor::UnitActivateRangedAbilities(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
    if (!EntitySubsystem)
    {
        // UE_LOG(LogRTSMass, Error, TEXT("UnitActivateRangedAbilities called but EntitySubsystem is null!"));
        return;
    }

    FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

    for (const FMassEntityHandle& Entity : Entities)
    {
        if (!EntityManager.IsEntityValid(Entity))
        {
            continue;
        }

        FMassActorFragment* ActorFragPtr = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
        if (ActorFragPtr)
        {
            AActor* Actor = ActorFragPtr->GetMutable(); // GetMutable if you might change actor state directly, Get if just reading
            if (IsValid(Actor))
            {
                AUnitBase* UnitBase = Cast<AUnitBase>(Actor);
                if (UnitBase)
                {
                    // At this point, UnitBase is valid.
                    // If your abilities require specific conditions checkable here (e.g., has a target, enough mana),
                    // you could read other fragments (like FMassAITargetFragment, FMassCombatStatsFragment)
                    // and perform those checks before dispatching the AsyncTask.

                    // For simplicity, this example proceeds directly to attempting activation on the GameThread.

                    TWeakObjectPtr<AUnitBase> WeakAttacker(UnitBase);
                    FMassEntityHandle AttackerEntity = Entity; // Capture for potential signals or logging

                    TWeakObjectPtr<UUnitStateProcessor> WeakThis(this);
                    // Dispatch to GameThread for ability activation as it involves Actor UFUNCTIONs
                    AsyncTask(ENamedThreads::GameThread, [this, WeakThis, AttackerEntity, WeakAttacker]() mutable
                    {
                        if (!WeakThis.IsValid() || bIsShuttingDown)
                        {
                            return;
                        }

                        AUnitBase* StrongAttacker = WeakAttacker.Get();

                        if (!EntitySubsystem) // Re-check EntitySubsystem on GameThread
                        {
                            // UE_LOG(LogRTSMass, Error, TEXT("UnitActivateRangedAbilities (GameThread): EntitySubsystem became null!"));
                            return;
                        }

                        // Check if world is tearing down
                        UWorld* GTWorld = EntitySubsystem->GetWorld();
                        if (!GTWorld || GTWorld->bIsTearingDown)
                        {
                            return;
                        }
                        // No need for GTEntityManager if not accessing fragments here, but good practice if you might add it later
                        // FMassEntityManager& GTEntityManager = EntitySubsystem->GetMutableEntityManager();

                        if (StrongAttacker /*&& GTEntityManager.IsEntityValid(AttackerEntity)*/) // Ensure Attacker is valid
                        {
                            bool bIsActivated = false;
                            UAutoAbilitySubsystem::NotifyTrigger(StrongAttacker, EAutoAbilityTrigger::OnEngage);
                            // Attempt to activate Throw Ability
                            // Add any prerequisite checks for ThrowAbility here if needed
                            if (StrongAttacker->ThrowAbilityID != EGASAbilityInputID::None && StrongAttacker->ThrowAbilities.Num() > 0) // Good practice: check if ID is set
                            {
                                bIsActivated = StrongAttacker->ActivateAbilityByInputID(StrongAttacker->ThrowAbilityID, StrongAttacker->ThrowAbilities);
                            }

                            // If Throw Ability was not activated, attempt Offensive Ability.
                            // bFireOffensiveAbilityOnce latches after the first engagement so
                            // one-shot toggles (Siege) are not re-triggered every attack.
                            const bool bOffensiveAllowed = !StrongAttacker->bFireOffensiveAbilityOnce || !StrongAttacker->bOffensiveAbilityFired;
                            if (!bIsActivated && bOffensiveAllowed && StrongAttacker->OffensiveAbilityID != EGASAbilityInputID::None && StrongAttacker->OffensiveAbilities.Num() > 0) // Good practice: check if ID is set
                            {
                                bIsActivated = StrongAttacker->ActivateAbilityByInputID(StrongAttacker->OffensiveAbilityID, StrongAttacker->OffensiveAbilities);
                                if (bIsActivated)
                                {
                                    StrongAttacker->bOffensiveAbilityFired = true;
                                }
                            }

                        }
                    }); // End AsyncTask Lambda
                } // End if (UnitBase)
            } // End if (IsValid(Actor))
        } // End if (ActorFragPtr)
    } // End loop through Entities
}

void UUnitStateProcessor::UnitMeeleAttack(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
    if (!EntitySubsystem || (World && World->GetNetMode() == NM_Client)) return;

    FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

    for (const FMassEntityHandle& Entity : Entities)
    {
        if (!EntityManager.IsEntityValid(Entity)) continue;

        FMassActorFragment* ActorFragPtr = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
        // Retrieve fragments needed for logic immediately
        const FMassCombatStatsFragment* AttackerStats = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(Entity);
        FMassCombatStatsFragment* TargetStatsFrag = nullptr; // Will fetch below
        FMassAITargetFragment* TargetFrag = EntityManager.GetFragmentDataPtr<FMassAITargetFragment>(Entity);

        if (ActorFragPtr && AttackerStats && TargetFrag && TargetFrag->bHasValidTarget && TargetFrag->TargetEntity.IsSet())
        {
             AUnitBase* UnitBase = Cast<AUnitBase>(ActorFragPtr->GetMutable());
             FMassEntityHandle TargetEntity = TargetFrag->TargetEntity;

             // The target Mass attacks (TargetEntity) is hit, not UnitToChase: the
             // detection does not set UnitToChase while SwitchingState is running. Then the
             // fragment of the new target (e.g. the DataCenter) got the damage, but actor and ability the
             // old one - and the actor sync restored the health (02.11.2026, Kraken).
             AActor* HitActor = UnitBase ? UnitBase->UnitToChase : nullptr;
             if (EntityManager.IsEntityValid(TargetEntity))
             {
                 if (FMassActorFragment* TargetActorFrag = EntityManager.GetFragmentDataPtr<FMassActorFragment>(TargetEntity))
                 {
                     if (AActor* EntityActor = TargetActorFrag->GetMutable(); IsValid(EntityActor))
                     {
                         HitActor = EntityActor;
                     }
                 }
             }

             if (UnitBase && IsValid(HitActor) && !UnitBase->UsesProjectileAgainstCurrentTarget() && EntityManager.IsEntityValid(TargetEntity))
             {
                // 1. HANDLE MATH & LOGIC HERE (While pointers are valid)
                TargetStatsFrag = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(TargetEntity);
                if (!TargetStatsFrag) continue;

                // Melee hit: widen the victim's detection range for a few seconds, but only while it
                // has no target of its own (the helper enforces that).
                if (FMassAIStateFragment* TargetAIStateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(TargetEntity))
                {
                    if (const FMassAITargetFragment* VictimTargetFrag = EntityManager.GetFragmentDataPtr<FMassAITargetFragment>(TargetEntity))
                    {
                        ApplyAttackedDetectionBonus(*TargetAIStateFrag, *VictimTargetFrag, *TargetStatsFrag);
                    }
                }
                
                bool bIsMagicDamage = UnitBase->IsDoingMagicDamage;
                float BaseDamage = AttackerStats->AttackDamage;
                float Defense = bIsMagicDamage ? TargetStatsFrag->MagicResistance : TargetStatsFrag->Armor;
                float DamageAfterDefense = FMath::Max(0.0f, BaseDamage - Defense);
                
                float DamageToApply = DamageAfterDefense;
                float ShieldDamage = 0.0f;
                float HealthDamage = 0.0f;

                // Calculate Shield/Health splits
                if (TargetStatsFrag->Shield > 0)
                {
                    ShieldDamage = FMath::Min(TargetStatsFrag->Shield, DamageToApply);
                    TargetStatsFrag->Shield -= ShieldDamage;
                    DamageToApply -= ShieldDamage;
                }
                if (DamageToApply > 0)
                {
                    HealthDamage = FMath::Min(TargetStatsFrag->Health, DamageToApply);
                    TargetStatsFrag->Health -= HealthDamage;
                }
                
                // Clamp Health
                TargetStatsFrag->Health = FMath::Max(0.0f, TargetStatsFrag->Health);

                // 2. PREPARE ASYNC DATA
                // We capture VALUES (HealthDamage, ShieldDamage), not pointers to fragments.
                TWeakObjectPtr<AUnitBase> WeakAttacker(UnitBase);
                TWeakObjectPtr<AActor> WeakTarget(HitActor);
                int32 TargetTeamId = TargetStatsFrag->TeamId;
                
                // Capture Tag requirement logic as a bool or ID, don't pass the StateFragment pointer
                bool bShouldApplyRootReduction = false; // Logic for this needs to stay on game thread or be pre-calculated
                // Note: Updating StateTimer is complex across threads. It's safer to defer a Command or use a Signal.

                // 3. DISPATCH GAME THREAD TASK (Visuals & Actor Updates only)
                AsyncTask(ENamedThreads::GameThread, [WeakAttacker, WeakTarget, HealthDamage, ShieldDamage, TargetTeamId]()
                {
                    AUnitBase* StrongAttacker = WeakAttacker.Get();
                    AActor* StrongTarget = WeakTarget.Get();

                    if (StrongAttacker && StrongTarget)
                    {
                        AUnitBase* TargetUnit = Cast<AUnitBase>(StrongTarget);

                        // Update Actor specific attributes (Syncing Mass data to Actor)
                        if (TargetUnit)
                        {
                            if (ShieldDamage > 0)
                            {
                                TargetUnit->SetShield_Implementation(TargetUnit->Attributes->GetShield() - ShieldDamage);
                            }
                            if (HealthDamage > 0)
                            {
                                TargetUnit->SetHealth_Implementation(TargetUnit->Attributes->GetHealth() - HealthDamage);
                            }

                            // UI Update
                            if(TargetUnit->HealthWidgetComp)
                            {
                                if (UUnitBaseHealthBar* HealthBarWidget = Cast<UUnitBaseHealthBar>(TargetUnit->HealthWidgetComp->GetUserWidgetObject()))
                                {
                                    HealthBarWidget->UpdateWidget();
                                }
                            }

                            // Notify Blueprint
                            TargetUnit->Attacked(StrongAttacker);
                        }

                        // GAS / Abilities
                        StrongAttacker->ServerStartAttackEvent_Implementation();

                        // Automatic abilities: the attacker attacks, the target is hit (melee).
                        UAutoAbilitySubsystem::NotifyTrigger(StrongAttacker, EAutoAbilityTrigger::OnAttack, TargetUnit);
                        UAutoAbilitySubsystem::NotifyTrigger(TargetUnit, EAutoAbilityTrigger::OnHit, StrongAttacker);

                        // --- THIS LINE SHOULD NOW BE SAFE ---
                        // Because we didn't corrupt memory with invalid fragment pointers earlier
                        if (StrongAttacker->AttackAbilityID != EGASAbilityInputID::None && StrongAttacker->AttackAbilities.Num() > 0)
                        {
                            StrongAttacker->ActivateAbilityByInputID(StrongAttacker->AttackAbilityID, StrongAttacker->AttackAbilities);
                        }
                        
                        StrongAttacker->ServerMeeleImpactEvent();

                        if (StrongAttacker->TeamId != TargetTeamId)
                        {
                            StrongAttacker->IncreaseExperience();
                        }
                        
                        // Fire melee impact VFX/SFX at the target's location via multicast RPC
                        if (APerformanceUnit* PerfAttacker = Cast<APerformanceUnit>(StrongAttacker))
                        {
                            if (PerfAttacker->HasAuthority())
                            {
                                const FVector ImpactLocation = ComputeImpactSurfaceXY(StrongAttacker, StrongTarget);

                                const float KillDelay = 2.0f; // Reasonable lifetime for spawned components
                                PerfAttacker->FireEffectsAtLocation(
                                    PerfAttacker->MeleeImpactVFX,
                                    PerfAttacker->MeleeImpactSound,
                                    PerfAttacker->ScaleImpactVFX,
                                    PerfAttacker->ScaleImpactSound,
                                    ImpactLocation,
                                    KillDelay,
                                    PerfAttacker->RotateImpactVFX,
                                    PerfAttacker->MeeleImpactVFXDelay,
                                    PerfAttacker->MeleeImpactSoundDelay);
                            }
                        }
                    }
                });
             }
        }
    }
}

void UUnitStateProcessor::UnitRangedAttack(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
    if (!EntitySubsystem || (World && World->GetNetMode() == NM_Client)) return;

    // Use Mutable immediately as we might change State tags/fragments
    FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager(); 

    for (FMassEntityHandle& Entity : Entities)
    {
        if (!EntityManager.IsEntityValid(Entity)) continue;

        // 1. Access Fragments Needed for Logic
        FMassActorFragment* ActorFragPtr = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
        FMassAITargetFragment* TargetFrag = EntityManager.GetFragmentDataPtr<FMassAITargetFragment>(Entity);
        const FTransformFragment* AttackerTransformFrag = EntityManager.GetFragmentDataPtr<FTransformFragment>(Entity);
        const FMassAgentCharacteristicsFragment* CharFrag = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(Entity);
        FMassAIStateFragment* AttackerStateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity);
    	
        // 2. Validate Prereqs
        if (ActorFragPtr && TargetFrag && TargetFrag->bHasValidTarget && TargetFrag->TargetEntity.IsSet() &&
            AttackerTransformFrag && CharFrag && AttackerStateFrag)
        {
             AUnitBase* AttackerUnitBase = Cast<AUnitBase>(ActorFragPtr->GetMutable());
             FMassEntityHandle TargetEntity = TargetFrag->TargetEntity;

             if (AttackerUnitBase && IsValid(AttackerUnitBase->UnitToChase) && AttackerUnitBase->UsesProjectileAgainstCurrentTarget() && EntityManager.IsEntityValid(TargetEntity))
             {
                // 3. CHECK RANGE HERE (In Mass Thread)
                // Checking range inside the Async task is risky and inefficient. Do it now.
                const FTransformFragment* TargetTransformFrag = EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetEntity);
                const FMassAgentCharacteristicsFragment* TargetCharFrag = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(TargetEntity);
                FMassCombatStatsFragment* TargetStatsFrag = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(TargetEntity);
                const FMassCombatStatsFragment* AttackerStats = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(Entity);

                if (!TargetTransformFrag || !TargetCharFrag || !TargetStatsFrag || !AttackerStats) continue;

                // Ranged attack started: same treatment as the melee path. The hardcoded 2.0 factor /
                // 2.0 s that used to live here are now the per-unit LoseSightRadiusFactor and
                // LoseSightRadiusFactorTimer properties, applied by the shared helper.
                if (FMassAIStateFragment* TargetAIStateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(TargetEntity))
                {
                    if (const FMassAITargetFragment* VictimTargetFrag = EntityManager.GetFragmentDataPtr<FMassAITargetFragment>(TargetEntity))
                    {
                        ApplyAttackedDetectionBonus(*TargetAIStateFrag, *VictimTargetFrag, *TargetStatsFrag);
                    }
                }
                
                float AttackerRange = AttackerUnitBase->Attributes ? AttackerUnitBase->GetEffectiveAttackRange() : 0.0f;
                
                float AttackerRadius = CharFrag->CapsuleRadius;
                float TargetRadius = TargetCharFrag->CapsuleRadius;

                FVector AttackerLoc = AttackerTransformFrag->GetTransform().GetLocation();
                FVector TargetLoc = TargetTransformFrag->GetTransform().GetLocation();

                if (CharFrag->bUseBoxComponent || TargetCharFrag->bUseBoxComponent)
                {
                    FVector Dir = (TargetLoc - AttackerLoc);
                    Dir.Z = 0.f;
                    if (!Dir.IsNearlyZero())
                    {
                        Dir.Normalize();
                        AttackerRadius = CharFrag->GetRadiusInDirection(Dir, AttackerTransformFrag->GetTransform().GetRotation().Rotator());
                        TargetRadius = TargetCharFrag->GetRadiusInDirection(-Dir, TargetTransformFrag->GetTransform().GetRotation().Rotator());
                    }
                }
                
                float RangeWithCapsule = AttackerRange + AttackerRadius + TargetRadius;
                // Third gate on the way to the shot - and up to here the unit has waited its
                // full PauseDuration. A strict check still discards the shot
                // at the last moment if the target walked away a bit during the pause.
                // The same hysteresis as in Attack- and PauseStateProcessor,
                // so that the cycle does not lapse just before firing.
                RangeWithCapsule *= RangedAttackRangeHysteresis;
                float AttackRangeSquared = FMath::Square(RangeWithCapsule);

                float DistSquared = FVector::DistSquared2D(AttackerLoc, TargetLoc);

                // If out of range, cancel attack and stop here
                if (DistSquared > AttackRangeSquared)
                {
                    AttackerStateFrag->SwitchingState = false;
                    continue;
                }
             	
                // 4. CAPTURE DATA FOR ASYNC
                // We know we are in range and valid. Capture what we need for the Visuals/Gameplay.
                TWeakObjectPtr<AUnitBase> WeakAttacker(AttackerUnitBase);
                TWeakObjectPtr<AActor> WeakTarget(AttackerUnitBase->UnitToChase); // Explicitly use the Actor we verified
                
                // Capture IDs by value (safer than checking StrongTarget->ID inside the lambda)
                EGASAbilityInputID AttackAbilityID = AttackerUnitBase->AttackAbilityID;
                EGASAbilityInputID ThrowAbilityID = AttackerUnitBase->ThrowAbilityID;
                EGASAbilityInputID OffensiveAbilityID = AttackerUnitBase->OffensiveAbilityID;
                
                // Copy arrays (Heavy operation, but required if accessing on another thread safely)
                TArray<TSubclassOf<UGameplayAbilityBase>> AttackAbilities = AttackerUnitBase->AttackAbilities;
                TArray<TSubclassOf<UGameplayAbilityBase>> ThrowAbilities = AttackerUnitBase->ThrowAbilities;
                TArray<TSubclassOf<UGameplayAbilityBase>> OffensiveAbilities = AttackerUnitBase->OffensiveAbilities;

                // 5. HANDLE MASS STATE CHANGE
                // Ideally, you switch state here in the processor, not in the async task.
                // However, based on your flow, we will signal the state change in the lambda context 
                // ONLY because we need to pass the entity handle safely. 
                
                TWeakObjectPtr<UUnitStateProcessor> WeakThis(this);
                // 6. DISPATCH VISUAL/GAMEPLAY TASK
                AsyncTask(ENamedThreads::GameThread, [this, WeakThis, Entity, TargetEntity, WeakAttacker, WeakTarget,
                    AttackAbilityID, ThrowAbilityID, OffensiveAbilityID,
                    AttackAbilities, ThrowAbilities, OffensiveAbilities]() mutable
                {
                    // Processor alive, EntitySubsystem present, world not tearing down (CanRunGameThreadTask).
                    UWorld* GTWorld = nullptr;
                    if (!CanRunGameThreadTask(WeakThis, GTWorld))
                    {
                    	return;
                    }

                    AUnitBase* StrongAttacker = WeakAttacker.Get();
                    AActor* StrongTarget = WeakTarget.Get();
                    
                    if (StrongAttacker && StrongTarget)
                    {
                        AUnitBase* TargetUnit = Cast<AUnitBase>(StrongTarget);

                        // UI Update
                        if(TargetUnit && TargetUnit->HealthWidgetComp)
                        {
                            if (UUnitBaseHealthBar* HealthBarWidget = Cast<UUnitBaseHealthBar>(TargetUnit->HealthWidgetComp->GetUserWidgetObject()))
                            {
                                HealthBarWidget->UpdateWidget();
                            }
                        }

                        // --- Core Actor Actions ---
                        StrongAttacker->ServerStartAttackEvent_Implementation();
                        // Automatic abilities on a shot (the hit itself is AProjectile::Impact).
                        UAutoAbilitySubsystem::NotifyTrigger(StrongAttacker, EAutoAbilityTrigger::OnAttack, TargetUnit);
                        
                        if (TargetUnit && IsValid(TargetUnit))
                        {
                            TargetUnit->Attacked(StrongAttacker);
                        }

                        bool bIsActivated = false;

                        // --- FIX: Use Captured IDs, don't check StrongTarget for Attacker's ID ---
                        if(AttackAbilityID != EGASAbilityInputID::None && AttackAbilities.Num() > 0)
                        {
                           bIsActivated = StrongAttacker->ActivateAbilityByInputID(AttackAbilityID, AttackAbilities);
                        }
                    
                        if (!bIsActivated && ThrowAbilityID != EGASAbilityInputID::None && ThrowAbilities.Num() > 0)
                        {
                           bIsActivated = StrongAttacker->ActivateAbilityByInputID(ThrowAbilityID, ThrowAbilities);
                        }
                        
                        const bool bOffensiveAllowed = !StrongAttacker->bFireOffensiveAbilityOnce || !StrongAttacker->bOffensiveAbilityFired;
                        if (!bIsActivated && bOffensiveAllowed && OffensiveAbilityID != EGASAbilityInputID::None && OffensiveAbilities.Num() > 0)
                        {
                            // Range check already passed in Processor
                            bIsActivated = StrongAttacker->ActivateAbilityByInputID(OffensiveAbilityID, OffensiveAbilities);
                            if (bIsActivated)
                            {
                                StrongAttacker->bOffensiveAbilityFired = true;
                            }
                        }

                        // Access Entity Manager on GameThread safely
                        FMassEntityManager& GTEntityManager = EntitySubsystem->GetMutableEntityManager();
                        if (!GTEntityManager.IsEntityValid(Entity)) return;

                        if (bIsActivated)
                        {
                           FMassAIStateFragment* AsyncStateFrag = GTEntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity);
                           if (AsyncStateFrag) AsyncStateFrag->SwitchingState = false;
                           return;
                        }

                        // Fallback: Spawn Projectile manually if no ability activated
                        // A bunker fires the projectiles of its loaded units in turn (bFireLoadedUnitsProjectiles).
                        // A flamethrower fires none: its flame does the damage (UFlamethrowerProcessor).
                        if (!StrongAttacker->Flamethrower.bEnabled)
                        {
                            StrongAttacker->SpawnProjectileWithEntities(StrongTarget, StrongAttacker, Entity, TargetEntity, StrongAttacker->PickLoadedShooter());
                        }
                        
                        // Switch State (assuming UnitSignals::Attack moves to Cooldown or similar)
                        SwitchState(UnitSignals::Attack, Entity, GTEntityManager);
                    }
                });
             }
        }
    }
}

void UUnitStateProcessor::SetUnitToChase(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
    if (!EntitySubsystem) return; // Early exit if subsystem is invalid

    // Use GetMutableEntityManager to allow getting mutable fragment data/actor pointers
    FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

    for (FMassEntityHandle& DetectorEntity : Entities)
    {
        // Minimal validation for the detector entity itself
            if (!EntityManager.IsEntityActive(DetectorEntity)) continue;
    	
        FMassActorFragment* DetectorActorFrag = EntityManager.GetFragmentDataPtr<FMassActorFragment>(DetectorEntity);
        // Use GetMutable() to get AActor* instead of const AActor*
        AUnitBase* DetectorUnitBase = DetectorActorFrag ? Cast<AUnitBase>(DetectorActorFrag->GetMutable()) : nullptr;

        // We MUST have the detector's AUnitBase to proceed
        if (!IsValid(DetectorUnitBase)) continue;

        // --- Core Logic: Get Target from Detector's Fragment ---
        // Target Fragment is read-only here, so GetFragmentDataPtr (const) is fine
        const FMassAITargetFragment* TargetFrag = EntityManager.GetFragmentDataPtr<FMassAITargetFragment>(DetectorEntity);

        AActor* TargetActorToChase = nullptr; // Assume no valid target initially

        // Check if fragment exists and indicates a valid target entity
        if (TargetFrag && TargetFrag->bHasValidTarget && TargetFrag->TargetEntity.IsSet())
        {
            const FMassEntityHandle TargetEntity = TargetFrag->TargetEntity;

            // Validate the target entity and get its Actor (non-const)
            if (EntityManager.IsEntityActive(TargetEntity))
            {
                // Use GetMutableFragmentDataPtr to potentially get a non-const Actor pointer
                FMassActorFragment* TargetActorFrag = EntityManager.GetFragmentDataPtr<FMassActorFragment>(TargetEntity);
                // Use GetMutable() to get AActor* instead of const AActor*
                AActor* TargetActor = TargetActorFrag ? TargetActorFrag->GetMutable() : nullptr;

                if (IsValid(TargetActor) && TargetActor != DetectorUnitBase)
                {
                    TargetActorToChase = TargetActor;
                }
            }
            // If TargetEntity is invalid, TargetActorFrag is null, or TargetActor is invalid/self, TargetActorToChase remains nullptr.
        }

        if (DetectorUnitBase->UnitToChase != TargetActorToChase)
        {
            DetectorUnitBase->UnitToChase = TargetActorToChase;
        }
    }
}
