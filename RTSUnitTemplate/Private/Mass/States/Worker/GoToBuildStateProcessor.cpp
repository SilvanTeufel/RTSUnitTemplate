// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/States/Worker/GoToBuildStateProcessor.h" // Adjust path
#include "Actors/WorkArea.h"
#include "Components/StaticMeshComponent.h"
#include "Components/CapsuleComponent.h"
#include "Characters/Unit/WorkingUnitBase.h"

// Engine & Mass includes
#include "MassCommonFragments.h"
#include "MassMovementFragments.h"
#include "MassExecutionContext.h"
#include "MassSignalSubsystem.h"     // For FMassSignalPayload and sending signals
#include "Async/Async.h"
#include "Engine/World.h"

// Your project specific includes
#include "MassNavigationFragments.h"
#include "MassActorSubsystem.h"
#include "Mass/UnitMassTag.h"
#include "Mass/Signals/MySignals.h"
#include "Characters/Unit/UnitBase.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "Core/RTSUnitUtils.h"


UGoToBuildStateProcessor::UGoToBuildStateProcessor(): EntityQuery()
{
    ExecutionFlags = (int32)EProcessorExecutionFlags::Server | (int32)EProcessorExecutionFlags::Client | (int32)EProcessorExecutionFlags::Standalone;
    ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::Behavior;
    ProcessingPhase = EMassProcessingPhase::PostPhysics;
    bAutoRegisterWithProcessingPhases = true;
    bRequiresGameThreadExecution = false;
}

void UGoToBuildStateProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
    EntityQuery.Initialize(EntityManager);
    EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
    // NO FMassActorFragment
    EntityQuery.AddRequirement<FMassMoveTargetFragment>(EMassFragmentAccess::ReadWrite);
    EntityQuery.AddRequirement<FMassWorkerStatsFragment>(EMassFragmentAccess::ReadOnly); // Contains target pos/radius now
    EntityQuery.AddRequirement<FMassAIStateFragment>(EMassFragmentAccess::ReadWrite);
    EntityQuery.AddRequirement<FMassCombatStatsFragment>(EMassFragmentAccess::ReadOnly);       // For speed
    EntityQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadOnly);
    // Client prediction: filled on the client to anticipate the server stop (Optional so the
    // server query still matches entities that lack it). Actor is read for MovementAcceptanceRadius.
    EntityQuery.AddRequirement<FMassClientPredictionFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
    EntityQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
    EntityQuery.AddTagRequirement<FMassStateGoToBuildTag>(EMassFragmentPresence::All);
    
    EntityQuery.AddTagRequirement<FMassStateGoToBaseTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateResourceExtractionTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateGoToResourceExtractionTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateBuildTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassIsEffectAreaTag>(EMassFragmentPresence::None);
    
    EntityQuery.AddTagRequirement<FMassStateAttackTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStatePauseTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateIdleTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateRunTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateCastingTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassIsEffectAreaTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassRotateToMouseTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateIsAttackedTag>(EMassFragmentPresence::None);
    
    EntityQuery.RegisterWithProcessor(*this);
}

void UGoToBuildStateProcessor::InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager)
{
    Super::InitializeInternal(Owner, EntityManager);
    SignalSubsystem = UWorld::GetSubsystem<UMassSignalSubsystem>(Owner.GetWorld());
}

void UGoToBuildStateProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{

	// See mass_scopes: makes this processor visible as column Exclusive/UGoToBuildStateProcessor in the CSV.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UGoToBuildStateProcessor);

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

// CLIENT: prediction only. Never authors state tags (the bubble is the sole tag authority for
// workers) and never writes the authoritative MoveTarget. WorkerStats is NOT replicated, so the
// destination comes from the replicated MoveTarget.Center and the arrival distance is recomputed
// from the replicated MovementAcceptanceRadius.
void UGoToBuildStateProcessor::ExecuteClient(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
    EntityQuery.ForEachEntityChunk(Context,
        [this](FMassExecutionContext& ChunkContext)
    {
        const int32 NumEntities = ChunkContext.GetNumEntities();
        TArrayView<FMassClientPredictionFragment> PredList = ChunkContext.GetMutableFragmentView<FMassClientPredictionFragment>();
        if (PredList.Num() == 0) return; // no prediction fragment on this archetype -> nothing to do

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

void UGoToBuildStateProcessor::ExecuteServer(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
    UWorld* World = EntityManager.GetWorld();

    if (!World)
    {
        return;
    }

    if (!SignalSubsystem) return;

    EntityQuery.ForEachEntityChunk(Context,
        [this, World](FMassExecutionContext& Context)
    {
        // --- Get Fragment Views ---
        const TConstArrayView<FTransformFragment> TransformList = Context.GetFragmentView<FTransformFragment>();
        const TArrayView<FMassMoveTargetFragment> MoveTargetList = Context.GetMutableFragmentView<FMassMoveTargetFragment>();
        const TConstArrayView<FMassWorkerStatsFragment> WorkerStatsList = Context.GetFragmentView<FMassWorkerStatsFragment>();
        const TArrayView<FMassAIStateFragment> AIStateList = Context.GetMutableFragmentView<FMassAIStateFragment>();
        const TConstArrayView<FMassCombatStatsFragment> StatsList = Context.GetFragmentView<FMassCombatStatsFragment>();
        const TConstArrayView<FMassAgentCharacteristicsFragment> CharList = Context.GetFragmentView<FMassAgentCharacteristicsFragment>();
        // Optional: only for the size of what stands on the construction site (see below).
        const TConstArrayView<FMassActorFragment> ActorList = Context.GetFragmentView<FMassActorFragment>();
 
        const int32 NumEntities = Context.GetNumEntities();
            
        for (int32 i = 0; i < NumEntities; ++i)
        {
            const FMassEntityHandle Entity = Context.GetEntity(i);
            const FTransform& CurrentTransform = TransformList[i].GetTransform();
            FMassMoveTargetFragment& MoveTarget = MoveTargetList[i];
            const FMassWorkerStatsFragment& WorkerStats = WorkerStatsList[i];
            FMassAIStateFragment& AIState = AIStateList[i];
            const FMassCombatStatsFragment& Stats = StatsList[i];
            const FMassAgentCharacteristicsFragment& CharFrag = CharList[i];
            // Increment state timer
            AIState.StateTimer += ExecutionInterval;
            // A lost Build signal left SwitchingState set for good: the worker stood on the site and never started
            // (reported 10.12.2026, "sometimes"). Same watchdog as Pause/Attack/Chase.
            RTSUnitUtils::TickSwitchingStateWatchdog(AIState, ExecutionInterval);
            
            // Basic validation of data from fragment (more robust checks should be external)
            if ((WorkerStats.BuildingAvailable || !WorkerStats.BuildingAreaAvailable) && !AIState.SwitchingState) // Example basic check
            {
                 if (SignalSubsystem)
                 {
                     SignalSubsystem->SignalEntityDeferred(Context, UnitSignals::GoToBase, Entity);
                 }
                 continue;
            }
            
            const float DistanceToTargetCenter = FVector::Dist2D(CurrentTransform.GetLocation(), WorkerStats.BuildAreaPosition);

            // Include the size of what stands on the construction site - as repairing has long
            // done (FollowRadius + both capsule radii). When building, so far a FIXED distance to the
            // center applied (5 x MovementAcceptanceRadius = 250 by default). The ConstructionUnit,
            // however, is scaled to the footprint; its capsule then reaches 350 and more. If it is larger
            // than the arrival distance, the worker can NEVER fulfil the condition - he stands in front of it
            // and waits. So its radius is now added on top.
            float ArrivalGap = WorkerStats.BuildAreaArrivalDistance;
            if (!ActorList.IsEmpty())
            {
                if (const AWorkingUnitBase* WorkerUnit = Cast<AWorkingUnitBase>(ActorList[i].Get()))
                {
                    if (const AWorkArea* PlacedArea = WorkerUnit->BuildArea)
                    {
                        // The reference is the FOOTPRINT of the construction site, not the ConstructionUnit.
                        //
                        // The first attempt hung on the pointer Area->ConstructionUnit - it is often null for the
                        // waiting worker (measured: CUDa=0 in practically all lines),
                        // then the surcharge was missing and the threshold stayed at 125, while
                        // the obstacle on the site measures several hundred units. The area
                        // itself, however, is always there, and the ConstructionUnit is scaled to exactly
                        // this footprint anyway - so it is the right measure.
                        float Occupied = 0.f;
                        if (const UStaticMeshComponent* AreaMesh = PlacedArea->Mesh)
                        {
                            const FVector HalfExtent = AreaMesh->Bounds.BoxExtent;
                            Occupied = FMath::Max(HalfExtent.X, HalfExtent.Y);
                        }
                        // If the ConstructionUnit is available after all and measures larger, it wins.
                        if (const AUnitBase* Occupying = PlacedArea->ConstructionUnit)
                        {
                            if (const UCapsuleComponent* CapsuleComp = Occupying->GetCapsuleComponent())
                            {
                                Occupied = FMath::Max(Occupied, CapsuleComp->GetScaledCapsuleRadius());
                            }
                        }
                        ArrivalGap += Occupied * PlacedArea->ConstructionUnitReachFactor;
                    }
                }
            }

            // Re-issue the march order if the worker stops on the way.
            //
            // Measured on 19.08.: workers stood 4005 away from the construction site with TargetSpeed 0 in
            // state GoToBuild - permanently. This processor issues NO move order itself;
            // it only checks arrival and abort. The order comes once on the state change from
            // UpdateUnitMovement. If the speed then drops to 0 (path finished, target moved,
            // arrival at the old target point), the worker stands forever and nobody sends him off.
            //
            // Only re-issue if he really stands OR the target differs clearly - commanding anew
            // every tick would constantly restart the path search and stop him all the more
            // (the same error as when chasing moving targets).
            if (DistanceToTargetCenter > ArrivalGap && !AIState.SwitchingState)
            {
                const bool bStandsStill = MoveTarget.DesiredSpeed.Get() <= KINDA_SMALL_NUMBER;
                const bool bTargetFar = FVector::Dist2D(MoveTarget.Center, WorkerStats.BuildAreaPosition) > 250.f;
                if (bStandsStill || bTargetFar)
                {
                    UpdateMoveTarget(MoveTarget, WorkerStats.BuildAreaPosition, Stats.RunSpeed, World);
                }
            }

            MoveTarget.DistanceToGoal = DistanceToTargetCenter - ArrivalGap; // Update distance

            // Close to the site but stuck (other workers and the construction push it off the arrival circle): after
            // 1.5 s without progress it counts as arrived and joins the build instead of standing next to it.
            bool bNearAndSettled = false;
            if (DistanceToTargetCenter <= ArrivalGap + 400.f)
            {
                const FVector HereLocation = CurrentTransform.GetLocation();
                if (FVector::Dist2D(HereLocation, AIState.LastProgressLocation) > 25.f)
                {
                    AIState.LastProgressLocation = HereLocation;
                    AIState.NoProgressTimer = 0.f;
                }
                else
                {
                    AIState.NoProgressTimer += ExecutionInterval;
                }
                bNearAndSettled = AIState.NoProgressTimer >= 1.5f;
            }
            else
            {
                AIState.NoProgressTimer = 0.f;
            }

            if ((DistanceToTargetCenter <= ArrivalGap || bNearAndSettled) && !AIState.SwitchingState)
            {
                AIState.SwitchingState = true;
                // Stop movement immediately and mirror to all clients
                StopMovement(MoveTarget, World);
                if (SignalSubsystem)
                {
                    SignalSubsystem->SignalEntityDeferred(Context, UnitSignals::Build, Entity);
                }
                continue;
            }
        } // End loop through entities
    }); // End ForEachEntityChunk

}
