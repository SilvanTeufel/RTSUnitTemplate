// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/States/Worker/GoToResourceExtractionStateProcessor.h"
#include "Core/RTSLog.h"
#include "Components/StaticMeshComponent.h"
#include "Actors/WorkArea.h"
#include "Characters/Unit/WorkingUnitBase.h" // Header for this processor
#include "MassExecutionContext.h"
#include "MassCommonFragments.h"     // For FTransformFragment
#include "MassMovementFragments.h"   // For FMassMoveTargetFragment, FMassVelocityFragment (optional but good practice)
#include "MassSignalSubsystem.h"
#include "Async/Async.h"

// --- Include your specific project Fragments, Tags, and Signals ---
#include "MassActorSubsystem.h"
#include "Mass/UnitMassTag.h"       // Contains State Tags (FMassStateGoToResourceExtractionTag)
#include "Mass/UnitNavigationFragments.h"  // FUnitNavigationPathFragment - only for the stall diagnostics
#include "NavigationSystem.h"
#include "NavigationData.h"
#include "Mass/Signals/MySignals.h"
#include "Characters/Unit/UnitBase.h"
#include "ProfilingDebugging/CsvProfiler.h"


UGoToResourceExtractionStateProcessor::UGoToResourceExtractionStateProcessor(): EntityQuery()
{
    ExecutionFlags = (int32)EProcessorExecutionFlags::Server | (int32)EProcessorExecutionFlags::Client | (int32)EProcessorExecutionFlags::Standalone;
    ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::Behavior;
    ProcessingPhase = EMassProcessingPhase::PostPhysics;
    bAutoRegisterWithProcessingPhases = true;
    bRequiresGameThreadExecution = false;
}

void UGoToResourceExtractionStateProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
    EntityQuery.Initialize(EntityManager);
    EntityQuery.AddTagRequirement<FMassStateGoToResourceExtractionTag>(EMassFragmentPresence::All);

    // Fragments needed:
    EntityQuery.AddRequirement<FMassAITargetFragment>(EMassFragmentAccess::ReadOnly);       // Read TargetEntity, LastKnownLocation, bHasValidTarget
    EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);         // Read current location for distance check
    EntityQuery.AddRequirement<FMassCombatStatsFragment>(EMassFragmentAccess::ReadOnly);    // Read RunSpeed
    EntityQuery.AddRequirement<FMassWorkerStatsFragment>(EMassFragmentAccess::ReadOnly);   // Read ResourceArrivalDistance
    EntityQuery.AddRequirement<FMassMoveTargetFragment>(EMassFragmentAccess::ReadWrite);    // Write new move target / stop movement
    EntityQuery.AddRequirement<FMassAIStateFragment>(EMassFragmentAccess::ReadWrite);
    EntityQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadOnly);
    // Client prediction: filled on the client to anticipate the server stop (Optional so the
    // server query still matches entities that lack it). Actor is read for MovementAcceptanceRadius.
    EntityQuery.AddRequirement<FMassClientPredictionFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
    EntityQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
    // ONLY for diagnostics: the path state is the remaining open question for the
    // GoToResource stalls. Optional, so the query still matches every entity.
    EntityQuery.AddRequirement<FUnitNavigationPathFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
    // EntityQuery.AddRequirement<FMassVelocityFragment>(EMassFragmentAccess::ReadOnly); // Might read velocity to see if stuck? Optional.


    EntityQuery.AddTagRequirement<FMassStateAttackTag>(EMassFragmentPresence::None);     // Dont Execute if this tag is present...
    EntityQuery.AddTagRequirement<FMassStatePauseTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateIsAttackedTag>(EMassFragmentPresence::None);

    EntityQuery.AddTagRequirement<FMassStateGoToBaseTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateResourceExtractionTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateGoToBuildTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateBuildTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassIsEffectAreaTag>(EMassFragmentPresence::None);
    
    EntityQuery.AddTagRequirement<FMassStateAttackTag>(EMassFragmentPresence::None);     // Dont Execute if this tag is present...
    EntityQuery.AddTagRequirement<FMassStatePauseTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateIdleTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateRunTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateCastingTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassIsEffectAreaTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassRotateToMouseTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateIsAttackedTag>(EMassFragmentPresence::None);
    
    EntityQuery.RegisterWithProcessor(*this);
}

void UGoToResourceExtractionStateProcessor::InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager)
{
    Super::InitializeInternal(Owner, EntityManager);
    SignalSubsystem = UWorld::GetSubsystem<UMassSignalSubsystem>(Owner.GetWorld());
}

void UGoToResourceExtractionStateProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{

	// See mass_scopes: makes this processor visible as column Exclusive/UGoToResourceExtractionStateProcessor in the CSV.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UGoToResourceExtractionStateProcessor);

    //QUICK_SCOPE_CYCLE_COUNTER(STAT_UGoToResourceExtractionStateProcessor_Execute);
    //TRACE_CPUPROFILER_EVENT_SCOPE(UGoToResourceExtractionStateProcessor_Execute);
    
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

// CLIENT: prediction only. The previous build re-authored worker state tags here (and self-
// signalled), which fought the bubble's tag re-application without hysteresis and caused the
// documented per-cycle GetUnitState flip / broken animation. That is gone: the bubble is the sole
// tag authority for workers. ResourceAvailable / BuildingAreaAvailable live in the un-replicated
// WorkerStats and are meaningless on the client, so we ignore them and only predict movement
// toward the replicated MoveTarget.Center.
void UGoToResourceExtractionStateProcessor::ExecuteClient(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
    EntityQuery.ForEachEntityChunk(Context,
        [this](FMassExecutionContext& ChunkContext)
    {
        const int32 NumEntities = ChunkContext.GetNumEntities();
        TArrayView<FMassClientPredictionFragment> PredList = ChunkContext.GetMutableFragmentView<FMassClientPredictionFragment>();
        if (PredList.Num() == 0) return;

        const TConstArrayView<FTransformFragment> TransformList = ChunkContext.GetFragmentView<FTransformFragment>();
        const TConstArrayView<FMassMoveTargetFragment> MoveTargetList = ChunkContext.GetFragmentView<FMassMoveTargetFragment>();
        const TConstArrayView<FMassActorFragment> ActorList = ChunkContext.GetFragmentView<FMassActorFragment>();

        for (int32 i = 0; i < NumEntities; ++i)
        {
            const FVector CurrentLocation = TransformList[i].GetTransform().GetLocation();
            const FMassMoveTargetFragment& MoveTarget = MoveTargetList[i];

            float ArrivalDistance = ArrivalDistanceMultiplier * 50.f; // fallback if actor not resolved yet
            if (ActorList.Num() > 0)
            {
                if (const AUnitBase* Unit = Cast<AUnitBase>(ActorList[i].Get()))
                {
                    ArrivalDistance = ArrivalDistanceMultiplier * Unit->MovementAcceptanceRadius;
                }
            }

            PredictWorkerStop(PredList[i], CurrentLocation, MoveTarget.Center, MoveTarget.DesiredSpeed.Get(), ArrivalDistance);
        }
    });
}

void UGoToResourceExtractionStateProcessor::ExecuteServer(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
    UWorld* World = Context.GetWorld(); // Get World via Context
    if (!World) return;

    if (!SignalSubsystem) return;

    // Using deferred signal commands via Context, no manual arrays or AsyncTask dispatch needed

    EntityQuery.ForEachEntityChunk(Context,
        // Capture World for helper functions
        [this, World](FMassExecutionContext& ChunkContext)
    {
        const int32 NumEntities = ChunkContext.GetNumEntities();
        if (NumEntities == 0) return;

        const auto TransformList = ChunkContext.GetFragmentView<FTransformFragment>();
        const auto WorkerStatsList = ChunkContext.GetFragmentView<FMassWorkerStatsFragment>();
        auto MoveTargetList = ChunkContext.GetMutableFragmentView<FMassMoveTargetFragment>();
        const TArrayView<FMassAIStateFragment> AIStateList = ChunkContext.GetMutableFragmentView<FMassAIStateFragment>();
        const auto CharList = ChunkContext.GetFragmentView<FMassAgentCharacteristicsFragment>();
        const auto CombatStatsList = ChunkContext.GetFragmentView<FMassCombatStatsFragment>();
        // Optional - can be empty, so check Num() before every access.
        const auto PathList = ChunkContext.GetFragmentView<FUnitNavigationPathFragment>();
        // Optional: only for the size of the deposit (see arrival calculation below).
        const TConstArrayView<FMassActorFragment> ActorList = ChunkContext.GetFragmentView<FMassActorFragment>();

        for (int32 i = 0; i < NumEntities; ++i)
        {

            const FMassEntityHandle Entity = ChunkContext.GetEntity(i);
            FMassAIStateFragment& AIState = AIStateList[i];
            const FTransform& Transform = TransformList[i].GetTransform();
            const FMassWorkerStatsFragment& WorkerStatsFrag = WorkerStatsList[i];
            const FMassAgentCharacteristicsFragment& CharFrag = CharList[i];
            const FMassCombatStatsFragment& CombatStats = CombatStatsList[i];
            FMassMoveTargetFragment& MoveTarget = MoveTargetList[i];

            AIState.StateTimer += ExecutionInterval;

            // --- 1. Check Target Validity ---

            if (!WorkerStatsFrag.ResourceAvailable)
            {
                // Target is lost or invalid. Signal to go idle or find a new task.
                if (SignalSubsystem)
                {
                    SignalSubsystem->SignalEntityDeferred(ChunkContext, UnitSignals::GoToBase, Entity);
                }
                continue;
            }

            // Not while the site already holds the finished building: Build/GoToBuild send the worker home then, and
            // going back to build here made it shuttle between the two (reported 03.12.2026).
            if (WorkerStatsFrag.BuildingAreaAvailable && !WorkerStatsFrag.BuildingAvailable && !AIState.SwitchingState)
            {
                AIState.SwitchingState = true;

                if (SignalSubsystem)
                {
                    SignalSubsystem->SignalEntityDeferred(ChunkContext, UnitSignals::GoToBuild, Entity);
                }
                continue;
            }

            const float DistanceToTargetCenter = FVector::Dist2D(Transform.GetLocation(), WorkerStatsFrag.ResourcePosition);

            MoveTarget.DistanceToGoal = DistanceToTargetCenter - WorkerStatsFrag.ResourceArrivalDistance; // Update distance

            if (DistanceToTargetCenter <= WorkerStatsFrag.ResourceArrivalDistance && !AIState.SwitchingState)
            {
                AIState.SwitchingState = true;

                // Stop movement and mirror to clients when reaching the resource
                StopMovement(MoveTarget, World);
                // Queue signals thread-safely using the deferred command buffer
                if (SignalSubsystem)
                {
                    SignalSubsystem->SignalEntityDeferred(ChunkContext, UnitSignals::ResourceExtraction, Entity);
                }
                continue;
            }

            // PURE DIAGNOSTICS, no intervention - measure first, then decide.
            // Two things stand out: this processor has NO progress watchdog, and
            // refreshing the move target is commented out (line below). So the target is only
            // set once on entering the state. If the worker gets stuck on the way,
            // nothing gets him out again. After the chase and run fixes `GoToResource` is
            // the largest remaining stall category (36-60 per run).
            {
                const FVector NowSeconds = Transform.GetLocation();
                if (FVector::Dist2D(NowSeconds, AIState.ResStallLocation) > 40.f)
                {
                    AIState.ResStallLocation = NowSeconds;
                    AIState.ResStallTimer = 0.f;
                    AIState.bResStallReported = false;
                }
                else
                {
                    AIState.ResStallTimer += ExecutionInterval;
                    if (AIState.ResStallTimer >= 8.f && !AIState.bResStallReported)
                    {
                        AIState.bResStallReported = true;

                        // The former columns TargetCmdDev / ResPos / Center are DONE and
                        // were removed: the distance between MoveTarget.Center and the resource
                        // is NO error indicator. The server itself clamps Center to the end of the
                        // walkable path (UnitMovementProcessor.cpp:726) - a Center away from the
                        // resource is the normal state. The endless loop that arose from comparing
                        // against it is fixed; the stall count stayed unchanged
                        // (19 and 38 against baseline 19). So the cause is NOT at the target.
                        //
                        // Now the path state is checked - the same signature as in the
                        // chase finding: a degenerate path (2 points = straight line) leads the
                        // unit against geometry without a new search being triggered.
                        //   TargetSpeed == 0     -> there is no move command at all
                        //   Searching == 1       -> stuck in pathfinding (speed is zeroed there)
                        //   PathPoints == 2      -> straight line, no real route
                        //   PathPoints == -1     -> the entity does not have the fragment at all
                        //   NextWP large         -> waypoint unreachable, unit blocked before it
                        int32 PathPoints = -1;
                        int32 PathIndex = -1;
                        int32 SearchesStraight = -1;
                        float NextWP = -1.f;
                        if (PathList.Num() > i)
                        {
                            const FUnitNavigationPathFragment& Nav = PathList[i];
                            SearchesStraight = Nav.bIsPathfindingInProgress ? 1 : 0;
                            PathIndex = Nav.CurrentPathPointIndex;
                            if (Nav.CurrentPath.IsValid())
                            {
                                const TArray<FNavPathPoint>& PointList = Nav.CurrentPath->GetPathPoints();
                                PathPoints = PointList.Num();
                                if (PointList.IsValidIndex(Nav.CurrentPathPointIndex))
                                {
                                    NextWP = FVector::Dist2D(NowSeconds, PointList[Nav.CurrentPathPointIndex].Location);
                                }
                            }
                            else
                            {
                                PathPoints = 0;
                            }
                        }

                        UE_LOG(LogRTSMass, Warning,
                            TEXT("[ResourceStall] bei (%.0f, %.0f) DistRessource=%.0f Ankunftsradius=%.0f SollTempo=%.0f Schaltet=%d Pfadpunkte=%d Index=%d NaechsterWP=%.0f Sucht=%d"),
                            NowSeconds.X, NowSeconds.Y, DistanceToTargetCenter,
                            WorkerStatsFrag.ResourceArrivalDistance,
                            MoveTarget.DesiredSpeed.Get(),
                            AIState.SwitchingState ? 1 : 0,
                            PathPoints, PathIndex, NextWP, SearchesStraight);

                        // --- Intervention: arrival may have become geometrically impossible ---
                        //
                        // Measured over 2 runs, 106 reports: of the 59 cases below 1000
                        // units distance 34 provably stood at the END of their path and 36
                        // directly at their next waypoint; the move command was ALWAYS
                        // active (TargetSpeed never 0) and none was stuck in pathfinding. Median distance
                        // 294 with an arrival radius of 125.
                        //
                        // This is a deadlock between two different arrival criteria:
                        //   UnitMovementProcessor.cpp:488  considers the worker arrived
                        //     as soon as he reaches MoveTarget.Center - and Center is clamped to the end
                        //     of the WALKABLE path (line 726 there). It resets the path
                        //     and does not replan (if/else-if).
                        //   this processor  waits for ResourcePosition +/- ResourceArrivalDistance,
                        //     i.e. for the REAL node.
                        // If the navmesh does not reach within 125 of the node, the two contradict
                        // each other permanently: the mover is done, the state machine waits
                        // forever. The worker stands until the game ends.
                        //
                        // Therefore: if he stands at the path end and the rest is only a known
                        // remaining distance, he counts as arrived. The intervention deliberately sits INSIDE
                        // the standstill branch - so it can only hit workers that already had
                        // 8 seconds without progress, and does not disturb normal operation.
                        const bool bAtPathEnd = (PathPoints <= 0) || (PathIndex >= PathPoints - 1);
                        const float RemainderThreshold = WorkerStatsFrag.ResourceArrivalDistance * StuckArrivalFactor;

                        if (bAtPathEnd && !AIState.SwitchingState
                            && DistanceToTargetCenter <= RemainderThreshold)
                        {
                            AIState.SwitchingState = true;
                            StopMovement(MoveTarget, World);


                            if (SignalSubsystem)
                            {
                                SignalSubsystem->SignalEntityDeferred(ChunkContext, UnitSignals::ResourceExtraction, Entity);
                            }
                            continue;
                        }

                        // The second half (47 of 106, median 1436 units away) deliberately
                        // stays WITHOUT intervention. The picture there is mixed - only 13 at the
                        // path end, 14 with 4-point and 6 with 9-point paths - these are mostly
                        // workers that really are on the way and get blocked, not ones
                        // with impossible arrival. Releasing them here would mean letting them "arrive"
                        // across the map. First measure what blocks them.
                    }
                }
            }

            // Refresh the move target - but ONLY on substantial deviation.
            //
            // The call was commented out here (and still is in GoToBaseStateProcessor),
            // because `UpdateMoveTarget` internally triggers `CreateNewAction`: called every tick
            // it restarts the movement endlessly and the unit never gets going - exactly
            // the bug that left the combat units standing still in chase.
            // Omitting it entirely is also wrong: the target is then only set ONCE on entering,
            // and if the worker is then assigned to another resource, ResourcePosition
            // changes but MoveTarget.Center does not. Measured on 2026-08-14:
            // 8 of 19 stall reports with a move target about 1700 units NEXT TO the
            // resource - the worker walked to the old point and never arrived.
            // The tolerance solves both: it is only re-set if the target really changed.
            // It is checked against the last COMMANDED point, not against MoveTarget.Center.
            //
            // Center is no good as memory here: the server overwrites it itself with the
            // end of the found path (UnitMovementProcessor.cpp:726) as soon as the path ends
            // more than 10 units before the target. For a resource node that is the normal case -
            // it has collision, the path ends before it. Comparing against Center therefore measures the
            // distance to the reachable point, finds it too large again every tick and re-sets the
            // target endlessly. That was the cause of the workers running on the spot:
            // measured on 2026-08-14 [ResourceRetarget] fired for the same resource positions
            // in EVERY frame, because UpdateMoveTarget internally calls CreateNewAction and thus
            // restarts the movement endlessly.
            //
            // Checked against the commanded point, the correction fires exactly when it
            // is meant to: when the worker was assigned to a DIFFERENT resource.
            const bool bTargetChanged =
                FVector::Dist2D(AIState.LastCommandedResourcePosition, WorkerStatsFrag.ResourcePosition) > WorkerRetargetTolerance;

            if (!AIState.SwitchingState && bTargetChanged)
            {
                const FVector PreviousValue = AIState.LastCommandedResourcePosition;

                UpdateMoveTarget(MoveTarget, WorkerStatsFrag.ResourcePosition, CombatStats.RunSpeed, World);
                AIState.LastCommandedResourcePosition = WorkerStatsFrag.ResourcePosition;

                // Second line AFTER the intervention - the first one comes before it and therefore could
                // not show at all whether the correction is even executed. That is exactly where
                // the evaluation in round 88 failed.
            }
        }
    }); // End ForEachEntityChunk


}
