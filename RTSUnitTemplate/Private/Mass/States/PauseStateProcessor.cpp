// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/States/PauseStateProcessor.h" // Adjust path
#include "MassExecutionContext.h"
#include "MassEntityManager.h"

// Fragments and tags
#include "MassActorSubsystem.h"
#include "MassMovementFragments.h"
#include "Mass/UnitMassTag.h"
#include "MassCommonFragments.h" // For transform
#include "MassSignalSubsystem.h"
#include "MassEntitySubsystem.h"
#include "Characters/Unit/UnitBase.h"
#include "Mass/Signals/MySignals.h"
#include "Core/RTSUnitUtils.h"
#include "Async/Async.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "Mass/Projectile/ProjectileVisualManager.h"
#include "Mass/Replication/RTSWorldCacheSubsystem.h"
#include "Mass/Replication/UnitClientBubbleInfo.h"
#include "Mass/Replication/ReplicationSettings.h"
#include "Mass/Traits/UnitReplicationFragments.h"
#include "MassReplicationFragments.h"
#include "Actors/Projectile.h"
#include "Components/CapsuleComponent.h"
#include "Mass/States/CombatPlaceholder.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "Core/RTSLineOfSight.h"

UPauseStateProcessor::UPauseStateProcessor(): EntityQuery()
{
    ExecutionFlags = (int32)EProcessorExecutionFlags::All;
    ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::Behavior;
    ProcessingPhase = EMassProcessingPhase::PostPhysics;
    bAutoRegisterWithProcessingPhases = true;
    bRequiresGameThreadExecution = true;
}

void UPauseStateProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
    EntityQuery.Initialize(EntityManager);
    
    EntityQuery.AddTagRequirement<FMassStatePauseTag>(EMassFragmentPresence::All); // Only pause entities

    EntityQuery.AddRequirement<FMassAIStateFragment>(EMassFragmentAccess::ReadWrite); // Read/write timer, change state
    EntityQuery.AddRequirement<FMassAITargetFragment>(EMassFragmentAccess::ReadWrite); // Read target
    EntityQuery.AddRequirement<FMassCombatStatsFragment>(EMassFragmentAccess::ReadOnly); // Read stats (AttackPauseDuration)
    EntityQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadOnly);
    EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadWrite); // Own position for distance check
    EntityQuery.AddRequirement<FMassMoveTargetFragment>(EMassFragmentAccess::ReadWrite);
    EntityQuery.AddRequirement<FMassVelocityFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
    EntityQuery.AddRequirement<FMassForceFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
    EntityQuery.AddRequirement<FMassClientPredictionFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
    EntityQuery.AddRequirement<FMassNetworkIDFragment>(EMassFragmentAccess::ReadOnly);
    EntityQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadWrite);

    EntityQuery.AddTagRequirement<FMassStateGoToBuildTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateBuildTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateGoToRepairTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateRepairTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateGoToBaseTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateGoToResourceExtractionTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateResourceExtractionTag>(EMassFragmentPresence::None);
    
    EntityQuery.AddTagRequirement<FMassStateCastingTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateAttackTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateIdleTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassIsEffectAreaTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassRotateToMouseTag>(EMassFragmentPresence::None);
    //EntityQuery.AddTagRequirement<FRunAnimationTag>(EMassFragmentPresence::None);

    EntityQuery.AddTagRequirement<FMassRotateToMouseTag>(EMassFragmentPresence::None);
    
    EntityQuery.RegisterWithProcessor(*this);
}

void UPauseStateProcessor::InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager)
{
    Super::InitializeInternal(Owner, EntityManager);
    SignalSubsystem = UWorld::GetSubsystem<UMassSignalSubsystem>(Owner.GetWorld());
    EntitySubsystem = UWorld::GetSubsystem<UMassEntitySubsystem>(Owner.GetWorld());

    if (SignalSubsystem)
    {
        // Bind the function to the "RangedAttack" signal
        ProjectileSignalDelegateHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::RangedAttack)
            .AddUFunction(this, GET_FUNCTION_NAME_CHECKED(UPauseStateProcessor, OnProjectileSignalReceived));
    }
}

void UPauseStateProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{

	// See mass_scopes: makes this processor visible as column Exclusive/UPauseStateProcessor in the CSV.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UPauseStateProcessor);

    TimeSinceLastRun += Context.GetDeltaTimeSeconds();
    if (TimeSinceLastRun < ExecutionInterval)
    {
        return; 
    }
    TimeSinceLastRun -= ExecutionInterval;

    UWorld* World = EntityManager.GetWorld();
    if (!World || !SignalSubsystem) return;

    const bool bIsClient = (World->GetNetMode() == NM_Client);

    EntityQuery.ForEachEntityChunk(Context, [this, bIsClient, &EntityManager](FMassExecutionContext& ChunkContext)
    {
        const int32 NumEntities = ChunkContext.GetNumEntities();
        auto StateList = ChunkContext.GetMutableFragmentView<FMassAIStateFragment>();
        auto TargetList = ChunkContext.GetMutableFragmentView<FMassAITargetFragment>();
        const auto StatsList = ChunkContext.GetFragmentView<FMassCombatStatsFragment>();
        auto VelocityList = ChunkContext.GetMutableFragmentView<FMassVelocityFragment>();
        auto ForceList = ChunkContext.GetMutableFragmentView<FMassForceFragment>();
        auto PredictionList = ChunkContext.GetMutableFragmentView<FMassClientPredictionFragment>();
        auto MoveTargetList = ChunkContext.GetMutableFragmentView<FMassMoveTargetFragment>();
        const auto TransformList = ChunkContext.GetFragmentView<FTransformFragment>();
        auto ActorList = ChunkContext.GetMutableFragmentView<FMassActorFragment>();

        for (int32 i = 0; i < NumEntities; ++i)
        {
            if (bIsClient)
            {
                ClientExecute(EntityManager, ChunkContext, StateList[i], TargetList[i], StatsList[i], ChunkContext.GetEntity(i), i, ActorList[i].GetMutable());
            }
            else
            {
                ServerExecute(EntityManager, ChunkContext, StateList[i], TargetList[i], StatsList[i], ChunkContext.GetEntity(i), i, ActorList[i].GetMutable());
            }
        }
    });

}

void UPauseStateProcessor::ServerExecute(FMassEntityManager& EntityManager, FMassExecutionContext& Context, 
    FMassAIStateFragment& StateFrag, const FMassAITargetFragment& TargetFrag, 
    const FMassCombatStatsFragment& Stats, const FMassEntityHandle Entity, const int32 EntityIdx, AActor* Actor)
{
    UWorld* World = EntityManager.GetWorld();
    if (!World) return;

    // Release a stuck SwitchingState again before the exits are checked
    // - otherwise the unit stays in Pause permanently. See
    // RTSUnitUtils::TickSwitchingStateWatchdog.
    RTSUnitUtils::TickSwitchingStateWatchdog(StateFrag, ExecutionInterval);

    FMassAITargetFragment& MutableTargetFrag = const_cast<FMassAITargetFragment&>(TargetFrag);

    if (!StateFrag.CanAttack)
    {
        MutableTargetFrag.TargetEntity.Reset();
        MutableTargetFrag.bHasValidTarget = false;
    }

    bool bIsTargetActive = RTSUnitUtils::IsEntityUsable(EntityManager, MutableTargetFrag.TargetEntity);

    // Guard and foreign access are deliberately DIRECTLY next to each other. Previously the four
    // lines for the friendly check, transform and characteristics view were in between; a crash on
    // 15.08.2026 hit exactly this access:
    //   Assertion failed: CurrentArchetype [MassEntityManager.cpp:2367]
    // This is the unchecked path (InternalGetFragmentDataPtr) - it does NOT check whether the
    // entity is still active but asserts directly on the archetype. A guard a handful of lines
    // earlier is not enough for that; the same lesson is further down before
    // TargetCharFrag. The crash was on the GameThread, not in a worker - so the
    // GameThread binding in the constructor protects nothing here.
    FMassCombatStatsFragment* TgtStatsPtr = bIsTargetActive
        ? EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(MutableTargetFrag.TargetEntity)
        : nullptr;
    const bool bIsTargetDead = TgtStatsPtr && TgtStatsPtr->Health <= 0.f;

    const bool bIsFriendlyActive = RTSUnitUtils::IsEntityUsable(EntityManager, MutableTargetFrag.FriendlyTargetEntity);
    const auto TransformList = Context.GetFragmentView<FTransformFragment>();
    const FTransform& Transform = TransformList[EntityIdx].GetTransform();
    const auto CharList = Context.GetFragmentView<FMassAgentCharacteristicsFragment>();
    const FMassAgentCharacteristicsFragment* CharFragPtr = CharList.IsValidIndex(EntityIdx) ? &CharList[EntityIdx] : nullptr;

    auto MoveTargetList = Context.GetMutableFragmentView<FMassMoveTargetFragment>();
    FMassMoveTargetFragment& MoveTarget = MoveTargetList[EntityIdx];
    
    // A pause already started is finished even if the target dies in the meantime.
    // This is where the projectile units fire their shot (RangedAttack at the end of the
    // pause); if the state was aborted before, StateTimer went to 0 and a unit with a long
    // PauseDuration - siege cannon: 3 s - started over at the next target and
    // never got to shoot.
    const bool bPauseInProgress = bFinishPauseOnTargetLoss
        && Stats.bUseProjectile
        && StateFrag.StateTimer > 0.f
        && StateFrag.StateTimer < Stats.PauseDuration;

    const bool bLostTarget = !bIsTargetActive || !MutableTargetFrag.bHasValidTarget || bIsTargetDead;
    const bool bFriendlyOutOfRange = bIsFriendlyActive
        && !RTSUnitUtils::IsWithinFollowThreshold(EntityManager, Entity, MutableTargetFrag,
            CharFragPtr, Transform.GetLocation(), MoveTarget, World, FollowAcceptanceMultiplier);

    if (bFriendlyOutOfRange || (bLostTarget && !bPauseInProgress))
    {
        if (!StateFrag.SwitchingState)
        {
            StateFrag.SwitchingState = true;
            
            RTSUnitUtils::ResolvePlaceholderAfterCombat(StateFrag, Actor);

            auto& Defer = Context.Defer();
            if (StateFrag.CanAttack && StateFrag.IsInitialized)
            {
                Defer.AddTag<FMassStateDetectTag>(Entity);
            }
            
            if (SignalSubsystem)
            {
                SignalSubsystem->SignalEntityDeferred(Context, UnitSignals::SetUnitStatePlaceholder, Entity);
            }
        }
        return;
    }

    StateFrag.StateTimer += ExecutionInterval;

    // bIsTargetActive comes from the start of this function. Between there and here lie
    // more than fifty lines with deferred commands and a SignalEntityDeferred. If the
    // target dies in this window or changes its archetype, the old flag still claims
    // "active" and the access below asserts:
    //   Assertion failed: CurrentArchetype [MassEntityManager.cpp:2367]
    // The GameThread binding (bRequiresGameThreadExecution in the constructor) does NOT
    // prevent this - it protects against foreign threads, not against a stale own guard.
    // Therefore check again immediately before the access.
    bIsTargetActive = bIsTargetActive && RTSUnitUtils::IsEntityUsable(EntityManager, MutableTargetFrag.TargetEntity);

    FMassAgentCharacteristicsFragment* TargetCharFrag = bIsTargetActive ? EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(MutableTargetFrag.TargetEntity) : nullptr;
    const FMassAgentCharacteristicsFragment& CharFrag = *CharFragPtr;
    FTransformFragment* TargetTransformFrag = bIsTargetActive ? EntityManager.GetFragmentDataPtr<FTransformFragment>(MutableTargetFrag.TargetEntity) : nullptr;
    const FTransform* TargetTransform = TargetTransformFrag ? &TargetTransformFrag->GetTransform() : nullptr;

    // As long as the target is alive and reachable, its current position IS the last
    // known one. Without this refresh LastKnownLocation froze as soon as the target left
    // sight. The unit then measured against a ghost point right next to itself,
    // considered itself in range and stayed stuck in Pause -> Attack -> Pause permanently,
    // while the real enemy was more than 1000 units away. Measured:
    // six units motionless for 12 s, nearest enemy 947 to 2357 units away.
    if (bIsTargetActive && TargetTransform)
    {
        MutableTargetFrag.LastKnownLocation = TargetTransform->GetLocation();
    }

    const float Dist = FVector::Dist2D(Transform.GetLocation(), MutableTargetFrag.LastKnownLocation);

    const float CombinedRadii = RTSUnitUtils::GetCombinedRadii(CharFrag, Transform, TargetCharFrag, TargetTransform, MutableTargetFrag.LastKnownLocation);
    const float AttackRange = Stats.AttackRange + CombinedRadii;

    // Same dead band as in AttackStateProcessor: entry at AttackRange, exit only
    // at AttackRange * hysteresis. Without it a unit at the range boundary lost its
    // started attack cycle on every flicker.
    const float BreakOffRange = AttackRange * FMath::Max(1.f, AttackRangeHysteresis);

    auto GoAfterTarget = [this, &Context, &Stats, Entity]()
    {
        if (SignalSubsystem)
        {
            SignalSubsystem->SignalEntityDeferred(Context,
                Stats.bCanMoveWhileAttacking ? UnitSignals::Run : UnitSignals::Chase, Entity);
        }
    };

    if (StateFrag.StateTimer >= Stats.PauseDuration && !StateFrag.SwitchingState)
    {
        // Cooldown over - now a new decision is made, and for that the REAL
        // range counts, not the hysteresis window.
        //
        // With BreakOffRange at this spot an endless loop arose: in the ring between
        // AttackRange and AttackRange * hysteresis, Pause sent the unit back into the
        // attack, AttackStateProcessor let it pass in the same extended window
        // and sent it back into pause. The unit thus stayed permanently at
        // a distance from the enemy instead of closing the last bit - most obvious with
        // short ranges like the Skitterling, where this distance is noticeable.
        //
        // This explicitly ALSO applies to ranged units. An exception branch that used
        // BreakOffRange here kept the Skitterling stuck: the
        // decision computes with AttackRange + CombinedRadii - i.e. including the radius of the
        // TARGET -, while the final check in UnitRangedAttack uses RangeWithCapsule.
        // A small unit in front of a large enemy was thus allowed to want to shoot without
        // the shot passing the check: pause, no shot, pause. The decision
        // must be tighter than the firing check, never wider.
        StateFrag.SwitchingState = true;

        // Small ABSOLUTE margin as a dead band against flip-flopping:
        // Chase reports "arrived" at Dist <= AttackRange, here it is sent off again from
        // Dist > AttackRange. Without the margin these are complementary thresholds - a unit
        // exactly on the edge switches on every distance fluctuation, and since both opponents
        // move, the distance fluctuates constantly.
        //
        // Deliberately ABSOLUTE and small, not multiplicative: a factor on the Chase side
        // (ChaseArrivalRangeFactor < 1) requires physically getting closer, which collision and
        // separation can prevent - then the unit chases forever and runs on the spot.
        // A factor HERE (BreakOffRange) was the previously documented bug in the other
        // direction: at range 900, 15 % is a full 135 units, and the units visibly parked
        // at a distance. 25 units are smaller than any attack range in the game
        // and are not noticeable visually.
        // Also keep following within 2D range if terrain is in between (RTSUnitUtils::IsTargetBehindTerrain) or -
        // for direct-fire ranged units - landscape/buildings block sight (URTSLineOfSightSubsystem). Once per attack cycle.
        if (Dist > AttackRange + PauseRechaseEpsilon
            || URTSLineOfSightSubsystem::IsTargetHidden(World, Entity, CharFrag, Stats, Transform.GetLocation(), MutableTargetFrag.LastKnownLocation, TargetCharFrag))
        {
            GoAfterTarget();
        }
        else if (Stats.bUseProjectile)
        {
            if (SignalSubsystem)
            {
                StateFrag.StateTimer = 0.f;
                // With SpawnProjectileAtPercentage > 0 the unit only switches to
                // attack here (same signal as in melee) - the shot is fired during the
                // attack animation, see UAttackStateProcessor. With 0 the shot is fired,
                // as before, already on entering the attack.
                SignalSubsystem->SignalEntityDeferred(
                    Context,
                    Stats.SpawnProjectileAtPercentage > 0.f ? UnitSignals::Attack : UnitSignals::RangedAttack,
                    Entity);
            }
        }
        else
        {
            if (SignalSubsystem)
            {
                SignalSubsystem->SignalEntityDeferred(Context, UnitSignals::Attack, Entity);
            }
        }
    }
    else if (Dist > BreakOffRange && !StateFrag.SwitchingState)
    {
        // While the cooldown is running, only abort beyond the dead band - that is
        // the case the hysteresis was meant for.
        StateFrag.SwitchingState = true;
        GoAfterTarget();
    }
}

void UPauseStateProcessor::ClientExecute(FMassEntityManager& EntityManager, FMassExecutionContext& Context, 
    FMassAIStateFragment& StateFrag, const FMassAITargetFragment& TargetFrag, 
    const FMassCombatStatsFragment& Stats, const FMassEntityHandle Entity, const int32 EntityIdx, AActor* Actor)
{
    if (StateFrag.SwitchingStateClient)
    {
        StateFrag.SwitchingStateClient = false;
    }


    // Pause tag, the move command did not strip Pause and ApplyAttackStopLogic will freeze it. ===

    ApplyAttackStopLogic(Context, Stats, TargetFrag, Entity, EntityIdx);

    StateFrag.StateTimerClient += ExecutionInterval;
    
    const auto TransformList = Context.GetFragmentView<FTransformFragment>();
    const FTransform& Transform = TransformList[EntityIdx].GetTransform();
    const auto CharList = Context.GetFragmentView<FMassAgentCharacteristicsFragment>();
    const FMassAgentCharacteristicsFragment& CharFrag = CharList[EntityIdx];

    bool bIsTargetActive = RTSUnitUtils::IsEntityUsable(EntityManager, TargetFrag.TargetEntity);
    const bool bIsFriendlyActive = RTSUnitUtils::IsEntityUsable(EntityManager, TargetFrag.FriendlyTargetEntity);
    auto MoveTargetList = Context.GetMutableFragmentView<FMassMoveTargetFragment>();
    FMassMoveTargetFragment& MoveTarget = MoveTargetList[EntityIdx];

    if (bIsFriendlyActive && !RTSUnitUtils::IsWithinFollowThreshold(EntityManager, Entity, TargetFrag, &CharFrag, Transform.GetLocation(), MoveTarget, EntityManager.GetWorld(), FollowAcceptanceMultiplier))
    {
        if (!StateFrag.SwitchingStateClient)
        {
            StateFrag.SwitchingStateClient = true;
            StateFrag.StateTimerClient = 0.f;
            auto& Defer = Context.Defer();

            RTSUnitUtils::ResolvePlaceholderAfterCombat(StateFrag, Actor);

            if (StateFrag.CanAttack && StateFrag.IsInitialized)
            {
                Defer.AddTag<FMassStateDetectTag>(Entity);
            }
            Defer.RemoveTag<FMassStatePauseTag>(Entity);
            Defer.AddTag<FMassStateIdleTag>(Entity);
        }
        return;
    }

    // Server parity (see ServerExecute): a target with Health <= 0 counts as lost. On the client
    // the corpse entity stays active (TargetEntity is deliberately never reset on the client), so
    // IsEntityActive() is not enough here - otherwise the unit stands a full PauseDuration in front of the corpse.
    // Same pattern as UAttackStateProcessor::ClientExecute.
    FMassCombatStatsFragment* TgtStatsPtr = bIsTargetActive ? EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(TargetFrag.TargetEntity) : nullptr;
    const bool bIsTargetDead = TgtStatsPtr && TgtStatsPtr->Health <= 0.f;

    if (bIsTargetDead)
    {
        if (!StateFrag.SwitchingStateClient)
        {
            StateFrag.SwitchingStateClient = true;
            StateFrag.StateTimerClient = 0.f;

            RTSUnitUtils::ResolvePlaceholderAfterCombat(StateFrag, Actor);

            auto& Defer = Context.Defer();
            if (StateFrag.CanAttack && StateFrag.IsInitialized)
            {
                Defer.AddTag<FMassStateDetectTag>(Entity);
            }
            Defer.RemoveTag<FMassStatePauseTag>(Entity);
            Defer.AddTag<FMassStateIdleTag>(Entity);
        }
        return;
    }

    // Same trap as in the server path: the guard is computed at the start of the function, deferred
    // commands lie in between. Check again before the foreign access, otherwise
    // CurrentArchetype asserts (MassEntityManager.cpp:2367).
    bIsTargetActive = bIsTargetActive && RTSUnitUtils::IsEntityUsable(EntityManager, TargetFrag.TargetEntity);

    FMassAgentCharacteristicsFragment* TargetCharFrag = bIsTargetActive ? EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(TargetFrag.TargetEntity) : nullptr;
    FTransformFragment* TargetTransformFrag = bIsTargetActive ? EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetFrag.TargetEntity) : nullptr;
    const FTransform* TargetTransform = TargetTransformFrag ? &TargetTransformFrag->GetTransform() : nullptr;

    const float Dist = FVector::Dist2D(Transform.GetLocation(), TargetFrag.LastKnownLocation);
    
    const float CombinedRadii = RTSUnitUtils::GetCombinedRadii(CharFrag, Transform, TargetCharFrag, TargetTransform, TargetFrag.LastKnownLocation);
    const float AttackRange = Stats.AttackRange + CombinedRadii;

    const bool bBehindTerrain = bIsTargetActive
        && URTSLineOfSightSubsystem::IsTargetHidden(EntityManager.GetWorld(), Entity, CharFrag, Stats, Transform.GetLocation(), TargetFrag.LastKnownLocation, TargetCharFrag);

    if (bIsTargetActive)
    {
        // While the server still holds the unit in combat, the client does not re-chase on its own distance check.
        if ((Dist <= AttackRange && !bBehindTerrain) || RTSUnitUtils::ClientServerHoldsCombat(EntityManager, Entity, Actor))
        {
            if (StateFrag.StateTimerClient >= Stats.PauseDuration)
            {
                if (!StateFrag.SwitchingStateClient)
                {
                    StateFrag.SwitchingStateClient = true;
                    StateFrag.StateTimerClient = 0.f;
                    auto PredictionList = Context.GetMutableFragmentView<FMassClientPredictionFragment>();
                    if (PredictionList.Num() > 0 && PredictionList.IsValidIndex(EntityIdx))
                    {
                        if (!Stats.bCanMoveWhileAttacking)
                        {
                            FMassClientPredictionFragment& Pred = PredictionList[EntityIdx];
                            Pred.Location = TargetFrag.LastKnownLocation;
                            Pred.PredDesiredSpeed = 0.f;
                            Pred.bHasData = true;
                            Pred.PredSource = 12; // [PredDiag]
                        }
                    }
                    Context.Defer().RemoveTag<FMassStatePauseTag>(Entity);
                    Context.Defer().AddTag<FMassStateAttackTag>(Entity);
                }
            }
        }
        else if (Dist > AttackRange + 150.f || bBehindTerrain)
        {
            if (!StateFrag.SwitchingStateClient)
            {
                StateFrag.SwitchingStateClient = true;
                StateFrag.StateTimerClient = 0.f;
                auto& Defer = Context.Defer();
                auto PredictionList = Context.GetMutableFragmentView<FMassClientPredictionFragment>();
                if (PredictionList.Num() > 0 && PredictionList.IsValidIndex(EntityIdx))
                {
                    FMassClientPredictionFragment& Pred = PredictionList[EntityIdx];
                    if (const FMassMoveTargetFragment* MoveTargetFrag = EntityManager.GetFragmentDataPtr<FMassMoveTargetFragment>(Entity))
                    {
                        Pred.Location = MoveTargetFrag->Center;
                    }
                    else
                    {
                        Pred.Location = TargetFrag.LastKnownLocation;
                    }
                    Pred.PredDesiredSpeed = Stats.RunSpeed;
                    Pred.bHasData = true;
                    Pred.PredSource = 13; // [PredDiag]
                }
                if (StateFrag.CanAttack && StateFrag.IsInitialized)
                {
                    Defer.AddTag<FMassStateDetectTag>(Entity);
                }
                Defer.RemoveTag<FMassStatePauseTag>(Entity);
                
                if (Stats.bCanMoveWhileAttacking)
                {
                    Defer.AddTag<FMassStateRunTag>(Entity);
                }
                else
                {
                    Defer.AddTag<FMassStateChaseTag>(Entity);
                }
            }
        }
    }
    else
    {
        if (!StateFrag.SwitchingStateClient)
        {
            StateFrag.SwitchingStateClient = true;
            StateFrag.StateTimerClient = 0.f;
            auto& Defer = Context.Defer();
            auto PredictionList = Context.GetMutableFragmentView<FMassClientPredictionFragment>();
            if (PredictionList.Num() > 0 && PredictionList.IsValidIndex(EntityIdx))
            {
                FMassClientPredictionFragment& Pred = PredictionList[EntityIdx];
                if (StateFrag.PlaceholderSignal == UnitSignals::Run)
                {
                    if (const FMassMoveTargetFragment* MoveTargetFrag = EntityManager.GetFragmentDataPtr<FMassMoveTargetFragment>(Entity))
                    {
                        Pred.Location = MoveTargetFrag->Center;
                    }
                    Pred.PredDesiredSpeed = Stats.RunSpeed;
                }
                else
                {
                    Pred.Location = Transform.GetLocation();
                    Pred.PredDesiredSpeed = 0.f;
                }
                Pred.bHasData = true;
                Pred.PredSource = 14; // [PredDiag]
            }
            
            Defer.RemoveTag<FMassStatePauseTag>(Entity);
            
            if (StateFrag.PlaceholderSignal == UnitSignals::Run)
                Defer.AddTag<FMassStateRunTag>(Entity);
            else
                Defer.AddTag<FMassStateIdleTag>(Entity);
        }
    }
}

void UPauseStateProcessor::ApplyAttackStopLogic(FMassExecutionContext& Context, 
    const FMassCombatStatsFragment& Stats, const FMassAITargetFragment& TargetFrag, 
    const FMassEntityHandle Entity, const int32 EntityIdx)
{
    if (!Stats.bCanMoveWhileAttacking)
    {
        auto VelocityList = Context.GetMutableFragmentView<FMassVelocityFragment>();
        auto ForceList = Context.GetMutableFragmentView<FMassForceFragment>();
        auto PredictionList = Context.GetMutableFragmentView<FMassClientPredictionFragment>();
        auto MoveTargetList = Context.GetMutableFragmentView<FMassMoveTargetFragment>();
        const auto TransformList = Context.GetFragmentView<FTransformFragment>();

        if (VelocityList.IsValidIndex(EntityIdx)) VelocityList[EntityIdx].Value *= 0.1f;
        if (ForceList.IsValidIndex(EntityIdx)) ForceList[EntityIdx].Value = FVector::ZeroVector;

        if (PredictionList.Num() > 0 && PredictionList.IsValidIndex(EntityIdx))
        {
            FMassClientPredictionFragment& Pred = PredictionList[EntityIdx];
            Pred.Location = TransformList[EntityIdx].GetTransform().GetLocation();
            Pred.PredDesiredSpeed = 0.f;
            Pred.bHasData = true;
            Pred.PredSource = 15; // [PredDiag]
        }
    }
}

// float UPauseStateProcessor::GetCombinedRadii...

void UPauseStateProcessor::OnProjectileSignalReceived(FName SignalName, const TArray<FMassEntityHandle>& Entities)
{
	if (!EntitySubsystem) return;
	
	UWorld* World = EntitySubsystem->GetWorld();
	if (!World || World->GetNetMode() != NM_Client) return; // FIX: spawn on the client only (server spawns via UnitBase)

	// Protection against multiple instances: only one spawn per entity per frame
	static TMap<FMassEntityHandle, uint64> LastSpawnFramePerEntity;
	const uint64 CurrentFrame = GFrameCounter;

	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
	for (const FMassEntityHandle& Entity : Entities)
	{
		if (EntityManager.IsEntityValid(Entity))
		{
			if (uint64* LastFrame = LastSpawnFramePerEntity.Find(Entity))
			{
				if (*LastFrame == CurrentFrame) continue; // Already spawned in this frame
			}
			LastSpawnFramePerEntity.Add(Entity, CurrentFrame);

			ExecuteProjectileSpawn(EntityManager, Entity);
		}
	}

	// Clean up old entries
	if (LastSpawnFramePerEntity.Num() > 2000)
	{
		for (auto It = LastSpawnFramePerEntity.CreateIterator(); It; ++It)
		{
			if (It.Value() < CurrentFrame) It.RemoveCurrent();
		}
	}
}

void UPauseStateProcessor::ExecuteProjectileSpawn(FMassEntityManager& EntityManager, const FMassEntityHandle Entity)
{
    // 1. Fetch data from fragments
    const FTransformFragment* TF = EntityManager.GetFragmentDataPtr<FTransformFragment>(Entity);
    const FMassAgentCharacteristicsFragment* AC = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(Entity);
    FMassActorFragment* AF = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
    const FMassAITargetFragment* TargetF = EntityManager.GetFragmentDataPtr<FMassAITargetFragment>(Entity);
    const FMassCombatStatsFragment* StatsF = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(Entity);

    if (!TF || !AC || !AF || !TargetF || !StatsF) return;

    AUnitBase* UnitActor = Cast<AUnitBase>(AF->GetMutable());
    if (!UnitActor) return;
    // AirGroundAttackMode can pick another class / spawn point per target - same choice as the server.
    FVector ShotSpawnOffset = FVector::ZeroVector;
    const TSubclassOf<AProjectile> ShotClass = UnitActor->GetProjectileClassForCurrentTarget(ShotSpawnOffset);
    if (!ShotClass) return;

    UWorld* World = UnitActor->GetWorld();
    if (!World) return;
    UProjectileVisualManager* VisualManager = World->GetSubsystem<UProjectileVisualManager>();
    if (!VisualManager) return;

    const AProjectile* ProjCDO = VisualManager->GetProjectileCDO(ShotClass);
    if (!ProjCDO) return;

    // 2. Position: use the actor logic directly for the muzzle point
    FVector SpawnLocation = UnitActor->GetProjectileSpawnLocation(ShotSpawnOffset);
    
    FTransform BaseSpawnXf = TF->GetTransform();
    BaseSpawnXf.SetLocation(SpawnLocation);

    const FVector BaseSpawnPos = SpawnLocation;
    
    // 3. Multi-shot logic from CDO (twin projectiles / homing salvos)
    int32 HomingCount = ProjCDO->HomingMissleCount;
    int32 BaseCount = (HomingCount > 0) ? HomingCount : 1;
    TArray<FVector> SpawnPositions;

    if (ProjCDO->TwinProjectileDistance >= 10.f)
    {
        FVector DirToTarget = (TargetF->LastKnownLocation - BaseSpawnPos).GetSafeNormal2D();
        FVector RightVector = UnitActor->GetTwinProjectileRight(ProjCDO, DirToTarget);
        FVector RightOffset = RightVector * ProjCDO->TwinProjectileDistance;
        SpawnPositions.Add(BaseSpawnPos - RightOffset);
        SpawnPositions.Add(BaseSpawnPos + RightOffset);
    }
    else
    {
        SpawnPositions.Add(BaseSpawnPos);
    }

    // 4. Final spawn via VisualManager
    float ProjectileSpeed = (UnitActor->Attributes && UnitActor->Attributes->GetProjectileSpeed() > 0.f) ? UnitActor->Attributes->GetProjectileSpeed() : ProjCDO->MovementSpeed;

    for (const FVector& Pos : SpawnPositions)
    {
        for (int32 i = 0; i < BaseCount; ++i)
        {
            FTransform FinalSpawnXf = BaseSpawnXf;
            FinalSpawnXf.SetLocation(Pos);
            
            FVector TargetLoc = TargetF->LastKnownLocation;
            FVector Direction = (TargetLoc - Pos).GetSafeNormal();
            float InitialAngle = 0.f;
            float RotSpeed = ProjCDO->HomingRotationSpeed;
            float MaxRadius = ProjCDO->HomingMaxSpiralRadius;
            float FinalSpeed = ProjectileSpeed;

            if (HomingCount > 0)
            {
                // Direction jitter for a fan-shaped start (identical to the server)
                if (BaseCount > 1)
                {
                    float JitterAngle = (360.0f / BaseCount) * i;
                    FVector Right, Up;
                    Direction.FindBestAxisVectors(Right, Up);
                    Direction = (Direction + (Right * FMath::Cos(FMath::DegreesToRadians(JitterAngle)) + Up * FMath::Sin(FMath::DegreesToRadians(JitterAngle))) * 0.1f).GetSafeNormal();
                }
                InitialAngle = FMath::RandRange(0.f, 360.f);
                RotSpeed *= FMath::RandRange(0.9f, 1.4f);
                if (FMath::RandBool()) RotSpeed *= -1.f;
                MaxRadius *= FMath::RandRange(0.8f, 1.2f);
                FinalSpeed += FMath::RandRange(-ProjCDO->HomingSpeedVariation, ProjCDO->HomingSpeedVariation);
            }
            else
            {
                InitialAngle = (HomingCount > 1) ? (360.0f / BaseCount) * i : 0.f;
            }

            if (!Direction.IsNearlyZero()) FinalSpawnXf.SetRotation(FQuat(Direction.Rotation()));

            bool bFinalFollowTarget = ProjCDO->FollowTarget;
            if (HomingCount > 0) bFinalFollowTarget = true; // FIX: enforce consistency with the server

            VisualManager->SpawnMassProjectile(
                ShotClass,
                FinalSpawnXf,
                UnitActor, nullptr,
                TargetLoc,
                Entity,
                TargetF->TargetEntity,
                FinalSpeed,
                StatsF->TeamId,
                bFinalFollowTarget, // FIX: this makes bIsHoming TRUE in the fragment
                InitialAngle,
                RotSpeed,
                MaxRadius,
                ProjCDO->HomingInterpSpeed,
                nullptr, // No deferral needed here since we are in the signal handler (game thread)
                UnitActor->ProjectileScale,
                -1.f, // Use CDO damage via lazy init
                -1,    // Use CDO MaxPiercedTargets via lazy init (FIX!)
                true   // bIsPredicted
            );
        }
    }
}
