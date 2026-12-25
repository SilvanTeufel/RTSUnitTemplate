// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/States/ChaseStateProcessor.h" // Adjust path
#include "Core/RTSLog.h"
#include "MassExecutionContext.h"
#include "MassEntityManager.h"

// Fragments and tags
#include "MassActorSubsystem.h"
#include "MassCommonFragments.h"
#include "MassMovementFragments.h"
#include "MassNavigationTypes.h"

#include "MassNavigationFragments.h" // Needed for the engine's FMassMoveTargetFragment
#include "MassCommandBuffer.h"      // Needed for FMassDeferredSetCommand, AddFragmentInstance, PushCommand
#include "MassSignalSubsystem.h"
#include "Characters/Unit/UnitBase.h"
#include "Core/RTSUnitUtils.h"
#include "Mass/States/CombatPlaceholder.h"

#include "Mass/UnitMassTag.h"
#include "Mass/UnitNavigationFragments.h"  // FUnitNavigationPathFragment - only for the stall diagnostics
#include "NavigationSystem.h"
#include "NavigationData.h"
#include "Mass/Signals/MySignals.h"
#include "Mass/Replication/RTSWorldCacheSubsystem.h"
#include "Mass/Replication/UnitClientBubbleInfo.h"
#include "MassReplicationFragments.h"
#include "Async/Async.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "Core/RTSLineOfSight.h"


UChaseStateProcessor::UChaseStateProcessor(): EntityQuery()
{
    ExecutionFlags = (int32)EProcessorExecutionFlags::Server | (int32)EProcessorExecutionFlags::Client | (int32)EProcessorExecutionFlags::Standalone;
    ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::Behavior;
    ProcessingPhase = EMassProcessingPhase::PostPhysics;
    bAutoRegisterWithProcessingPhases = true;
    bRequiresGameThreadExecution = true;
}

void UChaseStateProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
    EntityQuery.Initialize(EntityManager);
    EntityQuery.AddTagRequirement<FMassStateChaseTag>(EMassFragmentPresence::All); // Only chase entities

    EntityQuery.AddRequirement<FMassAIStateFragment>(EMassFragmentAccess::ReadWrite); // Change state, read timer
    EntityQuery.AddRequirement<FMassAITargetFragment>(EMassFragmentAccess::ReadOnly); // Read target
    EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly); // Read own position
    EntityQuery.AddRequirement<FMassCombatStatsFragment>(EMassFragmentAccess::ReadOnly); // Read own stats
    EntityQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadOnly);
    EntityQuery.AddRequirement<FMassMoveTargetFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional); // Set move target
    EntityQuery.AddRequirement<FMassVelocityFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional); // Set speed (for stopping)
    EntityQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadWrite);
    EntityQuery.AddRequirement<FMassNetworkIDFragment>(EMassFragmentAccess::ReadOnly);
    EntityQuery.AddRequirement<FMassClientPredictionFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
    // Only for the stall diagnostics: does a navigation path exist at all?
    EntityQuery.AddRequirement<FUnitNavigationPathFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);

    EntityQuery.AddTagRequirement<FMassStateGoToBuildTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateBuildTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateGoToRepairTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateRepairTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateGoToBaseTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateGoToResourceExtractionTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateResourceExtractionTag>(EMassFragmentPresence::None);
    
    EntityQuery.AddTagRequirement<FMassStateCastingTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateAttackTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStatePauseTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateIdleTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassIsEffectAreaTag>(EMassFragmentPresence::None);
    // Optional: FMassActorFragment for rotation or ability checks?

    EntityQuery.AddTagRequirement<FMassRotateToMouseTag>(EMassFragmentPresence::None);
    
    EntityQuery.RegisterWithProcessor(*this);
}

void UChaseStateProcessor::InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager)
{
    Super::InitializeInternal(Owner, EntityManager);
    SignalSubsystem = UWorld::GetSubsystem<UMassSignalSubsystem>(Owner.GetWorld());
}


FVector CalculateChaseOffset(const FMassEntityHandle& Entity, float MinRadius = 100.0f, float MaxRadius = 250.0f)
{
    if (!Entity.IsSet() || MinRadius >= MaxRadius || MinRadius < 0.f)
    {
        return FVector::ZeroVector;
    }

    // Use the entity index to seed our "randomness" deterministically.
    const uint32 Index = Entity.Index;

    // Use parts of the Golden Angle (137.5 degrees) for good angular distribution.
    const float AngleDeg = FMath::Fmod(static_cast<float>(Index) * 137.50776405f, 360.0f);

    // Vary the radius based on the index, ensuring it's within bounds.
    // We use a different multiplier to avoid radius aligning perfectly with angle for sequential indices.
    const float RadiusRange = MaxRadius - MinRadius;
    const float Radius = MinRadius + FMath::Fmod(static_cast<float>(Index) * 61.803398875f, RadiusRange);

    // Convert to radians for Cos/Sin
    const float AngleRad = FMath::DegreesToRadians(AngleDeg);

    // Calculate offset in X/Y plane
    return FVector(Radius * FMath::Cos(AngleRad),
                   Radius * FMath::Sin(AngleRad),
                   0.0f);
}

void UChaseStateProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{

	// See mass_scopes: makes this processor visible as column Exclusive/UChaseStateProcessor in the CSV.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UChaseStateProcessor);

    TimeSinceLastRun += Context.GetDeltaTimeSeconds();
    if (TimeSinceLastRun < ExecutionInterval)
    {
        return; 
    }
    TimeSinceLastRun -= ExecutionInterval;

    if (GetWorld() && GetWorld()->IsNetMode(NM_Client))
    {
        ExecuteClient(EntityManager, Context);
    }
    else
    {
        ExecuteServer(EntityManager, Context);
    }
}

void UChaseStateProcessor::ExecuteClient(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
    UWorld* World = Context.GetWorld();
    if (!World) return;

    EntityQuery.ForEachEntityChunk(Context,
        [this, World, &EntityManager](FMassExecutionContext& ChunkContext)
    {
        const int32 NumEntities = ChunkContext.GetNumEntities();
        const auto StateList = ChunkContext.GetMutableFragmentView<FMassAIStateFragment>();
        const auto TargetList = ChunkContext.GetFragmentView<FMassAITargetFragment>();
        const auto StatsList = ChunkContext.GetFragmentView<FMassCombatStatsFragment>();
        const auto ActorList = ChunkContext.GetMutableFragmentView<FMassActorFragment>();
        const auto NetIDList = ChunkContext.GetFragmentView<FMassNetworkIDFragment>();
        const auto TransformList = ChunkContext.GetFragmentView<FTransformFragment>();
        const auto CharList = ChunkContext.GetFragmentView<FMassAgentCharacteristicsFragment>();
        auto PredictionList = ChunkContext.GetMutableFragmentView<FMassClientPredictionFragment>();
        const bool bHasPrediction = PredictionList.Num() > 0;

        for (int32 i = 0; i < NumEntities; ++i)
        {
            FMassAIStateFragment& StateFrag = StateList[i];
            const FMassAITargetFragment& TargetFrag = TargetList[i];
            const FMassCombatStatsFragment& Stats = StatsList[i];
            const FMassEntityHandle Entity = ChunkContext.GetEntity(i);


            if (StateFrag.SwitchingStateClient)
            {
                StateFrag.SwitchingStateClient = false;
                continue;
            }

            // If already dead, skip any client-side tag manipulation
            if (DoesEntityHaveTag(EntityManager, Entity, FMassStateDeadTag::StaticStruct()))
            {
                continue;
            }

            // If health zero or below, mark dead and skip further changes
            if (Stats.Health <= 0.f)
            {
                auto& Defer = ChunkContext.Defer();
                Defer.AddTag<FMassStateDeadTag>(Entity);
                continue;
            }

            const FTransform& Transform = TransformList[i].GetTransform();
            
            // Case 1: Hold position => switch to Idle locally
            if (StateFrag.HoldPosition)
            {
                if (!StateFrag.SwitchingStateClient)
                {
                    StateFrag.StoredLocation = Transform.GetLocation();
                    StateFrag.PlaceholderSignal = UnitSignals::Idle;

                    SwitchToPlaceholderState(EntityManager, ChunkContext, Entity, StateFrag, ActorList[i].GetMutable());
                }
                continue;
            }

            bool bIsTargetActive = RTSUnitUtils::IsEntityUsable(EntityManager, TargetFrag.TargetEntity);
            const bool bIsFriendlyActive = RTSUnitUtils::IsEntityUsable(EntityManager, TargetFrag.FriendlyTargetEntity);

            if (bIsFriendlyActive && !RTSUnitUtils::FollowerMayEngage(EntityManager, TargetFrag, Transform.GetLocation()))
            {
                if (!StateFrag.SwitchingStateClient)
                {
                    SwitchToPlaceholderState(EntityManager, ChunkContext, Entity, StateFrag, ActorList[i].GetMutable());
                }
                continue;
            }

            if (!bIsTargetActive || (!TargetFrag.bHasValidTarget))
            {
                       
                if (!StateFrag.SwitchingStateClient)
                {
                    SwitchToPlaceholderState(EntityManager, ChunkContext, Entity, StateFrag, ActorList[i].GetMutable());
                }
                continue;
            }

            // Case 3: In range check for local state switch to Pause
            const FMassAgentCharacteristicsFragment& CharFrag = CharList[i];

            if (bIsTargetActive)
            {
                const float DistSq = FVector::DistSquared2D(Transform.GetLocation(), TargetFrag.LastKnownLocation);

                const bool bTgtUsable = RTSUnitUtils::IsEntityUsable(EntityManager, TargetFrag.TargetEntity);
                const FMassAgentCharacteristicsFragment* TargetCharFrag = bTgtUsable ? EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(TargetFrag.TargetEntity) : nullptr;
                const FTransformFragment* TargetTransformFrag = bTgtUsable ? EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetFrag.TargetEntity) : nullptr;
                const FTransform* TargetTransform = TargetTransformFrag ? &TargetTransformFrag->GetTransform() : nullptr;

                const float CombinedRadii = RTSUnitUtils::GetCombinedRadii(CharFrag, Transform, TargetCharFrag, TargetTransform, TargetFrag.LastKnownLocation);
                
                const float Tolerance = 10.f; // Client-Side Prediction Bias
                const float EffectiveAttackRange = Stats.AttackRange + CombinedRadii;
                const float AttackRangeSq = FMath::Square(EffectiveAttackRange + Tolerance);

                // Within 2D range, but terrain in between (target up on the cliff): keep pursuing.
                // Or the server already holds the unit in combat (Attack/Pause) - then the client stops chasing too.
                if ((DistSq <= AttackRangeSq
                    && !URTSLineOfSightSubsystem::IsTargetHidden(World, Entity, CharFrag, Stats, Transform.GetLocation(), TargetFrag.LastKnownLocation, TargetCharFrag))
                    || RTSUnitUtils::ClientServerHoldsCombat(EntityManager, Entity, ActorList[i].GetMutable()))
                {
                    if (!StateFrag.SwitchingStateClient)
                    {
                        StateFrag.SwitchingStateClient = true;
                        StateFrag.StateTimerClient = 0.f;

                        // Manipulate tags locally so the PauseStateProcessor takes over
                        auto& Defer = ChunkContext.Defer();
                        Defer.RemoveTag<FMassStateChaseTag>(Entity);
                        Defer.AddTag<FMassStatePauseTag>(Entity);

                        if (World)
                        {
                            if (URTSWorldCacheSubsystem* Cache = World->GetSubsystem<URTSWorldCacheSubsystem>())
                            {
                                if (AUnitClientBubbleInfo* Bubble = Cache->GetBubble(false))
                                {
                                    if (FUnitReplicationItem* Item = Bubble->Agents.FindItemByNetID(NetIDList[i].NetID))
                                    {
                                        Item->PredictionTimer = 0.f;
                                        Item->bPredictedLatch = false;
                                    }
                                }
                            }
                        }
                    }
                }
                else
                {
                    // Update prediction to chase the target (Prediction Bias)
                    if (bHasPrediction)
                    {
                        FMassClientPredictionFragment& Pred = PredictionList[i];
                        Pred.Location = TargetFrag.LastKnownLocation;
                        Pred.PredDesiredSpeed = Stats.RunSpeed;
                        Pred.bHasData = true;
                        Pred.PredSource = 23; // [PredDiag]
                    }
                }
            }
            else
            {
            }
        }
    });
}

void UChaseStateProcessor::ExecuteServer(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
    UWorld* World = Context.GetWorld(); // Use Context to get World
    if (!World) return;

    if (!SignalSubsystem) return;

    // Using Mass deferred command buffer for thread-safe signaling; no manual PendingSignals array needed.

    EntityQuery.ForEachEntityChunk(Context,
        // Use Mass deferred command buffer via ChunkContext.Defer() for thread-safe signaling.
        // Do NOT access SignalSubsystem directly from worker threads.
        [this, World, &EntityManager](FMassExecutionContext& ChunkContext)
    {
        const int32 NumEntities = ChunkContext.GetNumEntities();
        auto StateList = ChunkContext.GetMutableFragmentView<FMassAIStateFragment>(); // Keep mutable if State needs updates
        const auto TargetList = ChunkContext.GetFragmentView<FMassAITargetFragment>();
        const auto TransformList = ChunkContext.GetFragmentView<FTransformFragment>();
        const auto StatsList = ChunkContext.GetFragmentView<FMassCombatStatsFragment>();
        auto MoveTargetList = ChunkContext.GetMutableFragmentView<FMassMoveTargetFragment>(); // Mutable for Update/Stop
        const bool bHasMoveTarget = MoveTargetList.Num() > 0;
        const auto CharList = ChunkContext.GetFragmentView<FMassAgentCharacteristicsFragment>();
        const auto NavPathList = ChunkContext.GetFragmentView<FUnitNavigationPathFragment>(); // diagnostics only
        const bool bHasNavPathFrag = NavPathList.Num() > 0;

            
        for (int32 i = 0; i < NumEntities; ++i)
        {
            FMassAIStateFragment& StateFrag = StateList[i]; // Keep reference if State needs updates
            const FMassAITargetFragment& TargetFrag = TargetList[i];
            const FTransform& Transform = TransformList[i].GetTransform();
            const FMassCombatStatsFragment& Stats = StatsList[i];
            const FMassAgentCharacteristicsFragment& CharFrag = CharList[i];
            const FMassEntityHandle Entity = ChunkContext.GetEntity(i);

            // --- Target Lost ---
            StateFrag.StateTimer += ExecutionInterval;

            if (!Stats.bUseProjectile) // && TargetFrag.bHasValidTarget
            {
                if (SignalSubsystem)
                {
                    SignalSubsystem->SignalEntityDeferred(ChunkContext, UnitSignals::UseRangedAbilitys, Entity);
                }
            }

            // Release a stuck SwitchingState - BEFORE every exit from this
            // loop. The call used to sit further down, behind the "target lost" branch,
            // which sets the flag itself and then exits via continue: a unit that lost its
            // target set the flag, skipped the watchdog, entered the same branch on the next
            // tick and thus stood motionless in Chase for the rest of its life
            // - measured 160 s without a single change of position. The watchdog could not
            // save exactly the units it was built for.
            RTSUnitUtils::TickSwitchingStateWatchdog(StateFrag, ExecutionInterval);

            if (StateFrag.HoldPosition)
            {
                StateFrag.StoredLocation = Transform.GetLocation();
                StateFrag.SwitchingState = true;

                if (bHasMoveTarget)
                {
                    StopMovement(MoveTargetList[i], World);
                }

                if (SignalSubsystem)
                {
                    SignalSubsystem->SignalEntityDeferred(ChunkContext, UnitSignals::Idle, Entity);
                }
                continue;
            }
            
            bool bIsTargetActive = RTSUnitUtils::IsEntityUsable(EntityManager, TargetFrag.TargetEntity);
            const bool bIsFriendlyActive = RTSUnitUtils::IsEntityUsable(EntityManager, TargetFrag.FriendlyTargetEntity);

            // Progress watchdog - the same gap the RunStateProcessor had, just one
            // level further: Chase exits when the target is an ally (below) or dead or
            // invalid. But if a unit pursues a LIVING, merely unreachable target,
            // bIsTargetActive is true, no exit applies, and it runs endlessly without arriving.
            // Exactly this happens here constantly: a melee fighter (range 200) chases a
            // ranged fighter (range 900) that fires while retreating - the target stays permanently
            // valid and is never reached. Therefore check BEFORE all exit branches.
            // Values deliberately identical to the RunStall watchdog (6 s / 25 units).
            {
                // PROGRESS MEANS CLOSER TO THE TARGET, not "moved somehow".
                // The first version measured the unit's raw displacement against
                // LastProgressLocation. That is exactly what made it fail: a unit that wriggles back and forth
                // in front of the enemy moves more than the threshold every tick
                // and thus keeps resetting the timer - the watchdog could never
                // trigger. Measured on 2026-08-14: Chase accounted for by far the largest
                // share of "running on the spot" reports, and the same unit was reported
                // again and again at the same spot.
                const float ChaseStallTimeout = 6.f;
                const float ChaseStallProgressDistance = 25.f;
                const FVector ChaseNow = Transform.GetLocation();
                const float DistToTarget = FVector::Dist2D(ChaseNow, TargetFrag.LastKnownLocation);

                // Target change (different enemy, or the target jumped far)? Then the
                // old best mark is meaningless - start over instead of wrongly reporting a standstill.
                // An enemy moving normally stays within the tolerance
                // and is still correctly counted as "no progress".
                if (FVector::Dist2D(StateFrag.BestTargetRefDestination, TargetFrag.LastKnownLocation) > 1000.f)
                {
                    StateFrag.BestTargetRefDestination = TargetFrag.LastKnownLocation;
                    StateFrag.BestTargetDistance = DistToTarget;
                    StateFrag.LastProgressLocation = ChaseNow;
                    StateFrag.NoProgressTimer = 0.f;
                }
                else if (DistToTarget < StateFrag.BestTargetDistance - ChaseStallProgressDistance)
                {
                    StateFrag.BestTargetDistance = DistToTarget;
                    StateFrag.BestTargetRefDestination = TargetFrag.LastKnownLocation;
                    StateFrag.LastProgressLocation = ChaseNow;
                    StateFrag.NoProgressTimer = 0.f;
                }
                else
                {
                    StateFrag.NoProgressTimer += ExecutionInterval;
                    if (StateFrag.NoProgressTimer >= ChaseStallTimeout)
                    {
                        // TRIAGE: the three suspects can be separated here in ONE line.
                        //   DesiredSpeed == 0        -> the move order was never set
                        //   DesiredSpeed > 0, v ~ 0  -> order there, but blocked (collision/separation/nav)
                        //   v > 0, no progress       -> it moves, but runs in circles/back and forth
                        // Also: distance move target <-> enemy. If they diverge, the order
                        // does not point at the enemy at all.
                        const float Tempo = FVector::Dist2D(ChaseNow, StateFrag.LastProgressLocation);
                        const float TargetSpeed = bHasMoveTarget ? MoveTargetList[i].DesiredSpeed.Get() : -1.f;
                        const float TargetDev = bHasMoveTarget
                            ? FVector::Dist2D(MoveTargetList[i].Center, TargetFrag.LastKnownLocation) : -1.f;

                        // Navigation situation: separates "no path found" from "path there, movement
                        // is not executed". -1 means: the entity lacks the fragment altogether.
                        int32 PathPoints = -1;
                        int32 PathIndex = -1;
                        int32 SearchesStraight = -1;
                        float NextWP = -1.f;
                        if (bHasNavPathFrag)
                        {
                            const FUnitNavigationPathFragment& Nav = NavPathList[i];
                            SearchesStraight = Nav.bIsPathfindingInProgress ? 1 : 0;
                            PathIndex = Nav.CurrentPathPointIndex;
                            if (Nav.CurrentPath.IsValid())
                            {
                                const TArray<FNavPathPoint>& PointList = Nav.CurrentPath->GetPathPoints();
                                PathPoints = PointList.Num();
                                if (PointList.IsValidIndex(Nav.CurrentPathPointIndex))
                                {
                                    NextWP = FVector::Dist2D(ChaseNow, PointList[Nav.CurrentPathPointIndex].Location);
                                }
                            }
                            else
                            {
                                PathPoints = 0;
                            }
                        }


                        StateFrag.NoProgressTimer = 0.f;
                        StateFrag.BestTargetDistance = TNumericLimits<float>::Max();
                        StateFrag.LastProgressLocation = ChaseNow;
                        StateFrag.StoredLocation = ChaseNow;
                        StateFrag.SwitchingState = true;
                        if (bHasMoveTarget)
                        {
                            StopMovement(MoveTargetList[i], World);
                        }
                        if (SignalSubsystem)
                        {
                            SignalSubsystem->SignalEntityDeferred(ChunkContext, UnitSignals::Idle, Entity);
                        }
                        continue;
                    }
                }
            }

            // Following units may hunt until the leash to the leader breaks (FollowerMayEngage, with hysteresis).
            if (bIsFriendlyActive && !RTSUnitUtils::FollowerMayEngage(EntityManager, TargetFrag, Transform.GetLocation()))
            {
                StateFrag.StoredLocation = Transform.GetLocation();
                StateFrag.SwitchingState = true;

                if (bHasMoveTarget)
                {
                    StopMovement(MoveTargetList[i], World);
                }

                if (SignalSubsystem)
                {
                    SignalSubsystem->SignalEntityDeferred(ChunkContext, UnitSignals::Idle, Entity);
                }
                continue;
            }

            if (!bIsTargetActive || (!TargetFrag.bHasValidTarget && !StateFrag.SwitchingState))
            {
                // Queue signal instead of sending directly
                if (bHasMoveTarget)
                {
                    // Fallback to current location if StoredLocation is zero
                    FVector FinalTarget = StateFrag.StoredLocation.IsNearlyZero() ? Transform.GetLocation() : StateFrag.StoredLocation;
                    UpdateMoveTarget(
                     MoveTargetList[i],
                     FinalTarget,
                     Stats.RunSpeed,
                     World);
                }
                
                StateFrag.SwitchingState = true;
                if (SignalSubsystem)
                {
                    SignalSubsystem->SignalEntityDeferred(ChunkContext, UnitSignals::SetUnitStatePlaceholder, Entity);
                }
                continue;
            }

            // (The watchdog now runs further up, before the exit branches.)

            // --- Distance Check ---

            const FMassAgentCharacteristicsFragment* TargetCharFrag = RTSUnitUtils::IsEntityUsable(EntityManager, TargetFrag.TargetEntity) ? EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(TargetFrag.TargetEntity) : nullptr;
            const FTransformFragment* TargetTransformFrag = RTSUnitUtils::IsEntityUsable(EntityManager, TargetFrag.TargetEntity) ? EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetFrag.TargetEntity) : nullptr;
            const FTransform* TargetTransform = TargetTransformFrag ? &TargetTransformFrag->GetTransform() : nullptr;

            // Living target = its current position is the last known one. Without this,
            // the unit pursued a frozen point, considered itself arrived there
            // and stayed in Chase; detailed reasoning in
            // UPauseStateProcessor::ServerExecute.
            if (TargetTransform)
            {
                const_cast<FMassAITargetFragment&>(TargetFrag).LastKnownLocation = TargetTransform->GetLocation();
            }

            const float DistSq = FVector::DistSquared2D(Transform.GetLocation(), TargetFrag.LastKnownLocation);

            const float CombinedRadii = RTSUnitUtils::GetCombinedRadii(CharFrag, Transform, TargetCharFrag, TargetTransform, TargetFrag.LastKnownLocation);
            const float EffectiveAttackRange = Stats.AttackRange + CombinedRadii;

            // Chase deliberately stops SLIGHTLY INSIDE the range, not exactly on its edge.
            //
            // Previously the arrival threshold here was exactly EffectiveAttackRange - and
            // UPauseStateProcessor sends the unit off again as soon as Dist > EffectiveAttackRange.
            // These are complementary thresholds WITHOUT a dead band: a unit coming to rest exactly on the edge
            // flips between Chase and Pause on every jitter of the distance.
            // Since both opponents move, Dist constantly fluctuates around this point - exactly the
            // visible "trembling" when two units meet.
            //
            // The solution belongs on THIS side: the pause threshold must not be softened
            // (with BreakOffRange there the opposite bug arose earlier - units parked
            // permanently at a distance, see the comment in PauseStateProcessor). Whoever approaches closer
            // than necessary, on the other hand, creates a clean dead band: Chase stops at 0.9 * range,
            // Pause only takes hold from 1.0 * range - nothing happens in between.
            const float ArrivalRange = EffectiveAttackRange * FMath::Clamp(ChaseArrivalRangeFactor, 0.1f, 1.f);
            const float AttackRangeSq = FMath::Square(ArrivalRange);

            // --- In Attack Range ---
            // Within 2D range, but terrain in between (target up on the cliff): keep pursuing, the path leads
            // up the slope - see RTSUnitUtils::IsTargetBehindTerrain. Direct-fire ranged units also need
            // line of sight (landscape, buildings) - URTSLineOfSightSubsystem.
            if (DistSq <= AttackRangeSq && !StateFrag.SwitchingState
                && !URTSLineOfSightSubsystem::IsTargetHidden(World, Entity, CharFrag, Stats, Transform.GetLocation(), TargetFrag.LastKnownLocation, TargetCharFrag))
            {
                if (bHasMoveTarget)
                {
                    StopMovement(MoveTargetList[i], World);
                }
                
                if (SignalSubsystem)
                {
                    SignalSubsystem->SignalEntityDeferred(ChunkContext, UnitSignals::Pause, Entity);
                }
                StateFrag.SwitchingState = true;
                continue;
            }
            
           FVector TargetLocation = TargetFrag.LastKnownLocation;

           const FMassAgentCharacteristicsFragment* TargetCharFragPtr = RTSUnitUtils::IsEntityUsable(EntityManager, TargetFrag.TargetEntity) ? EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(TargetFrag.TargetEntity) : nullptr;
           if (TargetCharFragPtr  && !Stats.bCanMoveWhileAttacking) //  && !Stats.bCanMoveWhileAttacking
           {
               TargetLocation.Z = TargetCharFragPtr->LastGroundLocation;
           }

           if (bHasMoveTarget)
           {
               UpdateMoveTarget(MoveTargetList[i], TargetLocation, Stats.RunSpeed, World);
           }
        }
    }); // End ForEachEntityChunk
}

void UChaseStateProcessor::SwitchToPlaceholderState(FMassEntityManager& EntityManager, FMassExecutionContext& Context, const FMassEntityHandle Entity, FMassAIStateFragment& StateFrag, AActor* UnitActor)
{
    auto& Defer = Context.Defer();

    if (StateFrag.CanAttack && StateFrag.IsInitialized)
    {
        Defer.AddTag<FMassStateDetectTag>(Entity);
    }
    
    if (Context.GetWorld() && Context.GetWorld()->IsNetMode(NM_Client))
    {
        if (FMassClientPredictionFragment* Pred = EntityManager.GetFragmentDataPtr<FMassClientPredictionFragment>(Entity))
        {
            // The prediction IS the client's local move target: UUnitMovementProcessor steers to Pred.Location
            // and URunStateProcessor::ExecuteClient measures ARRIVAL against it while bHasData is set. Pinning it
            // to the current transform means "stop here" - correct only for a placeholder that does NOT move.
            // With PlaceholderSignal == Run we add FMassStateRunTag below, so the pin would make the unit measure
            // its distance to ITSELF, "arrive" on the very next Run tick and fall back to Idle where it stands.
            //
            // Resume target for a Run placeholder = StateFrag.StoredLocation - exactly what ExecuteServer resumes
            // to on this same lost-target branch, so client and server converge. Do NOT reuse the incoming
            // Pred.Location: the chase loop above overwrites it with TargetFrag.LastKnownLocation every tick, so
            // it points at the enemy we just lost, not at the commanded destination.
            if (StateFrag.PlaceholderSignal == UnitSignals::Run)
            {
                FVector ResumeLocation = StateFrag.StoredLocation;
                if (ResumeLocation.IsNearlyZero())
                {
                    // A Run placeholder mirrored from the replicated actor state never sets StoredLocation on the
                    // client - fall back to the replicated server target, as UPauseStateProcessor::ClientExecute
                    // does for its own Run placeholder.
                    if (const FMassMoveTargetFragment* MoveTargetFrag = EntityManager.GetFragmentDataPtr<FMassMoveTargetFragment>(Entity))
                    {
                        ResumeLocation = MoveTargetFrag->Center;
                    }
                }

                if (!ResumeLocation.IsNearlyZero())
                {
                    Pred->Location = ResumeLocation;
                    if (const FMassCombatStatsFragment* StatsPtr = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(Entity))
                    {
                        Pred->PredDesiredSpeed = StatsPtr->RunSpeed;
                    }
                    Pred->bHasData = true;
                    Pred->PredSource = 24; // [PredDiag]
                }
                else if (const FTransformFragment* TF = EntityManager.GetFragmentDataPtr<FTransformFragment>(Entity))
                {
                    // Nothing sane to resume to - keep the stop-here behaviour rather than steer to world origin.
                    Pred->Location = TF->GetTransform().GetLocation();
                    Pred->PredDesiredSpeed = 0.f;
                    Pred->bHasData = true;
                    Pred->PredSource = 25; // [PredDiag]
                }
            }
            else
            {
                if (const FTransformFragment* TF = EntityManager.GetFragmentDataPtr<FTransformFragment>(Entity))
                {
                    Pred->Location = TF->GetTransform().GetLocation();
                }
                Pred->PredDesiredSpeed = 0.f;
                Pred->bHasData = true;
                Pred->PredSource = 26; // [PredDiag]
            }
        }

        StateFrag.SwitchingStateClient = true;
        
        // --- PRECISE TAG MANAGEMENT ---
        // Only remove tags that definitely do NOT match the target state
        if (StateFrag.PlaceholderSignal != UnitSignals::Run) Defer.RemoveTag<FMassStateRunTag>(Entity);
        if (StateFrag.PlaceholderSignal != UnitSignals::PatrolRandom) Defer.RemoveTag<FMassStatePatrolRandomTag>(Entity);
        if (StateFrag.PlaceholderSignal != UnitSignals::PatrolIdle) Defer.RemoveTag<FMassStatePatrolIdleTag>(Entity);
        if (StateFrag.PlaceholderSignal != UnitSignals::Idle) Defer.RemoveTag<FMassStateIdleTag>(Entity);

        // These tags can always be removed, since they do not serve as placeholders
        Defer.RemoveTag<FMassStateChaseTag>(Entity);
        Defer.RemoveTag<FMassStateAttackTag>(Entity);
        Defer.RemoveTag<FMassStatePauseTag>(Entity);
        Defer.RemoveTag<FMassStateCastingTag>(Entity);
        Defer.RemoveTag<FMassStateIsAttackedTag>(Entity);
        Defer.RemoveTag<FMassStateGoToBaseTag>(Entity);
        Defer.RemoveTag<FMassStateGoToBuildTag>(Entity);
        Defer.RemoveTag<FMassStateBuildTag>(Entity);
        Defer.RemoveTag<FMassStateGoToResourceExtractionTag>(Entity);
        Defer.RemoveTag<FMassStateResourceExtractionTag>(Entity);

        // Prediction: set the correct placeholder tag based on the signal
        if (StateFrag.PlaceholderSignal == UnitSignals::PatrolRandom)
        {
            Defer.AddTag<FMassStatePatrolRandomTag>(Entity);
        }
        else if (StateFrag.PlaceholderSignal == UnitSignals::PatrolIdle)
        {
            Defer.AddTag<FMassStatePatrolIdleTag>(Entity);
        }
        else if (StateFrag.PlaceholderSignal == UnitSignals::Run)
        {
            Defer.AddTag<FMassStateRunTag>(Entity);
        }
        else
        {
            Defer.AddTag<FMassStateIdleTag>(Entity);
        }
        
        // Local actor synchronisation (UnitStatePlaceholder)
        if (AUnitBase* UnitBase = Cast<AUnitBase>(UnitActor))
        {
            if (StateFrag.PlaceholderSignal == UnitSignals::PatrolRandom) UnitBase->UnitStatePlaceholder = UnitData::Patrol;
            else if (StateFrag.PlaceholderSignal == UnitSignals::PatrolIdle) UnitBase->UnitStatePlaceholder = UnitData::PatrolIdle;
            else if (StateFrag.PlaceholderSignal == UnitSignals::Run) UnitBase->UnitStatePlaceholder = UnitData::Run;
            else UnitBase->UnitStatePlaceholder = UnitData::Idle;
        }
    }
    else
    {
        StateFrag.SwitchingState = true;
        if (SignalSubsystem)
        {
            SignalSubsystem->SignalEntityDeferred(Context, UnitSignals::SetUnitStatePlaceholder, Entity);
        }
    }
}

// void UChaseStateProcessor::CalculateRadii...
