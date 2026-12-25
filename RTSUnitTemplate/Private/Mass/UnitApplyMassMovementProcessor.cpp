// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/UnitApplyMassMovementProcessor.h"
#include "Core/RTSLog.h"

#include "MassCommonFragments.h"
#include "MassActorSubsystem.h"
#include "MassCommonTypes.h"
#include "MassLODFragments.h"
#include "MassMovementFragments.h"
#include "MassNavigationFragments.h"
#include "Mass/UnitMassTag.h"
#include "Characters/Unit/BuildingBase.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "Characters/Unit/AbilityUnit.h"
#include "EngineUtils.h"

// Deadlock resolution at obstacles - the rationale is on the field bTangentialAvoidance
// in the header, so it sits where the switch is visible.
FVector UUnitApplyMassMovementProcessor::RedirectedAvoidanceForce(const FVector& EvadeForce, const FVector& TargetVelocity, const FVector& ActualVelocity) const
{
	if (!bTangentialAvoidance) return EvadeForce;
	if (EvadeForce.IsNearlyZero() || TargetVelocity.IsNearlyZero()) return EvadeForce;

	const FVector MoveDirection = TargetVelocity.GetSafeNormal();
	const float FrontalShare = FVector::DotProduct(EvadeForce, MoveDirection);
	if (FrontalShare >= 0.f) return EvadeForce;   // pushes along, no deadlock

	const FVector FrontalPart = MoveDirection * FrontalShare;
	FVector LateralPart = EvadeForce - FrontalPart;
	if (LateralPart.IsNearlyZero())
	{
		// Exactly head-on - then the geometry gives no side. Always pick the same side,
		// so two units do not push each other back and forth.
		LateralPart = FVector(-MoveDirection.Y, MoveDirection.X, 0.f);
	}

	// The total magnitude is preserved, it only moves to the sideways direction - but only if the unit
	// is really stuck. If it is still moving briskly (tank through the gap between two others), the
	// sideways forces of both neighbours almost cancel; blowing the tiny remainder up to full magnitude meant: full force
	// to the left, when crossing the middle full force to the right - the tanks wobbled (05.12.2026). Then
	// the natural sideways share stays; only when slowing below ~25 % of the target speed does the redirection kick in.
	const float TargetSpeed = TargetVelocity.Size2D();
	const float Progress = TargetSpeed > KINDA_SMALL_NUMBER ? FVector::DotProduct(ActualVelocity, MoveDirection) / TargetSpeed : 0.f;
	const float Stuck = 1.f - FMath::SmoothStep(0.25f, 0.6f, Progress);
	const FVector Redirected = LateralPart.GetSafeNormal() * EvadeForce.Size2D();
	const FVector Redirection = FMath::Lerp(LateralPart, Redirected, Stuck);
	return FrontalPart * FMath::Clamp(AvoidanceBrakeFactor, 0.f, 1.f) + Redirection;
}
#include "Mass/UnitNavigationFragments.h"
#include "Steering/MassSteeringFragments.h"
#include "NavigationSystem.h"
#include "NavigationData.h"
#include "AI/Navigation/NavigationTypes.h"
#include "NavMesh/RecastNavMesh.h"
#include "NavAreas/NavArea_Obstacle.h"
#include "ProfilingDebugging/CsvProfiler.h"

// NOTE: client-side avoidance weakening is now done PER-PROCESSOR at the source (UnitSeparationProcessor,
// UnitSoftAvoidanceProcessor, UnitMovingAvoidanceProcessor) so separation (the lateral-push jitter culprit)
// can be weakened hard while soft-avoidance (keeps units ON the navmesh at corners) stays full. The former
// blanket consumer scale (net.RTS.Client.AvoidanceForceScale) was removed in favor of that split.

UUnitApplyMassMovementProcessor::UUnitApplyMassMovementProcessor(): EntityQuery()
{

	//ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::Movement;
	//ExecutionOrder.ExecuteAfter.Add(UE::Mass::ProcessorGroupNames::Avoidance);
	ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::Movement;
	ExecutionOrder.ExecuteAfter.Add(UE::Mass::ProcessorGroupNames::Avoidance);
	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::Server | EProcessorExecutionFlags::Client);
	ProcessingPhase = EMassProcessingPhase::PrePhysics;
	bAutoRegisterWithProcessingPhases = true;
	bRequiresGameThreadExecution = true;
}

// Hard navmesh barrier for the movement step (see ClampStepToNavMesh).
static TAutoConsoleVariable<int32> CVarRTS_NavClamp(
	TEXT("RTS.Move.NavClamp"),
	1,
	TEXT("1 = a movement step that would leave the navmesh is clamped to the mesh edge (units slide along it). ")
	TEXT("Stops separation/avoidance/formation pushes from shoving units up cliffs. 0 = old behaviour (only soft avoidance afterwards)."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarRTS_NavClampRepathSeconds(
	TEXT("RTS.Move.NavClampRepathSeconds"),
	0.3f,
	TEXT("A unit clamped at a navmesh edge this long (while it wants to move) drops its path and plans a new one ")
	TEXT("from where it stands. Its old waypoint lies behind the edge, sliding alone never gets there."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarRTS_NavRecoverySearchRadius(
	TEXT("RTS.Move.NavRecoverySearchRadius"),
	1000.f,
	TEXT("A ground unit standing off the navmesh (further than one step) walks back to the nearest navmesh point ")
	TEXT("found within this horizontal radius. Without it, it gets no path and only gets pushed around."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarRTS_MoveDiag(
	TEXT("RTS.MoveDiag"),
	0,
	TEXT("Belegzeilen der Bewegungsuntersuchung ([Zeitschritt], Standwache, Blockiert-Quote). ")
	TEXT("0 = aus (Vorgabe seit 18.09.2026), 1 = an.")
	TEXT("")
	TEXT("WOFUER: diese Zeilen stammen aus der Arbeiter-Haenger-Untersuchung und liefen seitdem ")
	TEXT("dauerhaft mit - im normalen Spiel neun Meldungen in 90 Sekunden. Sie sitzen auf rund ")
	TEXT("40 Zaehlern, die in der heissen Schleife je Einheit mitgefuehrt werden. Der Schalter ")
	TEXT("legt die MELDUNGEN still; die Zaehler selbst bleiben vorerst stehen, weil sie aus der ")
	TEXT("Chunk-Lambda herauszuloesen ein eigener, zu messender Eingriff waere und kein Aufraeumen."),
	ECVF_Default);


void UUnitApplyMassMovementProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.Initialize(EntityManager);
	
	EntityQuery.AddRequirement<FMassVelocityFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FMassForceFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FMassAIStateFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddTagRequirement<FUnitMassTag>(EMassFragmentPresence::All);
	EntityQuery.AddRequirement<FMassSteeringFragment>(EMassFragmentAccess::ReadOnly); 
	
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
	// FMassRotateToMouseTag, so the directly controlled CameraUnit may walk while
	// aiming. All other units carry both tags -> behaviour unchanged.
	// Original: AddTagRequirement<FMassRotateToMouseTag>(EMassFragmentPresence::None);
	EntityQuery.AddTagRequirement<FMassStopWhileAimingTag>(EMassFragmentPresence::None);
	EntityQuery.AddTagRequirement<FRunAnimationTag>(EMassFragmentPresence::None);
	
	EntityQuery.AddConstSharedRequirement<FMassMovementParameters>(EMassFragmentPresence::All);
	
	// Replan when the navmesh barrier holds the unit at an edge.
	EntityQuery.AddRequirement<FUnitNavigationPathFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.RegisterWithProcessor(*this);

	ClientEntityQuery.Initialize(EntityManager);
	ClientEntityQuery.AddRequirement<FMassVelocityFragment>(EMassFragmentAccess::ReadWrite);
	ClientEntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadWrite);
	ClientEntityQuery.AddRequirement<FMassForceFragment>(EMassFragmentAccess::ReadWrite);
	ClientEntityQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadOnly);
	ClientEntityQuery.AddRequirement<FMassAIStateFragment>(EMassFragmentAccess::ReadOnly);
	ClientEntityQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadOnly);
	//ClientEntityQuery.AddTagRequirement<FUnitMassTag>(EMassFragmentPresence::All);
	ClientEntityQuery.AddRequirement<FMassSteeringFragment>(EMassFragmentAccess::ReadOnly);
	ClientEntityQuery.AddConstSharedRequirement<FMassMovementParameters>(EMassFragmentPresence::All);
	// Mirror relevant state tags on client to limit work to moving entities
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
	// FMassRotateToMouseTag, so the directly controlled CameraUnit may walk while
	// aiming. All other units carry both tags -> behaviour unchanged.
	// Original: AddTagRequirement<FMassRotateToMouseTag>(EMassFragmentPresence::None);
	ClientEntityQuery.AddTagRequirement<FMassStopWhileAimingTag>(EMassFragmentPresence::None);
	ClientEntityQuery.AddTagRequirement<FRunAnimationTag>(EMassFragmentPresence::None);
	
	ClientEntityQuery.AddRequirement<FUnitNavigationPathFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	ClientEntityQuery.RegisterWithProcessor(*this);
}

void UUnitApplyMassMovementProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	// See mass_scopes: makes this processor visible as column Exclusive/UUnitApplyMassMovementProcessor in the CSV.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UUnitApplyMassMovementProcessor);



    const float DeltaTime = FMath::Min(0.1f, Context.GetDeltaTimeSeconds());
    if (DeltaTime <= 0.0f)
    {
        return;
    }

	UWorld* World = GetWorld();
	if (!World) return;
	
    if (World->IsNetMode(NM_Client))
    {
        ExecuteClient(EntityManager, Context);
    }
    else
    {
        ExecuteServer(EntityManager, Context);
    }
}

void UUnitApplyMassMovementProcessor::ExecuteClient(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
    const float DeltaTime = FMath::Min(0.1f, Context.GetDeltaTimeSeconds());

    ClientEntityQuery.ForEachEntityChunk(Context, [this, DeltaTime, &EntityManager](FMassExecutionContext& LocalContext)
    {
        const int32 NumEntities = LocalContext.GetNumEntities();
        if (NumEntities == 0) return;

        const FMassMovementParameters& MovementParams = LocalContext.GetConstSharedFragment<FMassMovementParameters>();
        const TConstArrayView<FMassSteeringFragment> SteeringList = LocalContext.GetFragmentView<FMassSteeringFragment>();
        const TArrayView<FTransformFragment> LocationList = LocalContext.GetMutableFragmentView<FTransformFragment>();
        const TArrayView<FMassForceFragment> ForceList = LocalContext.GetMutableFragmentView<FMassForceFragment>();
        const TArrayView<FMassVelocityFragment> VelocityList = LocalContext.GetMutableFragmentView<FMassVelocityFragment>();
        const TConstArrayView<FMassAgentCharacteristicsFragment> CharacteristicsList = LocalContext.GetFragmentView<FMassAgentCharacteristicsFragment>();
        const TArrayView<FUnitNavigationPathFragment> NavPathList = LocalContext.GetMutableFragmentView<FUnitNavigationPathFragment>();
        const float NavClampRepathSeconds = CVarRTS_NavClampRepathSeconds.GetValueOnAnyThread();
        const float NavRecoverySearchRadius = CVarRTS_NavRecoverySearchRadius.GetValueOnAnyThread();
        const TConstArrayView<FMassAIStateFragment> AIStateList = LocalContext.GetFragmentView<FMassAIStateFragment>();
        const TConstArrayView<FMassActorFragment> ActorList = LocalContext.GetFragmentView<FMassActorFragment>();

        const bool bFreezeXY = LocalContext.DoesArchetypeHaveTag<FMassStateStopXYMovementTag>();
        // Workers may still go right up to resource/construction site/base - their surroundings are often cut out
        // of the navmesh, the barrier would stop them at the rim.
        const bool bNavClampChunk = CVarRTS_NavClamp.GetValueOnAnyThread() != 0
            && !LocalContext.DoesArchetypeHaveTag<FMassStateGoToResourceExtractionTag>()
            && !LocalContext.DoesArchetypeHaveTag<FMassStateResourceExtractionTag>()
            && !LocalContext.DoesArchetypeHaveTag<FMassStateGoToBuildTag>()
            && !LocalContext.DoesArchetypeHaveTag<FMassStateBuildTag>()
            && !LocalContext.DoesArchetypeHaveTag<FMassStateGoToBaseTag>()
            && !LocalContext.DoesArchetypeHaveTag<FMassStateGoToRepairTag>()
            && !LocalContext.DoesArchetypeHaveTag<FMassStateRepairTag>();
        
        for (int32 EntityIndex = 0; EntityIndex < NumEntities; ++EntityIndex)
        {
            FMassVelocityFragment& Velocity = VelocityList[EntityIndex];
            const FMassSteeringFragment& Steering = SteeringList[EntityIndex];
            FMassForceFragment& Force = ForceList[EntityIndex];
            FTransform& CurrentTransform = LocationList[EntityIndex].GetMutableTransform();
            const FMassAIStateFragment& AIState = AIStateList[EntityIndex];

            if (!AIState.CanMove)
            {
                Velocity.Value = FVector::ZeroVector;
                Force.Value = FVector::ZeroVector;
                continue;
            }

            if (const AActor* Actor = ActorList[EntityIndex].Get())
            {
                if (Actor->GetName().Contains(TEXT("ConstructionSite")) || Actor->GetName().Contains(TEXT("ConstructionUnit")))
                {
                }
            }

            // DIAGNOSTIC (17.08.2026): does this applier even run on the client for the directly controlled
            // unit? After I removed my velocity write, Silvan reports "ice skating" again,
            // i.e. Velocity=0 - that would only be explainable if this branch does not reach the
            // entity or it gets slowed down here. Only the directly controlled
            // unit, at most three times per second.
            if (DoesEntityHaveTag(EntityManager, LocalContext.GetEntity(EntityIndex),
                                  FMassDirectControlTag::StaticStruct()))
            {
                static double LastOutput = 0.0;
                const double Now = FPlatformTime::Seconds();
                if (CVarRTS_MoveDiag.GetValueOnAnyThread() != 0 && Now - LastOutput > 0.33)
                {
                    LastOutput = Now;
                }
            }

            const float OriginalZVelocity = Velocity.Value.Z;
            const FVector DesiredVelocity = Steering.DesiredVelocity;
            const FVector AvoidanceForce = Force.Value;
            const float MaxSpeed = MovementParams.MaxSpeed;
            const float Acceleration = MovementParams.MaxAcceleration;

            const FVector CurrentHorizontalVelocity(Velocity.Value.X, Velocity.Value.Y, 0.f);
            const FVector DesiredHorizontalVelocity(DesiredVelocity.X, DesiredVelocity.Y, 0.f);
            // Avoidance Force is already weakened per-source on the client (separation/moving scaled down,
            // soft-avoidance kept full); integrate it as-is here.
            const FVector HorizontalAvoidanceForce(AvoidanceForce.X, AvoidanceForce.Y, 0.f);

            FVector AccelInput = (DesiredHorizontalVelocity - CurrentHorizontalVelocity);
            AccelInput = AccelInput.GetClampedToMaxSize(Acceleration);
            const FVector EffectiveAvoidanceForce = RedirectedAvoidanceForce(HorizontalAvoidanceForce, DesiredHorizontalVelocity, CurrentHorizontalVelocity);
            FVector HorizontalVelocityDelta = (AccelInput + EffectiveAvoidanceForce) * DeltaTime * 4.f;

            FVector NewHorizontalVelocity = CurrentHorizontalVelocity + HorizontalVelocityDelta;
            NewHorizontalVelocity = NewHorizontalVelocity.GetClampedToMaxSize(MaxSpeed);

            if (bFreezeXY)
            {
                Velocity.Value = FVector(0.f, 0.f, OriginalZVelocity);
            }
            else
            {
                Velocity.Value = FVector(NewHorizontalVelocity.X, NewHorizontalVelocity.Y, OriginalZVelocity);
            }

            const FVector CurrentLocation = CurrentTransform.GetLocation();
            FVector NewLocation = CurrentLocation + Velocity.Value * DeltaTime;

            UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(LocalContext.GetWorld());
            const FMassAgentCharacteristicsFragment& Characteristics = CharacteristicsList[EntityIndex];

            if (NavSys && !Characteristics.bIsFlying)
            {
                const FVector ProjectionExtent(Characteristics.CapsuleRadius * 4.0f, Characteristics.CapsuleRadius * 4.0f, SoftAvoidanceZExtent);

                FNavLocation ProjectedLocation;
                // Use capsule-based extent to detect if we are on the mesh or inside a DirtyArea
                bool bNeedsAvoidance = false;
                // The step was stopped at a navmesh edge.
                bool bClampedAtEdge = false;
                const bool bProjected = NavSys->ProjectPointToNavigation(NewLocation, ProjectedLocation, ProjectionExtent);
                const float OffMesh2D = bProjected ? FVector::Dist2D(NewLocation, ProjectedLocation.Location) : 0.f;
                if (!bProjected || OffMesh2D > 5.f)
                {
                    bNeedsAvoidance = true;

                    // HARD BARRIER: the step would leave the navmesh. Separation, avoidance and
                    // formation steering are forces in the plane - they do not ask where they push. Without
                    // the barrier the unit ended up beside the mesh, and the ground height pulled it up the cliff.
                    // The step ends at the nearest mesh point: the unit slides along the edge.
                    // Only for freshly crossed edges (distance <= step length or capsule radius) - whoever
                    // is already far off is not teleported but guided back as before.
                    if (bProjected && bNavClampChunk
                        && OffMesh2D <= FMath::Max(FVector::Dist2D(NewLocation, CurrentLocation) + 10.f, Characteristics.CapsuleRadius))
                    {
                        // Outward normal of the edge: from the mesh point to the rejected step target.
                        FVector EdgeNormal(NewLocation.X - ProjectedLocation.Location.X, NewLocation.Y - ProjectedLocation.Location.Y, 0.f);
                        EdgeNormal.Normalize();

                        NewLocation.X = ProjectedLocation.Location.X;
                        NewLocation.Y = ProjectedLocation.Location.Y;

                        // Velocity: only remove the component INTO the edge, the rest (along the edge)
                        // stays. Measured 07.10.: the first version set it to the set-back jump
                        // (step/DeltaTime) - that pointed somewhere else every frame, and the rotation that
                        // follows the velocity (RotateTowardsMovement) jittered.
                        const float IntoEdge = Velocity.Value.X * EdgeNormal.X + Velocity.Value.Y * EdgeNormal.Y;
                        if (IntoEdge > 0.f)
                        {
                            Velocity.Value.X -= EdgeNormal.X * IntoEdge;
                            Velocity.Value.Y -= EdgeNormal.Y * IntoEdge;
                        }

                        bClampedAtEdge = true;
                    }
                    else if (bNavClampChunk && !bFreezeXY)
                    {
                        // RETURN: the unit already stands further beside the mesh than one step
                        // explains (old push, spawn inside a building, barrier was off for its state).
                        // It cannot get back from there on its own: the UnitMovementProcessor finds no
                        // path for a start beside the mesh ("stay put"), the desired velocity
                        // stays zero, and only avoidance/separation forces still push it back and forth -
                        // that was the hanging with rotation jitter (07./08.10.). So here it walks
                        // back to the nearest mesh point itself, with a fixed direction (calm rotation). Afterwards
                        // the UnitMovementProcessor plans to the target as usual.
                        // Only if its path does NOT lead it to the mesh anyway.
                        FNavLocation RecoveryLocation = ProjectedLocation;
                        bool bRecoveryFound = bProjected;
                        if (!bRecoveryFound)
                        {
                            bRecoveryFound = NavSys->ProjectPointToNavigation(CurrentLocation, RecoveryLocation,
                                FVector(NavRecoverySearchRadius, NavRecoverySearchRadius, SoftAvoidanceZExtent));
                        }
                        if (bRecoveryFound)
                        {
                            FVector ToMesh(RecoveryLocation.Location.X - CurrentLocation.X, RecoveryLocation.Location.Y - CurrentLocation.Y, 0.f);
                            const float DistToMesh = ToMesh.Size();
                            const bool bPathLeadsToMesh = DesiredHorizontalVelocity.SizeSquared() > 1.f
                                && (DesiredHorizontalVelocity.GetSafeNormal2D() | ToMesh.GetSafeNormal2D()) > 0.f;
                            if (DistToMesh > KINDA_SMALL_NUMBER && !bPathLeadsToMesh)
                            {
                                const FVector Dir = ToMesh / DistToMesh;
                                const float RecoverySpeed = FMath::Max(MaxSpeed, 100.f);
                                const float Step = FMath::Min(DistToMesh, RecoverySpeed * DeltaTime);
                                NewLocation.X = CurrentLocation.X + Dir.X * Step;
                                NewLocation.Y = CurrentLocation.Y + Dir.Y * Step;
                                Velocity.Value.X = Dir.X * RecoverySpeed;
                                Velocity.Value.Y = Dir.Y * RecoverySpeed;

                                // Do NOT discard the path: every new search from beside the mesh could start on a
                                // wrong mesh island (08.10.: more hangers with that version).
                            }
                        }
                    }
                }
                else
                {
                    // NEW: check whether the projected point lies in a UNavArea_Obstacle (Energy Wall)!
                    if (const ARecastNavMesh* Recast = Cast<ARecastNavMesh>(NavSys->GetNavDataForProps(FNavAgentProperties())))
                    {
                        const uint32 PolyAreaID = Recast->GetPolyAreaID(ProjectedLocation.NodeRef);
                        const UClass* PolyAreaClass = Recast->GetAreaClass(PolyAreaID);
                        if (PolyAreaClass && PolyAreaClass->IsChildOf(UNavArea_Obstacle::StaticClass()))
                        {
                            bNeedsAvoidance = true;
                        }
                    }
                }

                if (bNeedsAvoidance)
                {
                    LocalContext.Defer().AddTag<FMassSoftAvoidanceTag>(LocalContext.GetEntity(EntityIndex));
                }

                // If the unit hangs at the edge, its path points behind the edge: the next
                // waypoint was planned before it was pushed aside, and now lies beyond
                // the cliff. Sliding alone never gets there - the direction flips every frame between
                // waypoint and edge (rotation jitter). So discard the path; the UnitMovementProcessor replans
                // on the next tick, from the current (mesh-projected) position.
                if (NavPathList.Num() > 0)
                {
                    FUnitNavigationPathFragment& NavPath = NavPathList[EntityIndex];
                    // VISIBILITY CHECK instead of a direction rule (08.10., log [RunStall]): path following advances
                    // the waypoint by proximity to the path segment (RTS_AdvancePathIndexByProjection).
                    // If a unit is pushed sideways past a cliff corner, it jumps to a
                    // waypoint BEHIND the corner - the straight line there goes over the cliff. It used to drive
                    // up, with the barrier it presses against the edge, gets no closer, and after 6 s
                    // the RunStall watchdog switches it to Idle (hanging until the next order).
                    // If it stands at the edge for a while, it is therefore checked whether the waypoint is even
                    // visible on the mesh. Only then replan - neighbours that press it against the edge
                    // while marching along it trigger nothing (waypoint visible).
                    // Second trigger (08.10., [RunStall] with navmesh data): units at the foot of a ramp
                    // stood ON the mesh, the barrier never kicked in (KantenSek=0), but the waypoint up on the
                    // ramp was not visible (SichtBlockiert=1) - the ramp side held them up. So
                    // also check when the unit is clearly slower than it wants to be. In a crowd
                    // this costs only one ray per 0.3 s; if the waypoint is visible, nothing happens.
                    const float DesiredSpeed2D = DesiredHorizontalVelocity.Size();
                    const bool bMuchTooSlow = DesiredSpeed2D > 100.f && DeltaTime > KINDA_SMALL_NUMBER
                        && FVector::Dist2D(NewLocation, CurrentLocation) / DeltaTime < DesiredSpeed2D * 0.35f;
                    if ((bClampedAtEdge || bMuchTooSlow) && DesiredSpeed2D > 1.f)
                    {
                        NavPath.NavClampSeconds += DeltaTime;
                    }
                    else
                    {
                        // Decay instead of resetting to zero: in a corner the barrier toggles frame by frame.
                        NavPath.NavClampSeconds = FMath::Max(0.f, NavPath.NavClampSeconds - DeltaTime * 0.5f);
                    }
                    if (NavPath.NavClampSeconds >= NavClampRepathSeconds)
                    {
                        NavPath.NavClampSeconds = 0.f;
                        if (NavPath.HasValidPath() && !NavPath.bIsPathfindingInProgress && NavPath.CurrentPath->IsValid())
                        {
                            const TArray<FNavPathPoint>& Points = NavPath.CurrentPath->GetPathPoints();
                            if (Points.IsValidIndex(NavPath.CurrentPathPointIndex))
                            {
                                FVector Hit;
                                if (UNavigationSystemV1::NavigationRaycast(NavSys, NewLocation, Points[NavPath.CurrentPathPointIndex].Location, Hit))
                                {
                                    NavPath.ResetPath();
                                    NavPath.bAutoRepath = true;
                                }
                            }
                        }
                    }
                }
            }

            CurrentTransform.SetTranslation(NewLocation);

            Force.Value = FVector::ZeroVector;
        }
    });
}

void UUnitApplyMassMovementProcessor::ExecuteServer(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
    const float DeltaTime = FMath::Min(0.1f, Context.GetDeltaTimeSeconds());

    // Blocked counter: units that WANT to walk (desired velocity set) but effectively
    // do not move. That is the symptom "stuck at a building", regardless of
    // whether the unit is currently following a computed path - the StuckTimer in the
    // UnitStateProcessor only works in waypoint mode and does not see this case.
    int32 BlockedUnits = 0;
    // Force balance of the blocked units - see comment at the counting site.
    double AvoidanceForceSum = 0.0;
    double CosineSum = 0.0;
    int32 WithAvoidanceForce = 0;
    int32 OpposingForceCount = 0;
    // Second explanation that must be checked: the tag FMassStateStopXYMovementTag sets
    // the velocity hard to zero (bFreezeXY further below) - independent of desired value and
    // path. If a blocked unit carries it, the avoidance force is not the cause at all.
    int32 BlockedWithFreeze = 0;
    double DesiredSpeedSum = 0.0;
    double ResultSpeedSum = 0.0;
    double PreviousSpeedSum = 0.0;
    double ForceVsTravelSum = 0.0;
    double DesiredVsTravelSum = 0.0;
    int32 WithTravel = 0;
    double AccelSum = 0.0;
    double DeltaTimeSum = 0.0;
    double StepSum = 0.0;
    int32 MovingUnits = 0;
    // Additionally separate: freshly spawned units (younger than 15 s). Exactly those
    // remain stuck at the building according to observation. The overall ratio alone is no good for that - it
    // also contains normal crowding in combat, which has nothing to do with spawning.
    int32 BlockedYoung = 0;
    int32 MovingYoung = 0;

    // Third, decisive metric: units that barely move from the spot over a longer
    // time - REGARDLESS of whether they want to walk.
    //
    // The ratio above only covers units with a set desired velocity. Whoever sticks to a
    // building because it no longer gets a movement order at all (state stuck instead of physics)
    // has desired velocity zero and does NOT show up there. Exactly this case is
    // counted here: remember the position per unit and check how long it has not moved.
    const double CurrentWorld = Context.GetWorld() ? Context.GetWorld()->GetTimeSeconds() : 0.0;
    int32 LongStationary = 0;
    int32 Observed = 0;
    // Counted separately: buildings naturally stand still and would otherwise inflate
    // the number. Only the rest is a finding.
    int32 StationaryBuildings = 0;
    // And the workers separately: they should never stand still for long, while a combat unit
    // on guard duty quite rightly does. Only this number matches the observation
    // "workers get stuck at the building".
    int32 StationaryWorkers = 0;
    int32 WorkersTotal = 0;
    // And the actual diagnostic value: in WHICH state are the stuck
    // workers? Only that says where the bug sits - in building, in gathering, on the way back.
    TMap<uint8, int32> StalledStateCounts;
    // The actual key figure. A worker in state Build or ResourceExtraction stands
    // still quite rightly - it is building or gathering, and these two make up 56 % of all
    // standstills. Counting them would dilute every improvement by more than half.
    // So only those are counted who WANT TO MOVE and still stand.
    int32 MovingWorkers = 0;
    int32 StalledMovingWorkers = 0;

    // Distance to the nearest building - for the hangers AND for all workers that want to walk.
    // Without the second distribution the first says nothing: if most workers travel near
    // buildings anyway, 'many hangers stand near buildings' would be no finding.
    if (Context.GetWorld() && (CurrentWorld - BuildingLocationsStamp > 1.0 || CurrentWorld < BuildingLocationsStamp))
    {
        BuildingLocationsStamp = CurrentWorld;
        BuildingLocations.Reset();
        for (TActorIterator<ABuildingBase> It(Context.GetWorld()); It; ++It)
        {
            if (*It) BuildingLocations.Add(It->GetActorLocation());
        }
    }
    int32 StalledNear = 0, StalledMid = 0, StalledFar = 0;
    // Force split by building proximity: the DynamicObstacleRegProcessor registers large
    // objects as a RING of many small sub-obstacles (100 radius each on the circumference),
    // and in MovingAvoidance every contact gets its own separation force, which are all
    // summed up. Close to a building the force would therefore have to be clearly larger
    // than in open field - if that is true, the ring is the cause.
    double ForceNearSum = 0.0; int32 ForceNearCount = 0;
    double ForceFarSum = 0.0; int32 ForceFarCount = 0;
    int32 AllNear = 0, AllMid = 0, AllFar = 0;

    EntityQuery.ForEachEntityChunk(Context, [this, DeltaTime, CurrentWorld, &DesiredSpeedSum, &ResultSpeedSum, &PreviousSpeedSum, &ForceVsTravelSum, &DesiredVsTravelSum, &WithTravel, &AccelSum, &DeltaTimeSum, &StepSum, &BlockedWithFreeze, &AvoidanceForceSum, &CosineSum, &WithAvoidanceForce, &OpposingForceCount, &BlockedUnits, &MovingUnits, &BlockedYoung, &MovingYoung, &LongStationary, &Observed, &StationaryBuildings, &StationaryWorkers, &WorkersTotal, &StalledStateCounts, &MovingWorkers, &StalledMovingWorkers, &StalledNear, &StalledMid, &StalledFar, &ForceNearSum, &ForceNearCount, &ForceFarSum, &ForceFarCount, &AllNear, &AllMid, &AllFar](FMassExecutionContext& LocalContext)
    {
        const int32 NumEntities = LocalContext.GetNumEntities();
        if (NumEntities == 0) return;

        const FMassMovementParameters& MovementParams = LocalContext.GetConstSharedFragment<FMassMovementParameters>();
        const TConstArrayView<FMassSteeringFragment> SteeringList = LocalContext.GetFragmentView<FMassSteeringFragment>();
        const TArrayView<FTransformFragment> LocationList = LocalContext.GetMutableFragmentView<FTransformFragment>();
        const TArrayView<FMassForceFragment> ForceList = LocalContext.GetMutableFragmentView<FMassForceFragment>();
        const TArrayView<FMassVelocityFragment> VelocityList = LocalContext.GetMutableFragmentView<FMassVelocityFragment>();
        const TConstArrayView<FMassAgentCharacteristicsFragment> CharacteristicsList = LocalContext.GetFragmentView<FMassAgentCharacteristicsFragment>();
        const TArrayView<FUnitNavigationPathFragment> NavPathList = LocalContext.GetMutableFragmentView<FUnitNavigationPathFragment>();
        const float NavClampRepathSeconds = CVarRTS_NavClampRepathSeconds.GetValueOnAnyThread();
        const float NavRecoverySearchRadius = CVarRTS_NavRecoverySearchRadius.GetValueOnAnyThread();
        const TConstArrayView<FMassAIStateFragment> AIStateList = LocalContext.GetFragmentView<FMassAIStateFragment>();
        const TConstArrayView<FMassActorFragment> ActorList = LocalContext.GetFragmentView<FMassActorFragment>();

        const bool bFreezeXY = LocalContext.DoesArchetypeHaveTag<FMassStateStopXYMovementTag>();
        // Workers may still go right up to resource/construction site/base - their surroundings are often cut out
        // of the navmesh, the barrier would stop them at the rim.
        const bool bNavClampChunk = CVarRTS_NavClamp.GetValueOnAnyThread() != 0
            && !LocalContext.DoesArchetypeHaveTag<FMassStateGoToResourceExtractionTag>()
            && !LocalContext.DoesArchetypeHaveTag<FMassStateResourceExtractionTag>()
            && !LocalContext.DoesArchetypeHaveTag<FMassStateGoToBuildTag>()
            && !LocalContext.DoesArchetypeHaveTag<FMassStateBuildTag>()
            && !LocalContext.DoesArchetypeHaveTag<FMassStateGoToBaseTag>()
            && !LocalContext.DoesArchetypeHaveTag<FMassStateGoToRepairTag>()
            && !LocalContext.DoesArchetypeHaveTag<FMassStateRepairTag>();

        for (int32 EntityIndex = 0; EntityIndex < NumEntities; ++EntityIndex)
        {
            FMassVelocityFragment& Velocity = VelocityList[EntityIndex];
            const FMassSteeringFragment& Steering = SteeringList[EntityIndex];
            FMassForceFragment& Force = ForceList[EntityIndex];
            FTransform& CurrentTransform = LocationList[EntityIndex].GetMutableTransform();
            const FMassAIStateFragment& AIState = AIStateList[EntityIndex];

            if (!AIState.CanMove)
            {
                Velocity.Value = FVector::ZeroVector;
                Force.Value = FVector::ZeroVector;
                continue;
            }

            if (const AActor* Actor = ActorList[EntityIndex].Get())
            {
                if (Actor->GetName().Contains(TEXT("ConstructionSite")) || Actor->GetName().Contains(TEXT("ConstructionUnit")))
                {
                }
            }

            const float OriginalZVelocity = Velocity.Value.Z;
            const FVector DesiredVelocity = Steering.DesiredVelocity;
            const FVector AvoidanceForce = Force.Value;
            const float MaxSpeed = MovementParams.MaxSpeed;
            const float Acceleration = MovementParams.MaxAcceleration;

            const FVector CurrentHorizontalVelocity(Velocity.Value.X, Velocity.Value.Y, 0.f);
            const FVector DesiredHorizontalVelocity(DesiredVelocity.X, DesiredVelocity.Y, 0.f);
            const FVector HorizontalAvoidanceForce(AvoidanceForce.X, AvoidanceForce.Y, 0.f);

            FVector AccelInput = (DesiredHorizontalVelocity - CurrentHorizontalVelocity);
            AccelInput = AccelInput.GetClampedToMaxSize(Acceleration);
            const FVector EffectiveAvoidanceForce = RedirectedAvoidanceForce(HorizontalAvoidanceForce, DesiredHorizontalVelocity, CurrentHorizontalVelocity);
            FVector HorizontalVelocityDelta = (AccelInput + EffectiveAvoidanceForce) * DeltaTime * 4.f;

            FVector NewHorizontalVelocity = CurrentHorizontalVelocity + HorizontalVelocityDelta;
            NewHorizontalVelocity = NewHorizontalVelocity.GetClampedToMaxSize(MaxSpeed);

            if (bFreezeXY)
            {
                Velocity.Value = FVector(0.f, 0.f, OriginalZVelocity);
            }
            else
            {
                Velocity.Value = FVector(NewHorizontalVelocity.X, NewHorizontalVelocity.Y, OriginalZVelocity);
            }

            const FVector CurrentLocation = CurrentTransform.GetLocation();
            FVector NewLocation = CurrentLocation + Velocity.Value * DeltaTime;

            UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(LocalContext.GetWorld());
            const FMassAgentCharacteristicsFragment& Characteristics = CharacteristicsList[EntityIndex];

            if (NavSys && !Characteristics.bIsFlying)
            {
                const FVector ProjectionExtent(Characteristics.CapsuleRadius * 4.0f, Characteristics.CapsuleRadius * 4.0f, SoftAvoidanceZExtent);

                FNavLocation ProjectedLocation;
                // Use capsule-based extent to detect if we are on the mesh or inside a DirtyArea
                bool bNeedsAvoidance = false;
                // The step was stopped at a navmesh edge.
                bool bClampedAtEdge = false;
                const bool bProjected = NavSys->ProjectPointToNavigation(NewLocation, ProjectedLocation, ProjectionExtent);
                const float OffMesh2D = bProjected ? FVector::Dist2D(NewLocation, ProjectedLocation.Location) : 0.f;
                if (!bProjected || OffMesh2D > 5.f)
                {
                    bNeedsAvoidance = true;

                    // HARD BARRIER: the step would leave the navmesh. Separation, avoidance and
                    // formation steering are forces in the plane - they do not ask where they push. Without
                    // the barrier the unit ended up beside the mesh, and the ground height pulled it up the cliff.
                    // The step ends at the nearest mesh point: the unit slides along the edge.
                    // Only for freshly crossed edges (distance <= step length or capsule radius) - whoever
                    // is already far off is not teleported but guided back as before.
                    if (bProjected && bNavClampChunk
                        && OffMesh2D <= FMath::Max(FVector::Dist2D(NewLocation, CurrentLocation) + 10.f, Characteristics.CapsuleRadius))
                    {
                        // Outward normal of the edge: from the mesh point to the rejected step target.
                        FVector EdgeNormal(NewLocation.X - ProjectedLocation.Location.X, NewLocation.Y - ProjectedLocation.Location.Y, 0.f);
                        EdgeNormal.Normalize();

                        NewLocation.X = ProjectedLocation.Location.X;
                        NewLocation.Y = ProjectedLocation.Location.Y;

                        // Velocity: only remove the component INTO the edge, the rest (along the edge)
                        // stays. Measured 07.10.: the first version set it to the set-back jump
                        // (step/DeltaTime) - that pointed somewhere else every frame, and the rotation that
                        // follows the velocity (RotateTowardsMovement) jittered.
                        const float IntoEdge = Velocity.Value.X * EdgeNormal.X + Velocity.Value.Y * EdgeNormal.Y;
                        if (IntoEdge > 0.f)
                        {
                            Velocity.Value.X -= EdgeNormal.X * IntoEdge;
                            Velocity.Value.Y -= EdgeNormal.Y * IntoEdge;
                        }

                        bClampedAtEdge = true;
                    }
                    else if (bNavClampChunk && !bFreezeXY)
                    {
                        // RETURN: the unit already stands further beside the mesh than one step
                        // explains (old push, spawn inside a building, barrier was off for its state).
                        // It cannot get back from there on its own: the UnitMovementProcessor finds no
                        // path for a start beside the mesh ("stay put"), the desired velocity
                        // stays zero, and only avoidance/separation forces still push it back and forth -
                        // that was the hanging with rotation jitter (07./08.10.). So here it walks
                        // back to the nearest mesh point itself, with a fixed direction (calm rotation). Afterwards
                        // the UnitMovementProcessor plans to the target as usual.
                        // Only if its path does NOT lead it to the mesh anyway.
                        FNavLocation RecoveryLocation = ProjectedLocation;
                        bool bRecoveryFound = bProjected;
                        if (!bRecoveryFound)
                        {
                            bRecoveryFound = NavSys->ProjectPointToNavigation(CurrentLocation, RecoveryLocation,
                                FVector(NavRecoverySearchRadius, NavRecoverySearchRadius, SoftAvoidanceZExtent));
                        }
                        if (bRecoveryFound)
                        {
                            FVector ToMesh(RecoveryLocation.Location.X - CurrentLocation.X, RecoveryLocation.Location.Y - CurrentLocation.Y, 0.f);
                            const float DistToMesh = ToMesh.Size();
                            const bool bPathLeadsToMesh = DesiredHorizontalVelocity.SizeSquared() > 1.f
                                && (DesiredHorizontalVelocity.GetSafeNormal2D() | ToMesh.GetSafeNormal2D()) > 0.f;
                            if (DistToMesh > KINDA_SMALL_NUMBER && !bPathLeadsToMesh)
                            {
                                const FVector Dir = ToMesh / DistToMesh;
                                const float RecoverySpeed = FMath::Max(MaxSpeed, 100.f);
                                const float Step = FMath::Min(DistToMesh, RecoverySpeed * DeltaTime);
                                NewLocation.X = CurrentLocation.X + Dir.X * Step;
                                NewLocation.Y = CurrentLocation.Y + Dir.Y * Step;
                                Velocity.Value.X = Dir.X * RecoverySpeed;
                                Velocity.Value.Y = Dir.Y * RecoverySpeed;

                                // Do NOT discard the path: every new search from beside the mesh could start on a
                                // wrong mesh island (08.10.: more hangers with that version).
                            }
                        }
                    }
                }
                else
                {
                    // NEW: check whether the projected point lies in a UNavArea_Obstacle (Energy Wall)!
                    if (const ARecastNavMesh* Recast = Cast<ARecastNavMesh>(NavSys->GetNavDataForProps(FNavAgentProperties())))
                    {
                        const uint32 PolyAreaID = Recast->GetPolyAreaID(ProjectedLocation.NodeRef);
                        const UClass* PolyAreaClass = Recast->GetAreaClass(PolyAreaID);
                        if (PolyAreaClass && PolyAreaClass->IsChildOf(UNavArea_Obstacle::StaticClass()))
                        {
                            bNeedsAvoidance = true;
                        }
                    }
                }

                if (bNeedsAvoidance)
                {
                    LocalContext.Defer().AddTag<FMassSoftAvoidanceTag>(LocalContext.GetEntity(EntityIndex));
                }

                // If the unit hangs at the edge, its path points behind the edge: the next
                // waypoint was planned before it was pushed aside, and now lies beyond
                // the cliff. Sliding alone never gets there - the direction flips every frame between
                // waypoint and edge (rotation jitter). So discard the path; the UnitMovementProcessor replans
                // on the next tick, from the current (mesh-projected) position.
                if (NavPathList.Num() > 0)
                {
                    FUnitNavigationPathFragment& NavPath = NavPathList[EntityIndex];
                    // VISIBILITY CHECK instead of a direction rule (08.10., log [RunStall]): path following advances
                    // the waypoint by proximity to the path segment (RTS_AdvancePathIndexByProjection).
                    // If a unit is pushed sideways past a cliff corner, it jumps to a
                    // waypoint BEHIND the corner - the straight line there goes over the cliff. It used to drive
                    // up, with the barrier it presses against the edge, gets no closer, and after 6 s
                    // the RunStall watchdog switches it to Idle (hanging until the next order).
                    // If it stands at the edge for a while, it is therefore checked whether the waypoint is even
                    // visible on the mesh. Only then replan - neighbours that press it against the edge
                    // while marching along it trigger nothing (waypoint visible).
                    // Second trigger (08.10., [RunStall] with navmesh data): units at the foot of a ramp
                    // stood ON the mesh, the barrier never kicked in (KantenSek=0), but the waypoint up on the
                    // ramp was not visible (SichtBlockiert=1) - the ramp side held them up. So
                    // also check when the unit is clearly slower than it wants to be. In a crowd
                    // this costs only one ray per 0.3 s; if the waypoint is visible, nothing happens.
                    const float DesiredSpeed2D = DesiredHorizontalVelocity.Size();
                    const bool bMuchTooSlow = DesiredSpeed2D > 100.f && DeltaTime > KINDA_SMALL_NUMBER
                        && FVector::Dist2D(NewLocation, CurrentLocation) / DeltaTime < DesiredSpeed2D * 0.35f;
                    if ((bClampedAtEdge || bMuchTooSlow) && DesiredSpeed2D > 1.f)
                    {
                        NavPath.NavClampSeconds += DeltaTime;
                    }
                    else
                    {
                        // Decay instead of resetting to zero: in a corner the barrier toggles frame by frame.
                        NavPath.NavClampSeconds = FMath::Max(0.f, NavPath.NavClampSeconds - DeltaTime * 0.5f);
                    }
                    if (NavPath.NavClampSeconds >= NavClampRepathSeconds)
                    {
                        NavPath.NavClampSeconds = 0.f;
                        if (NavPath.HasValidPath() && !NavPath.bIsPathfindingInProgress && NavPath.CurrentPath->IsValid())
                        {
                            const TArray<FNavPathPoint>& Points = NavPath.CurrentPath->GetPathPoints();
                            if (Points.IsValidIndex(NavPath.CurrentPathPointIndex))
                            {
                                FVector Hit;
                                if (UNavigationSystemV1::NavigationRaycast(NavSys, NewLocation, Points[NavPath.CurrentPathPointIndex].Location, Hit))
                                {
                                    NavPath.ResetPath();
                                    NavPath.bAutoRepath = true;
                                }
                            }
                        }
                    }
                }
            }

            // Does the unit want to walk but does not get anywhere?
            if (DesiredVelocity.SizeSquared2D() > FMath::Square(50.f))
            {
                const bool bStands = FVector::DistSquared2D(NewLocation, CurrentLocation) < FMath::Square(0.5f);
                ++MovingUnits;
                if (bStands)
                {
                    ++BlockedUnits;
                    if (bFreezeXY)
                    {
                        ++BlockedWithFreeze;
                    }

                    // Why is it standing? The avoidance force goes directly into the acceleration
                    // (AccelInput + HorizontalAvoidanceForce). If it points against the walking direction,
                    // both cancel out and the unit treads on the spot. The cosine
                    // between desired direction and avoidance force makes exactly that visible:
                    // -1 = exactly opposite, +1 = same direction.
                    // The EFFECTIVE force is measured, not the raw one: the redirection changes
                    // only the effective one, and exactly its direction decides whether the unit
                    // gets slowed down. Measuring the raw force could not show the effect of the
                    // fix at all.
                    if (!EffectiveAvoidanceForce.IsNearlyZero())
                    {
                        const float Cosine = FVector::DotProduct(
                            DesiredHorizontalVelocity.GetSafeNormal(), EffectiveAvoidanceForce.GetSafeNormal());
                        AvoidanceForceSum += EffectiveAvoidanceForce.Size2D();
                        // The velocities themselves: desired, the computed result and the
                        // acceleration. If NewHorizontalVelocity is noticeably greater than zero
                        // but the position unchanged, the movement is taken back again outside
                        // this processor.
                        DesiredSpeedSum += DesiredHorizontalVelocity.Size2D();
                        // Two angles separate the cases: if the AVOIDANCE FORCE points against the
                        // current motion, avoidance is braking. If the DESIRED value points against the
                        // current motion, the target direction jumps back and forth and the
                        // acceleration cancels out the unit's own movement - two entirely
                        // different causes with entirely different fixes.
                        if (!CurrentHorizontalVelocity.IsNearlyZero())
                        {
                            const FVector Travel = CurrentHorizontalVelocity.GetSafeNormal();
                            ForceVsTravelSum += FVector::DotProduct(Travel, EffectiveAvoidanceForce.GetSafeNormal());
                            DesiredVsTravelSum += FVector::DotProduct(Travel, DesiredHorizontalVelocity.GetSafeNormal());
                            ++WithTravel;
                        }

                        // Ratio of the forces: the avoidance force goes unfiltered into the
                        // same sum as the target acceleration. If it is a multiple
                        // of that, it can permanently neutralise the steering to the target - then
                        // limiting the force is the right lever, not its direction.
                        AccelSum += AccelInput.Size2D();
                        // The time step itself: the velocity is integrated with
                        // (AccelInput + force) * DeltaTime * 4. If DeltaTime gets
                        // large - many matches in parallel, time dilation, load spike -, this step
                        // overshoots the desired velocity and the unit
                        // oscillates instead of settling.
                        DeltaTimeSum += DeltaTime;
                        StepSum += (AccelInput + EffectiveAvoidanceForce).Size2D() * DeltaTime * 4.f;
                        ResultSpeedSum += NewHorizontalVelocity.Size2D();
                        PreviousSpeedSum += CurrentHorizontalVelocity.Size2D();
                        CosineSum += Cosine;
                        ++WithAvoidanceForce;
                        if (Cosine < -0.5f)
                        {
                            ++OpposingForceCount;
                        }
                    }
                }

                // Age via the associated actor: freshly spawned means younger than 15 s here.
                if (const AActor* Owner = ActorList[EntityIndex].Get())
                {
                    if (Owner->GetGameTimeSinceCreation() < 15.f)
                    {
                        ++MovingYoung;
                        if (bStands)
                        {
                            ++BlockedYoung;
                        }
                    }
                }
            }

            // Standstill watch: remember the last position and timestamp per unit. Whoever has
            // moved less than 150 uu in more than 30 world seconds counts as
            // stuck - regardless of intent to move and state.
            {
                ++Observed;
                const AAbilityUnit* AsUnitForState = Cast<AAbilityUnit>(ActorList[EntityIndex].Get());
                float LastBuildingDistance = TNumericLimits<float>::Max();
                const bool bIsWorker = Cast<AWorkingUnitBase>(ActorList[EntityIndex].Get()) != nullptr;
                bool bWantsToMove = false;
                if (bIsWorker)
                {
                    ++WorkersTotal;
                    if (AsUnitForState)
                    {
                        switch (AsUnitForState->GetUnitState())
                        {
                        case UnitData::Run:
                        case UnitData::Patrol:
                        case UnitData::PatrolRandom:
                        case UnitData::GoToBase:
                        case UnitData::GoToBuild:
                        case UnitData::GoToRepair:
                        case UnitData::GoToResourceExtraction:
                        case UnitData::Chase:
                            bWantsToMove = true;
                            break;
                        default:
                            break;
                        }
                    }
                    if (bWantsToMove)
                    {
                        ++MovingWorkers;
                        float NearestBuilding = TNumericLimits<float>::Max();
                        for (const FVector& BuildingLocation : BuildingLocations)
                        {
                            NearestBuilding = FMath::Min(NearestBuilding, (float)FVector::Dist2D(NewLocation, BuildingLocation));
                        }
                        if (NearestBuilding < 300.f)       ++AllNear;
                        else if (NearestBuilding < 800.f)  ++AllMid;
                        else                                 ++AllFar;
                        LastBuildingDistance = NearestBuilding;
                    }
                }
                const FMassEntityHandle Who = LocalContext.GetEntity(EntityIndex);
                FStationaryWatch& Guard = StationaryWatches.FindOrAdd(Who);
                if (Guard.Time <= 0.0 || FVector::DistSquared2D(NewLocation, Guard.BuildingLocation) > FMath::Square(150.f))
                {
                    Guard.BuildingLocation = NewLocation;
                    Guard.Time = CurrentWorld;
                }
                else if (CurrentWorld - Guard.Time > 30.0)
                {
                    ++LongStationary;
                    if (Cast<ABuildingBase>(ActorList[EntityIndex].Get()))
                    {
                        ++StationaryBuildings;
                    }
                    if (bIsWorker)
                    {
                        ++StationaryWorkers;
                        if (bWantsToMove)
                        {
                            ++StalledMovingWorkers;
                            if (LastBuildingDistance < 300.f)       ++StalledNear;
                            else if (LastBuildingDistance < 800.f)  ++StalledMid;
                            else                                      ++StalledFar;
                            if (LastBuildingDistance < 300.f)
                            {
                                ForceNearSum += HorizontalAvoidanceForce.Size2D();
                                ++ForceNearCount;
                            }
                            else if (LastBuildingDistance >= 800.f)
                            {
                                ForceFarSum += HorizontalAvoidanceForce.Size2D();
                                ++ForceFarCount;
                            }
                        }
                        if (const AAbilityUnit* AsUnitBase = Cast<AAbilityUnit>(ActorList[EntityIndex].Get()))
                        {
                            StalledStateCounts.FindOrAdd(static_cast<uint8>(AsUnitBase->GetUnitState().GetValue()))++;
                        }
                    }
                }
            }

            CurrentTransform.SetTranslation(NewLocation);

            Force.Value = FVector::ZeroVector;
        }
    });

    // From here on only evidence lines - see RTS.MoveDiag. Normally the whole section
    // is skipped so the output log stays empty in the game.
    if (CVarRTS_MoveDiag.GetValueOnGameThread() == 0)
    {
        return;
    }

    // Evidence line, at most once per second: share of units that want to walk but
    // stand. If this number rises, movement is jamming - exactly the observed picture.
    // Evidence line of the standstill watch - its own throttle, so it also appears when
    // no unit that wants to walk is currently blocked.
    if (LongStationary > 0)
    {
        static thread_local double LastStatusReport = 0.0;
        if (CurrentWorld - LastStatusReport > 5.0 || CurrentWorld < LastStatusReport)
        {
            LastStatusReport = CurrentWorld;

            if (MovingWorkers > 0)
            {


            }

            // Breakdown by state, sorting descending not needed - the numbers are small.
            // States as plain text: someone would later have to look up a raw enum number in the log
            // by hand, and from experience it stays undeciphered.
            const UEnum* StateEnum = StaticEnum<UnitData::EState>();
            FString Breakdown;
            for (const TPair<uint8, int32>& ListEntry : StalledStateCounts)
            {
                const FString Name = StateEnum
                    ? StateEnum->GetNameStringByValue(ListEntry.Key)
                    : FString::FromInt(ListEntry.Key);
                Breakdown += FString::Printf(TEXT("%s=%d "), *Name, ListEntry.Value);
            }
        }
    }

    if (MovingUnits > 0 && BlockedUnits > 0)
    {
        static thread_local double LastReport = 0.0;
        const double NowSeconds = Context.GetWorld() ? Context.GetWorld()->GetTimeSeconds() : 0.0;
        if (NowSeconds - LastReport > 1.0 || NowSeconds < LastReport)
        {
            LastReport = NowSeconds;

            if (WithAvoidanceForce > 0)
            {


            }
        }
    }
}