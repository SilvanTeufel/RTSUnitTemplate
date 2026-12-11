// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/States/Worker/GoToRepairStateProcessor.h"

// Engine & Mass includes
#include "MassCommonFragments.h"
#include "MassMovementFragments.h"
#include "MassExecutionContext.h"
#include "MassSignalSubsystem.h"
#include "MassNavigationFragments.h"
#include "MassActorSubsystem.h"
#include "Mass/UnitMassTag.h"
#include "Mass/Signals/MySignals.h"
#include "Characters/Unit/UnitBase.h"
#include "NavigationSystem.h"
#include "NavMesh/RecastNavMesh.h"
#include "NavAreas/NavArea_Obstacle.h"
#include "ProfilingDebugging/CsvProfiler.h"

UGoToRepairStateProcessor::UGoToRepairStateProcessor(): EntityQuery()
{
    ExecutionFlags = (int32)EProcessorExecutionFlags::Server | (int32)EProcessorExecutionFlags::Client | (int32)EProcessorExecutionFlags::Standalone;
    ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::Behavior;
    ProcessingPhase = EMassProcessingPhase::PostPhysics;
    bAutoRegisterWithProcessingPhases = true;
    // Game thread: the repair slot search queries navmesh polys and their areas.
    bRequiresGameThreadExecution = true;
}

void UGoToRepairStateProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
    EntityQuery.Initialize(EntityManager);

    EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
    EntityQuery.AddRequirement<FMassMoveTargetFragment>(EMassFragmentAccess::ReadWrite);
    EntityQuery.AddRequirement<FMassVelocityFragment>(EMassFragmentAccess::ReadWrite);
    EntityQuery.AddRequirement<FMassAIStateFragment>(EMassFragmentAccess::ReadWrite);
    EntityQuery.AddRequirement<FMassCombatStatsFragment>(EMassFragmentAccess::ReadOnly);
    EntityQuery.AddRequirement<FMassWorkerStatsFragment>(EMassFragmentAccess::ReadWrite);
    EntityQuery.AddRequirement<FMassAITargetFragment>(EMassFragmentAccess::ReadOnly);
    EntityQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadOnly);
    // Client prediction fragment (Optional so server query still matches entities without it).
    EntityQuery.AddRequirement<FMassClientPredictionFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);

    EntityQuery.AddTagRequirement<FMassStateGoToRepairTag>(EMassFragmentPresence::All);

    // Exclude unrelated/blocked states
    EntityQuery.AddTagRequirement<FMassStateDeadTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateAttackTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStatePauseTag>(EMassFragmentPresence::None);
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

    RepairingQuery.Initialize(EntityManager);
    RepairingQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
    RepairingQuery.AddRequirement<FMassAITargetFragment>(EMassFragmentAccess::ReadOnly);
    RepairingQuery.AddTagRequirement<FMassStateRepairTag>(EMassFragmentPresence::All);
    RepairingQuery.AddTagRequirement<FMassStateDeadTag>(EMassFragmentPresence::None);
    RepairingQuery.RegisterWithProcessor(*this);
}

namespace GoToRepairSlot
{
    struct FClaim
    {
        FMassEntityHandle Owner;
        FVector Location;
    };

    /** Building radius towards Out (unit vector from the building to the worker). */
    static float TargetRadiusToward(const FMassAgentCharacteristicsFragment* FriendlyChar, const FTransformFragment* FriendlyXform,
        float FallbackRadius, const FVector& Out)
    {
        if (FriendlyChar && FriendlyChar->bUseBoxComponent && FriendlyXform)
        {
            return FriendlyChar->GetRadiusInDirection(Out, FriendlyXform->GetTransform().GetRotation().Rotator());
        }
        return FallbackRadius;
    }

    /**
     * True when a worker can stand at Point for good: the navmesh is there (close by, not just somewhere within a big
     * projection box) and neither the point nor its rim at Radius is building obstacle area - UnitSoftAvoidanceProcessor
     * pushes units out of NavArea_Obstacle polys. OutOnNav is the projected point.
     */
    static bool IsCleanStandPoint(UNavigationSystemV1& NavSys, const ARecastNavMesh* Recast, const FVector& Point, float Radius, FVector& OutOnNav)
    {
        const FVector Extent(FMath::Max(10.f, Radius), FMath::Max(10.f, Radius), 500.f);
        auto IsClean = [&](const FVector& P, FNavLocation& Out)
        {
            if (!NavSys.ProjectPointToNavigation(P, Out, Extent))
            {
                return false;
            }
            if (Recast)
            {
                const UClass* AreaClass = Recast->GetAreaClass(Recast->GetPolyAreaID(Out.NodeRef));
                if (AreaClass && AreaClass->IsChildOf(UNavArea_Obstacle::StaticClass()))
                {
                    return false;
                }
            }
            return true;
        };
        FNavLocation Center;
        if (!IsClean(Point, Center))
        {
            return false;
        }
        for (int32 s = 0; s < 4; ++s)
        {
            const FVector Rim = Center.Location + FVector(s < 2 ? (s == 0 ? Radius : -Radius) : 0.f, s >= 2 ? (s == 2 ? Radius : -Radius) : 0.f, 0.f);
            FNavLocation RimNav;
            if (!IsClean(Rim, RimNav))
            {
                return false;
            }
        }
        OutOnNav = Center.Location;
        return true;
    }
}

void UGoToRepairStateProcessor::InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager)
{
    Super::InitializeInternal(Owner, EntityManager);
    SignalSubsystem = UWorld::GetSubsystem<UMassSignalSubsystem>(Owner.GetWorld());
}

void UGoToRepairStateProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{

	// Siehe mass_scopes: macht diesen Prozessor als Spalte Exclusive/UGoToRepairStateProcessor im CSV sichtbar.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UGoToRepairStateProcessor);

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

// CLIENT: prediction only (no tag authoring, no MoveTarget writes). For repair the server keeps
// MoveTarget.Center on the follow ring around the friendly target, so Center is already the stop
// point -> predict toward it directly (arrival distance 0). Center is replicated each update, so
// the client tracks the (moving) target between replications instead of stalling.
void UGoToRepairStateProcessor::ExecuteClient(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
    EntityQuery.ForEachEntityChunk(Context,
        [this](FMassExecutionContext& ChunkContext)
    {
        const int32 NumEntities = ChunkContext.GetNumEntities();
        TArrayView<FMassClientPredictionFragment> PredList = ChunkContext.GetMutableFragmentView<FMassClientPredictionFragment>();
        if (PredList.Num() == 0) return;

        const TConstArrayView<FTransformFragment> TransformList = ChunkContext.GetFragmentView<FTransformFragment>();
        const TConstArrayView<FMassMoveTargetFragment> MoveTargetList = ChunkContext.GetFragmentView<FMassMoveTargetFragment>();

        for (int32 i = 0; i < NumEntities; ++i)
        {
            const FVector CurrentLocation = TransformList[i].GetTransform().GetLocation();
            const FMassMoveTargetFragment& MoveTarget = MoveTargetList[i];
            PredictWorkerStop(PredList[i], CurrentLocation, MoveTarget.Center, MoveTarget.DesiredSpeed.Get(), 0.f);
        }
    });
}

void UGoToRepairStateProcessor::ExecuteServer(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
    if (!SignalSubsystem)
    {
        return;
    }

    UWorld* World = EntityManager.GetWorld();
    UNavigationSystemV1* NavSys = World ? FNavigationSystem::GetCurrent<UNavigationSystemV1>(World) : nullptr;
    const ARecastNavMesh* Recast = NavSys ? Cast<ARecastNavMesh>(NavSys->GetNavDataForProps(FNavAgentProperties())) : nullptr;
    const float Now = World ? World->GetTimeSeconds() : 0.f;

    // Taken repair slots per building: where repairing workers stand, plus the slots the approaching ones hold.
    TMap<FMassEntityHandle, TArray<GoToRepairSlot::FClaim>> Claims;
    RepairingQuery.ForEachEntityChunk(Context, [&Claims](FMassExecutionContext& ChunkContext)
    {
        const auto TransformList = ChunkContext.GetFragmentView<FTransformFragment>();
        const auto TargetList = ChunkContext.GetFragmentView<FMassAITargetFragment>();
        for (int32 i = 0; i < ChunkContext.GetNumEntities(); ++i)
        {
            Claims.FindOrAdd(TargetList[i].FriendlyTargetEntity).Add({ ChunkContext.GetEntity(i), TransformList[i].GetTransform().GetLocation() });
        }
    });
    EntityQuery.ForEachEntityChunk(Context, [&Claims](FMassExecutionContext& ChunkContext)
    {
        const auto WorkerStatsList = ChunkContext.GetFragmentView<FMassWorkerStatsFragment>();
        const auto TargetList = ChunkContext.GetFragmentView<FMassAITargetFragment>();
        for (int32 i = 0; i < ChunkContext.GetNumEntities(); ++i)
        {
            const FMassWorkerStatsFragment& Stats = WorkerStatsList[i];
            if (Stats.RepairSlotTarget.IsSet() && Stats.RepairSlotTarget == TargetList[i].FriendlyTargetEntity)
            {
                Claims.FindOrAdd(Stats.RepairSlotTarget).Add({ ChunkContext.GetEntity(i), Stats.RepairSlot });
            }
        }
    });

    EntityQuery.ForEachEntityChunk(Context,
        [this, &EntityManager, World, NavSys, Recast, Now, &Claims](FMassExecutionContext& ChunkContext)
    {
        const int32 NumEntities = ChunkContext.GetNumEntities();
        
        auto StateList = ChunkContext.GetMutableFragmentView<FMassAIStateFragment>();
        auto MoveTargetList = ChunkContext.GetMutableFragmentView<FMassMoveTargetFragment>();
        auto VelocityList = ChunkContext.GetMutableFragmentView<FMassVelocityFragment>();
        const auto StatsList = ChunkContext.GetFragmentView<FMassCombatStatsFragment>();
        const auto WorkerStatsList = ChunkContext.GetMutableFragmentView<FMassWorkerStatsFragment>();
        const auto TransformList = ChunkContext.GetFragmentView<FTransformFragment>();
        const auto TargetList = ChunkContext.GetFragmentView<FMassAITargetFragment>();
        const auto CharList = ChunkContext.GetFragmentView<FMassAgentCharacteristicsFragment>();
        for (int32 i = 0; i < NumEntities; ++i)
        {
            FMassAIStateFragment& StateFrag = StateList[i];
            FMassMoveTargetFragment& MoveTarget = MoveTargetList[i];
            const FMassCombatStatsFragment& StatsFrag = StatsList[i];
            FMassWorkerStatsFragment& WorkerStats = WorkerStatsList[i];
            const FTransform& CurrentTransform = TransformList[i].GetTransform();
            const FMassAITargetFragment& TargetFrag = TargetList[i];
            const FMassAgentCharacteristicsFragment& CharFrag = CharList[i];
            const FMassEntityHandle Entity = ChunkContext.GetEntity(i);

            // Not while the site already holds the finished building: Build/GoToBuild send the worker home then, and
            // going back to build here made it shuttle between the two (reported 03.12.2026).
            if (WorkerStats.BuildingAreaAvailable && !WorkerStats.BuildingAvailable && !StateFrag.SwitchingState)
            {
                StateFrag.SwitchingState = true;
                if (SignalSubsystem)
                {
                    SignalSubsystem->SignalEntityDeferred(ChunkContext, UnitSignals::GoToBuild, Entity);
                }
                continue;
            }

            // Validate friendly target
            const FMassEntityHandle TargetEntity = TargetFrag.FriendlyTargetEntity;
            bool bIsTargetActive = EntityManager.IsEntityActive(TargetEntity);
            bool bIsTargetAlive = false;

            if (bIsTargetActive)
            {
                if (const FMassCombatStatsFragment* TargetStats = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(TargetEntity))
                {
                    bIsTargetAlive = TargetStats->Health > 0.f;
                }
            }

            if (!bIsTargetActive || (!bIsTargetAlive && !StateFrag.SwitchingState))
            {
                StateFrag.SwitchingState = true;
                if (SignalSubsystem)
                {
                    SignalSubsystem->SignalEntityDeferred(ChunkContext, UnitSignals::GoToBase, Entity);
                }
                continue;
            }

            // Get friendly target location and radius
            FVector FriendlyLoc = TargetFrag.LastKnownFriendlyLocation;
            float FriendlyRadius = 0.f;
            if (const FTransformFragment* FriendlyXform = bIsTargetActive ? EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetFrag.FriendlyTargetEntity) : nullptr)
            {
                FriendlyLoc = FriendlyXform->GetTransform().GetLocation();
            }
            if (const FMassAgentCharacteristicsFragment* FriendlyChar = bIsTargetActive ? EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(TargetFrag.FriendlyTargetEntity) : nullptr)
            {
                FriendlyRadius = FriendlyChar->CapsuleRadius;
            }

            // Reichweite aus RepairDistance, NICHT mehr aus FollowRadius.
            //
            // Anmarsch und Reparatur rechneten vorher mit verschiedenen Groessen: hier
            // FollowRadius, in SyncRepairTime dagegen RepairDistance. War FollowRadius klein,
            // musste der Arbeiter viel naeher heran, als das Reparieren spaeter verlangte - und
            // kam wegen Ausweichen und Kollision oft nie an. Das war "faengt manchmal nicht an
            // zu reparieren". Beide Seiten benutzen jetzt denselben Wert.
            const float FollowRadius = FMath::Max(0.f, WorkerStats.RepairDistance);
            
            float AttackerRadius = CharFrag.CapsuleRadius;
            float TargetRadius = FriendlyRadius;

            FVector Dir = (FriendlyLoc - CurrentTransform.GetLocation());
            Dir.Z = 0.f;

            if (!Dir.IsNearlyZero())
            {
                Dir.Normalize();
                AttackerRadius = CharFrag.GetRadiusInDirection(Dir, CurrentTransform.GetRotation().Rotator());

                if (const FMassAgentCharacteristicsFragment* FriendlyChar = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(TargetFrag.FriendlyTargetEntity))
                {
                    if (FriendlyChar->bUseBoxComponent)
                    {
                        if (const FTransformFragment* FriendlyXform = EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetFrag.FriendlyTargetEntity))
                        {
                            TargetRadius = FriendlyChar->GetRadiusInDirection(-Dir, FriendlyXform->GetTransform().GetRotation().Rotator());
                        }
                    }
                }
            }

            const float EffectiveReach = AttackerRadius + TargetRadius + FollowRadius;
            const float EnterBuffer = 20.f; // hysteresis buffer for enter

            const float Dist2D = FVector::Dist2D(CurrentTransform.GetLocation(), FriendlyLoc);

            // Repair slot (user 04.12.2026: "a clean position on the navmesh next to the building - the cheapest one for
            // them"). The old target was a ring point recomputed from the worker's own position every update: it turned
            // with the worker, often lay in the navmesh hole cut around the building, and the pathfinder then led every
            // worker to the same nearest reachable point - they slid sideways along the building and stood in a pile.
            const FMassAgentCharacteristicsFragment* FriendlyCharPtr = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(TargetEntity);
            const FTransformFragment* FriendlyXformPtr = EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetEntity);
            const float OwnRadius = CharFrag.CapsuleRadius;
            const float SlotSpacing = FMath::Max(30.f, OwnRadius * 1.8f);
            const TArray<GoToRepairSlot::FClaim>* TargetClaims = Claims.Find(TargetEntity);

            // A slot is usable while it is near enough to the (possibly moving) building and outside its footprint. Up to
            // RepairSlotMaxExtraReach beyond the normal reach, for buildings whose obstacle area reaches further out.
            const float MaxExtra = FMath::Max(0.f, RepairSlotMaxExtraReach);
            auto IsSlotInReach = [&](const FVector& Slot)
            {
                FVector Out = Slot - FriendlyLoc;
                Out.Z = 0.f;
                const float D = Out.Size();
                if (D < KINDA_SMALL_NUMBER) return false;
                Out /= D;
                const float Inner = OwnRadius + GoToRepairSlot::TargetRadiusToward(FriendlyCharPtr, FriendlyXformPtr, FriendlyRadius, Out);
                return D >= Inner - 10.f && D <= Inner + FollowRadius - EnterBuffer - 10.f + MaxExtra;
            };
            auto IsSlotFree = [&](const FVector& Slot)
            {
                if (TargetClaims)
                {
                    for (const GoToRepairSlot::FClaim& Claim : *TargetClaims)
                    {
                        if (Claim.Owner != Entity && FVector::DistSquared2D(Claim.Location, Slot) < FMath::Square(SlotSpacing))
                        {
                            return false;
                        }
                    }
                }
                return true;
            };

            FVector SlotCheck;
            const bool bSlotValid = WorkerStats.RepairSlotTarget == TargetEntity && IsSlotInReach(WorkerStats.RepairSlot)
                && (!NavSys || GoToRepairSlot::IsCleanStandPoint(*NavSys, Recast, WorkerStats.RepairSlot, OwnRadius, SlotCheck));
            if (!bSlotValid && !StateFrag.SwitchingState)
            {
                WorkerStats.RepairSlotTarget = FMassEntityHandle();
                WorkerStats.RepairInReachSince = -1.f;
                if (NavSys)
                {
                    // Cheapest first: start at the worker's own side of the building and widen the angle step by step; on
                    // each side take the innermost clean point (outwards in RepairSlotRadiusStep up to the extra reach).
                    FVector ToSelf = CurrentTransform.GetLocation() - FriendlyLoc;
                    ToSelf.Z = 0.f;
                    const FVector Bearing = ToSelf.IsNearlyZero() ? FVector::XAxisVector : ToSelf.GetSafeNormal();
                    const float Step = FMath::Clamp(RepairSlotAngleStep, 5.f, 90.f);
                    const int32 Steps = FMath::CeilToInt(180.f / Step);
                    const float RadiusStep = FMath::Max(10.f, RepairSlotRadiusStep);
                    const int32 RadialSteps = FMath::CeilToInt((FollowRadius * 0.5f + MaxExtra) / RadiusStep);
                    bool bFound = false;
                    for (int32 k = 0; k <= Steps * 2 && !bFound; ++k)
                    {
                        const float Angle = (k == 0) ? 0.f : ((k % 2 == 1) ? 1.f : -1.f) * Step * ((k + 1) / 2);
                        if (FMath::Abs(Angle) > 180.f) continue;
                        const FVector Out = Bearing.RotateAngleAxis(Angle, FVector::UpVector);
                        const float Inner = OwnRadius + GoToRepairSlot::TargetRadiusToward(FriendlyCharPtr, FriendlyXformPtr, FriendlyRadius, Out);
                        for (int32 n = 0; n <= RadialSteps; ++n)
                        {
                            FVector Candidate = FriendlyLoc + Out * (Inner + FollowRadius * 0.5f + n * RadiusStep);
                            Candidate.Z = FriendlyCharPtr ? FriendlyCharPtr->LastGroundLocation : FriendlyLoc.Z;
                            FVector OnNav;
                            if (!GoToRepairSlot::IsCleanStandPoint(*NavSys, Recast, Candidate, OwnRadius, OnNav))
                            {
                                continue;
                            }
                            if (!IsSlotInReach(OnNav) || !IsSlotFree(OnNav))
                            {
                                continue;
                            }
                            WorkerStats.RepairSlot = OnNav;
                            WorkerStats.RepairSlotTarget = TargetEntity;
                            Claims.FindOrAdd(TargetEntity).Add({ Entity, OnNav });
                            TargetClaims = Claims.Find(TargetEntity);
                            bFound = true;
                            break;
                        }
                    }
                }
            }
            const bool bHasSlot = WorkerStats.RepairSlotTarget == TargetEntity;

            // Start repairing at the slot (it may lie a little beyond the plain reach, see RepairSlotMaxExtraReach). Without
            // a slot (no clean navmesh around), or when the slot stays out of reach for a while (other units in the way),
            // the plain reach check decides as before.
            const bool bAtSlotNow = bHasSlot && FVector::Dist2D(CurrentTransform.GetLocation(), WorkerStats.RepairSlot) <= RepairSlotArrivalDistance;
            const bool bInReach = Dist2D <= (EffectiveReach - EnterBuffer) || bAtSlotNow;
            if (bInReach)
            {
                if (WorkerStats.RepairInReachSince < 0.f)
                {
                    WorkerStats.RepairInReachSince = Now;
                }
            }
            else
            {
                WorkerStats.RepairInReachSince = -1.f;
            }
            const bool bAtSlot = !bHasSlot || bAtSlotNow
                || (WorkerStats.RepairInReachSince >= 0.f && Now - WorkerStats.RepairInReachSince >= RepairSlotMaxWait);

            // If within reach, stop and switch to actual Repair state
            if (bInReach && bAtSlot && !StateFrag.SwitchingState)
            {
                StateFrag.SwitchingState = true;
                WorkerStats.RepairInReachSince = -1.f;
                StopMovement(MoveTarget, World);
                // Stop on the spot: StopMovement only zeroes the desired speed, the worker arrived at full run speed
                // and braked for another 150-200 uu inside Repair - that was the sideways slide (measured 04.12.2026).
                VelocityList[i].Value.X = 0.f;
                VelocityList[i].Value.Y = 0.f;
                if (SignalSubsystem)
                {
                    SignalSubsystem->SignalEntityDeferred(ChunkContext, UnitSignals::Repair, Entity);
                }
                continue;
            }

            if (!StateFrag.SwitchingState)
            {
                FVector DesiredPos;
                if (bHasSlot)
                {
                    DesiredPos = WorkerStats.RepairSlot;
                }
                else
                {
                    // Fallback: a point on the repair ring OUTSIDE the building (both radii plus half the repair
                    // distance; the enter check above needs Reach - 20).
                    FVector ToSelf2D = (CurrentTransform.GetLocation() - FriendlyLoc);
                    ToSelf2D.Z = 0.f;
                    const float Len = ToSelf2D.Size2D();
                    const FVector Dir2D = Len > KINDA_SMALL_NUMBER ? ToSelf2D / Len : FVector::XAxisVector;
                    DesiredPos = FriendlyLoc + Dir2D * (AttackerRadius + TargetRadius + FollowRadius * 0.5f);
                    DesiredPos.Z = FriendlyCharPtr ? FriendlyCharPtr->LastGroundLocation : FriendlyLoc.Z;
                }

                // Only on a real change: UpdateMoveTarget starts a new move action (and may replan) every call.
                if (MoveTarget.GetCurrentAction() != EMassMovementAction::Move
                    || FVector::DistSquared2D(MoveTarget.Center, DesiredPos) > FMath::Square(10.f)
                    || MoveTarget.DesiredSpeed.Get() <= KINDA_SMALL_NUMBER)
                {
                    UpdateMoveTarget(MoveTarget, DesiredPos, StatsFrag.RunSpeed, World);
                }
            }
        }
    });
}
