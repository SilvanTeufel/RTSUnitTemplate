// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/UnitMovementProcessor.h"
#include "Core/RTSLog.h"
#include "Mass/Traits/UnitReplicationFragments.h"   // FUnitReplicatedTransformFragment
#include "Animations/UnitAnimationProcessor.h"        // RTSDiagIsSelected
#include "HAL/IConsoleManager.h"
#include "ProfilingDebugging/CsvProfiler.h"

/**
 * How far the client may run ahead of the authoritative position before it stops (uu, 2D).
 *
 * WHY: measured on 16.09.2026 on a selected unit, the client showed
 *   [WackelDiag] istBewegung=0.00 sollBewegung=48.34 (0%) Abstand=179.8 Korrektur=29.9
 * throughout the whole measurement series. The distance to the real server position was PERMANENTLY
 * around 180 uu and did not oscillate around 0. So the unit was drawn the whole time at a
 * place where it was not.
 *
 * It is an equilibrium of forces: per 10 Hz tick the mover pushes about 30 uu away from the server,
 * and the reconciler pulls the same 30 uu back per tick. Both work against each other permanently,
 * and exactly this tugging is the visible jitter.
 *
 * The existing damping in ClientReplicationProcessor does NOT help against it, for two
 * reasons at once (both proven in the same log):
 *   - it requires fresh replication data (ActualAuthMove > 1 cm). A unit that is blocked on the
 *     server, however, moves exactly 0.00 - precisely the case the damping is meant for,
 *     it locks itself out of.
 *   - it additionally requires a distance < 75 uu ("blocked and already close"). At 180 uu
 *     distance that is never true - although a LARGE distance is the stronger reason to brake,
 *     not the weaker one.
 *
 * The brake here is deliberately NOT tied to blocked detection. With a large distance the
 * ambiguity ("no data" vs. "server is standing") does not matter: running 180 uu ahead of a
 * position one does not know is wrong in BOTH readings. So this brake cannot trigger the
 * freeze fallback the fresh-data guard was built against.
 *
 * 120 uu correspond to about four reconcile ticks of lag at full running speed - well
 * above normal network offset, well below the measured 180.
 */
// Path sync client -> server (see its use in the client branch).
static TAutoConsoleVariable<float> CVarRTS_ClientRouteMismatchDistance(
	TEXT("RTS.ClientRouteMismatchDistance"),
	300.f,
	TEXT("Client: a moving unit this far from its (extrapolated) server position for RTS.ClientRouteMismatchSeconds ")
	TEXT("re-plans its path starting at the server position, so it takes the server's route. 0 = off."),
	ECVF_Default);
static TAutoConsoleVariable<float> CVarRTS_ClientRouteMismatchSeconds(
	TEXT("RTS.ClientRouteMismatchSeconds"),
	1.0f,
	TEXT("See RTS.ClientRouteMismatchDistance."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarRTS_ClientMaxAhead(
    TEXT("RTS.ClientMaxVoraus"),
    120.f,
    TEXT("Client: bei diesem Abstand (uu, 2D) zur autoritativen Position ist das lokale Tempo auf 0 heruntergefahren. 0 = aus."),
    ECVF_Default);

/**
 * Distance from which the local speed starts to drop (uu, 2D).
 *
 * ADDENDUM 16.09.2026: the first version was a hard switching threshold at 120 uu - and it did
 * not eliminate the jitter, only shifted it. Measured afterwards:
 *   Abstandsbremse haelt an: Abstand=120.3 > 120.0
 *   Abstandsbremse haelt an: Abstand=127.0 > 120.0
 *   [WackelDiag] Abstand=123.7 ... 132.0
 * The distance fell from 180 to 130 and OSCILLATED around the threshold there. The reason is a
 * design mistake of mine: the brake triggered on the SAME quantity it regulates. Above the
 * threshold it stops, the reconciler pulls below the threshold, it releases, the mover
 * pushes above it again - a two-point controller oscillating around its own switching point.
 *
 * Hence now a CURVE instead of a threshold: between Soft and MaxAhead the speed falls
 * linearly to 0. There is no switching point left that anything could oscillate around.
 */
static TAutoConsoleVariable<float> CVarRTS_ClientAheadSoft(
    TEXT("RTS.ClientVorausWeich"),
    45.f,
    TEXT("Client: ab diesem Abstand (uu, 2D) faellt das lokale Tempo linear ab, bis es bei RTS.ClientMaxVoraus 0 erreicht."),
    ECVF_Default);

/**
 * How many reconcile ticks the authoritative position has to stand still before the mover stops completely.
 *
 * The curve alone does NOT eliminate the jitter completely: the reconciler corrects in
 * 10 Hz jumps, and as long as any residual distance remains, a sawtooth remains too.
 * The residual distance can only be zeroed if the mover stops pushing.
 *
 * That is exactly what this hold is for - and it deliberately triggers on a DIFFERENT quantity than the one
 * it influences: it depends on whether the SERVER is moving, not on how far away the client
 * is. It is only released once the authoritative position moves again. So it cannot
 * oscillate around its own switching point - that was the mistake of the first version.
 */
static TAutoConsoleVariable<int32> CVarRTS_ClientAuthStillTicks(
    TEXT("RTS.ClientAuthStillTakte"),
    5,
    TEXT("Client: soviele Reconcile-Takte ohne jede Serverbewegung, bevor der lokale Mover ganz haelt (0 = aus)."),
    ECVF_Default);

/**
 * Distance brake only when the client is AHEAD of the authoritative position (in running direction).
 *
 * Measured 07.10.2026 (formation test, listen server + client): the brake used the undirected
 * distance. When the client was BEHIND the server, it was still braked to 0, fell further back
 * and only advanced via the reconciler's 10 Hz jumps: client speed 3-15 cm/s versus
 * 800-870 on the server, DesiredVelocity = 0 in over 60 % of frames, distance up to 1037 uu.
 * The name of the brake ("Ahead") always meant only the lead.
 * The hold while the server is standing (bAuthStillHalt) stays undirected.
 */
static TAutoConsoleVariable<int32> CVarRTS_ClientLeadDirectional(
    TEXT("RTS.ClientLeadDirectional"),
    1,
    TEXT("1 = Abstandsbremse nur bei Vorsprung des Clients in Laufrichtung (Vorgabe). 0 = ungerichtet wie frueher."),
    ECVF_Default);

/**
 * Lead permitted due to REPLICATION, as time: the brake only starts at
 * RTS.ClientVorausWeich + Speed * LeadTime and only stops at RTS.ClientMaxVoraus + Speed * LeadTime.
 *
 * Measured 07.10.2026: the server state arrives at net.RTS.Bubble.NetUpdateHz = 5, so it is up to
 * 200 ms plus latency old. At 800-850 cm/s the client is therefore NORMALLY 150-250 uu "ahead" - the
 * fixed 45..120 uu curve braked it to 0 practically all the time (Ahead=2403, Zeroed=1809 in 2 s):
 * stop-and-go, the visible stutter. 0.35 s = one 5 Hz tick plus reserve for latency.
 */
static TAutoConsoleVariable<float> CVarRTS_ClientLeadTime(
    TEXT("RTS.ClientLeadTime"),
    0.f,
    TEXT("Client: Sekunden Vorsprung, die zusaetzlich als Replikationsrueckstand gelten. Vorgabe 0 - ersetzt durch ")
    TEXT("die Hochrechnung der Serverlage (RTS.ClientExtrapolateMax). Nur noch als Notbehelf zum Vergleichen."),
    ECVF_Default);

/**
 * Extrapolation of the replicated server state to NOW (user request 07.10.2026: work with the data
 * available on the client instead of enlarging thresholds). The reconciler estimates the server speed
 * from the last two fresh updates (FUnitReplicatedTransformFragment::EstimatedVelocity).
 * The value is the maximum age (s) to extrapolate over - beyond that the server counts as standing.
 */
static TAutoConsoleVariable<float> CVarRTS_ClientExtrapolateMax(
    TEXT("RTS.ClientExtrapolateMax"),
    // 1.0 instead of 0.4: on the dedicated server fresh states arrived on average only every 0.3-0.6 s. Extrapolation
    // only happens anyway as long as the server reports a speed (MoveTarget.DesiredSpeed > 10).
    1.0f,
    TEXT("Client: Serverlage bis zu so vielen Sekunden mit dem geschaetzten Servertempo hochrechnen (0 = aus, rohe Lage)."),
    ECVF_Default);

/** Free run after an own command: for this long the distance brake does not brake the client at all. */
static TAutoConsoleVariable<float> CVarRTS_ClientFreshCommandWindow(
    TEXT("RTS.ClientFreshCommandWindow"),
    1.0f,
    TEXT("Client: Sekunden nach einem vorhergesagten Bewegungsbefehl, in denen die Abstandsbremse nicht greift (war fest 0,6)."),
    ECVF_Default);

/** Residual distance from which the hold while the server is standing applies at all (uu, 2D). */
static TAutoConsoleVariable<float> CVarRTS_ClientAuthStillTolerance(
    TEXT("RTS.ClientAuthStillToleranz"),
    25.f,
    TEXT("Client: unter diesem Abstand haelt der Mover auch bei stehendem Server nicht an - so nah ist die Abweichung unsichtbar."),
    ECVF_Default);

// ... other includes ...
#include "MassExecutionContext.h"
#include "Steering/MassSteeringFragments.h" // Ensure included
#include "NavigationSystem.h"
#include "NavigationData.h"
#include "NavigationPath.h"
#include "Mass/UnitMassTag.h"
#include "Mass/Signals/MySignals.h"
#include "MassSignalSubsystem.h"
#include "MassEntitySubsystem.h"
#include "NavFilters/NavigationQueryFilter.h"
#include "System/RTSBuildingGapSubsystem.h"

static int32 RTS_GapPassClass(const FMassAgentCharacteristicsFragment& Char);
#include "NavAreas/NavArea_Obstacle.h"
#include "NavAreas/NavArea_EnergyWall.h"
#include "NavMesh/RecastNavMesh.h"
#include "Async/Async.h"
#include "Misc/ScopeLock.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerState.h"
#include "Characters/Unit/UnitBase.h"
#include "Components/CapsuleComponent.h"

// Projection-based, MONOTONIC path-index advance (shared by client + server path-following).
// The old logic advanced PathFrag.CurrentPathPointIndex ONLY when the unit was within PathWaypointAcceptanceRadius
// of the CURRENT waypoint. If the unit was pushed PAST a waypoint (overshoot / sideways separation shove / volatile
// FOLLOW target) without entering that radius, the index STALLED and the unit steered BACKWARD toward the passed
// waypoint -> the "waypoint error" jerk (worst on FOLLOW, where the follow target is self-referential + the leader
// moves, so re-pathfinding is constant and early waypoints land near/behind the unit). Instead we project the unit
// onto the path polyline and steer toward the FORWARD end of the closest segment, clamped to never go backward
// (monotonic). Bounded look-ahead keeps it cheap and avoids skipping across hairpins. 2D (flat navigation).
static void RTS_AdvancePathIndexByProjection(FUnitNavigationPathFragment& PathFrag, const TArray<FNavPathPoint>& PathPoints, const FVector& CurrentLocation, UNavigationSystemV1* NavSys = nullptr)
{
	const int32 NumPts = PathPoints.Num();
	if (NumPts < 2) return;
	const int32 Cur = FMath::Clamp(PathFrag.CurrentPathPointIndex, 0, NumPts - 1);

	// Path from an edge re-search: only advance when the current waypoint is reached or passed along
	// its own segment. Jumping ahead to a closer later segment had first led the
	// unit against the edge (ramp foot, 08.10.) - it would immediately steer it there again.
	if (PathFrag.bStrictAdvance)
	{
		int32 Idx = FMath::Max(Cur, 1);
		while (Idx < NumPts - 1)
		{
			const FVector A = PathPoints[Idx - 1].Location;
			const FVector B = PathPoints[Idx].Location;
			FVector AB = B - A; AB.Z = 0.f;
			const float ABLenSq = AB.SizeSquared();
			FVector AP = CurrentLocation - A; AP.Z = 0.f;
			const bool bReached = FVector::DistSquared2D(CurrentLocation, B) <= FMath::Square(75.f);
			bool bPassed = !bReached && ABLenSq > KINDA_SMALL_NUMBER && FVector::DotProduct(AP, AB) / ABLenSq >= 0.99f;
			// Also "already further than the waypoint": closer to the next point than the waypoint itself. Otherwise a
			// unit pushed past sideways ran BACK to the waypoint (08.10., visible on the client).
			if (!bReached && !bPassed)
			{
				bPassed = FVector::DistSquared2D(CurrentLocation, PathPoints[Idx + 1].Location)
					< FVector::DistSquared2D(B, PathPoints[Idx + 1].Location);
			}
			// "Passed" alone is not enough: far to the side of the waypoint (ramp foot, 08.10.) the next
			// one is often behind the edge. Only advance if it is visible on the navmesh from here.
			if (bPassed && NavSys)
			{
				FNavLocation Here;
				FVector Hit;
				bPassed = NavSys->ProjectPointToNavigation(CurrentLocation, Here, FVector(100.f, 100.f, 300.f))
					&& !UNavigationSystemV1::NavigationRaycast(NavSys, Here.Location, PathPoints[Idx + 1].Location, Hit);
			}
			if (!bReached && !bPassed)
			{
				break;
			}
			++Idx;
		}
		PathFrag.CurrentPathPointIndex = FMath::Max(Cur, Idx);
		return;
	}
	const int32 StartSeg = FMath::Max(0, Cur - 1);                 // include the segment leading to the current target
	const int32 EndSeg = FMath::Min(NumPts - 2, Cur + 4);          // bounded look-ahead (cheap; realistic overshoot)
	int32 BestTargetIdx = Cur;
	float BestSegDistSq = TNumericLimits<float>::Max();
	for (int32 Seg = StartSeg; Seg <= EndSeg; ++Seg)
	{
		const FVector A = PathPoints[Seg].Location;
		const FVector B = PathPoints[Seg + 1].Location;
		FVector AB = B - A; AB.Z = 0.f;
		const float ABLenSq = AB.SizeSquared();
		if (ABLenSq <= KINDA_SMALL_NUMBER) continue;
		FVector AP = CurrentLocation - A; AP.Z = 0.f;
		const float T = FMath::Clamp(FVector::DotProduct(AP, AB) / ABLenSq, 0.f, 1.f);
		const FVector Proj = A + AB * T;
		const float DistSq = FVector::DistSquared2D(CurrentLocation, Proj);
		if (DistSq < BestSegDistSq)
		{
			BestSegDistSq = DistSq;
			BestTargetIdx = Seg + 1; // steer toward the forward end of the segment the unit is currently on
		}
	}
	PathFrag.CurrentPathPointIndex = FMath::Clamp(FMath::Max(Cur, BestTargetIdx), 0, NumPts - 1); // monotonic
}

UUnitMovementProcessor::UUnitMovementProcessor(): EntityQuery()
{
    // Run BEFORE steering, avoidance, and movement integration
    ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::Tasks; // Or potentially Input
    ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::Server | EProcessorExecutionFlags::Client);
    ProcessingPhase = EMassProcessingPhase::PrePhysics; // Good phase for pathfinding/intent
    
    bAutoRegisterWithProcessingPhases = true;
    bRequiresGameThreadExecution = true;
}

void UUnitMovementProcessor::InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager)
{
    Super::InitializeInternal(Owner, EntityManager);
    EntitySubsystem = UWorld::GetSubsystem<UMassEntitySubsystem>(Owner.GetWorld());
}

void UUnitMovementProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
    EntityQuery.Initialize(EntityManager);
    
    EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);        // READ current position
    EntityQuery.AddRequirement<FMassMoveTargetFragment>(EMassFragmentAccess::ReadWrite);  // READ the target location/speed
    EntityQuery.AddRequirement<FMassSteeringFragment>(EMassFragmentAccess::ReadWrite); // WRITE desired velocity
    EntityQuery.AddRequirement<FUnitNavigationPathFragment>(EMassFragmentAccess::ReadWrite); // Keep for managing path state
    EntityQuery.AddRequirement<FMassAIStateFragment>(EMassFragmentAccess::ReadOnly);
    EntityQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadOnly);
    EntityQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadOnly);
    EntityQuery.AddTagRequirement<FUnitMassTag>(EMassFragmentPresence::All);
    
    EntityQuery.AddTagRequirement<FMassStateRunTag>(EMassFragmentPresence::Any);   
    EntityQuery.AddTagRequirement<FMassStateChaseTag>(EMassFragmentPresence::Any);  
    EntityQuery.AddTagRequirement<FMassStatePatrolRandomTag>(EMassFragmentPresence::Any); 
    EntityQuery.AddTagRequirement<FMassStatePatrolTag>(EMassFragmentPresence::Any);
    EntityQuery.AddTagRequirement<FMassStatePatrolIdleTag>(EMassFragmentPresence::Any);
    EntityQuery.AddTagRequirement<FMassStateIdleTag>(EMassFragmentPresence::Any);
    
    EntityQuery.AddTagRequirement<FMassStateAttackTag>(EMassFragmentPresence::Any);   
    EntityQuery.AddTagRequirement<FMassStatePauseTag>(EMassFragmentPresence::Any);
    //EntityQuery.AddTagRequirement<FMassStateCastingTag>(EMassFragmentPresence::Any);
    
    EntityQuery.AddTagRequirement<FMassStateGoToBaseTag>(EMassFragmentPresence::Any);
    EntityQuery.AddTagRequirement<FMassStateGoToResourceExtractionTag>(EMassFragmentPresence::Any);
    EntityQuery.AddTagRequirement<FMassStateGoToBuildTag>(EMassFragmentPresence::Any);
    EntityQuery.AddTagRequirement<FMassStateGoToRepairTag>(EMassFragmentPresence::Any);

    EntityQuery.AddTagRequirement<FMassStateResourceExtractionTag>(EMassFragmentPresence::Any);
    EntityQuery.AddTagRequirement<FMassStateBuildTag>(EMassFragmentPresence::Any);
    EntityQuery.AddTagRequirement<FMassStateRepairTag>(EMassFragmentPresence::Any);
    
    EntityQuery.AddTagRequirement<FMassStateStopMovementTag>(EMassFragmentPresence::None);  
    EntityQuery.AddTagRequirement<FMassStateFrozenTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateIsAttackedTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateDeadTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassIsEffectAreaTag>(EMassFragmentPresence::None);
    // LUX-ANPASSUNG (16.08.2026): gates on FMassStopWhileAimingTag instead of
    // FMassRotateToMouseTag, so the directly controlled CameraUnit may run while
    // aiming. All other units carry both tags -> behavior unchanged.
    // Original: AddTagRequirement<FMassRotateToMouseTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStopWhileAimingTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FRunAnimationTag>(EMassFragmentPresence::None);
    
    EntityQuery.RegisterWithProcessor(*this);

	ClientEntityQuery.Initialize(EntityManager);
	ClientEntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
	ClientEntityQuery.AddRequirement<FMassMoveTargetFragment>(EMassFragmentAccess::ReadOnly);
	ClientEntityQuery.AddRequirement<FMassSteeringFragment>(EMassFragmentAccess::ReadWrite);
	ClientEntityQuery.AddRequirement<FUnitNavigationPathFragment>(EMassFragmentAccess::ReadWrite);
	ClientEntityQuery.AddRequirement<FMassAIStateFragment>(EMassFragmentAccess::ReadOnly);
	ClientEntityQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadOnly);
	ClientEntityQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadOnly);
	ClientEntityQuery.AddRequirement<FMassClientPredictionFragment>(EMassFragmentAccess::ReadWrite);
	// Optional: if the fragment is missing, only the brake is omitted - the unit must not be
	// filtered out of movement because of it.
	ClientEntityQuery.AddRequirement<FUnitReplicatedTransformFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);

    ClientEntityQuery.AddTagRequirement<FUnitMassTag>(EMassFragmentPresence::All);
    
    ClientEntityQuery.AddTagRequirement<FMassStateRunTag>(EMassFragmentPresence::Any);   
    ClientEntityQuery.AddTagRequirement<FMassStateChaseTag>(EMassFragmentPresence::Any);  
    ClientEntityQuery.AddTagRequirement<FMassStatePatrolRandomTag>(EMassFragmentPresence::Any); 
    ClientEntityQuery.AddTagRequirement<FMassStatePatrolTag>(EMassFragmentPresence::Any);
    ClientEntityQuery.AddTagRequirement<FMassStatePatrolIdleTag>(EMassFragmentPresence::Any);
    ClientEntityQuery.AddTagRequirement<FMassStateIdleTag>(EMassFragmentPresence::Any);
    
    ClientEntityQuery.AddTagRequirement<FMassStateAttackTag>(EMassFragmentPresence::Any);   
    ClientEntityQuery.AddTagRequirement<FMassStatePauseTag>(EMassFragmentPresence::Any);
    //ClientEntityQuery.AddTagRequirement<FMassStateCastingTag>(EMassFragmentPresence::Any);
    
    ClientEntityQuery.AddTagRequirement<FMassStateGoToBaseTag>(EMassFragmentPresence::Any);
    ClientEntityQuery.AddTagRequirement<FMassStateGoToResourceExtractionTag>(EMassFragmentPresence::Any);
    ClientEntityQuery.AddTagRequirement<FMassStateGoToBuildTag>(EMassFragmentPresence::Any);
    ClientEntityQuery.AddTagRequirement<FMassStateGoToRepairTag>(EMassFragmentPresence::Any);

    ClientEntityQuery.AddTagRequirement<FMassStateResourceExtractionTag>(EMassFragmentPresence::Any);
    ClientEntityQuery.AddTagRequirement<FMassStateBuildTag>(EMassFragmentPresence::Any);
    ClientEntityQuery.AddTagRequirement<FMassStateRepairTag>(EMassFragmentPresence::Any);
    
    ClientEntityQuery.AddTagRequirement<FMassStateStopMovementTag>(EMassFragmentPresence::None);  
    ClientEntityQuery.AddTagRequirement<FMassStateFrozenTag>(EMassFragmentPresence::None);
    ClientEntityQuery.AddTagRequirement<FMassStateIsAttackedTag>(EMassFragmentPresence::None);
    ClientEntityQuery.AddTagRequirement<FMassStateDeadTag>(EMassFragmentPresence::None);
    ClientEntityQuery.AddTagRequirement<FMassIsEffectAreaTag>(EMassFragmentPresence::None);
    // LUX-ANPASSUNG (16.08.2026): gates on FMassStopWhileAimingTag instead of
    // FMassRotateToMouseTag, so the directly controlled CameraUnit may run while
    // aiming. All other units carry both tags -> behavior unchanged.
    // Original: AddTagRequirement<FMassRotateToMouseTag>(EMassFragmentPresence::None);
    ClientEntityQuery.AddTagRequirement<FMassStopWhileAimingTag>(EMassFragmentPresence::None);
    ClientEntityQuery.AddTagRequirement<FRunAnimationTag>(EMassFragmentPresence::None);
    
	ClientEntityQuery.RegisterWithProcessor(*this);
}



void UUnitMovementProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	// See mass_scopes: makes this processor visible as column Exclusive/UUnitMovementProcessor in the CSV.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UUnitMovementProcessor);



    UWorld* World = GetWorld();
    if (!World) return;
    
    // Lazy-init EntitySubsystem on first Execute in case InitializeInternal ran before world subsystems were ready (common on clients)
    if (!EntitySubsystem)
    {
        EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>();
        if (!EntitySubsystem)
        {
            return;
        }
    }

    if (World->IsNetMode(NM_Client))
    {
        ExecuteClient(EntityManager, Context);
    }
    else
    {
        ExecuteServer(EntityManager, Context);
    }
}

void UUnitMovementProcessor::ExecuteClient(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
    UWorld* World = GetWorld();
    if (!World) return;

    // Measured ping (round trip) of the local player. A predicted unit is NORMALLY ahead of the server state by
    // ping x speed: the client sets off immediately, the server only after the command's one-way trip,
    // and its state arrives with the return trip. The distance brake must not brake that.
    float RoundTripSeconds = 0.f;
    if (const APlayerController* LocalPC = World->GetFirstPlayerController())
    {
        if (const APlayerState* LocalPS = LocalPC->PlayerState)
        {
            // Up to 1 s: 100-300 ms is normal on the internet, the calculation should apply there just the same.
            RoundTripSeconds = FMath::Clamp(LocalPS->GetPingInMilliseconds() / 1000.f, 0.f, 1.f);
        }
    }
    UNavigationSystemV1* NavSystem = UNavigationSystemV1::GetCurrent(World);
    const bool bHasNavSystem = (NavSystem != nullptr);

    ClientEntityQuery.ForEachEntityChunk(Context,
        [&](FMassExecutionContext& ChunkContext)
    {
        const int32 NumEntities = ChunkContext.GetNumEntities();
        if (NumEntities == 0) return;

        const TConstArrayView<FTransformFragment> TransformList = ChunkContext.GetFragmentView<FTransformFragment>();
        const TConstArrayView<FMassMoveTargetFragment> TargetList = ChunkContext.GetFragmentView<FMassMoveTargetFragment>();
        const TArrayView<FUnitNavigationPathFragment> PathList = ChunkContext.GetMutableFragmentView<FUnitNavigationPathFragment>();
        const TArrayView<FMassSteeringFragment> SteeringList = ChunkContext.GetMutableFragmentView<FMassSteeringFragment>();
        const TConstArrayView<FMassAIStateFragment> AIStateList = ChunkContext.GetFragmentView<FMassAIStateFragment>();
        const TConstArrayView<FMassAgentCharacteristicsFragment> CharList = ChunkContext.GetFragmentView<FMassAgentCharacteristicsFragment>();
        const TConstArrayView<FMassActorFragment> ActorList = ChunkContext.GetFragmentView<FMassActorFragment>();
        TArrayView<FMassClientPredictionFragment> PredList = ChunkContext.GetMutableFragmentView<FMassClientPredictionFragment>();
        const FUnitReplicatedTransformFragment* ReplXfList =
            ChunkContext.GetFragmentView<FUnitReplicatedTransformFragment>().GetData();

        for (int32 i = 0; i < NumEntities; ++i)
        {
            const FMassEntityHandle Entity = ChunkContext.GetEntity(i);
            if (!EntityManager.IsEntityValid(Entity)) continue;

            FMassSteeringFragment& Steering = SteeringList[i];
            Steering.DesiredVelocity = FVector::ZeroVector;

            const FMassAIStateFragment& AIState = AIStateList[i];
            const FMassMoveTargetFragment& MoveTarget = TargetList[i];
            

            if (!AIState.IsInitialized)
            {
                continue;
            }
            if (!AIState.CanMove)
            {
                continue;
            }

            const FTransform& CurrentMassTransform = TransformList[i].GetTransform();
            FUnitNavigationPathFragment& PathFrag = PathList[i];
            const FMassAgentCharacteristicsFragment& CharFrag = CharList[i];

            // Stationary worker states (Build / ResourceExtraction / Repair) must NOT be locally moved on
            // the client. A prediction left over from the preceding GoTo state (Pred.bHasData=true with a
            // now-frozen Location) makes this mover keep steering toward that stale point - and the
            // Pred.bHasData branch below bumps a zero DesiredSpeed up to 100 - so the unit drifts/jitters
            // while the server (DesiredSpeed=0, no prediction) stands completely still. Drop the stale
            // prediction and hold; the reconciler keeps the unit at the authoritative server position.
            {
                const bool bStationaryWorker =
                    DoesEntityHaveTag(EntityManager, Entity, FMassStateBuildTag::StaticStruct()) ||
                    DoesEntityHaveTag(EntityManager, Entity, FMassStateResourceExtractionTag::StaticStruct()) ||
                    DoesEntityHaveTag(EntityManager, Entity, FMassStateRepairTag::StaticStruct());
                if (bStationaryWorker)
                {
                    PredList[i].bHasData = false;
                    Steering.DesiredVelocity = FVector::ZeroVector;
                    PathFrag.ResetPath();
                    PathFrag.bIsPathfindingInProgress = false;
                    continue;
                }
            }

            FVector CurrentLocation = CurrentMassTransform.GetLocation();
            FVector FinalDestination = MoveTarget.Center;
            float DesiredSpeedUsed = MoveTarget.DesiredSpeed.Get();
            float AcceptanceRadiusUsed = MoveTarget.SlackRadius;

            FMassClientPredictionFragment& Pred = PredList[i];
            if (Pred.bHasData)
            {
                FinalDestination = Pred.Location;
                if (Pred.PredDesiredSpeed > KINDA_SMALL_NUMBER)
                {
                    DesiredSpeedUsed = Pred.PredDesiredSpeed;
                }
                else if (DesiredSpeedUsed <= KINDA_SMALL_NUMBER)
                {
                    // Only raise if there is anything to drive at all.
                    //
                    // AttackStateProcessor, ChaseStateProcessor and IdleStateProcessor deliberately
                    // place a prediction on their OWN position with PredDesiredSpeed=0 -
                    // meaning "stay here". When that was raised to 100 across the board,
                    // the unit constantly drove past its own point and back
                    // again: the jitter visible on the client (measured on 14.09.2026,
                    // prediction ON at own position with speed=0).
                    //
                    // So if it is already at the predicted point, 0 stays 0. Only when it is
                    // really away from it, the stopgap applies as before.
                    const float HoldRadius = (Pred.PredAcceptanceRadius > KINDA_SMALL_NUMBER)
                        ? Pred.PredAcceptanceRadius : 100.f;
                    if (FVector::DistSquared2D(CurrentLocation, Pred.Location) > FMath::Square(HoldRadius))
                    {
                        DesiredSpeedUsed = 100.f;
                    }
                }
                if (Pred.PredAcceptanceRadius > KINDA_SMALL_NUMBER)
                {
                    AcceptanceRadiusUsed = Pred.PredAcceptanceRadius;
                }
                else if (AcceptanceRadiusUsed <= KINDA_SMALL_NUMBER)
                {
                    AcceptanceRadiusUsed = 100.f;
                }
                // Clear the prediction ONLY when the UNIT has actually reached its predicted target.
                // PREVIOUS BUG: this compared MoveTarget.Center vs Pred.Location. With replication ON, the server
                // replicates MoveTarget.Center == the commanded target (== Pred.Location) almost immediately, so the
                // condition was satisfied the instant the bubble delivered the new MoveTarget.Center - while the unit
                // was still at the START (cur far away). That cleared the prediction every command, local movement
                // stopped, and the unit snapped on the next 10Hz replication tick ("held, then snaps"). With
                // replication OFF it never fired because MoveTarget.Center stayed stale. Per the invariant
                // "a prediction must not be cleared while the unit has not reached its target", gate the clear on the
                // UNIT's distance to Pred.Location, not the server target's.
                if (FVector::DistSquared2D(CurrentLocation, Pred.Location) <= FMath::Square(AcceptanceRadiusUsed) &&
                    FVector::DistSquared2D(CurrentLocation, MoveTarget.Center) <= FMath::Square(AcceptanceRadiusUsed))
                {
                    Pred.bHasData = false;
                }

                // NOTE on a rollback from 14.09.2026:
                //
                // There was briefly a second exit here that deleted the prediction
                // as soon as the server had first agreed with it and then deviated again. It did end
                // the measured backward drift in PatrolIdle, but exposed something
                // worse: without prediction the client falls back to
                // MoveTarget.Center - and after that ALL units ran back to the waypoint,
                // even after a move command from the CustomController.
                //
                // That means: the old prediction only HELD the unit in place. The
                // actual defect is that MoveTarget.Center on the client points to the
                // waypoint. Removing the prediction without fixing that makes it worse.
                // Do not try again before the origin of MoveTarget.Center on the
                // client has been clarified.
            }

            
            // ---- Distance brake ------------------------------------------------------
            // Never run far ahead of the authoritative position. The reasoning is at the top at
            // the switch RTS.ClientMaxVoraus; in short: units were measured permanently running 180 uu
            // beside their real position because mover and reconciler balanced each other.
            if (ReplXfList)
            {
                // Server state extrapolated to NOW (speed from the last two updates, age max.
                // RTS.ClientExtrapolateMax). Without it, at a 5 Hz bubble and full speed the client was
                // constantly 150-250 uu "ahead" and braked all the time (stop-and-go).
                //
                // Whether the server is driving is told unambiguously by its REPLICATED speed (MoveTarget.DesiredSpeed
                // is set from the bubble on the client) - unlike "how long has no new state arrived".
                // Measured 07.10.2026 on the dedicated server: fresh states on average every 0.3-0.6 s,
                // single ones up to 4.7 s - time alone considered driving servers to be standing.
                const bool bServerSaysMoving = MoveTarget.DesiredSpeed.Get() > 10.f;
                //
                // Age of the server state = time since ARRIVAL + half ping (server -> client trip). Hence
                // extrapolation uses "now + half ping"; the upper limit grows by the same amount.
                const float OneWaySeconds = RoundTripSeconds * 0.5f;
                FVector AuthoritativeLocation = ReplXfList[i].Transform.GetLocation();
                if (bServerSaysMoving && CVarRTS_ClientExtrapolateMax.GetValueOnAnyThread() > 0.f)
                {
                    const FVector Extrapolated = ReplXfList[i].GetExtrapolatedLocation(World->GetTimeSeconds() + OneWaySeconds,
                        CVarRTS_ClientExtrapolateMax.GetValueOnAnyThread() + OneWaySeconds);
                    // Never extrapolate past the goal: the server unit stops there. Without this limit the
                    // extrapolated state ran past the goal at the last speed on arrival, the client counted as
                    // "run ahead" and was zeroed shortly before the goal - then the reconciler dragged it along jerkily
                    // (measured 07.10.2026: ZeroedLead 1900-3650 per 2 s exactly at the end of every command).
                    const FVector RawLocation = AuthoritativeLocation;
                    const float RawToTarget = FVector::Dist2D(RawLocation, FinalDestination);
                    const FVector Step = Extrapolated - RawLocation;
                    const float StepLength = Step.Size2D();
                    AuthoritativeLocation = (StepLength > RawToTarget && StepLength > KINDA_SMALL_NUMBER)
                        ? RawLocation + Step * (RawToTarget / StepLength)
                        : Extrapolated;
                }
                const float MaxAhead = CVarRTS_ClientMaxAhead.GetValueOnAnyThread();

                // If the server is driving according to its speed, but its last state is older than the extrapolation
                // reaches, the client simply does NOT know the server state. Then do not brake - the prediction keeps
                // driving until fresh data arrives again. Measured 07.10.2026 on the dedicated server:
                // gaps up to 3.3 s, the seen server state lay 11-19 m behind although the group centers
                // of client and server were equal -> client stopped, then relocated by the reconciler.
                const float ExtrapolateMax = CVarRTS_ClientExtrapolateMax.GetValueOnAnyThread();
                const bool bServerDataStale = bServerSaysMoving && ReplXfList[i].LastFreshTime >= 0.0
                    && (World->GetTimeSeconds() - ReplXfList[i].LastFreshTime) > FMath::Max(ExtrapolateMax, 0.2f);

                // ---- Path sync -----------------------------------------------------------
                // Client and server each search their own path. Observed 08.10.: at a fork
                // one of 100 units repeatedly took a completely different route on the client than on the
                // server - the reconciler pulled it back, partly with a snap. So if the unit runs far
                // beside the extrapolated server state for a while, the client replans from the SERVER STATE:
                // the same start as on the server yields the same route.
                {
                    const float MismatchDistance = CVarRTS_ClientRouteMismatchDistance.GetValueOnAnyThread();
                    const bool bFreshCommand = Pred.CommandPredictTime >= 0.f
                        && (World->GetTimeSeconds() - Pred.CommandPredictTime) < CVarRTS_ClientFreshCommandWindow.GetValueOnAnyThread();
                    const bool bMismatch = MismatchDistance > 0.f && bServerSaysMoving && !bServerDataStale && !bFreshCommand
                        && bHasNavSystem && !AuthoritativeLocation.IsNearlyZero() && PathFrag.HasValidPath()
                        && FVector::Dist2D(CurrentLocation, AuthoritativeLocation) > MismatchDistance;
                    PathFrag.RouteMismatchSeconds = bMismatch ? PathFrag.RouteMismatchSeconds + Context.GetDeltaTimeSeconds() : 0.f;

                    if (bMismatch && PathFrag.RouteMismatchSeconds >= CVarRTS_ClientRouteMismatchSeconds.GetValueOnAnyThread()
                        && !PathFrag.bIsPathfindingInProgress)
                    {
                        PathFrag.RouteMismatchSeconds = 0.f;
                        FNavLocation ServerStart;
                        if (NavSystem->ProjectPointToNavigation(AuthoritativeLocation, ServerStart, NavMeshProjectionExtent))
                        {
                            PathFrag.ResetPath();
                            PathFrag.bIsPathfindingInProgress = true;
                            PathFrag.PathTargetLocation = FinalDestination;
                            RequestPathfindingAsync(Entity, ServerStart.Location, FinalDestination, false, RTS_GapPassClass(CharFrag));
                        }
                    }
                }

                if (MaxAhead > 0.f && !AuthoritativeLocation.IsNearlyZero() && !bServerDataStale)
                {
                    const float UndirectedDistance = FVector::Dist2D(CurrentLocation, AuthoritativeLocation);
                    // Directed via PROGRESS: lead = by how much the client is closer to the goal
                    // than the server. The first version used the direction "server -> goal" - if the server is
                    // already at the goal, this vector points anywhere, and stragglers counted as run ahead
                    // (measured 07.10.2026: 14 units 8-12 m behind the server, 1806 brakings in 2 s).
                    float AheadDistance = UndirectedDistance;
                    if (CVarRTS_ClientLeadDirectional.GetValueOnAnyThread() != 0)
                    {
                        AheadDistance = FMath::Max(0.f,
                            FVector::Dist2D(AuthoritativeLocation, FinalDestination) - FVector::Dist2D(CurrentLocation, FinalDestination));
                    }
                    // Normal lead of a prediction: the client sets off earlier by the OUTBOUND trip of the command
                    // -> speed x half ping (+ optional RTS.ClientLeadTime). The return trip is covered by the extrapolation.
                    const float ReplicationLead = DesiredSpeedUsed
                        * (OneWaySeconds + FMath::Max(0.f, CVarRTS_ClientLeadTime.GetValueOnAnyThread()));


                    // A freshly client-commanded move MAY run ahead - that is the
                    // immediate reaction to one's own click before the server confirms it.
                    const bool bFreshOrdered = Pred.CommandPredictTime >= 0.f
                        && (World->GetTimeSeconds() - Pred.CommandPredictTime) < CVarRTS_ClientFreshCommandWindow.GetValueOnAnyThread();

                    // (1) The SERVER is standing - then the client has nothing to predict.
                    //     Triggers on a different quantity than the one it influences, and
                    //     therefore cannot oscillate around its own switching point.
                    const int32 StillTicks = CVarRTS_ClientAuthStillTicks.GetValueOnAnyThread();

                    // LATCH. Switching on may check the distance - that happens once.
                    // Switching off depends ONLY on whether the server moves again. See the
                    // reasoning at FMassClientPredictionFragment::bAuthStillHalt: v2 also checked
                    // the distance right here and therefore oscillated around the tolerance.
                    const float StillTime = FUnitReplicatedTransformFragment::GetServerStillTime();
                    bool bServerNotMoving = false;
                    if (StillTime > 0.f)
                    {
                        // Time-based (see RTS.ClientServerStillTime) and DIRECTED: only hold when the
                        // client is closer to the goal than the standing server - i.e. has run ahead. If it is
                        // behind, it keeps driving to the goal. Before, the hold also stopped stragglers,
                        // which then stayed short of the goal (measured 07.10.2026, 6.6 m short).
                        const FVector RawServerLocation = ReplXfList[i].Transform.GetLocation();
                        bServerNotMoving = !bServerSaysMoving
                            && ReplXfList[i].IsServerStill(World->GetTimeSeconds(), StillTime)
                            && UndirectedDistance > CVarRTS_ClientAuthStillTolerance.GetValueOnAnyThread()
                            && FVector::Dist2D(CurrentLocation, FinalDestination) + CVarRTS_ClientAuthStillTolerance.GetValueOnAnyThread()
                               < FVector::Dist2D(RawServerLocation, FinalDestination);
                        Pred.bAuthStillHalt = bServerNotMoving;
                    }
                    else
                    {
                        // Old tick counting (RTS.ClientServerStillTime 0).
                        if (Pred.AuthStillStreak == 0)
                        {
                            Pred.bAuthStillHalt = false;
                        }
                        else if (StillTicks > 0
                            && Pred.AuthStillStreak >= StillTicks
                            && UndirectedDistance > CVarRTS_ClientAuthStillTolerance.GetValueOnAnyThread())
                        {
                            Pred.bAuthStillHalt = true;
                        }
                        bServerNotMoving = Pred.bAuthStillHalt;
                    }

                    // (2) Soft curve instead of switching threshold. Between Soft and MaxAhead
                    //     the speed falls linearly to 0 - there is no point left that
                    //     anything could oscillate around.
                    // Both limits shifted by the replication lag (RTS.ClientLeadTime).
                    const float Soft = FMath::Min(CVarRTS_ClientAheadSoft.GetValueOnAnyThread(),
                                                   MaxAhead - 1.f) + ReplicationLead;
                    const float MaxLead = MaxAhead + ReplicationLead;
                    const float Share = FMath::Clamp(
                        1.f - (AheadDistance - Soft) / FMath::Max(MaxLead - Soft, 1.f), 0.f, 1.f);

                    if (!bFreshOrdered && (bServerNotMoving || Share < 1.f))
                    {
                        const float PreviousSpeed = DesiredSpeedUsed;
                        DesiredSpeedUsed = bServerNotMoving ? 0.f : DesiredSpeedUsed * Share;

                        if (RTSDiagIsSelected(ActorList[i].Get()))
                        {
                        }

                        if (DesiredSpeedUsed <= KINDA_SMALL_NUMBER)
                        {

                            Steering.DesiredVelocity = FVector::ZeroVector;
                            continue;
                        }
                    }
                }
            }

            if (CharFrag.bIsFlying)
            {
            // Fliers steer in the PLANE (10.11.2026). The goal height is often the goal's ground height (Chase
            // sets LastGroundLocation), but the unit flies FlyHeight above it. With a 3D direction the
            // horizontal share (only it is applied) shrank to almost zero near the goal and before plateaus, and the
            // 3D arrival was never reached - the flier "hung" before cliffs. Height is regulated by the hover processor.
                if (FVector::DistSquared2D(CurrentLocation, FinalDestination) > FMath::Square(AcceptanceRadiusUsed))
                {
                    FVector MoveDir = (FinalDestination - CurrentLocation).GetSafeNormal2D();
                    Steering.DesiredVelocity = MoveDir * DesiredSpeedUsed;
                }
                continue;
            }

            // ============================================================================
            // Direct control (WASD): steer directly without pathfinding.
            //
            // With direct control the goal lies a fixed distance AHEAD of the unit and moves
            // along every frame. The path therefore constantly counted as outdated: measured, a new search
            // started about every 40 ms, and during a search the code below sets
            // DesiredVelocity to zero - visible in the log as alternating "Steer=797 / Steer=0".
            // Exactly that was the sluggish start. The player steers by sight here anyway,
            // so direct steering is the right behavior and not just a shortcut.
            // ============================================================================
            if (DoesEntityHaveTag(EntityManager, Entity, FMassDirectControlTag::StaticStruct()))
            {
                // Do NOT keep steering at the goal: otherwise the unit overshoots, turns back
                // and oscillates around the point - visible as wobbling while standing.
                const FVector ToTarget = FinalDestination - CurrentLocation;
                Steering.DesiredVelocity =
                    (ToTarget.SizeSquared2D() <= FMath::Square(AcceptanceRadiusUsed))
                        ? FVector::ZeroVector
                        : ToTarget.GetSafeNormal2D() * DesiredSpeedUsed;
                PathFrag.ResetPath();
                PathFrag.bIsPathfindingInProgress = false;
                continue;
            }
            
            if (const AUnitBase* UnitBase = Cast<AUnitBase>( ActorList[i].Get()))
            {
                if (const UCapsuleComponent* Capsule = UnitBase->GetCapsuleComponent())
                {
                    CurrentLocation.Z -= Capsule->GetScaledCapsuleHalfHeight()/2;
                }
            }
            
            // ----------------------------------------------------------------------------------
            // Arrival: radius at least as large as ONE movement step, and do not keep steering
            // at the goal. Reasoning at the field bArrivalGuardInPathMode in the header.
            //
            // Without the margin the unit at low frame rate jumps over the goal area
            // (at 10 FPS about 45 units per tick), so it never reaches it - and without
            // zeroing the target speed it keeps running, turns around and oscillates.
            // ----------------------------------------------------------------------------------
            // The margin applies ONLY to 'point counts as reached, reset path' - NOT
            // to stopping. The first version used the same enlarged radius for both,
            // so units counted as arrived hundreds of units before the goal and stayed
            // there: the stuck rate rose from 6 to 50 %. GetDeltaTimeSeconds here returns the
            // processor interval (0.1 s), correspondingly more with time dilation - the margin
            // is therefore additionally capped.
            float AcceptanceRadiusUsedForPath = AcceptanceRadiusUsed;
            if (bArrivalGuardInPathMode)
            {
                const float StepWidth = DesiredSpeedUsed * Context.GetDeltaTimeSeconds();
                const float Impact = FMath::Min(StepWidth * ArrivalRadiusStepFactor, AcceptanceRadiusUsed * 2.f);
                AcceptanceRadiusUsedForPath = FMath::Max(AcceptanceRadiusUsed, Impact);
            }

            if (FVector::DistSquared2D(CurrentLocation, FinalDestination) <= FMath::Square(AcceptanceRadiusUsedForPath))
            {
                PathFrag.ResetPath();
                PathFrag.bIsPathfindingInProgress = false;
            }

            // Stop only at the REAL arrival radius - otherwise the unit stops short of the goal.
            if (bArrivalGuardInPathMode
                && FVector::DistSquared2D(CurrentLocation, FinalDestination) <= FMath::Square(AcceptanceRadiusUsed))
            {
                // Do not keep steering at the goal - same rule as for direct control above.
                Steering.DesiredVelocity = FVector::ZeroVector;
            }
            // Replan only for a SUBSTANTIALLY different goal, not for every float difference.
            //
            // Before, this was `PathTargetLocation != FinalDestination` - an exact comparison.
            // When chasing an enemy the goal moves every tick, so the comparison is
            // practically always true: every round a new path search was started, and while it
            // runs, the branch further below sets `Steering.DesiredVelocity = ZeroVector`. The
            // unit therefore stood permanently still although its MoveTarget carried full speed, and the
            // path never got beyond two points because it was discarded again right away.
            // Exactly the picture from the measurement: TargetSpeed 900, offset 0, path points 2.
            else if ((!PathFrag.HasValidPath()
                      || FVector::Dist2D(PathFrag.PathTargetLocation, FinalDestination) > PathRetargetTolerance)
                     && !PathFrag.bIsPathfindingInProgress
                     && World->GetTimeSeconds() >= PathFrag.EarliestNextSearch)
            {
                // Begin a new path request if we have navigation; otherwise, steer directly.
                if (bHasNavSystem)
                {
                    PathFrag.bIsPathfindingInProgress = true;
                    
                    // IMPORTANT: We store exactly what we request (UNPROJECTED)
                    PathFrag.PathTargetLocation = FinalDestination;
                    
                    if (Pred.bHasData)
                    {
                        Pred.Location = FinalDestination;
                    }

                    FNavLocation ProjectedStartLocation;
                    if (NavSystem->ProjectPointToNavigation(CurrentLocation, ProjectedStartLocation, NavMeshProjectionExtent))
                    {
                        // FIX A: Activate the absolute brake immediately so momentum does not push us into the wall!
                        Steering.DesiredVelocity = FVector::ZeroVector; 
                        
                        // We pass FinalDestination directly to the pathfinder!
                        RequestPathfindingAsync(Entity, ProjectedStartLocation.Location, FinalDestination, PathFrag.bAutoRepath, RTS_GapPassClass(CharFrag));
                        PathFrag.bAutoRepath = false;
                    }
                    else
                    {
                        // CHANGED: No blind flight!
                        Steering.DesiredVelocity = FVector::ZeroVector;
                        PathFrag.bIsPathfindingInProgress = false;
                        PathFrag.ResetPath();
                    }
                }
                else
                {
                    // CHANGED: DirectSteer for ground troops WITHOUT a path is dangerous.
                    // If they have no path, they should stand still, not fly!
                    Steering.DesiredVelocity = FVector::ZeroVector; 
                    PathFrag.bIsPathfindingInProgress = false;
                }
            }
            else if (PathFrag.bIsPathfindingInProgress)
            {
                // CHANGED: No more blind running forward!
                // While computing the path we stand still, so as not to glitch through walls.
                Steering.DesiredVelocity = FVector::ZeroVector; 
            }
            else if (PathFrag.HasValidPath())
            {
                // NEW: If the navmesh under us was regenerated (EnergyWall built),
                // we discard the old path immediately so we replan in the next frame!
                if (!PathFrag.CurrentPath->IsValid())
                {
                    PathFrag.ResetPath();
                    Steering.DesiredVelocity = FVector::ZeroVector;
                    continue; 
                }

                const TArray<FNavPathPoint>& PathPoints = PathFrag.CurrentPath->GetPathPoints();

                // Monotonic projection-based advance (replaces proximity-only ++index that stalled on overshoot/
                // pushed-past waypoints -> backward "waypoint error", worst on FOLLOW). See helper above.
                RTS_AdvancePathIndexByProjection(PathFrag, PathPoints, CurrentLocation, NavSystem);

                if (PathPoints.IsValidIndex(PathFrag.CurrentPathPointIndex))
                {
                    FVector MoveDir = (PathPoints[PathFrag.CurrentPathPointIndex].Location - CurrentLocation).GetSafeNormal();
                    Steering.DesiredVelocity = MoveDir * DesiredSpeedUsed;
                }
                else
                {
                    PathFrag.ResetPath();
                }
            }
            else
            {
                 // CHANGED: DirectSteer for ground troops WITHOUT a path is dangerous.
                 // If they have no path, they should stand still, not fly!
                 Steering.DesiredVelocity = FVector::ZeroVector;
            }
        }
    });
}

void UUnitMovementProcessor::ExecuteServer(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
    UWorld* World = GetWorld();
    if (!World) return;
    UNavigationSystemV1* NavSystem = UNavigationSystemV1::GetCurrent(World);
    if (!NavSystem) return;

    EntityQuery.ForEachEntityChunk(Context,
        [&](FMassExecutionContext& ChunkContext)
    {
        const int32 NumEntities = ChunkContext.GetNumEntities();
        if (NumEntities == 0) return;

        const TConstArrayView<FTransformFragment> TransformList = ChunkContext.GetFragmentView<FTransformFragment>();
        const TArrayView<FMassMoveTargetFragment> TargetList = ChunkContext.GetMutableFragmentView<FMassMoveTargetFragment>();
        const TArrayView<FUnitNavigationPathFragment> PathList = ChunkContext.GetMutableFragmentView<FUnitNavigationPathFragment>();
        const TArrayView<FMassSteeringFragment> SteeringList = ChunkContext.GetMutableFragmentView<FMassSteeringFragment>();
        const TConstArrayView<FMassAIStateFragment> AIStateList = ChunkContext.GetFragmentView<FMassAIStateFragment>();
        const TConstArrayView<FMassAgentCharacteristicsFragment> CharList = ChunkContext.GetFragmentView<FMassAgentCharacteristicsFragment>();
        const TConstArrayView<FMassActorFragment> ActorList = ChunkContext.GetFragmentView<FMassActorFragment>();
            
        for (int32 i = 0; i < NumEntities; ++i)
        {
            const FMassEntityHandle Entity = ChunkContext.GetEntity(i);
            if (!EntityManager.IsEntityValid(Entity)) continue;

            FMassSteeringFragment& Steering = SteeringList[i];
            Steering.DesiredVelocity = FVector::ZeroVector; // Default to stopped for this frame

            const FMassAIStateFragment& AIState = AIStateList[i];
            FMassMoveTargetFragment& MoveTarget = TargetList[i];

            if (const AActor* Actor = ActorList[i].Get())
            {
                if (Actor->GetName().Contains(TEXT("ConstructionSite")) || Actor->GetName().Contains(TEXT("ConstructionUnit")))
                {
                }
            }

            if (!AIState.CanMove || !AIState.IsInitialized)
            {
                continue;
            }
            
            const FTransform& CurrentMassTransform = TransformList[i].GetTransform();
            FUnitNavigationPathFragment& PathFrag = PathList[i];
            const FMassAgentCharacteristicsFragment& CharFrag = CharList[i];
            
            FVector CurrentLocation = CurrentMassTransform.GetLocation();
            FVector FinalDestination = MoveTarget.Center;
            const float DesiredSpeed = MoveTarget.DesiredSpeed.Get();
            const float AcceptanceRadius = MoveTarget.SlackRadius;

            if (CharFrag.bIsFlying)
            {
                // Plane instead of 3D - see client branch above.
                if (FVector::DistSquared2D(CurrentLocation, FinalDestination) > FMath::Square(AcceptanceRadius))
                {
                    FVector MoveDir = (FinalDestination - CurrentLocation).GetSafeNormal2D();
                    Steering.DesiredVelocity = MoveDir * DesiredSpeed;
                }
                continue; 
            }

            // Direct control (WASD) - same reasoning as in the client branch above: the goal
            // moves along with the unit, every path search zeroes the steering in between. Also set on
            // the server, so server and client drive the same movement profile; otherwise the
            // reconciliation constantly corrects against a differently running server.
            if (DoesEntityHaveTag(EntityManager, Entity, FMassDirectControlTag::StaticStruct()))
            {
                // Observe arrival - see client branch above (wobbling while standing).
                const FVector ToTarget = FinalDestination - CurrentLocation;
                Steering.DesiredVelocity =
                    (ToTarget.SizeSquared2D() <= FMath::Square(AcceptanceRadius))
                        ? FVector::ZeroVector
                        : ToTarget.GetSafeNormal2D() * DesiredSpeed;
                PathFrag.ResetPath();
                PathFrag.bIsPathfindingInProgress = false;
                continue;
            }

            if (const AUnitBase* UnitBase = Cast<AUnitBase>( ActorList[i].Get()))
            {
                if (const UCapsuleComponent* Capsule = UnitBase->GetCapsuleComponent())
                {
                    CurrentLocation.Z -= Capsule->GetScaledCapsuleHalfHeight()/2;
                }
            }
     
            // ----------------------------------------------------------------------------------
            // Arrival: radius at least as large as ONE movement step, and do not keep steering
            // at the goal. Reasoning at the field bArrivalGuardInPathMode in the header.
            //
            // Without the margin the unit at low frame rate jumps over the goal area
            // (at 10 FPS about 45 units per tick), so it never reaches it - and without
            // zeroing the target speed it keeps running, turns around and oscillates.
            // ----------------------------------------------------------------------------------
            // The margin applies ONLY to 'point counts as reached, reset path' - NOT
            // to stopping. The first version used the same enlarged radius for both,
            // so units counted as arrived hundreds of units before the goal and stayed
            // there: the stuck rate rose from 6 to 50 %. GetDeltaTimeSeconds here returns the
            // processor interval (0.1 s), correspondingly more with time dilation - the margin
            // is therefore additionally capped.
            float AcceptanceRadiusForPath = AcceptanceRadius;
            if (bArrivalGuardInPathMode)
            {
                const float StepWidth = DesiredSpeed * Context.GetDeltaTimeSeconds();
                const float Impact = FMath::Min(StepWidth * ArrivalRadiusStepFactor, AcceptanceRadius * 2.f);
                AcceptanceRadiusForPath = FMath::Max(AcceptanceRadius, Impact);
            }

            if (FVector::DistSquared2D(CurrentLocation, FinalDestination) <= FMath::Square(AcceptanceRadiusForPath))
            {
                PathFrag.ResetPath();
                PathFrag.bIsPathfindingInProgress = false;
            }

            // Stop only at the REAL arrival radius - otherwise the unit stops short of the goal.
            if (bArrivalGuardInPathMode
                && FVector::DistSquared2D(CurrentLocation, FinalDestination) <= FMath::Square(AcceptanceRadius))
            {
                // Do not keep steering at the goal - same rule as for direct control above.
                Steering.DesiredVelocity = FVector::ZeroVector;
            }
            // Replan only for a SUBSTANTIALLY different goal, not for every float difference.
            //
            // Before, this was `PathTargetLocation != FinalDestination` - an exact comparison.
            // When chasing an enemy the goal moves every tick, so the comparison is
            // practically always true: every round a new path search was started, and while it
            // runs, the branch further below sets `Steering.DesiredVelocity = ZeroVector`. The
            // unit therefore stood permanently still although its MoveTarget carried full speed, and the
            // path never got beyond two points because it was discarded again right away.
            // Exactly the picture from the measurement: TargetSpeed 900, offset 0, path points 2.
            else if ((!PathFrag.HasValidPath()
                      || FVector::Dist2D(PathFrag.PathTargetLocation, FinalDestination) > PathRetargetTolerance)
                     && !PathFrag.bIsPathfindingInProgress
                     && World->GetTimeSeconds() >= PathFrag.EarliestNextSearch)
            {
                PathFrag.bIsPathfindingInProgress = true;
                
                // IMPORTANT: We store exactly what we request (UNPROJECTED)
                PathFrag.PathTargetLocation = FinalDestination;

                FNavLocation ProjectedStartLocation;
                if (NavSystem->ProjectPointToNavigation(CurrentLocation, ProjectedStartLocation, NavMeshProjectionExtent))
                {
                    // FIX A: Activate the absolute brake immediately so momentum does not push us into the wall!
                    Steering.DesiredVelocity = FVector::ZeroVector; 
                    
                    // We pass FinalDestination directly to the pathfinder!
                    RequestPathfindingAsync(Entity, ProjectedStartLocation.Location, FinalDestination, PathFrag.bAutoRepath, RTS_GapPassClass(CharFrag));
                    PathFrag.bAutoRepath = false;
                }
                else
                {
                    // CHANGED: No more blind flight! If we are not on the navmesh, we stand still.
                    Steering.DesiredVelocity = FVector::ZeroVector;
                    PathFrag.bIsPathfindingInProgress = false; 
                    PathFrag.ResetPath();
                }
            }
            else if (PathFrag.bIsPathfindingInProgress)
            {
            }
            else if (PathFrag.HasValidPath())
            {
                // NEW: If the navmesh under us was regenerated (EnergyWall built),
                // we discard the old path immediately so we replan in the next frame!
                if (!PathFrag.CurrentPath->IsValid())
                {
                    PathFrag.ResetPath();
                    Steering.DesiredVelocity = FVector::ZeroVector;
                    continue; 
                }

                const TArray<FNavPathPoint>& PathPoints = PathFrag.CurrentPath->GetPathPoints();

                // Monotonic projection-based advance (same logic as client; keeps server/client path-following
                // identical so their trajectories don't diverge extra — important since FOLLOW positions already
                // differ slightly between server and client).
                RTS_AdvancePathIndexByProjection(PathFrag, PathPoints, CurrentLocation, NavSystem);

                if (PathPoints.IsValidIndex(PathFrag.CurrentPathPointIndex))
                {
                    FVector MoveDir = (PathPoints[PathFrag.CurrentPathPointIndex].Location - CurrentLocation).GetSafeNormal();
                    Steering.DesiredVelocity = MoveDir * DesiredSpeed;
                }
                else
                {
                    PathFrag.ResetPath();
                }
            }
            else
            {
                 // CHANGED: On the server too, a ground troop without a path must not just run straight ahead.
                 Steering.DesiredVelocity = FVector::ZeroVector; 
            }
        }
    });
}


/**
 * Access point for a goal that is only reachable as a partial path from here.
 *
 * WHY (08.11.): If wall towers and energy walls close a base off into a nav island, the
 * tower center is no longer reachable from outside. Detour then returns a partial path to the
 * polygon closest to the goal AS THE CROW FLIES - for a base on a plateau that is the
 * foot of the cliff below the tower. The Xenos ran against the cliff there instead of going up the slope to
 * the outer side of the wall; only those that happened to appear on the right side
 * attacked.
 *
 * Remedy: sample rings around the goal and take the nearest ring on which a point is
 * FULLY reachable (no partial path); on that ring the shortest path wins. The result is
 * remembered for a few seconds per goal and start cell - otherwise an attack squad queries
 * the same up to 48 paths for every unit. "Nothing" found is remembered too (briefly), so a
 * truly unreachable goal does not cost the full search on every replan.
 */
static TAutoConsoleVariable<int32> CVarRTS_PathApproachSearch(
    TEXT("RTS.Path.ApproachSearch"),
    1,
    TEXT("1 = a partial path that ends far from its target (target on a nav island behind a cliff or wall) is replaced by ")
    TEXT("a full path to the nearest reachable point around the target (RTS_FindApproachPath). 0 = off (plain partial path)."),
    ECVF_Default);

/**
 * Goal behind an EnergyWall (10.11.2026): a peninsula whose neck a player closed with walls.
 *
 * The strict filter excludes the wall area, so the goal lies on a nav island. The partial path
 * ended at the shore closest as the crow flies - often on the other side of the water, far from the wall - and
 * RTS_FindApproachPath only searches up to 1000 uu around the goal. The Xenos stood on the wrong shore instead
 * of attacking the wall and its towers.
 *
 * Remedy: If the path WITH wall passage (default filter) reaches the goal fully, the blockade is at a
 * wall. This path is cut at the first wall entry (raycast per segment with the strict filter,
 * hit confirmed by area class) - the unit walks up to the wall, where it sees the wall towers.
 */
static TAutoConsoleVariable<int32> CVarRTS_PathWallApproach(
    TEXT("RTS.Path.WallApproach"),
    1,
    TEXT("1 = a target that is only blocked by an EnergyWall is approached up to the wall (path through the wall, ")
    TEXT("cut in front of it) instead of the nearest shore. 0 = off."),
    ECVF_Default);

/** Building gap pass class of a unit (URTSBuildingGapSubsystem): box = narrower half extent, else capsule radius. Flyers 0. */
static int32 RTS_GapPassClass(const FMassAgentCharacteristicsFragment& Char)
{
    if (Char.bIsFlying)
    {
        return 0;
    }
    const bool bBox = Char.bUseBoxComponent && Char.BoxExtent.X > 0.f && Char.BoxExtent.Y > 0.f;
    const float HalfWidth = bBox ? FMath::Min(Char.BoxExtent.X, Char.BoxExtent.Y) : Char.CapsuleRadius;
    return URTSBuildingGapSubsystem::GetPassClass(HalfWidth, bBox);
}

/** Is there wall area around P (ring up to Radius)? For the question whether a partial path already ends at a wall anyway. */
static bool RTS_IsNearEnergyWall(const ANavigationData* NavData, const FVector& P, float Radius)
{
    const ARecastNavMesh* Recast = Cast<const ARecastNavMesh>(NavData);
    if (!Recast)
    {
        return false;
    }
    FSharedConstNavQueryFilter OpenFilter = NavData->GetDefaultQueryFilter();
    for (const float R : { Radius * 0.5f, Radius })
    {
        for (int32 A = 0; A < 8; ++A)
        {
            const float Ang = A * (PI / 4.f);
            FNavLocation Proj;
            if (NavData->ProjectPoint(P + FVector(FMath::Cos(Ang) * R, FMath::Sin(Ang) * R, 0.f), Proj, FVector(40.f, 40.f, 300.f), OpenFilter)
                && Proj.NodeRef != INVALID_NAVNODEREF)
            {
                const UClass* Area = NavData->GetAreaClass(static_cast<int32>(Recast->GetPolyAreaID(Proj.NodeRef)));
                if (Area && Area->IsChildOf(UNavArea_EnergyWall::StaticClass()))
                {
                    return true;
                }
            }
        }
    }
    return false;
}

static FNavPathSharedPtr RTS_FindWallApproachPath(UNavigationSystemV1* NavSystem, const ANavigationData* NavData,
    const FSharedConstNavQueryFilter& StrictFilter, const FVector& Start, const FVector& Target)
{
    const ARecastNavMesh* Recast = Cast<const ARecastNavMesh>(NavData);
    if (!Recast)
    {
        return nullptr;
    }
    FSharedConstNavQueryFilter OpenFilter = NavData->GetDefaultQueryFilter();
    FPathFindingQuery Q(nullptr, *NavData, Start, Target, OpenFilter);
    Q.SetAllowPartialPaths(false);
    FPathFindingResult R = NavSystem->FindPathSync(Q, EPathFindingMode::Regular);
    if (!R.IsSuccessful() || !R.Path.IsValid() || R.Path->IsPartial() || R.Path->GetPathPoints().Num() < 2)
    {
        return nullptr;
    }

    auto IsWallAt = [&](const FVector& P) -> bool
    {
        FNavLocation Proj;
        if (!NavData->ProjectPoint(P, Proj, FVector(40.f, 40.f, 300.f), OpenFilter) || Proj.NodeRef == INVALID_NAVNODEREF)
        {
            return false;
        }
        const UClass* Area = NavData->GetAreaClass(static_cast<int32>(Recast->GetPolyAreaID(Proj.NodeRef)));
        return Area && Area->IsChildOf(UNavArea_EnergyWall::StaticClass());
    };

    TArray<FNavPathPoint>& Points = R.Path->GetPathPoints();
    for (int32 i = 0; i + 1 < Points.Num(); ++i)
    {
        const FVector A = Points[i].Location;
        const FVector B = Points[i + 1].Location;
        FVector Hit;
        if (!NavData->Raycast(A, B, Hit, StrictFilter))
        {
            continue;
        }
        const FVector Dir = (B - A).GetSafeNormal2D();
        // Confirm the hit: just behind it there must be wall area, otherwise it was an edge.
        if (!IsWallAt(Hit + Dir * 40.f) && !IsWallAt(Hit + Dir * 90.f))
        {
            continue;
        }
        // End slightly before the wall - not on its area, which the strict filter excludes.
        FVector End = Hit - Dir * 60.f;
        if (FVector::DistSquared2D(End, A) > FVector::DistSquared2D(Hit, A))
        {
            End = A;
        }
        Points.SetNum(i + 2);
        Points[i + 1].Location = End;
        if (FVector::Dist2D(End, A) < 1.f)
        {
            Points.SetNum(i + 1);
        }
        if (Points.Num() < 2)
        {
            // Already at the wall: a two-point path on the spot so the unit does not replan.
            const FNavPathPoint Stand = Points[0];
            Points.SetNum(1);
            Points.Add(Stand);
        }
        R.Path->SetIsPartial(true);
        R.Path->MarkReady();
        return R.Path;
    }
    return nullptr;
}

static FNavPathSharedPtr RTS_FindApproachPath(UNavigationSystemV1* NavSystem, const ANavigationData* NavData,
    const FSharedConstNavQueryFilter& Filter, const FVector& Start, const FVector& Target)
{
    struct FApproachEntry { FVector Point; double Time; bool bFound; };
    static FCriticalSection CacheLock;
    static TMap<FIntVector, FApproachEntry> Cache;

    const double Now = FPlatformTime::Seconds();
    const FIntVector Key((int32)FMath::FloorToInt(Target.X / 200.f), (int32)FMath::FloorToInt(Target.Y / 200.f),
        (int32)FMath::FloorToInt(Start.X / 3000.f) * 1000 + (int32)FMath::FloorToInt(Start.Y / 3000.f));

    auto FullPath = [&](const FVector& To) -> FNavPathSharedPtr
    {
        FPathFindingQuery Q(nullptr, *NavData, Start, To, Filter);
        Q.SetAllowPartialPaths(false);
        const FPathFindingResult R = NavSystem->FindPathSync(Q, EPathFindingMode::Regular);
        if (R.IsSuccessful() && R.Path.IsValid() && !R.Path->IsPartial() && R.Path->GetPathPoints().Num() > 1)
        {
            return R.Path;
        }
        return nullptr;
    };

    {
        FScopeLock Lock(&CacheLock);
        if (Cache.Num() > 512)
        {
            for (auto It = Cache.CreateIterator(); It; ++It)
            {
                if (Now - It->Value.Time > 10.0) It.RemoveCurrent();
            }
        }
        if (const FApproachEntry* E = Cache.Find(Key))
        {
            if (!E->bFound && Now - E->Time < 3.0)
            {
                return nullptr;
            }
            if (E->bFound && Now - E->Time < 8.0)
            {
                const FVector P = E->Point;
                Lock.Unlock();
                if (FNavPathSharedPtr Cached = FullPath(P))
                {
                    return Cached;
                }
            }
        }
    }

    static const float Radii[] = { 250.f, 450.f, 700.f, 1000.f };
    const int32 NumAngles = 12;
    FNavPathSharedPtr Best;
    FVector BestPoint = FVector::ZeroVector;
    for (const float Radius : Radii)
    {
        float BestLen = TNumericLimits<float>::Max();
        for (int32 A = 0; A < NumAngles; ++A)
        {
            const float Ang = (A + 0.5f * (Radius > 300.f && Radius < 800.f)) * (2.f * PI / NumAngles);
            const FVector Probe = Target + FVector(FMath::Cos(Ang) * Radius, FMath::Sin(Ang) * Radius, 0.f);
            FNavLocation Proj;
            if (!NavSystem->ProjectPointToNavigation(Probe, Proj, FVector(120.f, 120.f, 600.f), NavData, Filter))
            {
                continue;
            }
            if (FVector::Dist2D(Proj.Location, Target) > Radius + 150.f)
            {
                continue;
            }
            if (FNavPathSharedPtr P = FullPath(Proj.Location))
            {
                const float Len = P->GetLength();
                if (Len < BestLen)
                {
                    BestLen = Len;
                    Best = P;
                    BestPoint = Proj.Location;
                }
            }
        }
        if (Best.IsValid())
        {
            break;
        }
    }

    FScopeLock Lock(&CacheLock);
    Cache.Add(Key, FApproachEntry{ BestPoint, Now, Best.IsValid() });
    return Best;
}

void UUnitMovementProcessor::RequestPathfindingAsync(FMassEntityHandle Entity, FVector StartLocation, FVector EndLocation, bool bAutoRepath, int32 GapPassClass)
{
    UWorld* World = GetWorld();
    if (!World) return;

    UNavigationSystemV1* NavSystem = UNavigationSystemV1::GetCurrent(World);
    if (!NavSystem)
    {
        ResetPathfindingFlagDeferred(Entity);
        return;
    }

    ANavigationData* NavData = NavSystem->GetDefaultNavDataInstance(FNavigationSystem::ECreateIfEmpty::DontCreate);
    if (!NavData)
    {
        ResetPathfindingFlagDeferred(Entity);
        return;
    }
    
    const bool bClientWorld = World->IsNetMode(NM_Client);

    if (!CachedStrictFilter.IsValid())
    {
        FSharedNavQueryFilter NewFilter = NavData->GetDefaultQueryFilter()->GetCopy();
        // CHANGED: Exclude ONLY the EnergyWall! Base stays reachable.
        NewFilter->SetExcludedArea(NavData->GetAreaID(UNavArea_EnergyWall::StaticClass()));
        CachedStrictFilter = NewFilter;
    }
    
    if (!EvadeDiscardCounter.IsValid())
    {
        EvadeDiscardCounter = MakeShared<FThreadSafeCounter, ESPMode::ThreadSafe>();
    }

    // Units too wide for narrow building gaps also exclude those gap tiers (URTSBuildingGapSubsystem, 21.12.2026).
    FSharedConstNavQueryFilter PathFilter = CachedStrictFilter;
    if (GapPassClass > 0)
    {
        if (URTSBuildingGapSubsystem* Gaps = World->GetSubsystem<URTSBuildingGapSubsystem>())
        {
            PathFilter = Gaps->GetPathFilter(NavData, CachedStrictFilter, GapPassClass);
        }
    }

    AsyncTask(ENamedThreads::AnyBackgroundThreadNormalTask,
        [NavSystem, NavData, Entity, StartLocation, EndLocation, World, bClientWorld, bAutoRepath, StrictFilter = PathFilter, Counter = EvadeDiscardCounter] () mutable
    {
        // --- 1. STRICT MODE: hardcode exclusion ---
        // We use the cached filter
        
        // PROJECT THE GOAL - the actual fix (19.08.).
        //
        // The start had long been passed projected at the call site, the goal not
        // ("We pass FinalDestination directly to the pathfinder!"). Measured: of the
        // failed requests 85 % of goals were not on the navmesh at all, the remaining
        // 15 % on average 498 units off it. A goal that cannot be projected makes the WHOLE
        // query fail - even with SetAllowPartialPaths(true) - and returns a valid
        // path object with zero points. The movement processor then requests again in the next tick:
        // ~48500 failed requests per match, and workers standing before a construction site
        // although their MoveTarget carried full speed.
        //
        // If projection fails too, the raw goal is passed as before - then nothing is
        // gained, but nothing lost either.
        int32 TargetProjOk = -1;
        float TargetOffset = -1.f;
        FVector TargetForSearch = EndLocation;
        {
            FNavLocation TargetProj;
            if (NavSystem->ProjectPointToNavigation(EndLocation, TargetProj, FVector(200.f, 200.f, 500.f)))
            {
                TargetProjOk = 1;
                TargetOffset = FVector::Dist(EndLocation, TargetProj.Location);
                TargetForSearch = TargetProj.Location;
            }
            else
            {
                TargetProjOk = 0;
            }
        }

        FPathFindingQuery Query(nullptr, *NavData, StartLocation, TargetForSearch, StrictFilter);

        // Allows partial paths: it plans up to the shore because the island is now mathematically "infinitely" far away.
        Query.SetAllowPartialPaths(true); 

        FPathFindingResult PathResult = NavSystem->FindPathSync(Query, EPathFindingMode::Regular);
        bool bHasAccess = false;

        // Partial path ending far before the goal (goal on a nav island behind cliff or wall):
        // instead of ending at the shore closest as the crow flies, head for the nearest fully reachable point around
        // the goal - see RTS_FindApproachPath.
        if (PathResult.IsSuccessful() && PathResult.Path.IsValid() && PathResult.Path->IsPartial()
            && FVector::Dist2D(PathResult.Path->GetEndLocation(), TargetForSearch) > 200.f
            && CVarRTS_PathApproachSearch.GetValueOnAnyThread() > 0)
        {
            const FVector PartEnd = PathResult.Path->GetEndLocation();
            // If the partial path already ends at a wall (goal directly behind it, e.g. chase across the
            // wall), it stays: that is the point closest to the wall toward the goal, good for ranged units. Only an
            // end far from any wall - the shore opposite the peninsula - is replaced by the wall path.
            FNavPathSharedPtr WallAccess = (CVarRTS_PathWallApproach.GetValueOnAnyThread() > 0
                    && !RTS_IsNearEnergyWall(NavData, PartEnd, 350.f))
                ? RTS_FindWallApproachPath(NavSystem, NavData, StrictFilter, StartLocation, TargetForSearch)
                : nullptr;
            if (WallAccess.IsValid())
            {
                static FThreadSafeCounter WallReports;
                if (WallReports.Increment() % 50 == 1)
                {
                }
                PathResult.Path = WallAccess;
                PathResult.Result = ENavigationQueryResult::Success;
                bHasAccess = true;
            }
            else if (FNavPathSharedPtr Access = RTS_FindApproachPath(NavSystem, NavData, StrictFilter, StartLocation, TargetForSearch))
            {
                // Report rarely: partial path end versus access point, both as distance to the goal.
                static FThreadSafeCounter AccessReports;
                if (AccessReports.Increment() % 50 == 1)
                {
                }
                PathResult.Path = Access;
                PathResult.Result = ENavigationQueryResult::Success;
                bHasAccess = true;
            }
        }

        // --- 2. ESCAPE MODE FALLBACK ---
        if (PathResult.Result == ENavigationQueryResult::Fail)
        {
            // Inline escape filter (allows everything again)
            FSharedConstNavQueryFilter EscapeFilter = NavData->GetDefaultQueryFilter();
            
            FPathFindingQuery EscapeQuery(nullptr, *NavData, StartLocation, TargetForSearch, EscapeFilter);
            EscapeQuery.SetAllowPartialPaths(true);

            PathResult = NavSystem->FindPathSync(EscapeQuery, EPathFindingMode::Regular);

            if (PathResult.IsSuccessful() && PathResult.Path.IsValid() && PathResult.Path->GetPathPoints().Num() > 0)
            {
                const TArray<FNavPathPoint>& PathPoints = PathResult.Path->GetPathPoints();
                
                // What kind of polygon are we STARTING on?
                bool bStartsInWall = false;
                
                for (int32 i = 0; i < PathPoints.Num(); ++i)
                {
                    if (PathPoints[i].HasNodeRef())
                    {
                        const UClass* AreaClass = NavData->GetAreaClass(PathPoints[i].NodeRef);
                        // CHANGED: check for EnergyWall
                        bStartsInWall = AreaClass && AreaClass->IsChildOf(UNavArea_EnergyWall::StaticClass());
                        break; 
                    }
                }

                if (!bStartsInWall)
                {
                    // DIAGNOSTIC (18.08.): Here an already found partial path is thrown away if the
                    // unit is not stuck in an energy wall. After that it has NO path at all, and the
                    // movement processor requests again in the next tick - an endless loop. Measured
                    // were 47 standing builders per match with a valid start AND valid goal.
                    // Counted is how often a USABLE path (>1 point) is discarded; every
                    // hundredth discard is reported so the log does not flood.
                    if (PathPoints.Num() > 1)
                    {
                        const int32 Number = Counter.IsValid() ? Counter->Increment() : 0;
                        if (Number % 100 == 1)
                        {
                            UE_LOG(LogRTSMass, Warning,
                                TEXT("[Ausweichpfad] Teilpfad mit %d Punkten verworfen (nicht in Energiewand) - Verwerfung Nr. %d"),
                                PathPoints.Num(), Number);
                        }
                    }
                    PathResult.Result = ENavigationQueryResult::Fail;
                    PathResult.Path->ResetForRepath();
                }
                else
                {
                    int32 CutOffIndex = -1;
                    for (int32 i = 0; i < PathPoints.Num(); ++i)
                    {
                        if (!PathPoints[i].HasNodeRef()) continue;
                        const UClass* AreaClass = NavData->GetAreaClass(PathPoints[i].NodeRef);
                        // CHANGED: check for EnergyWall
                        const bool bIsObstacle = AreaClass && AreaClass->IsChildOf(UNavArea_EnergyWall::StaticClass());

                        if (!bIsObstacle) {
                            // FIX B: ANTI-TUNNELING CHECK
                            float DistToSafeGround = FVector::Dist2D(StartLocation, PathPoints[i].Location);
                            if (DistToSafeGround > 120.0f) // Tolerance value for wall thickness
                            {
                                PathResult.Result = ENavigationQueryResult::Fail;
                                PathResult.Path->ResetForRepath();
                                CutOffIndex = -1; 
                                break;
                            }

                            CutOffIndex = i + 1; 
                            break;
                        }
                    }

                    if (CutOffIndex > 0 && CutOffIndex < PathPoints.Num())
                    {
                        TArray<FNavPathPoint>& MutablePoints = const_cast<TArray<FNavPathPoint>&>(PathResult.Path->GetPathPoints());
                        MutablePoints.SetNum(CutOffIndex);
                    }
                }
            }
        }
        
        AsyncTask(ENamedThreads::GameThread,
            [Entity, PathResult, World, EndLocation, bClientWorld, bAutoRepath, bHasAccess, Counter, TargetProjOk, TargetOffset]() mutable
        {
            if (!World) return;

            UMassEntitySubsystem* EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>();
            if (!EntitySubsystem) return;

            FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

            if (!EntityManager.IsEntityValid(Entity)) return;

            EntityManager.Defer().PushCommand<FMassDeferredSetCommand>(
                [Entity, PathResult, EndLocation, bClientWorld, bAutoRepath, bHasAccess, World, Counter, TargetProjOk, TargetOffset](FMassEntityManager& System)
                {
                    if (FUnitNavigationPathFragment* PathFrag = System.GetFragmentDataPtr<FUnitNavigationPathFragment>(Entity))
                    {
                        PathFrag->bIsPathfindingInProgress = false;

                        // Goal not on the navmesh: short lockout, otherwise this request repeats
                        // every tick until the end of the match (see comment at EarliestNextSearch).
                        if (TargetProjOk == 0 && World)
                        {
                            PathFrag->EarliestNextSearch = World->GetTimeSeconds() + 2.f;
                        }

                        const bool bTargetChanged = FVector::DistSquared2D(PathFrag->PathTargetLocation, EndLocation) > FMath::Square(10.f);
                        if (bTargetChanged)
                        {
                            // DIAGNOSTIC: goal moved during the search - result expires.
                            if (Counter.IsValid())
                            {
                                const int32 Nr = Counter->Increment();
                                if (Nr % 100 == 1)
                                {
                                    UE_LOG(LogRTSMass, Warning,
                                        TEXT("[Pfadabgelehnt] Grund=ZielBewegt Nr=%d"), Nr);
                                }
                            }
                            return;
                        }

                        // DIAGNOSTIC: Why is a result not adopted? Acceptance requires
                        // MORE THAN ONE path point - a partial path of a boxed-in unit has exactly
                        // one. Then the unit stays without a path and requests again in the next
                        // tick. Exactly the picture of the standing builders (path points=0, searching=0).
                        if (Counter.IsValid()
                            && !(PathResult.IsSuccessful() && PathResult.Path.IsValid()
                                 && PathResult.Path->GetPathPoints().Num() > 1))
                        {
                            const int32 Nr = Counter->Increment();
                            if (Nr % 100 == 1)
                            {
                                const int32 PointList = PathResult.Path.IsValid()
                                    ? PathResult.Path->GetPathPoints().Num() : -1;
                                // Log the team too. Without it the line cannot be evaluated:
                                // both factions write into the same file. On 19.08. there remained
                                // 700-900 failed requests per match pointing to a region west
                                // behind the Sing base - without team info one cannot tell
                                // whose units issue them.
                                int32 TeamId = -1;
                                if (const FMassCombatStatsFragment* TeamStats =
                                        System.GetFragmentDataPtr<FMassCombatStatsFragment>(Entity))
                                {
                                    TeamId = TeamStats->TeamId;
                                }
                                // Log the state too. Suspicion: the remaining errors target
                                // GetPatrolHomeLocation - the home point is built PURELY ARITHMETICALLY from
                                // waypoint + scatter offset, without navmesh check (the counterpart
                                // SetNewRandomPatrolTarget uses GetRandomReachablePointInRadius). If
                                // a waypoint is near the map edge, the home point ends up outside.
                                // If the rejections come from Patrol/Idle states, that is the proof.
                                // StoredLocation is the home point from GetPatrolHomeLocation:
                                // waypoint + scatter offset, PURELY ARITHMETIC, without navmesh check (the
                                // counterpart SetNewRandomPatrolTarget uses
                                // GetRandomReachablePointInRadius). If the home point coincides with the
                                // rejected goal, it is the source of the remaining errors.
                                FVector Home = FVector::ZeroVector;
                                if (const FMassAIStateFragment* ZState =
                                        System.GetFragmentDataPtr<FMassAIStateFragment>(Entity))
                                {
                                    Home = ZState->StoredLocation;
                                }

                                // Which state drives the march? "Home = goal" means a
                                // state processor builds the command from StoredLocation - the state
                                // names which one. The command path via the controller is already
                                // ruled out (4 matches, 0 callstack hits), so it must be one
                                // of these processors.
                                const TCHAR* StateName = TEXT("?");
                                if (System.GetFragmentDataPtr<FMassAIStateFragment>(Entity))
                                {
                                    struct FTagProbe { const UScriptStruct* Typ; const TCHAR* Name; };
                                    const FTagProbe Samples[] = {
                                        { FMassStateRunTag::StaticStruct(),           TEXT("Run") },
                                        { FMassStateChaseTag::StaticStruct(),         TEXT("Chase") },
                                        { FMassStatePatrolRandomTag::StaticStruct(),  TEXT("PatrolRandom") },
                                        { FMassStatePatrolIdleTag::StaticStruct(),    TEXT("PatrolIdle") },
                                        { FMassStateIdleTag::StaticStruct(),          TEXT("Idle") },
                                        { FMassStateGoToBaseTag::StaticStruct(),      TEXT("GoToBase") },
                                        { FMassStateGoToBuildTag::StaticStruct(),     TEXT("GoToBuild") },
                                        { FMassStateGoToResourceExtractionTag::StaticStruct(), TEXT("GoToResource") },
                                    };
                                    for (const FTagProbe& Probe : Samples)
                                    {
                                        if (DoesEntityHaveTag(System, Entity, Probe.Typ))
                                        {
                                            StateName = Probe.Name;
                                            break;
                                        }
                                    }
                                }
                                // Log the goal itself. Since projecting the goal did NOT
                                // fix the error (100 % of the remaining failures have
                                // no navigation mesh at all within 200/200/500), the question is no
                                // longer why the search fails, but WHERE these goals are.
                                UE_LOG(LogRTSMass, Warning,
                                    TEXT("[Pfadabgelehnt] Team=%d Client=%d Zustand=%s Grund=%s Punkte=%d ZielProj=%d ZielVersatz=%.0f Ziel=(%.0f, %.0f, %.0f) Heim=(%.0f, %.0f) Nr=%d"),
                                    // Client or server? Both callstack attempts (command path and
                                    // UpdateMoveTarget) sat server-side and stayed empty - if the
                                    // failed requests come from the CLIENT, that explains both at once.
                                    // bClientWorld is already known here anyway.
                                    TeamId, bClientWorld ? 1 : 0, StateName,
                                    PathResult.IsSuccessful() ? TEXT("ZuWenigPunkte") : TEXT("SucheGescheitert"),
                                    PointList, TargetProjOk, TargetOffset,
                                    EndLocation.X, EndLocation.Y, EndLocation.Z,
                                    Home.X, Home.Y, Nr);
                            }
                        }

                        if (PathResult.IsSuccessful() && PathResult.Path.IsValid() && PathResult.Path->GetPathPoints().Num() > 1)
                        {
                            PathFrag->CurrentPath = PathResult.Path;
                            PathFrag->CurrentPathPointIndex = 1;
                            PathFrag->bStrictAdvance = bAutoRepath;

                            const FVector PathEndLoc = PathResult.Path->GetEndLocation();
                            if ((bAutoRepath || bHasAccess) && FVector::DistSquared(PathEndLoc, EndLocation) > FMath::Square(10.0f))
                            {
                                // Access path (RTS_FindApproachPath) likewise: the goal stays the enemy. If
                                // MoveTarget.Center were shortened to the access point, Chase would reset it to the enemy in the next
                                // tick and trigger a new search including brake every time.
                                // Automatic re-search (navmesh edge): the command's goal stays as it is.
                                // Before, MoveTarget.Center was also shortened to the end of a partial path here -
                                // if the search started on a wrong nav island (unit at the cliff), the end lay
                                // next to it: it "arrived" and stayed there until a new command came (08.10.).
                                // Still drive the partial path; when it ends, the processor replans regularly.
                                PathFrag->PathTargetLocation = EndLocation;
                            }
                            else if (FVector::DistSquared(PathEndLoc, EndLocation) > FMath::Square(10.0f))
                            {
                                PathFrag->PathTargetLocation = PathEndLoc;
                                // CLIENT: do NOT overwrite MoveTarget.Center with the LOCAL path end.
                                // MoveTarget.Center is the REPLICATED authoritative server endpoint (bubble TargetLoc,
                                // MassUnitReplicatorBase.cpp:357 -> ClientReplicationProcessor.cpp:358). The client-side
                                // pathfinding ends, especially at cliffs/DirtyAreas/navmesh holes, at a DIFFERENT point
                                // than the server's (partial paths / differing projection). If the client set its
                                // own endpoint, the unit would chase a different goal than the server, "never arrive" and
                                // jitter in place. The local path still steers via PathTargetLocation/CurrentPath;
                                // only the goal/arrival reference (MoveTarget.Center) stays server-authoritative.
                                if (!bClientWorld)
                                {
                                    if (FMassMoveTargetFragment* TargetFrag = System.GetFragmentDataPtr<FMassMoveTargetFragment>(Entity))
                                    {
                                        TargetFrag->Center = PathEndLoc;
                                    }
                                }
                                else
                                {
                                    // CLIENT FIX (partial path): the client mover steers to Pred.Location
                                    // (FinalDestination), NOT MoveTarget.Center. For a target that is NOT fully
                                    // reachable (gap / obstacle / off-nav / elevated) every path is PARTIAL and ends at
                                    // PathEndLoc != Pred.Location. The mover's re-request gate fires whenever
                                    // PathTargetLocation != FinalDestination, so the client re-requests EVERY frame
                                    // (pathing=1 forever), never reaches the follow-path branch, and stands still -
                                    // while the SERVER, which clamps MoveTarget.Center to PathEndLoc above, walks to the
                                    // navmesh edge. Mirror that clamp onto the PREDICTION only (MoveTarget.Center stays
                                    // server-authoritative): now PathTargetLocation == FinalDestination, the client
                                    // follows the partial path to the reachable edge and arrives, matching the server.
                                    if (FMassClientPredictionFragment* PredFrag = System.GetFragmentDataPtr<FMassClientPredictionFragment>(Entity))
                                    {
                                        if (PredFrag->bHasData)
                                        {
                                            PredFrag->Location = PathEndLoc;
                                        }
                                    }
                                }
                            }
                            else
                            {
                                PathFrag->PathTargetLocation = EndLocation;
                            }
                        }
                        else
                        {
                            PathFrag->ResetPath();
                        }
                    }
                });
        });
    });
}

// Create a new deferred version of your helper function
void UUnitMovementProcessor::ResetPathfindingFlagDeferred(FMassEntityHandle Entity)
{
     if (!EntitySubsystem) return; // Make sure EntitySubsystem is valid
     
     FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
     if (!EntityManager.IsEntityValid(Entity)) return;

     EntityManager.Defer().PushCommand<FMassDeferredSetCommand>(
         [Entity](FMassEntityManager& System)
         {
             if (FUnitNavigationPathFragment* PathFrag = System.GetFragmentDataPtr<FUnitNavigationPathFragment>(Entity))
             {
                 PathFrag->bIsPathfindingInProgress = false;
             }
         });
}