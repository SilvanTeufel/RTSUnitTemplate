// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/States/MainStateProcessor.h"
#include "Core/RTSLog.h"

#include "MassExecutionContext.h"
#include "MassSignalSubsystem.h"
#include "Mass/UnitMassTag.h"
#include "Mass/UnitNavigationFragments.h"  // only for the stall diagnostic
#include "NavigationSystem.h"  // only for the stall diagnostic: is the unit on the navmesh?
#include "Mass/Signals/MySignals.h"
#include "Async/Async.h"
#include "Characters/Unit/UnitBase.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "ProfilingDebugging/CsvProfiler.h"

UMainStateProcessor::UMainStateProcessor(): EntityQuery()
{
    ExecutionFlags = (int32)EProcessorExecutionFlags::Server | (int32)EProcessorExecutionFlags::Client | (int32)EProcessorExecutionFlags::Standalone;
    ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::Behavior;
    ProcessingPhase = EMassProcessingPhase::PostPhysics;
    bAutoRegisterWithProcessingPhases = true;
    bRequiresGameThreadExecution = false;
}

void UMainStateProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
    EntityQuery.Initialize(EntityManager);

    EntityQuery.AddRequirement<FMassAIStateFragment>(EMassFragmentAccess::ReadWrite); // Change state, read timer
    EntityQuery.AddRequirement<FMassCombatStatsFragment>(EMassFragmentAccess::ReadWrite); // Read/write own stats
    EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
    EntityQuery.AddRequirement<FEffectAreaImpactFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
    // Only for the [Stall] diagnostic: target speed, remaining distance and path state. Optional, so the
    // query hits the same entities as before - a required entry would silently
    // restrict the processor to a subset of the units.
    EntityQuery.AddRequirement<FMassMoveTargetFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
    EntityQuery.AddRequirement<FUnitNavigationPathFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
    EntityQuery.AddTagRequirement<FMassStateFrozenTag>(EMassFragmentPresence::None);
    //EntityQuery.AddTagRequirement<FMassStopUnitDetectionTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateNeedsInitialKickTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateDeadTag>(EMassFragmentPresence::None);
    
	EntityQuery.RegisterWithProcessor(*this);
}

void UMainStateProcessor::InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager)
{
    Super::InitializeInternal(Owner, EntityManager);
    SignalSubsystem = UWorld::GetSubsystem<UMassSignalSubsystem>(Owner.GetWorld());
}

void UMainStateProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{

	// See mass_scopes: makes this processor visible as column Exclusive/UMainStateProcessor in the CSV.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UMainStateProcessor);

    // --- Throttling Check ---
    TimeSinceLastRunA += Context.GetDeltaTimeSeconds();

    if (TimeSinceLastRunA < ExecutionInterval)
    {
        return; // Skip execution this frame
    }
    // Interval reached, reset timer
    TimeSinceLastRunA -= ExecutionInterval; // Or TimeSinceLastRun = 0.0f;

    // Branch by net mode
    if (GetWorld() && GetWorld()->IsNetMode(NM_Client))
    {
        ExecuteClient(EntityManager, Context);
    }
    else
    {
        ExecuteServer(EntityManager, Context);
    }
}

void UMainStateProcessor::ExecuteServer(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
    // --- Get World and Signal Subsystem (only if interval was met) ---
    UWorld* World = EntityManager.GetWorld(); // Use EntityManager for World consistently
    if (!World) return;

    if (!SignalSubsystem) return;

    EntityQuery.ForEachEntityChunk(Context,
        [this, World, &EntityManager](FMassExecutionContext& ChunkContext)
    {
        const int32 NumEntities = ChunkContext.GetNumEntities();
        auto StatsList = ChunkContext.GetMutableFragmentView<FMassCombatStatsFragment>();
        auto StateList = ChunkContext.GetMutableFragmentView<FMassAIStateFragment>(); // Mutable needed
        auto ImpactList = ChunkContext.GetFragmentView<FEffectAreaImpactFragment>();
        auto TransformList = ChunkContext.GetFragmentView<FTransformFragment>();
        const auto MoveList = ChunkContext.GetFragmentView<FMassMoveTargetFragment>();
        const auto NavList  = ChunkContext.GetFragmentView<FUnitNavigationPathFragment>();

        // DIAGNOSTIC "runs on the spot": the state is in tags, and all units of a
        // chunk share the archetype - so determine once per chunk, not per unit.
        // Only movement states are of interest; whoever idles or attacks SHOULD stand.
        const TCHAR* StallStateName = nullptr;
        if      (ChunkContext.DoesArchetypeHaveTag<FMassStateChaseTag>())        StallStateName = TEXT("Chase");
        else if (ChunkContext.DoesArchetypeHaveTag<FMassStateRunTag>())          StallStateName = TEXT("Run");
        else if (ChunkContext.DoesArchetypeHaveTag<FMassStatePatrolRandomTag>()) StallStateName = TEXT("PatrolRandom");
        else if (ChunkContext.DoesArchetypeHaveTag<FMassStatePatrolTag>())       StallStateName = TEXT("Patrol");
        else if (ChunkContext.DoesArchetypeHaveTag<FMassStateGoToBaseTag>())     StallStateName = TEXT("GoToBase");
        else if (ChunkContext.DoesArchetypeHaveTag<FMassStateGoToBuildTag>())    StallStateName = TEXT("GoToBuild");
        else if (ChunkContext.DoesArchetypeHaveTag<FMassStateGoToResourceExtractionTag>()) StallStateName = TEXT("GoToResource");

        for (int32 i = 0; i < NumEntities; ++i)
        {
            const FMassEntityHandle Entity = ChunkContext.GetEntity(i);
            FMassAIStateFragment& StateFrag = StateList[i]; // Mutable ref needed
            FMassCombatStatsFragment& StatsFrag = StatsList[i];
            const FEffectAreaImpactFragment* ImpactFragPtr = ImpactList.Num() > 0 ? &ImpactList[i] : nullptr;

            HandleLoseSightExtension(StateFrag, StatsFrag);

            // DIAGNOSTIC "runs on the spot" - only log, no intervention.
            if (StallStateName)
            {
                const FVector NowSeconds = TransformList[i].GetTransform().GetLocation();
                if (FVector::Dist2D(NowSeconds, StateFrag.StallDiagLocation) > 40.f)
                {
                    StateFrag.StallDiagLocation = NowSeconds;
                    StateFrag.StallDiagTimer = 0.f;
                    StateFrag.bStallDiagReported = false;
                }
                else
                {
                    StateFrag.StallDiagTimer += ExecutionInterval;
                    if (StateFrag.StallDiagTimer >= 8.f && !StateFrag.bStallDiagReported)
                    {
                        StateFrag.bStallDiagReported = true;
                            // If the projection of the OWN position fails, the unit has landed next to the
                            // navigation mesh - then UnitMovementProcessor sets speed 0 and
                            // discards the path, and exactly the same in the next tick. It would have to
                            // move to get back, but does not move without a path. This number
                            // separates "stands wrongly itself" from "target unreachable".
                            // Two projections: the own position AND the target. The first is settled
                            // (2 of 116 were off) - the unit stands correctly, the
                            // start projection succeeds, the path request goes out and fails. That leaves
                            // the question whether the TARGET is on the mesh at all; then the
                            // construction site would have been placed at an unreachable spot.
                            int32 OnNavMesh = -1, TargetOnNavMesh = -1;
                            if (UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(World))
                            {
                                FNavLocation ProjectedPoint;
                                OnNavMesh = NavSys->ProjectPointToNavigation(
                                    NowSeconds, ProjectedPoint, FVector(500.f, 500.f, 500.f)) ? 1 : 0;
                                if (MoveList.Num() > 0)
                                {
                                    FNavLocation TargetProjected;
                                    TargetOnNavMesh = NavSys->ProjectPointToNavigation(
                                        MoveList[i].Center, TargetProjected, FVector(500.f, 500.f, 500.f)) ? 1 : 0;
                                }
                            }
                            float TargetSpeed = -1.f, RemainingPath = -1.f;
                            int32 PathPoints = -1, PathIndex = -1, Searches = -1;
                            if (MoveList.Num() > 0)
                            {
                                TargetSpeed = MoveList[i].DesiredSpeed.Get();
                                RemainingPath = MoveList[i].DistanceToGoal;
                            }
                            if (NavList.Num() > 0)
                            {
                                const FUnitNavigationPathFragment& Nav = NavList[i];
                                Searches = Nav.bIsPathfindingInProgress ? 1 : 0;
                                PathIndex = Nav.CurrentPathPointIndex;
                                PathPoints = Nav.CurrentPath.IsValid() ? Nav.CurrentPath->GetPathPoints().Num() : 0;
                            }
                        // Log SwitchingState too: GoToBuildStateProcessor hangs BOTH exits (abort and
                            // arrival) on !SwitchingState, and the watchdog
                            // RTSUnitUtils::TickSwitchingStateWatchdog only runs in Attack/Chase/Pause.
                            // If the flag is set, the worker is permanently frozen. Without this information
                            // the suspicion cannot be told apart from "is just standing in the way".
                            UE_LOG(LogRTSMass, Warning,
                            TEXT("[Stall] Team=%d Einheit steht seit %.0fs im Zustand %s bei (%.0f, %.0f) Wechselt=%d "
                                 "SollTempo=%.0f RestWeg=%.0f Pfadpunkte=%d Index=%d Sucht=%d AufNetz=%d ZielAufNetz=%d"),
                            StatsFrag.TeamId, StateFrag.StallDiagTimer, StallStateName, NowSeconds.X, NowSeconds.Y,
                            StateFrag.SwitchingState ? 1 : 0,
                            TargetSpeed, RemainingPath, PathPoints, PathIndex, Searches, OnNavMesh, TargetOnNavMesh);
                    }
                }
            }
            else
            {
                StateFrag.StallDiagTimer = 0.f;
                StateFrag.bStallDiagReported = false;
            }

            if (StateFrag.BirthTime == TNumericLimits<float>::Max())
            {
                if (SignalSubsystem)
                {
                    SignalSubsystem->SignalEntityDeferred(ChunkContext, UnitSignals::UnitSpawned, Entity);
                }
                StateFrag.BirthTime = World->GetTimeSeconds();

                // Initialize StoredLocation ("home") only if nothing has claimed it yet.
                // UMassActorBindingComponent seeds it from AMassUnitBase::SpawnStoredLocation
                // (a point near the unit's waypoint), and overwriting that with the raw spawn
                // position is what made units walk back to spawn after a fight.
                if (StateFrag.StoredLocation.IsNearlyZero())
                {
                    StateFrag.StoredLocation = TransformList[i].GetTransform().GetLocation();
                }
            }else
            {
                const float Age = World->GetTimeSeconds() - StateFrag.BirthTime;
                const bool bIsOldEnough =  Age >= 1.f;
                
                if (SignalSubsystem && bIsOldEnough)
                {
                    SignalSubsystem->SignalEntityDeferred(ChunkContext, UnitSignals::SyncUnitBase, Entity);
                }
            }

            // --- 1. Check CURRENT entity's health ---
            bool bShouldDie = false;
            if (StatsFrag.MaxHealth > 0.f)
            {
                // Normal units die at Health <= 0
                bShouldDie = (StatsFrag.Health <= 0.f);
            }
            else if (ImpactFragPtr)
            {
                // EffectAreas with MaxHealth 0 die only on an explicit destruction request
                bShouldDie = ImpactFragPtr->bPendingDestruction;
            }

            if (bShouldDie)
            {
                if (SignalSubsystem)
                {
                    SignalSubsystem->SignalEntityDeferred(ChunkContext, UnitSignals::Dead, Entity);
                }
                continue; // Skip further checks for this dead entity
            }
        } // End Entity Loop
    }); // End ForEachEntityChunk
}

void UMainStateProcessor::ExecuteClient(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
    UWorld* World = Context.GetWorld();
    if (!World)
    {
        return;
    }

    EntityQuery.ForEachEntityChunk(Context,
        [this, World, &EntityManager](FMassExecutionContext& ChunkContext)
    {
        const int32 NumEntities = ChunkContext.GetNumEntities();
        auto StatsList = ChunkContext.GetMutableFragmentView<FMassCombatStatsFragment>();
        auto StateList = ChunkContext.GetMutableFragmentView<FMassAIStateFragment>();
        auto ImpactList = ChunkContext.GetFragmentView<FEffectAreaImpactFragment>();
        auto TransformList = ChunkContext.GetFragmentView<FTransformFragment>();

        for (int32 i = 0; i < NumEntities; ++i)
        {
            FMassCombatStatsFragment& StatsFrag = StatsList[i];
            const FMassEntityHandle Entity = ChunkContext.GetEntity(i);
            FMassAIStateFragment& StateFrag = StateList[i];
            const FEffectAreaImpactFragment* ImpactFragPtr = ImpactList.Num() > 0 ? &ImpactList[i] : nullptr;

            HandleLoseSightExtension(StateFrag, StatsFrag);
            
            if (StateFrag.BirthTime == TNumericLimits<float>::Max())
            {
                StateFrag.BirthTime = World->GetTimeSeconds();
                if (SignalSubsystem)
                {
                    SignalSubsystem->SignalEntityDeferred(ChunkContext, UnitSignals::UnitSpawned, Entity);
                }

                // Initialize StoredLocation ("home") only if nothing has claimed it yet.
                // UMassActorBindingComponent seeds it from AMassUnitBase::SpawnStoredLocation
                // (a point near the unit's waypoint), and overwriting that with the raw spawn
                // position is what made units walk back to spawn after a fight.
                if (StateFrag.StoredLocation.IsNearlyZero())
                {
                    StateFrag.StoredLocation = TransformList[i].GetTransform().GetLocation();
                }
            }

            bool bShouldDie = false;
            if (StatsFrag.MaxHealth > 0.f)
            {
                bShouldDie = (StatsFrag.Health <= 0.f);
            }
            else if (ImpactFragPtr)
            {
                bShouldDie = ImpactFragPtr->bPendingDestruction;
            }

            if (bShouldDie)
            {
                HandleUnitDeathClient(Entity, ChunkContext);
            }
        }
    });
}


void UMainStateProcessor::HandleUnitDeathClient(FMassEntityHandle Entity, FMassExecutionContext& Context)
{
    auto& Defer = Context.Defer();
    // Set Dead tag
    Defer.AddTag<FMassStateDeadTag>(Entity);
    // Remove other state tags on client side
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
    Defer.RemoveTag<FMassStateGoToRepairTag>(Entity);
    Defer.RemoveTag<FMassStateRepairTag>(Entity);
}

void UMainStateProcessor::HandleLoseSightExtension(FMassAIStateFragment& StateFrag,
    FMassCombatStatsFragment& StatsFrag)
{
    if (StateFrag.bHasExtendedLoseSight)
    {
        StateFrag.ExtendedLoseSightTimer -= ExecutionInterval;
        if (StateFrag.ExtendedLoseSightTimer <= 0.f)
        {
            // Clear the additive detection bonus (see ApplyAttackedDetectionBonus in UnitMassTag.h).
            // This used to divide StatsFrag.LoseSightRadius by LoseSightRadiusFactor instead. That was
            // broken: UUnitActorToFragmentSyncProcessor::SyncCombatStats rewrites LoseSightRadius from
            // the actor every PrePhysics tick, so the *= boost was gone after one tick and this /= then
            // HALVED the configured radius for a tick - the opposite of the intended effect.
            StateFrag.DetectionBonusRadius = 0.f;
            StateFrag.bHasExtendedLoseSight = false;
            StateFrag.ExtendedLoseSightTimer = 0.f;
        }
    }
}
