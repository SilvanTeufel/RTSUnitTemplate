// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/States/RunStateProcessor.h"
#include "Core/RTSLog.h"

#include "MassExecutionContext.h"
#include "MassSignalSubsystem.h"
#include "MassCommonFragments.h"
#include "MassMovementFragments.h"
#include "MassNavigationFragments.h"
#include "Mass/UnitMassTag.h"
#include "Mass/UnitNavigationFragments.h"  // only for the stall diagnostic
#include "NavigationSystem.h"
#include "NavigationData.h"
#include "Core/RTSUnitUtils.h"
#include "Mass/Signals/MySignals.h"
#include "Characters/Unit/UnitBase.h"
#include "Mass/States/CombatPlaceholder.h"
#include "Async/Async.h"
#include "NavigationSystem.h"
#include "NavMesh/RecastNavMesh.h"
#include "NavAreas/NavArea_Obstacle.h"
#include "ProfilingDebugging/CsvProfiler.h"

URunStateProcessor::URunStateProcessor(): EntityQuery()
{
    ExecutionFlags = (int32)EProcessorExecutionFlags::Server | (int32)EProcessorExecutionFlags::Client | (int32)EProcessorExecutionFlags::Standalone;
    ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::Behavior;
    ProcessingPhase = EMassProcessingPhase::PostPhysics;
    bAutoRegisterWithProcessingPhases = true;
    // This processor randomly accesses fragments of OTHER entities (TargetEntity /
    // FriendlyTargetEntity), which is outside the per-chunk safety contract of a parallel
    // ForEachEntityChunk: the IsEntityActive/IsEntityBuilt check and the GetFragmentDataPtr
    // that follows are not atomic, so another thread can move the target to a different
    // archetype in between (assert "CurrentArchetype", MassEntityManager.cpp:2367).
    // Attack/Chase/PauseStateProcessor do the same cross-entity reads and are game-thread
    // for exactly this reason - keep this one consistent with them.
    bRequiresGameThreadExecution = true;
}

void URunStateProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
    EntityQuery.Initialize(EntityManager);
    
 EntityQuery.AddTagRequirement<FMassStateRunTag>(EMassFragmentPresence::All); // Optionally check tag on the client
    
	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);       // Read current position
	EntityQuery.AddRequirement<FMassMoveTargetFragment>(EMassFragmentAccess::ReadWrite); // Read target data, stopping requires write
    EntityQuery.AddRequirement<FMassClientPredictionFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
    EntityQuery.AddRequirement<FMassVelocityFragment>(EMassFragmentAccess::ReadWrite);
    EntityQuery.AddRequirement<FMassAIStateFragment>(EMassFragmentAccess::ReadWrite);
    EntityQuery.AddRequirement<FMassAITargetFragment>(EMassFragmentAccess::ReadOnly);
   	EntityQuery.AddRequirement<FMassCombatStatsFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadWrite);
    // Only for the stall diagnostic: does a navigation path exist at all?
    EntityQuery.AddRequirement<FUnitNavigationPathFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);

    EntityQuery.AddTagRequirement<FMassStateGoToBuildTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateBuildTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateGoToRepairTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateRepairTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateGoToBaseTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateGoToResourceExtractionTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateResourceExtractionTag>(EMassFragmentPresence::None);
    
    EntityQuery.AddTagRequirement<FMassStateCastingTag>(EMassFragmentPresence::None);
	EntityQuery.AddTagRequirement<FMassStateDeadTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassIsEffectAreaTag>(EMassFragmentPresence::None);
    
    EntityQuery.AddTagRequirement<FMassRotateToMouseTag>(EMassFragmentPresence::None);
	EntityQuery.RegisterWithProcessor(*this);
}

void URunStateProcessor::InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager)
{
	Super::InitializeInternal(Owner, EntityManager);
	SignalSubsystem = UWorld::GetSubsystem<UMassSignalSubsystem>(Owner.GetWorld());
}

void URunStateProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{

	// See mass_scopes: makes this processor visible as column Exclusive/URunStateProcessor in the CSV.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(URunStateProcessor);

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

static TAutoConsoleVariable<int32> CVarRTS_RunSettleLog(
    TEXT("RTS.RunSettleLog"), 0,
    TEXT("1 = log every crowd-settle arrival ([RunSettle], server and client)."));

namespace
{
    // How long after a run command the rule "close to target AND velocity zero -> Idle" does NOT
    // apply. In the first tick of a command every unit still stands (it accelerates first) - with a
    // target below VelocityDistanceCheck, Run then immediately switched to Idle, but the movement kept
    // going: the unit glided to the target without run animation (measured 04.11.2026 on the EdgeDancer,
    // command over 150 uu: state Idle at up to 360 uu/s). For units that are really stuck the
    // rule still applies after the grace period, plus the progress watchdog (RunStallTimeout).
    // 1 s rather than tight: the path search runs asynchronously, at low frame rate the unit was
    // still standing after 0.7 s and fell to Idle despite the grace period.
    constexpr float RunVelocityIdleGraceSeconds = 1.0f;
}

void URunStateProcessor::ExecuteClient(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
    UWorld* World = Context.GetWorld();
    if (!World)
    {
        return;
    }

    // On client, only check for arrival and switch to Idle locally by adjusting tags via deferred commands.
    EntityQuery.ForEachEntityChunk(Context,
        [this, World, &EntityManager](FMassExecutionContext& ChunkContext)
    {
        const int32 NumEntities = ChunkContext.GetNumEntities();
        auto StateList = ChunkContext.GetMutableFragmentView<FMassAIStateFragment>();
        const auto TransformList = ChunkContext.GetFragmentView<FTransformFragment>();
        auto MoveTargetList = ChunkContext.GetMutableFragmentView<FMassMoveTargetFragment>();
        auto PredictionList = ChunkContext.GetMutableFragmentView<FMassClientPredictionFragment>();
        const bool bHasPredList = PredictionList.Num() > 0;
        auto VelocityList = ChunkContext.GetMutableFragmentView<FMassVelocityFragment>();
        const auto StatsList = ChunkContext.GetFragmentView<FMassCombatStatsFragment>();
        const auto TargetList = ChunkContext.GetFragmentView<FMassAITargetFragment>();
        auto ActorList = ChunkContext.GetMutableFragmentView<FMassActorFragment>();

        for (int32 i = 0; i < NumEntities; ++i)
        {
            const FMassEntityHandle Entity = ChunkContext.GetEntity(i);
            FMassAIStateFragment& StateFrag = StateList[i];
            FMassMoveTargetFragment& MoveTarget = MoveTargetList[i];
            const FMassCombatStatsFragment& Stats = StatsList[i];
            const FMassAITargetFragment& TargetFrag = TargetList[i];


            if (StateFrag.SwitchingStateClient)
            {
                StateFrag.SwitchingStateClient = false;
            }

            // If already dead, do not modify any tags on client
            if (DoesEntityHaveTag(EntityManager, Entity, FMassStateDeadTag::StaticStruct()))
            {
                continue;
            }
            // If health is zero or below, mark as dead and skip further processing
            if (Stats.Health <= 0.f)
            {
                auto& Defer = ChunkContext.Defer();
                Defer.AddTag<FMassStateDeadTag>(Entity);
                continue;
            }

            const FTransform& CurrentMassTransform = TransformList[i].GetTransform();
            const FVector CurrentLocation = CurrentMassTransform.GetLocation();
            
            if (StateFrag.HoldPosition)
            {
                if (!StateFrag.SwitchingStateClient)
                {
                    StateFrag.StoredLocation = CurrentLocation;
                    // Hold stops on the spot: without this the unit rolled on with its old velocity (measured
                    // ~0.9 s / 130 uu after the hold) and the animation showed running all that time.
                    VelocityList[i].Value = FVector::ZeroVector;

                    if (bHasPredList)
                    {
                        FMassClientPredictionFragment& Pred = PredictionList[i];
                        Pred.Location = StateFrag.StoredLocation;
                        Pred.PredDesiredSpeed = Stats.RunSpeed;
                        Pred.PredAcceptanceRadius = 100.f;
                        Pred.bHasData = true;
                        Pred.PredSource = 16; // [PredDiag]
                    }
                    
                    SwitchToIdleState(EntityManager, ChunkContext, Entity, StateFrag, ActorList[i].GetMutable());
                }
                continue;
            }
            
            // A unit with a FRESH client prediction (bHasData) must measure "arrival" against its COMMANDED target
            // (Pred.Location), NOT the replicated MoveTarget.Center. The latter can be stale (the new target hasn't
            // round-tripped through the server yet — and with replication off it NEVER updates), so the unit standing
            // near the OLD MoveTarget.Center is falsely flagged "arrived" right after a command -> SwitchToIdleState
            // resets Pred.Location to the current position -> the mover's convergence check clears bHasData -> the
            // prediction is destroyed before it can drive movement. Using Pred.Location breaks that cycle.
            const bool bClientPredicting = bHasPredList && PredictionList[i].bHasData;
            FVector FinalDestination = bClientPredicting ? PredictionList[i].Location : MoveTarget.Center;
            float AcceptanceRadius = bClientPredicting
                ? FMath::Max(PredictionList[i].PredAcceptanceRadius, MoveTarget.SlackRadius)
                : MoveTarget.SlackRadius;

            // Progress watchdog - the same as in the server branch, which the client lacked so far.
            //
            // The client only knew TWO exits from Run: "close enough to target" or "close enough
            // AND velocity zero". If a collision holds the unit FAR from the target,
            // neither applies - the RunTag stays forever, the run animation keeps
            // playing, and the unit never moves again. Exactly that happens when switching
            // between PatrolRandom and PatrolIdle when two units collide.
            //
            // Progress means CLOSER TO THE TARGET, not "moved somehow": a unit wiggling back and forth
            // in front of an obstacle shifts every tick and would constantly reset a
            // distance-travelled timer.
            if (RunStallTimeout > 0.f)
            {
                const float DistToTarget = FVector::Dist2D(CurrentLocation, FinalDestination);

                if (FVector::Dist2D(StateFrag.BestTargetRefDestination, FinalDestination) > 250.f)
                {
                    // New target - the old best mark is meaningless.
                    StateFrag.BestTargetRefDestination = FinalDestination;
                    StateFrag.BestTargetDistance = DistToTarget;
                    StateFrag.LastProgressLocation = CurrentLocation;
                    StateFrag.NoProgressTimer = 0.f;
                }
                // Net displacement also counts as progress - as in the server branch (08.10.). Measured: 36
                // client triggers with offset 1200-4800, i.e. units on a detour. The watchdog
                // deleted their prediction and set them to Idle - afterwards the server corrected them (snaps).
                else if (DistToTarget < StateFrag.BestTargetDistance - RunStallProgressDistance
                    || FVector::Dist2D(CurrentLocation, StateFrag.LastProgressLocation) > 400.f)
                {
                    StateFrag.BestTargetDistance = FMath::Min(StateFrag.BestTargetDistance, DistToTarget);
                    StateFrag.LastProgressLocation = CurrentLocation;
                    StateFrag.NoProgressTimer = 0.f;
                }
                else
                {
                    StateFrag.NoProgressTimer += ExecutionInterval;
                    // Crowd settle: close to the goal and no longer getting closer counts as arrived. In a group
                    // the neighbours keep the unit from its own point and push it around, so neither the radius
                    // nor "speed ~0" fires and it ran on the spot for 1-2 s (measured most on Vector).
                    const bool bClientRunUpPast = !bHasPredList || PredictionList[i].CommandPredictTime < 0.f
                        || (World->GetTimeSeconds() - PredictionList[i].CommandPredictTime) >= RunVelocityIdleGraceSeconds;
                    if (bClientRunUpPast && DistToTarget <= VelocityDistanceCheck && RunSettleSeconds > 0.f && StateFrag.NoProgressTimer >= RunSettleSeconds
                        && !StateFrag.SwitchingStateClient)
                    {
                        StateFrag.NoProgressTimer = 0.f;
                        if (bHasPredList)
                        {
                            PredictionList[i].bHasData = false;
                        }
                        VelocityList[i].Value = FVector::ZeroVector;
                        SwitchToIdleState(EntityManager, ChunkContext, Entity, StateFrag, ActorList[i].GetMutable());
                        continue;
                    }
                    if (StateFrag.NoProgressTimer >= RunStallTimeout && !StateFrag.SwitchingStateClient)
                    {

                        StateFrag.NoProgressTimer = 0.f;
                        StateFrag.BestTargetDistance = TNumericLimits<float>::Max();
                        StateFrag.LastProgressLocation = CurrentLocation;

                        // The prediction has to go too. In UnitMovementProcessor it overrides
                        // the server target - if it stays, the unit immediately runs against the same
                        // unreachable point again and gets stuck again.
                        if (bHasPredList)
                        {
                            PredictionList[i].bHasData = false;
                        }
                        VelocityList[i].Value = FVector::ZeroVector;
                        SwitchToIdleState(EntityManager, ChunkContext, Entity, StateFrag, ActorList[i].GetMutable());
                        continue;
                    }
                }
            }

            // Only arrival check on client (skip if following a unit)
            const bool bHasFriendly = EntityManager.IsEntityValid(TargetFrag.FriendlyTargetEntity);
         
            // Ramp-up: shortly after the command "standing" does not count as "arrived" (RunVelocityIdleGraceSeconds).
            const bool bRunUpPast = !bHasPredList || PredictionList[i].CommandPredictTime < 0.f
                || (World->GetTimeSeconds() - PredictionList[i].CommandPredictTime) >= RunVelocityIdleGraceSeconds;
            if (FVector::Dist2D(CurrentLocation, FinalDestination) <= AcceptanceRadius || 
                (bRunUpPast && FVector::Dist2D(CurrentLocation, FinalDestination) <= VelocityDistanceCheck && VelocityList[i].Value.IsNearlyZero(VelocityToIdle)))
            {
                if (!StateFrag.SwitchingStateClient)
                {
                    VelocityList[i].Value = FVector::ZeroVector;
                    SwitchToIdleState(EntityManager, ChunkContext, Entity, StateFrag, ActorList[i].GetMutable());
                }
                continue;
            }

            const bool bHasDetectTag = DoesEntityHaveTag(EntityManager, Entity, FMassStateDetectTag::StaticStruct());

            if (bHasDetectTag && (!bHasFriendly || RTSUnitUtils::FollowerMayEngage(EntityManager, TargetFrag, CurrentLocation)))
            {
                const bool bIsTargetActive = EntityManager.IsEntityActive(TargetFrag.TargetEntity) && EntityManager.IsEntityBuilt(TargetFrag.TargetEntity);
                if (TargetFrag.bHasValidTarget && bIsTargetActive)
                {
                    if (!Stats.bCanMoveWhileAttacking)
                    {
                        if (!StateFrag.SwitchingStateClient)
                        {
                            SwitchToChaseState(EntityManager, ChunkContext, Entity, StateFrag);
                        }
                        continue;
                    }
                    else
                    {
                        // For bCanMoveWhileAttacking units, we check if they should switch to Pause (start attacking)
                        const float DistSq = FVector::DistSquared2D(CurrentLocation, TargetFrag.LastKnownLocation);

                        const FMassAgentCharacteristicsFragment* CharFrag = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(Entity);
                        const bool bIsEnemyActive = EntityManager.IsEntityActive(TargetFrag.TargetEntity) && EntityManager.IsEntityBuilt(TargetFrag.TargetEntity);
                        const FMassAgentCharacteristicsFragment* TargetCharFrag = bIsEnemyActive ? EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(TargetFrag.TargetEntity) : nullptr;
                        const FTransformFragment* TargetTransformFrag = bIsEnemyActive ? EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetFrag.TargetEntity) : nullptr;
                        const FTransform* TargetTransform = TargetTransformFrag ? &TargetTransformFrag->GetTransform() : nullptr;

                        const float CombinedRadii = CharFrag ? RTSUnitUtils::GetCombinedRadii(*CharFrag, CurrentMassTransform, TargetCharFrag, TargetTransform, TargetFrag.LastKnownLocation) : 0.f;
                        const float EffectiveAttackRange = Stats.AttackRange + CombinedRadii;
                        const float AttackRangeSq = FMath::Square(EffectiveAttackRange);

                        if (DistSq <= AttackRangeSq)
                        {
                            if (!StateFrag.SwitchingStateClient)
                            {
                                SwitchToPauseState(EntityManager, ChunkContext, Entity, StateFrag);
                            }
                            continue;
                        }
                    }
                }
            }
        }
    });
}

void URunStateProcessor::ExecuteServer(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	UWorld* World = Context.GetWorld(); // Use Context to get World
    if (!World) return;

    if (!SignalSubsystem) return;
    
    EntityQuery.ForEachEntityChunk(Context,

        [this, World, &EntityManager](FMassExecutionContext& ChunkContext)
    {
        const int32 NumEntities = ChunkContext.GetNumEntities();
        auto StateList = ChunkContext.GetMutableFragmentView<FMassAIStateFragment>(); // Keep mutable if State needs updates
        const auto TransformList = ChunkContext.GetFragmentView<FTransformFragment>();
        auto MoveTargetList = ChunkContext.GetMutableFragmentView<FMassMoveTargetFragment>(); // Mutable for Update/Stop
        auto VelocityList = ChunkContext.GetMutableFragmentView<FMassVelocityFragment>();
        // Diagnostic + new search instead of Idle when standing still (RunStall)
        const auto NavPathList = ChunkContext.GetMutableFragmentView<FUnitNavigationPathFragment>();
        const bool bHasNavPathFrag = NavPathList.Num() > 0;
        const auto TargetList = ChunkContext.GetFragmentView<FMassAITargetFragment>();
        const auto StatsList = ChunkContext.GetFragmentView<FMassCombatStatsFragment>();
        const auto CharList = ChunkContext.GetFragmentView<FMassAgentCharacteristicsFragment>();
        auto ActorList = ChunkContext.GetMutableFragmentView<FMassActorFragment>();
            
        for (int32 i = 0; i < NumEntities; ++i)
        {
            const FMassEntityHandle Entity = ChunkContext.GetEntity(i);
            if (!DoesEntityHaveTag(EntityManager, Entity, FMassStateRunTag::StaticStruct()))
            {
                continue;
            }

            FMassAIStateFragment& StateFrag = StateList[i]; // Keep reference if State needs updates
            FMassMoveTargetFragment& MoveTarget = MoveTargetList[i]; // Mutable for Update/Stop
            const FMassAITargetFragment& TargetFrag = TargetList[i];
            const FMassCombatStatsFragment& Stats = StatsList[i];
            const FMassAgentCharacteristicsFragment& CharFrag = CharList[i];
            
            const FTransform& CurrentMassTransform = TransformList[i].GetTransform();
            const FVector CurrentLocation = CurrentMassTransform.GetLocation();

            // Recalculate follow position if moving and following
          const bool bIsFriendlyActiveServer = EntityManager.IsEntityActive(TargetFrag.FriendlyTargetEntity) && EntityManager.IsEntityBuilt(TargetFrag.FriendlyTargetEntity);
            /*
            if (bIsFriendlyActiveServer)
            {
                FVector FriendlyLoc = TargetFrag.LastKnownFriendlyLocation;
                if (const FTransformFragment* FriendlyXform = EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetFrag.FriendlyTargetEntity))
                {
                    FriendlyLoc = FriendlyXform->GetTransform().GetLocation();
                }

                FVector DesiredPos = RTSUnitUtils::CalculateFollowPosition(EntityManager, Entity, TargetFrag, &CharFrag, CurrentLocation, FriendlyLoc, World);
                UpdateMoveTarget(MoveTarget, DesiredPos, Stats.RunSpeed, World);
            }
            */
            if (bIsFriendlyActiveServer)
            {
                // On the server LastKnownFriendlyLocation is only set once (when the follow target is
                // assigned) and is NOT kept up to date while the friendly moves. Read the live transform
                // of the friendly entity so the follow position tracks its current position.
                FVector FriendlyLoc = TargetFrag.LastKnownFriendlyLocation;
                if (const FTransformFragment* FriendlyXform = EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetFrag.FriendlyTargetEntity))
                {
                    FriendlyLoc = FriendlyXform->GetTransform().GetLocation();
                }
                StateFrag.StoredLocation = RTSUnitUtils::CalculateFollowPosition(EntityManager, Entity, TargetFrag, &CharFrag, CurrentLocation, FriendlyLoc, World);
            }
            
            if (StateFrag.HoldPosition)
            {
                StateFrag.StoredLocation = CurrentLocation;
                StopMovement(MoveTargetList[i], World);
                // See the client branch: stop at once instead of rolling out with the old velocity.
                VelocityList[i].Value = FVector::ZeroVector;
                SwitchToIdleState(EntityManager, ChunkContext, Entity, StateFrag, ActorList[i].GetMutable());
                continue;
            }
            
            const FVector FinalDestination = MoveTarget.Center;
            const float AcceptanceRadius = MoveTarget.SlackRadius; //150.f;

            StateFrag.StateTimer += ExecutionInterval;

            // A run command to an UNREACHABLE point had no exit so far: both
            // Idle conditions further below require closeness to the target. If the unit stands still
            // far away - blocked path, target behind impassable terrain, or the attack point snapped to a
            // cliff edge (see AttackWaypointInwardPull in the
            // RuleBasedDecider) - the distance is large AND the velocity zero, so
            // neither applies. The RunTag stayed forever: the run animation
            // plays, the unit never moves again. Hence a progress watchdog here,
            // and BEFORE all exit branches so no continue can skip it.
            if (RunStallTimeout > 0.f)
            {
                // PROGRESS MEANS CLOSER TO THE TARGET, not "moved somehow" - the same bug
                // that was already in the ChaseStateProcessor. A unit wiggling back and forth in front of an
                // obstacle shifts by more than the threshold every tick and thus kept resetting the
                // timer; the watchdog could never trigger.
                const float DistToDest = FVector::Dist2D(CurrentLocation, FinalDestination);

                // New target? Then the old best mark is meaningless - start over instead of
                // wrongly reporting a standstill (see BestTargetRefDestination).
                if (FVector::Dist2D(StateFrag.BestTargetRefDestination, FinalDestination) > 250.f)
                {
                    StateFrag.BestTargetRefDestination = FinalDestination;
                    StateFrag.BestTargetDistance = DistToDest;
                    StateFrag.LastProgressLocation = CurrentLocation;
                    StateFrag.NoProgressTimer = 0.f;
                    if (bHasNavPathFrag) { NavPathList[i].StallRepathCount = 0; }
                }
                // Second kind of progress (08.10.): a detour moves away from the target in straight line for a while.
                // Measured: a unit with Vel 788, 19 path points and 1199 travelled was set to Idle as a
                // standstill. Whoever moves this far net is not wiggling - wiggling stays far below.
                else if (DistToDest < StateFrag.BestTargetDistance - RunStallProgressDistance
                    || FVector::Dist2D(CurrentLocation, StateFrag.LastProgressLocation) > 400.f)
                {
                    StateFrag.BestTargetDistance = FMath::Min(StateFrag.BestTargetDistance, DistToDest);
                    StateFrag.LastProgressLocation = CurrentLocation;
                    StateFrag.NoProgressTimer = 0.f;
                    if (bHasNavPathFrag) { NavPathList[i].StallRepathCount = 0; }
                }
                else
                {
                    StateFrag.NoProgressTimer += ExecutionInterval;
                    // Crowd settle (see the client branch): near the goal, no longer closing in, no path search.
                    if (DistToDest <= VelocityDistanceCheck && RunSettleSeconds > 0.f && StateFrag.NoProgressTimer >= RunSettleSeconds
                        && (World->GetTimeSeconds() - MoveTarget.GetCurrentActionStartTime()) >= RunVelocityIdleGraceSeconds
                        && !(bHasNavPathFrag && NavPathList[i].bIsPathfindingInProgress))
                    {
                        StateFrag.NoProgressTimer = 0.f;
                        StopMovement(MoveTarget, World);
                        VelocityList[i].Value = FVector::ZeroVector;
                        SwitchToIdleState(EntityManager, ChunkContext, Entity, StateFrag, ActorList[i].GetMutable());
                        continue;
                    }
                    if (StateFrag.NoProgressTimer >= RunStallTimeout)
                    {
                        // Same triage as for [ChaseStall]: separates "no command" from
                        // "command there, but blocked" from "moves without progress", and
                        // shows the navigation situation too.
                        int32 PathPoints = -1, PathIndex = -1, SearchesStraight = -1;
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
                                    NextWP = FVector::Dist2D(CurrentLocation, PointList[Nav.CurrentPathPointIndex].Location);
                                }
                            }
                            else { PathPoints = 0; }
                        }
                        UE_LOG(LogRTSMass, Warning,
                            TEXT("[RunStall] Team=%d bei (%.0f, %.0f) DistZiel=%.0f SollTempo=%.0f Versatz=%.0f Pfadpunkte=%d Index=%d NaechsterWP=%.0f Sucht=%d"),
                            Stats.TeamId, CurrentLocation.X, CurrentLocation.Y, DistToDest,
                            MoveTarget.DesiredSpeed.Get(),
                            FVector::Dist2D(CurrentLocation, StateFrag.LastProgressLocation),
                            PathPoints, PathIndex, NextWP, SearchesStraight);

                        // Replan first, then give up (08.10.): a reachable target with a path that snags on an
                        // edge ended in Idle here - the unit stood until the next command.
                        // Two fresh searches from the current position (with safe advancing); only if it
                        // still makes no headway afterwards does it count as unreachable.
                        if (bHasNavPathFrag && NavPathList[i].StallRepathCount < 2)
                        {
                            FUnitNavigationPathFragment& Nav = NavPathList[i];
                            ++Nav.StallRepathCount;
                            if (!Nav.bIsPathfindingInProgress)
                            {
                                Nav.ResetPath();
                                Nav.bAutoRepath = true;
                            }
                            StateFrag.NoProgressTimer = 0.f;
                            StateFrag.BestTargetDistance = DistToDest;
                            StateFrag.LastProgressLocation = CurrentLocation;
                        }
                        else
                        {
                            if (bHasNavPathFrag) { NavPathList[i].StallRepathCount = 0; }
                            StateFrag.NoProgressTimer = 0.f;
                            StateFrag.BestTargetDistance = TNumericLimits<float>::Max();
                            StateFrag.LastProgressLocation = CurrentLocation;
                            StateFrag.StoredLocation = CurrentLocation;
                            VelocityList[i].Value = FVector::ZeroVector;
                            StopMovement(MoveTargetList[i], World);
                            // Idle sets the detect tag again, so the unit can immediately acquire
                            // again and accept new commands instead of staying blocked.
                            SwitchToIdleState(EntityManager, ChunkContext, Entity, StateFrag, ActorList[i].GetMutable());
                            continue;
                        }
                    }
                }
            }

            const bool bIsTargetActive = EntityManager.IsEntityActive(TargetFrag.TargetEntity) && EntityManager.IsEntityBuilt(TargetFrag.TargetEntity);
            
            if (DoesEntityHaveTag(EntityManager,Entity, FMassStateDetectTag::StaticStruct()) && TargetFrag.bHasValidTarget && bIsTargetActive && !Stats.bCanMoveWhileAttacking
                && (!bIsFriendlyActiveServer || RTSUnitUtils::FollowerMayEngage(EntityManager, TargetFrag, CurrentLocation)))
            {
                SwitchToChaseState(EntityManager, ChunkContext, Entity, StateFrag);
                continue;
            }
            else if (FVector::Dist2D(CurrentLocation, FinalDestination) <= AcceptanceRadius || 
                     ((World->GetTimeSeconds() - MoveTarget.GetCurrentActionStartTime()) >= RunVelocityIdleGraceSeconds
                      // During a path search the mover deliberately steers to zero (FIX A in
                      // UnitMovementProcessor) - "standing" then means "waiting for the path", not
                      // "arrived". Otherwise the unit fell to Idle here and kept moving without run animation
                      // once the path arrived.
                      && !(bHasNavPathFrag && NavPathList[i].bIsPathfindingInProgress)
                      && FVector::Dist2D(CurrentLocation, FinalDestination) <= VelocityDistanceCheck && VelocityList[i].Value.IsNearlyZero(VelocityToIdle)))
            {
                // Idle means STANDING - the march target has to go too.
                //
                // Previously the MoveTarget stayed at full speed. The UnitMovementProcessor
                // also moves units in state Idle as long as their MoveTarget carries a speed -
                // so the unit kept gliding to the target in Idle state, without run animation
                // (reported 04.11.2026: "units slide"). The branches for standstill and
                // new search further above also stop the unit here.
                StopMovement(MoveTarget, World);
                VelocityList[i].Value = FVector::ZeroVector;
                SwitchToIdleState(EntityManager, ChunkContext, Entity, StateFrag, ActorList[i].GetMutable());
                continue;
            }
            else if ( DoesEntityHaveTag(EntityManager, Entity, FMassStateDetectTag::StaticStruct()) &&
                    TargetFrag.bHasValidTarget && bIsTargetActive && Stats.bCanMoveWhileAttacking && !bIsFriendlyActiveServer)
            {
                    const float DistSq = FVector::DistSquared2D(CurrentLocation, TargetFrag.LastKnownLocation);
                    
                    const FMassAgentCharacteristicsFragment* TargetCharFragPtr = bIsTargetActive ? EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(TargetFrag.TargetEntity) : nullptr;
                    const FTransformFragment* TargetTransformFrag = bIsTargetActive ? EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetFrag.TargetEntity) : nullptr;
                    const FTransform* TargetTransform = TargetTransformFrag ? &TargetTransformFrag->GetTransform() : nullptr;

                    const float CombinedRadii = RTSUnitUtils::GetCombinedRadii(CharFrag, CurrentMassTransform, TargetCharFragPtr, TargetTransform, TargetFrag.LastKnownLocation);
                    const float EffectiveAttackRange = Stats.AttackRange + CombinedRadii;
                    const float AttackRangeSq = FMath::Square(EffectiveAttackRange);

                    if (DistSq <= AttackRangeSq && !StateFrag.SwitchingState)
                    {
                        SwitchToPauseState(EntityManager, ChunkContext, Entity, StateFrag);
                        continue;
                    }
            }
            
        }
    }); // End ForEachEntityChunk

}

void URunStateProcessor::SwitchToIdleState(FMassEntityManager& EntityManager, FMassExecutionContext& Context, const FMassEntityHandle Entity, FMassAIStateFragment& StateFrag, AActor* UnitActor)
{
    auto& Defer = Context.Defer();

    if (StateFrag.CanAttack && StateFrag.IsInitialized)
    {
        Defer.AddTag<FMassStateDetectTag>(Entity);
    }

    RTSUnitUtils::ResolvePlaceholderAfterCombat(StateFrag, UnitActor, /*bFromCombat*/ false);
    
    if (Context.GetWorld() && Context.GetWorld()->IsNetMode(NM_Client))
    {
        if (FMassClientPredictionFragment* Pred = EntityManager.GetFragmentDataPtr<FMassClientPredictionFragment>(Entity))
        {
            if (const FTransformFragment* TransformFrag = EntityManager.GetFragmentDataPtr<FTransformFragment>(Entity))
            {
                Pred->Location = TransformFrag->GetTransform().GetLocation();
            }
            Pred->PredDesiredSpeed = 0.f;
            Pred->bHasData = true;
            Pred->PredSource = 17; // [PredDiag]
        }
        // Where the client stopped is its idle spot. Otherwise the client's Idle compared against the
        // commanded point (or, without a client command, the spot from before the move) and predicted a run
        // back to it every frame while the server held the unit - running on the spot. Returning to a spot is
        // the server's call; once it really does, its replicated move brings the client along.
        if (const FTransformFragment* IdleXf = EntityManager.GetFragmentDataPtr<FTransformFragment>(Entity))
        {
            StateFrag.StoredLocation = IdleXf->GetTransform().GetLocation();
        }

        StateFrag.SwitchingStateClient = true;
        Defer.RemoveTag<FMassStateRunTag>(Entity);
        Defer.RemoveTag<FMassStateChaseTag>(Entity);
        Defer.RemoveTag<FMassStateAttackTag>(Entity);
        Defer.RemoveTag<FMassStatePauseTag>(Entity);
        Defer.RemoveTag<FMassStatePatrolRandomTag>(Entity);
        Defer.RemoveTag<FMassStatePatrolIdleTag>(Entity);
        Defer.RemoveTag<FMassStateCastingTag>(Entity);
        Defer.RemoveTag<FMassStateIsAttackedTag>(Entity);
        Defer.RemoveTag<FMassStateGoToBaseTag>(Entity);
        Defer.RemoveTag<FMassStateGoToBuildTag>(Entity);
        Defer.RemoveTag<FMassStateBuildTag>(Entity);
        Defer.RemoveTag<FMassStateGoToResourceExtractionTag>(Entity);
        Defer.RemoveTag<FMassStateResourceExtractionTag>(Entity);
        Defer.AddTag<FMassStateIdleTag>(Entity);
    }
    else
    {
        StateFrag.SwitchingState = true;
        if (SignalSubsystem)
        {
            SignalSubsystem->SignalEntityDeferred(Context, UnitSignals::Idle, Entity);
        }
    }
}

void URunStateProcessor::SwitchToChaseState(FMassEntityManager& EntityManager, FMassExecutionContext& Context, const FMassEntityHandle Entity, FMassAIStateFragment& StateFrag)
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
            if (const FMassAITargetFragment* TargetFrag = EntityManager.GetFragmentDataPtr<FMassAITargetFragment>(Entity))
            {
                Pred->Location = TargetFrag->LastKnownLocation;
                if (const FMassCombatStatsFragment* Stats = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(Entity))
                {
                    Pred->PredDesiredSpeed = Stats->RunSpeed;
                }
                Pred->bHasData = true;
                Pred->PredSource = 18; // [PredDiag]
            }
        }
        
        StateFrag.SwitchingStateClient = true;
        Defer.RemoveTag<FMassStateRunTag>(Entity);
        Defer.RemoveTag<FMassStateIdleTag>(Entity);
        Defer.RemoveTag<FMassStateAttackTag>(Entity);
        Defer.RemoveTag<FMassStatePauseTag>(Entity);
        Defer.RemoveTag<FMassStatePatrolRandomTag>(Entity);
        Defer.RemoveTag<FMassStatePatrolIdleTag>(Entity);
        Defer.RemoveTag<FMassStateCastingTag>(Entity);
        Defer.RemoveTag<FMassStateIsAttackedTag>(Entity);
        Defer.RemoveTag<FMassStateGoToBaseTag>(Entity);
        Defer.RemoveTag<FMassStateGoToBuildTag>(Entity);
        Defer.RemoveTag<FMassStateBuildTag>(Entity);
        Defer.RemoveTag<FMassStateGoToResourceExtractionTag>(Entity);
        Defer.RemoveTag<FMassStateResourceExtractionTag>(Entity);
        Defer.AddTag<FMassStateChaseTag>(Entity);
    }
    else
    {
        StateFrag.SwitchingState = true;
        if (SignalSubsystem)
        {
            SignalSubsystem->SignalEntityDeferred(Context, UnitSignals::Chase, Entity);
        }
    }
}

void URunStateProcessor::SwitchToPauseState(FMassEntityManager& EntityManager, FMassExecutionContext& Context, const FMassEntityHandle Entity, FMassAIStateFragment& StateFrag)
{
    if (Context.GetWorld() && Context.GetWorld()->IsNetMode(NM_Client))
    {
        const FMassCombatStatsFragment* Stats = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(Entity);
        if (FMassClientPredictionFragment* Pred = EntityManager.GetFragmentDataPtr<FMassClientPredictionFragment>(Entity))
        {
            if (!Stats || !Stats->bCanMoveWhileAttacking)
            {
                if (const FTransformFragment* TransformFrag = EntityManager.GetFragmentDataPtr<FTransformFragment>(Entity))
                {
                    Pred->Location = TransformFrag->GetTransform().GetLocation();
                }
                Pred->PredDesiredSpeed = 0.f;
                Pred->bHasData = true;
                Pred->PredSource = 19; // [PredDiag]
            }
        }
        
        auto& Defer = Context.Defer();
        StateFrag.SwitchingStateClient = true;
        Defer.RemoveTag<FMassStateRunTag>(Entity);
        Defer.RemoveTag<FMassStateIdleTag>(Entity);
        Defer.RemoveTag<FMassStateChaseTag>(Entity);
        Defer.RemoveTag<FMassStateAttackTag>(Entity);
        Defer.RemoveTag<FMassStatePatrolRandomTag>(Entity);
        Defer.RemoveTag<FMassStatePatrolIdleTag>(Entity);
        Defer.RemoveTag<FMassStateCastingTag>(Entity);
        Defer.RemoveTag<FMassStateIsAttackedTag>(Entity);
        Defer.RemoveTag<FMassStateGoToBaseTag>(Entity);
        Defer.RemoveTag<FMassStateGoToBuildTag>(Entity);
        Defer.RemoveTag<FMassStateBuildTag>(Entity);
        Defer.RemoveTag<FMassStateGoToResourceExtractionTag>(Entity);
        Defer.RemoveTag<FMassStateResourceExtractionTag>(Entity);
        Defer.AddTag<FMassStatePauseTag>(Entity);
    }
    else
    {
        StateFrag.SwitchingState = true;
        if (SignalSubsystem)
        {
            SignalSubsystem->SignalEntityDeferred(Context, UnitSignals::Pause, Entity);
        }
    }
}
