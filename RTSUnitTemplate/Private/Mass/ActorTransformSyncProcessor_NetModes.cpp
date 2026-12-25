// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// UActorTransformSyncProcessor: client, replicated-client and server execution paths (split from ActorTransformSyncProcessor.cpp, 22.12.2026 - no logic change).

#include "Mass/ActorTransformSyncProcessor.h"
#include "Core/RTSLog.h"
#include "Mass/UnitMassTag.h"
#include "MassExecutionContext.h"
#include "MassEntityManager.h"
#include "MassCommonFragments.h"          // For FTransformFragment
#include "MassRepresentationFragments.h"  // For FMassRepresentationLODFragment
#include "MassRepresentationTypes.h"      // For FMassRepresentationLODParams, EMassLOD
#include "MassActorSubsystem.h"           // Potentially useful, good to know about
#include "Characters/Unit/UnitBase.h"
#include "EngineUtils.h"
#include "Characters/Unit/BuildingBase.h"
#include "Actors/WorkArea.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Volume.h"
#include "Async/Async.h"
#include "NavigationSystem.h"
#include "LandscapeProxy.h"
#include "Core/RTSGround.h"
#include "HAL/IConsoleManager.h"
#include "Engine/World.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "Steering/MassSteeringFragments.h"
#include "ActorTransformSyncProcessor_Internal.h"


// IDEA 1 — CLIENT render smoothing. The unit ACTOR's position is hard-copied from the authoritative Mass
// FTransformFragment every frame (no smoothing) -> any residual high-frequency jitter in the fragment (10Hz
// reconcile beat, correction yanks, avoidance leftovers) shows on screen 1:1. Here we render the actor at a
// position that EASES toward the authoritative one (bounded max-lag), filtering the jitter at the OUTPUT while
// the Mass fragment (gameplay/avoidance/selection-source) stays exact. Client-only; units only (effect areas
// are excluded so their actor->fragment sync isn't fed a smoothed position). Source-agnostic catch-all.
static TAutoConsoleVariable<int32> CVarRTS_ClientRenderSmoothing(
	TEXT("net.RTS.Client.RenderSmoothing"), 1,
	TEXT("Client-only: smooth the rendered unit actor position toward the authoritative Mass transform (filters residual jitter at the visual output). 1=on, 0=off."),
	ECVF_Default);
static TAutoConsoleVariable<float> CVarRTS_ClientRenderSmoothingSpeed(
	TEXT("net.RTS.Client.RenderSmoothingSpeed"), 14.0f,
	TEXT("VInterpTo speed for client render smoothing. Higher = tighter/less lag (less smoothing); lower = smoother but more visual lag."),
	ECVF_Default);
static TAutoConsoleVariable<float> CVarRTS_ClientRenderSmoothingMaxLag(
	TEXT("net.RTS.Client.RenderSmoothingMaxLag"), 60.0f,
	TEXT("Max horizontal distance (cm) the rendered actor may lag behind the authoritative position before being clamped (so big legit moves still follow promptly)."),
	ECVF_Default);

/**
 * Steering velocity for the stuck facing (CVarRTS_StuckFacesSteering), zero close to the move goal: there the steering
 * points at the goal from wherever the unit is shoved to and swings round with every shove - in a formation move that
 * doubled the turns of arriving units (measured 20.12.2026: 26 instead of 2 direction changes within 300 uu of the goal).
 * Zero = the old facing (velocity only).
 */
/**
 * Units that fire on the move (bCanMoveWhileAttacking + bRotatesToMovementIfMoveWhileAttacking: RelayIFV, Strider) face their
 * movement while they DRIVE and the enemy while they stand. The switch used to be "velocity above 50 uu/s" alone - a tank
 * standing in a crowd and shoved by the separation (20-60 uu/s), or pulled by the client's reconcile, crossed it back
 * and forth and turned between enemy and shove direction every few frames (reported 23.12.2026, "rotation jitter in the
 * fight, also when standing tightly between others", more on the client; measured on the client 53 yaw reversals of
 * ~24 degrees in 63 frames on a RelayIFV in Pause/Attack, 1 on the server). Driving now needs a move order that is not
 * reached yet (MoveTarget with speed, goal further than 2x the acceptance radius) - or a clear speed no shove reaches.
 */
static bool IsDrivingWhileAttacking(const FVector& Velocity, const TConstArrayView<FMassMoveTargetFragment>& MoveTargetList,
    int32 Index, const FVector& Location, float AcceptanceRadius)
{
    if (Velocity.IsNearlyZero(50.f))
    {
        return false;
    }
    if (!Velocity.IsNearlyZero(250.f))
    {
        return true;
    }
    if (MoveTargetList.Num() == 0)
    {
        return true; // no move target to ask: the old rule
    }
    const FMassMoveTargetFragment& MoveTarget = MoveTargetList[Index];
    return MoveTarget.DesiredSpeed.Get() > 10.f
        && FVector::DistSquared2D(MoveTarget.Center, Location) > FMath::Square(FMath::Max(100.f, AcceptanceRadius * 2.f));
}

/** Client, Attack/Pause of a unit that fires on the move: face the steering's desired velocity (see the call). */
static FVector ClientCombatFacingVelocity(const FVector& Velocity, const TConstArrayView<FMassSteeringFragment>& SteeringList, int32 Index, bool bUseSteering)
{
    if (bUseSteering && SteeringList.Num() > 0 && !SteeringList[Index].DesiredVelocity.IsNearlyZero(50.f))
    {
        return SteeringList[Index].DesiredVelocity;
    }
    return Velocity;
}

static FVector SteeringForFacing(const TConstArrayView<FMassSteeringFragment>& SteeringList,
    const TConstArrayView<FMassMoveTargetFragment>& MoveTargetList, int32 Index, const FVector& Location)
{
    if (SteeringList.Num() == 0)
    {
        return FVector::ZeroVector;
    }
    if (MoveTargetList.Num() > 0 && FVector::DistSquared2D(MoveTargetList[Index].Center, Location) < FMath::Square(300.f))
    {
        return FVector::ZeroVector;
    }
    return SteeringList[Index].DesiredVelocity;
}

// ===================================================================================================
// REJECTED: short ground trace around the last found ground height  (18.09.2026)
//
// IDEA: HandleGroundAndHeight casts one trace of 3000 uu per unit and frame (1000 above to
// 2000 below). Measured 0.556 ms at 510 units. The assumption was that a LineTrace
// costs in proportion to the broadphase cells it crosses - a trace of only +/-200 uu around
// CharFragment.LastGroundLocation would be a fifteenth as long and should save about 85 %.
// The fallback to the long trace covered jumps, cliffs and teleports.
//
// MEASURED: the shortcut applied in 99.1 % of all calls (fallback 0.9 %, mean distance to the
// anchor 241 uu at a span of 200) - and the ground time stayed at 0.556 ms. Difference 0.000 ms.
//
// WHAT FOLLOWS: the cost of a LineTrace is NOT in the distance covered but in
// setting up the query - query parameters, entering the physics scene, preparing the result.
// SHORTENING a trace therefore gains nothing. Whoever wants to lower this item must OMIT traces
// (e.g. for units that have not moved in XY since the last frame) or
// combine them - not shorten them.
//
// DO NOT TRY AGAIN. The measurement is clear: 99.1 % hit rate at 0.000 ms gain.
//
// Side finding from the same measurement: the first attempt failed on an own guard
// "LastGroundLocation != 0" as a validity check. LevelSix has ground at
// Z = 0 over wide parts, so a VALID anchor of 0.0 was indistinguishable from "never set" -
// hit rate 1.8 %. Zero is a valid value on this map, not a sentinel.
// ===================================================================================================

static TAutoConsoleVariable<int32> CVarRTS_MeasureTagCost(
	TEXT("RTS.ChunkTags.MessAlt"),
	0,
	TEXT("Misst, was die frueher hier stehende Abfrage JE EINHEIT gekostet haette, und meldet es ")
	TEXT("alle 5 s. Fuehrt die zehn DoesEntityHaveTag zusaetzlich aus und verwirft das Ergebnis - ")
	TEXT("die gemeldete Zeit ist also genau die Arbeit, welche die Chunk-Umstellung eingespart hat. ")
	TEXT("Sauberer als zwei getrennte Laeufe zu vergleichen: dieselbe Szene, dieselbe Kamera, ")
	TEXT("dasselbe Bild."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarRTS_VerifyChunkTags(
	TEXT("RTS.ChunkTags.Verify"),
	0,
	TEXT("Prueft die Chunk-weite Tag-Abkuerzung gegen die Abfrage je Entitaet. VORGABE AUS, weil ")
	TEXT("die Pruefung genau das tut, was die Abkuerzung einspart. EINSCHALTEN in einer Partie mit ")
	TEXT("GEMISCHTEN Zustaenden - kaempfende, bauende, sammelnde, tote Einheiten nebeneinander. Der ")
	TEXT("automatische Messfall taugt dafuer NICHT: dort marschieren alle Einheiten gleich, und die ")
	TEXT("Pruefung sah nur 2 verschiedene Tag-Kombinationen - 0 Deviations belegen dann wenig. Die ")
	TEXT("Logzeile nennt die Zahl der Kombinationen mit; erst bei vielen ist die Annahme geprueft."),
	ECVF_Default);

// Yaw-only facing for WORKING workers (Build / Repair / ResourceExtraction): turn toward the
// actual work target. Must NOT aim at WorkerStats.BuildAreaPosition — that is the worker's own
// stand-point on the area edge, so (BuildAreaPosition - WorkerLocation) is a near-zero vector
// whose direction is noise (sideways/away, depending on where the worker stopped inside the
// arrival radius). BuildArea/ResourcePlace are replicated, so this works on server AND client.
// Returns true when the working state was handled (target found, or intentionally holding yaw).
static bool RotateYawTowardsWorkTarget(AUnitBase* UnitBase, FMassEntityManager& EntityManager,
    const FMassAITargetFragment& TargetFrag, const FMassCombatStatsFragment& Stats,
    const FMassAgentCharacteristicsFragment& Char, const FVector& CurrentLocation,
    float DeltaTime, bool bIsBuilding, bool bIsRepairing, bool bIsExtracting,
    FTransform& InOutMassTransform)
{
    FVector WorkLocation = FVector::ZeroVector;
    bool bHasWorkLocation = false;

    if (bIsBuilding && IsValid(UnitBase->BuildArea))
    {
        WorkLocation = UnitBase->BuildArea->GetActorLocation();
        bHasWorkLocation = true;
    }
    else if (bIsExtracting && IsValid(UnitBase->ResourcePlace))
    {
        WorkLocation = UnitBase->ResourcePlace->GetActorLocation();
        bHasWorkLocation = true;
    }
    else if (bIsRepairing)
    {
        if (EntityManager.IsEntityValid(TargetFrag.FriendlyTargetEntity))
        {
            if (const FTransformFragment* TargetXform = EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetFrag.FriendlyTargetEntity))
            {
                WorkLocation = TargetXform->GetTransform().GetLocation();
                bHasWorkLocation = true;
            }
        }
        // Client fallback: FriendlyTargetEntity is mirrored from the replicated FollowUnit and can
        // lag behind (unlinked client Mass handle). The replicated actor pointer needs no Mass link.
        if (!bHasWorkLocation && IsValid(UnitBase->FollowUnit))
        {
            WorkLocation = UnitBase->FollowUnit->GetActorLocation();
            bHasWorkLocation = true;
        }
        if (!bHasWorkLocation && !TargetFrag.LastKnownFriendlyLocation.IsNearlyZero())
        {
            WorkLocation = TargetFrag.LastKnownFriendlyLocation;
            bHasWorkLocation = true;
        }
    }

    if (!bHasWorkLocation)
    {
        return false; // caller decides on a fallback
    }

    FVector Dir = WorkLocation - CurrentLocation;
    Dir.Z = 0.f;
    if (Dir.SizeSquared() < 25.f || !Dir.Normalize())
    {
        return true; // standing on top of the target: hold current yaw instead of feeding noise in
    }

    const float TargetYaw = Dir.ToOrientationQuat().Rotator().Yaw;
    FRotator CurrentRot = InOutMassTransform.GetRotation().Rotator();

    // Deadzone against micro-jitter once we face the target
    if (FMath::Abs(FMath::FindDeltaAngleDegrees(CurrentRot.Yaw, TargetYaw)) < 2.0f)
    {
        return true;
    }

    const float RotationSpeedDeg = Stats.RotationSpeed * Char.RotationSpeed;
    if (RotationSpeedDeg > KINDA_SMALL_NUMBER)
    {
        CurrentRot.Yaw = FMath::FixedTurn(CurrentRot.Yaw, TargetYaw, RotationSpeedDeg * DeltaTime);
    }
    else
    {
        CurrentRot.Yaw = TargetYaw;
    }
    InOutMassTransform.SetRotation(CurrentRot.Quaternion());
    return true;
}

// The player's directly controlled unit is NEVER throttled.
//
// It is under the player's hand: catching up only every half second is immediately visible there
// as stutter, while nobody notices it on one of 500 units in a crowd. It is
// also exactly ONE unit per player - so the exception costs nothing.
static bool IsCameraUnit(const AUnitBase* Unit)
{
	static const FGameplayTag CameraUnitRootTag =
		FGameplayTag::RequestGameplayTag(FName("Character.CameraUnit"), false);

	return Unit != nullptr
		&& CameraUnitRootTag.IsValid()
		&& Unit->UnitTags.HasTag(CameraUnitRootTag);
}

void UActorTransformSyncProcessor::ExecuteClient(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
    /*
    const float FrameDeltaTime = Context.GetDeltaTimeSeconds();
    
    float ActualDeltaTime = 0.0f;
    if (!ShouldProceedWithTick(FrameDeltaTime, ActualDeltaTime)) return;
    */
    float ActualDeltaTime = Context.GetDeltaTimeSeconds();
    const float CurrentTime = Context.GetWorld()->GetTimeSeconds();

    TArray<FActorTransformUpdatePayload> PendingActorUpdates;
    PendingActorUpdates.Reserve(ClientEntityQuery.GetNumMatchingEntities());
    
    ClientEntityQuery.ForEachEntityChunk(Context,
        [this, &EntityManager, ActualDeltaTime, CurrentTime, &PendingActorUpdates](FMassExecutionContext& ChunkContext)
    {
        const int32 NumEntities = ChunkContext.GetNumEntities();
            
        TArrayView<FTransformFragment> TransformFragments = ChunkContext.GetMutableFragmentView<FTransformFragment>();
        TArrayView<FMassActorFragment> ActorFragments = ChunkContext.GetMutableFragmentView<FMassActorFragment>();
        const TConstArrayView<FMassCombatStatsFragment> StatsList = ChunkContext.GetFragmentView<FMassCombatStatsFragment>();
        TArrayView<FMassAgentCharacteristicsFragment> CharList = ChunkContext.GetMutableFragmentView<FMassAgentCharacteristicsFragment>();
        const TConstArrayView<FMassVelocityFragment> VelocityList = ChunkContext.GetFragmentView<FMassVelocityFragment>();
        const TConstArrayView<FMassSteeringFragment> SteeringList = ChunkContext.GetFragmentView<FMassSteeringFragment>();
        const TConstArrayView<FMassMoveTargetFragment> FacingMoveTargetList = ChunkContext.GetFragmentView<FMassMoveTargetFragment>();
        const TConstArrayView<FMassAIStateFragment> StateList = ChunkContext.GetFragmentView<FMassAIStateFragment>();
        TArrayView<FMassAITargetFragment> TargetList = ChunkContext.GetMutableFragmentView<FMassAITargetFragment>();
        const TConstArrayView<FMassRepresentationLODFragment> LODFragments = ChunkContext.GetFragmentView<FMassRepresentationLODFragment>();

        // ============================================================================
        // TAG QUERY PER CHUNK INSTEAD OF PER UNIT  (18.09.2026)
        //
        // MEASURED BENEFIT: 0.55 ms per frame at 510 units. RTS.ChunkTags.MessAlt 1 measures the
        // old variant in place: 160.8 ms over 151,980 entities in 5 s. That is about
        // 2.6 % of the frame time while marching (21.10 ms) - real, but not a big item.
        //
        // WHY IT IS SAFE, although tags are assigned INDIVIDUALLY in 106 places:
        //   1. Engine source MassEntityQuery.cpp: ForEachEntityChunk runs
        //      "for (const int32 ArchetypeIndex : OrderedArchetypeIndices)" and calls
        //      ExecuteFunction PER ARCHETYPE. A chunk pass never sees two archetypes.
        //   2. Tags ARE part of the archetype. Defer().AddTag<T>(Entity) moves the entity into
        //      a different archetype - mixed tags within a chunk cannot arise.
        //   3. RTS.ChunkTags.Verify 1 compared every entity of every chunk against DoesEntityHaveTag:
        //      0 deviations in ~200,000 comparisons. BUT only 2 different tag combinations,
        //      because in the measurement case all units do the same - weak on its own.
        //      1 and 2 carry the argument, not 3.
        //
        // HOW TO REVERT IT:
        //   - delete this line, the verify block and the ten "const bool bChunk_..."
        //   - replace every  bChunk_MassStateXTag  with
        //       DoesEntityHaveTag(EntityManager, Entity, FMassStateXTag::StaticStruct())
        //   - FChunkTagLookup in UnitMassTag.h can then be removed as well
        //   This is what it looked like before:
        //       const bool bIsIdle = DoesEntityHaveTag(EntityManager, Entity, FMassStateIdleTag::StaticStruct());
        //       if (DoesEntityHaveTag(EntityManager, Entity, FMassStateFrozenTag::StaticStruct())) continue;
        //   Cost of reverting: +0.55 ms per frame.
        // ============================================================================
        // Tags once per chunk instead of per unit - see FChunkTagLookup in UnitMassTag.h.

        // Within a chunk all entities share the same archetype and thus

        // the same tags; the per-unit query was pure repetition.

        int32 ChunkUnitCount = 0;
        int32 ChunkExemptCount = 0;
        const FChunkTagLookup ChunkTags(EntityManager, ChunkContext);
        if (CVarRTS_VerifyChunkTags.GetValueOnAnyThread() != 0)
        {
        	VerifyChunkTags(EntityManager, ChunkContext, ChunkTags, {
        		FMassStateFrozenTag::StaticStruct(), FMassStateIdleTag::StaticStruct(),
        		FMassStateDeadTag::StaticStruct(), FMassStateAttackTag::StaticStruct(),
        		FMassStatePauseTag::StaticStruct(), FMassStateBuildTag::StaticStruct(),
        		FMassStateRepairTag::StaticStruct(), FMassStateResourceExtractionTag::StaticStruct(),
        		FMassUnitYawFollowTag::StaticStruct(), FMassRotateToMouseTag::StaticStruct() });
        }

        const bool bChunk_MassRotateToMouseTag = ChunkTags.Has(FMassRotateToMouseTag::StaticStruct());

        const bool bChunk_MassStateAttackTag = ChunkTags.Has(FMassStateAttackTag::StaticStruct());

        const bool bChunk_MassStateBuildTag = ChunkTags.Has(FMassStateBuildTag::StaticStruct());

        const bool bChunk_MassStateDeadTag = ChunkTags.Has(FMassStateDeadTag::StaticStruct());

        const bool bChunk_MassStateFrozenTag = ChunkTags.Has(FMassStateFrozenTag::StaticStruct());

        const bool bChunk_MassStateIdleTag = ChunkTags.Has(FMassStateIdleTag::StaticStruct());

        const bool bChunk_MassStatePauseTag = ChunkTags.Has(FMassStatePauseTag::StaticStruct());

        const bool bChunk_MassStateRepairTag = ChunkTags.Has(FMassStateRepairTag::StaticStruct());

        const bool bChunk_MassStateResourceExtractionTag = ChunkTags.Has(FMassStateResourceExtractionTag::StaticStruct());

        const bool bChunk_MassUnitYawFollowTag = ChunkTags.Has(FMassUnitYawFollowTag::StaticStruct());

        for (int32 i = 0; i < NumEntities; ++i)
        {
            // Mirror server: skip updates for entities not visible
            if (LODFragments[i].LOD == EMassLOD::Off) continue;

            // [TagKostenDiag] See RTS.ChunkTags.MessAlt.
            if (CVarRTS_MeasureTagCost.GetValueOnAnyThread() != 0)
            {
                static double TC_Sum = 0.0;
                static int32 TK_Images = 0;
                static double TC_LastReport = 0.0;
                static int32 TK_Entities = 0;

                const FMassEntityHandle TK_Entity = ChunkContext.GetEntity(i);
                const double TC_Start = FPlatformTime::Seconds();
                volatile int32 TK_Sink = 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassStateFrozenTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassStateIdleTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassStateDeadTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassStateAttackTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassStatePauseTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassStateBuildTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassStateRepairTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassStateResourceExtractionTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassUnitYawFollowTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassRotateToMouseTag::StaticStruct()) ? 1 : 0;
                TC_Sum += FPlatformTime::Seconds() - TC_Start;
                ++TK_Entities;

                const double TC_Now = FPlatformTime::Seconds();
                if (TC_Now - TC_LastReport > 5.0)
                {
                    TC_LastReport = TC_Now;
                    TC_Sum = 0.0; TK_Entities = 0;
                }
            }

            // GetMassActorLocation. 510 actor objects scattered across memory; exactly that
            // prevents parallelism. If the time sits here, splitting up is the way.
            AActor* Actor = ActorFragments[i].GetMutable();
            AUnitBase* UnitBase = Cast<AUnitBase>(Actor);
            if (!IsValid(UnitBase)) continue;
            
            const FMassEntityHandle Entity = ChunkContext.GetEntity(i);
            if (bChunk_MassStateFrozenTag) continue;
            
            const bool bIsIdle = bChunk_MassStateIdleTag;
            FTransform& MassTransform = TransformFragments[i].GetMutableTransform();
            const FQuat CurrentRotation = Actor->GetActorRotation().Quaternion();
            FVector FinalLocation = MassTransform.GetLocation();
            
            // Determine the actor's current location once
            FVector CurrentActorLocation = UnitBase->GetMassActorLocation();

            const bool bIsDead = bChunk_MassStateDeadTag;

            if (bIsDead)
            {
                FinalLocation.X = CurrentActorLocation.X;
                FinalLocation.Y = CurrentActorLocation.Y;
            }

            // 1. Adjust rotation based on state (moving vs. attacking vs. working)
            const bool bIsBuilding = bChunk_MassStateBuildTag;
            const bool bIsRepairing = bChunk_MassStateRepairTag;
            const bool bIsExtracting = bChunk_MassStateResourceExtractionTag;
            const bool bIsAttackingOrPaused = bChunk_MassStateAttackTag ||
                                              bChunk_MassStatePauseTag ||
                                              bIsBuilding || bIsRepairing || bIsExtracting;

            const bool bIsIdleHold = bChunk_MassStateIdleTag && StateList[i].HoldPosition;
            const bool bHasValidTarget = TargetList[i].bHasValidTarget && EntityManager.IsEntityActive(TargetList[i].TargetEntity);
            const bool bShouldRotateToTarget = bIsAttackingOrPaused || (bIsIdleHold && bHasValidTarget);

            const bool bRotatesToMovementWhileAttacking = StatsList[i].bCanMoveWhileAttacking && StatsList[i].bRotatesToMovementIfMoveWhileAttacking;
            // Idle units walking back to their idle spot after a chase (09.12.2026, user): the Idle state excluded the
            // movement facing, so they walked back still looking at the (dead) enemy. A real walk - clear speed and
            // not at the spot yet - turns them along the movement; separation nudges stay below the speed.
            const bool bIdleWalkingBack = bIsIdle && !VelocityList[i].Value.IsNearlyZero(120.f)
                && !FinalLocation.Equals(StateList[i].StoredLocation, UnitBase->MovementAcceptanceRadius * 2.f);

            const bool bIsYawFollowing = bChunk_MassUnitYawFollowTag;
            
            const bool bIsWorking = bIsBuilding || bIsRepairing || bIsExtracting;

            // ============================================================================
            // LUX-ANPASSUNG (16.08.2026) — while aiming, the yaw belongs to the mouse.
            // Before the change an aiming unit was excluded from this processor entirely
            // (tag block, see ConfigureQueries). Now it runs here
            // too, so the POSITION keeps being synchronised - but the ROTATION must
            // stay with UMassRotateToMouseProcessor, otherwise the unit turns toward the
            // movement direction instead of the firing direction.
            // Only applies to the directly controlled CameraUnit: every other unit additionally carries
            // FMassStopWhileAimingTag and is still excluded entirely.
            // Original: if (bIsDead || (bIsYawFollowing && !bIsWorking))
            // ============================================================================
            const bool bLuxAimingAtMouse = bChunk_MassRotateToMouseTag;

            if (bIsDead || (bIsYawFollowing && !bIsWorking) || bLuxAimingAtMouse)
            {
                // Regular rotation updates are skipped for dead units (Death spin is handled in HandleGroundAndHeight)
                // or while UUnitRotateToTargetProcessor owns the yaw (FMassUnitYawFollowTag).
                // Exception: WORKING units — that processor only reads the enemy target slot and its
                // query excludes the work states, so work-target facing below must run here.
            }
            else if (TargetList[i].bRotateTowardsAbility)
            {
                const bool bReached = RotateTowardsAbility(UnitBase, TargetList[i], StatsList[i], CharList[i], FinalLocation, ActualDeltaTime, MassTransform);
                if (bReached)
                {
                    TargetList[i].bRotateTowardsAbility = false;
                }
            }
            // LUX-ANPASSUNG (17.08.2026) - during a cast the MOVEMENT DIRECTION must not take over
            // the rotation. MEASURED: while casting on the move the client jumped back and forth by up to 150 degrees
            // (ClientYaw 67.4 / -87.3 / 67.4 / -20.8 ...), although the replication correction
            // was already off - so there were two LOCAL sources. The branch above
            // (bRotateTowardsAbility) clears its flag once the rotation is "reached",
            // CastingStateProcessor sets it again on the next tick - and exactly in the frames
            // in between, this branch turned toward the movement direction.
            // The first half of the condition already excludes casting; the second
            // (bRotatesToMovementWhileAttacking) lacked the same exception.
            // Client, firing on the move: the velocity flips back and forth with the reconcile beat (measured 23.12.2026:
            // a RelayIFV in Pause moved ~30 uu forward and back every 0.3 s, heading -3 / 177 degrees) - facing it turned the
            // hull to and fro. The steering's desired velocity points at the move goal and does not flip.
            else if ((!bShouldRotateToTarget && UnitBase->GetUnitState() != UnitData::Casting && (!bIsIdle || bIdleWalkingBack)) || (bRotatesToMovementWhileAttacking && IsDrivingWhileAttacking(ClientCombatFacingVelocity(VelocityList[i].Value, SteeringList, i, bIsAttackingOrPaused), FacingMoveTargetList, i, FinalLocation, UnitBase->MovementAcceptanceRadius) && UnitBase->GetUnitState() != UnitData::Casting))
            {
                RotateTowardsMovement(UnitBase, ClientCombatFacingVelocity(VelocityList[i].Value, SteeringList, i, bIsAttackingOrPaused && bRotatesToMovementWhileAttacking), SteeringForFacing(SteeringList, FacingMoveTargetList, i, FinalLocation), StatsList[i], CharList[i], StateList[i], FinalLocation, ActualDeltaTime, MassTransform);
            }
            else
            {
                // Working workers face their actual work target (BuildArea / ResourcePlace / repaired unit)
                bool bRotatedToWorkTarget = false;
                if (bIsBuilding || bIsRepairing || bIsExtracting)
                {
                    bRotatedToWorkTarget = RotateYawTowardsWorkTarget(UnitBase, EntityManager, TargetList[i], StatsList[i], CharList[i],
                        FinalLocation, ActualDeltaTime, bIsBuilding, bIsRepairing, bIsExtracting, MassTransform);
                }

                // No fallback for extraction: without a ResourcePlace pointer, holding the current yaw
                // beats turning toward an unrelated friendly target.
                // A cast with an ability target owns the facing (branch above). Without this hold the yaw ping-ponged
                // between the ability target and the enemy: the branch above clears its flag once the facing is
                // reached, this fallback then turned toward the enemy until CastingStateProcessor set the flag again
                // the next tick. Big, slowly turning units (Kraken boss, 360 deg/s) visibly shook (19.11.2026).
                const bool bHoldForCast = UnitBase->GetUnitState() == UnitData::Casting
                    && !TargetList[i].AbilityTargetLocation.IsNearlyZero();
                if (!bRotatedToWorkTarget && !bIsExtracting && !bHoldForCast)
                {
                    const bool bPreferEnemy = bChunk_MassStateAttackTag ||
                                              bChunk_MassStatePauseTag;
                    RotateTowardsTarget(UnitBase, EntityManager, TargetList[i], StatsList[i], CharList[i], FinalLocation, ActualDeltaTime, MassTransform, bPreferEnemy);
                }
            }

            // 2. Adjust height for ground snapping or flying
            //
            // THIS CALL WAS MISSING (restored 18.09.2026) - the same mistake for the SECOND time:
            // it sat in the body of the [BodenDiag] block that measured it, and my
            // brace-counting removal of the diagnostics took it along. Before that,
            // DispatchPendingUpdates had disappeared the same way.
            //
            // HOW IT SHOWED: units placed in the air no longer fell
            // to the ground; nobody walked up ramps any more; flying units no longer
            // adjusted their height over the terrain. Without this call there is no
            // height adjustment on the server at all.
            HandleGroundAndHeight(UnitBase, CharList[i], CurrentActorLocation, ActualDeltaTime, MassTransform, FinalLocation, bIsDead);

            // 3. Apply final location to the AUTHORITATIVE Mass fragment (exact — used by avoidance/gameplay/selection).
            MassTransform.SetLocation(FinalLocation);

            const bool bLocationChanged = !CurrentActorLocation.Equals(FinalLocation, 0.025f);
            const bool bRotationChanged = !CurrentRotation.Equals(MassTransform.GetRotation(), 0.0001f);

            // IDEA 1 — client render smoothing: build a SMOOTHED visual transform (separate from the exact fragment)
            // that eases horizontally toward the authoritative location, filtering residual jitter at the OUTPUT.
            // Both the ISM visual (PositionedTransform) and the actor use it; the fragment stays exact (no feedback).
            // State = last frame's PositionedTransform. bVisualMoved keeps the ISM re-rendering while it eases in.
            FTransform VisualXf = MassTransform;
            bool bVisualMoved = false;
            if (CVarRTS_ClientRenderSmoothing.GetValueOnAnyThread() != 0 && ActualDeltaTime > 0.f)
            {
                const FVector AuthLoc = MassTransform.GetLocation();
                const FVector PrevVis = CharList[i].PositionedTransform.GetLocation();
                FVector SmoothLoc = FMath::VInterpTo(PrevVis, AuthLoc, ActualDeltaTime, CVarRTS_ClientRenderSmoothingSpeed.GetValueOnAnyThread());
                FVector Lag = SmoothLoc - AuthLoc; Lag.Z = 0.f;
                const float MaxLag = FMath::Max(0.f, CVarRTS_ClientRenderSmoothingMaxLag.GetValueOnAnyThread());
                if (Lag.SizeSquared() > FMath::Square(MaxLag)) SmoothLoc = AuthLoc + Lag.GetClampedToMaxSize(MaxLag);
                SmoothLoc.Z = AuthLoc.Z;
                VisualXf.SetLocation(SmoothLoc);
                bVisualMoved = !PrevVis.Equals(SmoothLoc, 0.025f);
            }

            CharList[i].PositionedTransform = VisualXf;
            CharList[i].bTransformDirty |= (bLocationChanged || bRotationChanged || bVisualMoved);

            // See RTS.ActorSync.Interval: negative = value from the processor (default 0 = every frame).
            const float ActorSyncInterval = CalculateActorSyncInterval();
            const bool bNeedsActorSync = (CurrentTime - CharList[i].LastActorSyncTime) >= ActorSyncInterval;

            // Same exception as in the server branch - the client draws the same rings,
            // health bars and attached effects and therefore needs the same rule.
            const bool bNeedsSyncEveryFrame =
                UnitBase->bUseSkeletalMovement || UnitBase->HasActiveAttachedEffect()
                || IsCameraUnit(UnitBase);
            if (bNeedsSyncEveryFrame) { ++ChunkExemptCount; }

            if (bLocationChanged || bRotationChanged || bVisualMoved)
            {
                if (bNeedsSyncEveryFrame || bNeedsActorSync)
                {
                    PendingActorUpdates.Emplace(Actor, VisualXf, UnitBase->bUseSkeletalMovement, UnitBase->InstanceIndex);
                    if (!bNeedsSyncEveryFrame)
                    {
                        CharList[i].LastActorSyncTime = CurrentTime;
                    }
                }
            }
        }
    });

    DispatchPendingUpdates(MoveTemp(PendingActorUpdates));
}

void UActorTransformSyncProcessor::ExecuteRepClient(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
    const float FrameDeltaTime = Context.GetDeltaTimeSeconds();
    float ActualDeltaTime = 0.0f;
    if (!ShouldProceedWithTick(FrameDeltaTime, ActualDeltaTime)) return;

    const int32 TotalMatchingEntities = ClientEntityQuery.GetNumMatchingEntities();
    //UE_LOG(LogRTSMass, Warning, TEXT("[Client] UActorTransformSyncProcessor Matching=%d"), TotalMatchingEntities);
    if (TotalMatchingEntities == 0)
    {
        return;
    }

    TArray<FActorTransformUpdatePayload> PendingActorUpdates;
    PendingActorUpdates.Reserve(TotalMatchingEntities);

    ClientEntityQuery.ForEachEntityChunk(Context,
        [this, &EntityManager, ActualDeltaTime, &PendingActorUpdates](FMassExecutionContext& ChunkContext)
    {
        const int32 NumEntities = ChunkContext.GetNumEntities();

        //TArrayView<FTransformFragment> TransformFragments = ChunkContext.GetMutableFragmentView<FTransformFragment>();
            const TConstArrayView<FTransformFragment> TransformFragments = ChunkContext.GetFragmentView<FTransformFragment>();
            TArrayView<FMassActorFragment> ActorFragments = ChunkContext.GetMutableFragmentView<FMassActorFragment>();
        TArrayView<FMassAgentCharacteristicsFragment> CharList = ChunkContext.GetMutableFragmentView<FMassAgentCharacteristicsFragment>();
        const TConstArrayView<FMassRepresentationLODFragment> LODFragments = ChunkContext.GetFragmentView<FMassRepresentationLODFragment>();

        // Tags once per chunk instead of per unit - see GetChunkComposition in UnitMassTag.h.

        // Within a chunk all entities share the same archetype and thus

        // the same tags; the per-unit query was pure repetition.

        int32 ChunkUnitCount = 0;
        int32 ChunkExemptCount = 0;
        const FChunkTagLookup ChunkTags(EntityManager, ChunkContext);
        if (CVarRTS_VerifyChunkTags.GetValueOnAnyThread() != 0)
        {
        	VerifyChunkTags(EntityManager, ChunkContext, ChunkTags, {
        		FMassStateFrozenTag::StaticStruct(), FMassStateIdleTag::StaticStruct(),
        		FMassStateDeadTag::StaticStruct(), FMassStateAttackTag::StaticStruct(),
        		FMassStatePauseTag::StaticStruct(), FMassStateBuildTag::StaticStruct(),
        		FMassStateRepairTag::StaticStruct(), FMassStateResourceExtractionTag::StaticStruct(),
        		FMassUnitYawFollowTag::StaticStruct(), FMassRotateToMouseTag::StaticStruct() });
        }

        const bool bChunk_MassStateDeadTag = ChunkTags.Has(FMassStateDeadTag::StaticStruct());

        for (int32 i = 0; i < NumEntities; ++i)
        {
            // Only update if visible
            if (LODFragments[i].LOD == EMassLOD::Off) continue;

            // [TagKostenDiag] See RTS.ChunkTags.MessAlt.
            if (CVarRTS_MeasureTagCost.GetValueOnAnyThread() != 0)
            {
                static double TC_Sum = 0.0;
                static int32 TK_Images = 0;
                static double TC_LastReport = 0.0;
                static int32 TK_Entities = 0;

                const FMassEntityHandle TK_Entity = ChunkContext.GetEntity(i);
                const double TC_Start = FPlatformTime::Seconds();
                volatile int32 TK_Sink = 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassStateFrozenTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassStateIdleTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassStateDeadTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassStateAttackTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassStatePauseTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassStateBuildTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassStateRepairTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassStateResourceExtractionTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassUnitYawFollowTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassRotateToMouseTag::StaticStruct()) ? 1 : 0;
                TC_Sum += FPlatformTime::Seconds() - TC_Start;
                ++TK_Entities;

                const double TC_Now = FPlatformTime::Seconds();
                if (TC_Now - TC_LastReport > 5.0)
                {
                    TC_LastReport = TC_Now;
                    TC_Sum = 0.0; TK_Entities = 0;
                }
            }

            // GetMassActorLocation. 510 actor objects scattered across memory; exactly that
            // prevents parallelism. If the time sits here, splitting up is the way.
            AActor* Actor = ActorFragments[i].GetMutable();
            AUnitBase* UnitBase = Cast<AUnitBase>(Actor);
            if (!IsValid(UnitBase)) continue;
        
            const FTransform& ReplicatedTransform = TransformFragments[i].GetTransform();

            // Adjust with ground/height logic on client too
            FTransform LocalTransform = ReplicatedTransform;
            FVector FinalLocation = LocalTransform.GetLocation();
            const FVector CurrentActorLocation = UnitBase->GetMassActorLocation();

            const FMassEntityHandle Entity = ChunkContext.GetEntity(i);
            const bool bIsDead = bChunk_MassStateDeadTag;

            if (bIsDead)
            {
                FinalLocation.X = CurrentActorLocation.X;
                FinalLocation.Y = CurrentActorLocation.Y;
            }

            HandleGroundAndHeight(UnitBase, CharList[i], CurrentActorLocation, ActualDeltaTime, LocalTransform, FinalLocation, bIsDead);

            LocalTransform.SetLocation(FinalLocation);
            PendingActorUpdates.Emplace(Actor, LocalTransform, UnitBase->bUseSkeletalMovement, UnitBase->InstanceIndex);
        }
    });

    DispatchPendingUpdates(MoveTemp(PendingActorUpdates));
}

void UActorTransformSyncProcessor::ExecuteServer(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
    // Frame-wide counters. Must be OUTSIDE the chunk loop: the loop runs per
    // chunk, and a chunk only knows its own ~25 entities.
    int32 FrameUnitCount = 0;
    int32 FrameExemptCount = 0;   /*
    const float FrameDeltaTime = Context.GetDeltaTimeSeconds();
    
    float ActualDeltaTime = 0.0f;
    if (!ShouldProceedWithTick(FrameDeltaTime, ActualDeltaTime)) return;
    */
    float ActualDeltaTime = Context.GetDeltaTimeSeconds();
    // Determine if we are on a client world. This will be used to guard our logs.
    const bool bIsClient = GetWorld() && GetWorld()->IsNetMode(NM_Client);
    
    const float CurrentTime = Context.GetWorld()->GetTimeSeconds();
    
    TArray<FActorTransformUpdatePayload> PendingActorUpdates;
    PendingActorUpdates.Reserve(EntityQuery.GetNumMatchingEntities());
    
    EntityQuery.ForEachEntityChunk(Context,
        [this, &FrameUnitCount, &FrameExemptCount, &EntityManager, ActualDeltaTime, CurrentTime, &PendingActorUpdates, bIsClient](FMassExecutionContext& ChunkContext)
    {
        const int32 NumEntities = ChunkContext.GetNumEntities();
            
        TArrayView<FTransformFragment> TransformFragments = ChunkContext.GetMutableFragmentView<FTransformFragment>();
        TArrayView<FMassActorFragment> ActorFragments = ChunkContext.GetMutableFragmentView<FMassActorFragment>();
        const TConstArrayView<FMassCombatStatsFragment> StatsList = ChunkContext.GetFragmentView<FMassCombatStatsFragment>();
        TArrayView<FMassAgentCharacteristicsFragment> CharList = ChunkContext.GetMutableFragmentView<FMassAgentCharacteristicsFragment>();
        const TConstArrayView<FMassVelocityFragment> VelocityList = ChunkContext.GetFragmentView<FMassVelocityFragment>();
        const TConstArrayView<FMassSteeringFragment> SteeringList = ChunkContext.GetFragmentView<FMassSteeringFragment>();
        const TConstArrayView<FMassMoveTargetFragment> FacingMoveTargetList = ChunkContext.GetFragmentView<FMassMoveTargetFragment>();
        const TConstArrayView<FMassAIStateFragment> StateList = ChunkContext.GetFragmentView<FMassAIStateFragment>();
        TArrayView<FMassAITargetFragment> TargetList = ChunkContext.GetMutableFragmentView<FMassAITargetFragment>();

        // Tags once per chunk instead of per unit - see GetChunkComposition in UnitMassTag.h.

        // Within a chunk all entities share the same archetype and thus

        // the same tags; the per-unit query was pure repetition.

        int32 ChunkUnitCount = 0;
        int32 ChunkExemptCount = 0;
        const FChunkTagLookup ChunkTags(EntityManager, ChunkContext);
        if (CVarRTS_VerifyChunkTags.GetValueOnAnyThread() != 0)
        {
        	VerifyChunkTags(EntityManager, ChunkContext, ChunkTags, {
        		FMassStateFrozenTag::StaticStruct(), FMassStateIdleTag::StaticStruct(),
        		FMassStateDeadTag::StaticStruct(), FMassStateAttackTag::StaticStruct(),
        		FMassStatePauseTag::StaticStruct(), FMassStateBuildTag::StaticStruct(),
        		FMassStateRepairTag::StaticStruct(), FMassStateResourceExtractionTag::StaticStruct(),
        		FMassUnitYawFollowTag::StaticStruct(), FMassRotateToMouseTag::StaticStruct() });
        }

        const bool bChunk_MassRotateToMouseTag = ChunkTags.Has(FMassRotateToMouseTag::StaticStruct());

        const bool bChunk_MassStateAttackTag = ChunkTags.Has(FMassStateAttackTag::StaticStruct());

        const bool bChunk_MassStateBuildTag = ChunkTags.Has(FMassStateBuildTag::StaticStruct());

        const bool bChunk_MassStateDeadTag = ChunkTags.Has(FMassStateDeadTag::StaticStruct());

        const bool bChunk_MassStateFrozenTag = ChunkTags.Has(FMassStateFrozenTag::StaticStruct());

        const bool bChunk_MassStateIdleTag = ChunkTags.Has(FMassStateIdleTag::StaticStruct());

        const bool bChunk_MassStatePauseTag = ChunkTags.Has(FMassStatePauseTag::StaticStruct());

        const bool bChunk_MassStateRepairTag = ChunkTags.Has(FMassStateRepairTag::StaticStruct());

        const bool bChunk_MassStateResourceExtractionTag = ChunkTags.Has(FMassStateResourceExtractionTag::StaticStruct());

        const bool bChunk_MassUnitYawFollowTag = ChunkTags.Has(FMassUnitYawFollowTag::StaticStruct());

        for (int32 i = 0; i < NumEntities; ++i)
        {
            
            // [TagKostenDiag] See RTS.ChunkTags.MessAlt.
            if (CVarRTS_MeasureTagCost.GetValueOnAnyThread() != 0)
            {
                static double TC_Sum = 0.0;
                static int32 TK_Images = 0;
                static double TC_LastReport = 0.0;
                static int32 TK_Entities = 0;

                const FMassEntityHandle TK_Entity = ChunkContext.GetEntity(i);
                const double TC_Start = FPlatformTime::Seconds();
                volatile int32 TK_Sink = 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassStateFrozenTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassStateIdleTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassStateDeadTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassStateAttackTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassStatePauseTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassStateBuildTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassStateRepairTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassStateResourceExtractionTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassUnitYawFollowTag::StaticStruct()) ? 1 : 0;
                TK_Sink += DoesEntityHaveTag(EntityManager, TK_Entity, FMassRotateToMouseTag::StaticStruct()) ? 1 : 0;
                TC_Sum += FPlatformTime::Seconds() - TC_Start;
                ++TK_Entities;

                const double TC_Now = FPlatformTime::Seconds();
                if (TC_Now - TC_LastReport > 5.0)
                {
                    TC_LastReport = TC_Now;
                    TC_Sum = 0.0; TK_Entities = 0;
                }
            }

            // GetMassActorLocation. 510 actor objects scattered across memory; exactly that
            // prevents parallelism. If the time sits here, splitting up is the way.
            AActor* Actor = ActorFragments[i].GetMutable();
            AUnitBase* UnitBase = Cast<AUnitBase>(Actor);
            if (!IsValid(UnitBase)) continue;
            const FMassEntityHandle Entity = ChunkContext.GetEntity(i);
            if (bChunk_MassStateFrozenTag) continue;

            const bool bIsIdle = bChunk_MassStateIdleTag;
            FTransform& MassTransform = TransformFragments[i].GetMutableTransform();
            const FQuat CurrentRotation = Actor->GetActorRotation().Quaternion();
            FVector FinalLocation = MassTransform.GetLocation();
            
            // Determine the actor's current location once, as it's used by multiple functions
            FVector CurrentActorLocation = UnitBase->GetMassActorLocation();

            const bool bIsDead = bChunk_MassStateDeadTag;

            if (bIsDead)
            {
                FinalLocation.X = CurrentActorLocation.X;
                FinalLocation.Y = CurrentActorLocation.Y;
            }

            // 1. Adjust rotation based on state (moving vs. attacking vs. working)
            const bool bIsBuilding = bChunk_MassStateBuildTag;
            const bool bIsRepairing = bChunk_MassStateRepairTag;
            const bool bIsExtracting = bChunk_MassStateResourceExtractionTag;
            const bool bIsAttackingOrPaused = bChunk_MassStateAttackTag ||
                                              bChunk_MassStatePauseTag ||
                                              bIsBuilding || bIsRepairing || bIsExtracting;

            const bool bIsIdleHold = bChunk_MassStateIdleTag && StateList[i].HoldPosition;
            const bool bHasValidTarget = TargetList[i].bHasValidTarget && EntityManager.IsEntityActive(TargetList[i].TargetEntity);
            const bool bShouldRotateToTarget = bIsAttackingOrPaused || (bIsIdleHold && bHasValidTarget);

            const bool bRotatesToMovementWhileAttacking = StatsList[i].bCanMoveWhileAttacking && StatsList[i].bRotatesToMovementIfMoveWhileAttacking;
            // Idle units walking back to their idle spot after a chase (09.12.2026, user): the Idle state excluded the
            // movement facing, so they walked back still looking at the (dead) enemy. A real walk - clear speed and
            // not at the spot yet - turns them along the movement; separation nudges stay below the speed.
            const bool bIdleWalkingBack = bIsIdle && !VelocityList[i].Value.IsNearlyZero(120.f)
                && !FinalLocation.Equals(StateList[i].StoredLocation, UnitBase->MovementAcceptanceRadius * 2.f);

            const bool bIsYawFollowing = bChunk_MassUnitYawFollowTag;
            
            const bool bIsWorking = bIsBuilding || bIsRepairing || bIsExtracting;

            // ============================================================================
            // LUX-ANPASSUNG (16.08.2026) — while aiming, the yaw belongs to the mouse.
            // Before the change an aiming unit was excluded from this processor entirely
            // (tag block, see ConfigureQueries). Now it runs here
            // too, so the POSITION keeps being synchronised - but the ROTATION must
            // stay with UMassRotateToMouseProcessor, otherwise the unit turns toward the
            // movement direction instead of the firing direction.
            // Only applies to the directly controlled CameraUnit: every other unit additionally carries
            // FMassStopWhileAimingTag and is still excluded entirely.
            // Original: if (bIsDead || (bIsYawFollowing && !bIsWorking))
            // ============================================================================
            const bool bLuxAimingAtMouse = bChunk_MassRotateToMouseTag;

            if (bIsDead || (bIsYawFollowing && !bIsWorking) || bLuxAimingAtMouse)
            {
                // Regular rotation updates are skipped for dead units (Death spin is handled in HandleGroundAndHeight)
                // or while UUnitRotateToTargetProcessor owns the yaw (FMassUnitYawFollowTag).
                // Exception: WORKING units — that processor only reads the enemy target slot and its
                // query excludes the work states, so work-target facing below must run here.
            }
            else if (TargetList[i].bRotateTowardsAbility)
            {
                // Pass the consolidated AI Target fragment.
                const bool bReached = RotateTowardsAbility(UnitBase, TargetList[i], StatsList[i], CharList[i], CurrentActorLocation, ActualDeltaTime, MassTransform);
                if (bReached)
                {
                    TargetList[i].bRotateTowardsAbility = false;
                }
            }
            // LUX-ANPASSUNG (17.08.2026) - during a cast the MOVEMENT DIRECTION must not take over
            // the rotation. MEASURED: while casting on the move the client jumped back and forth by up to 150 degrees
            // (ClientYaw 67.4 / -87.3 / 67.4 / -20.8 ...), although the replication correction
            // was already off - so there were two LOCAL sources. The branch above
            // (bRotateTowardsAbility) clears its flag once the rotation is "reached",
            // CastingStateProcessor sets it again on the next tick - and exactly in the frames
            // in between, this branch turned toward the movement direction.
            // The first half of the condition already excludes casting; the second
            // (bRotatesToMovementWhileAttacking) lacked the same exception.
            else if ((!bShouldRotateToTarget && UnitBase->GetUnitState() != UnitData::Casting && (!bIsIdle || bIdleWalkingBack)) || (bRotatesToMovementWhileAttacking && IsDrivingWhileAttacking(VelocityList[i].Value, FacingMoveTargetList, i, CurrentActorLocation, UnitBase->MovementAcceptanceRadius) && UnitBase->GetUnitState() != UnitData::Casting))
            {
                RotateTowardsMovement(UnitBase, VelocityList[i].Value, SteeringForFacing(SteeringList, FacingMoveTargetList, i, CurrentActorLocation), StatsList[i], CharList[i], StateList[i], CurrentActorLocation, ActualDeltaTime, MassTransform);
            }
            else
            {
                // Working workers face their actual work target (BuildArea / ResourcePlace / repaired unit)
                bool bRotatedToWorkTarget = false;
                if (bIsBuilding || bIsRepairing || bIsExtracting)
                {
                    bRotatedToWorkTarget = RotateYawTowardsWorkTarget(UnitBase, EntityManager, TargetList[i], StatsList[i], CharList[i],
                        CurrentActorLocation, ActualDeltaTime, bIsBuilding, bIsRepairing, bIsExtracting, MassTransform);
                }

                // No fallback for extraction: without a ResourcePlace pointer, holding the current yaw
                // beats turning toward an unrelated friendly target.
                // A cast with an ability target owns the facing (branch above). Without this hold the yaw ping-ponged
                // between the ability target and the enemy: the branch above clears its flag once the facing is
                // reached, this fallback then turned toward the enemy until CastingStateProcessor set the flag again
                // the next tick. Big, slowly turning units (Kraken boss, 360 deg/s) visibly shook (19.11.2026).
                const bool bHoldForCast = UnitBase->GetUnitState() == UnitData::Casting
                    && !TargetList[i].AbilityTargetLocation.IsNearlyZero();
                if (!bRotatedToWorkTarget && !bIsExtracting && !bHoldForCast)
                {
                    const bool bPreferEnemy = bChunk_MassStateAttackTag ||
                                              bChunk_MassStatePauseTag;
                    RotateTowardsTarget(UnitBase, EntityManager, TargetList[i], StatsList[i], CharList[i], CurrentActorLocation, ActualDeltaTime, MassTransform, bPreferEnemy);
                }
            }

            // 2. Adjust height for ground snapping or flying
            //
            // THIS CALL WAS MISSING (restored 18.09.2026) - the same mistake for the SECOND time:
            // it sat in the body of the [BodenDiag] block that measured it, and my
            // brace-counting removal of the diagnostics took it along. Before that,
            // DispatchPendingUpdates had disappeared the same way.
            //
            // HOW IT SHOWED: units placed in the air no longer fell
            // to the ground; nobody walked up ramps any more; flying units no longer
            // adjusted their height over the terrain. Without this call there is no
            // height adjustment on the server at all.
            HandleGroundAndHeight(UnitBase, CharList[i], CurrentActorLocation, ActualDeltaTime, MassTransform, FinalLocation, bIsDead);

            // 3. Apply final location and cache the result
            MassTransform.SetLocation(FinalLocation);

            // ISM FIX: for ISM units (bUseSkeletalMovement==false) GetMassActorLocation() returns the
            // LIVE FTransformFragment value (== FinalLocation.XY, since HandleGroundAndHeight only changes Z).
            // CurrentActorLocation can therefore NEVER detect horizontal movement ->
            // bLocationChanged stays false -> bTransformDirty stays false -> the PlacementProcessor
            // skips the ISM instance (skip gate) -> "teleporting" on the server. Like the client
            // (bVisualMoved), compare against the last rendered PositionedTransform BEFORE it
            // is overwritten. (SKM is not affected: there GetMassActorLocation() returns the actor position
            // lagging by one frame, and SKM renders via the actor anyway.)
            const FVector PrevVisualLocation = CharList[i].PositionedTransform.GetLocation();
            const bool bLocationChanged = !PrevVisualLocation.Equals(FinalLocation, 0.025f);
            const bool bRotationChanged = !CurrentRotation.Equals(MassTransform.GetRotation(), 0.0001f);

            CharList[i].PositionedTransform = MassTransform;
            CharList[i].bTransformDirty |= (bLocationChanged || bRotationChanged);

            // 4. Queue an update to be performed on the game thread if the transform has changed
         
            if (!bIsClient)
            {
                //UE_LOG(LogRTSMass, Error, TEXT("Server FinalLocation %s"), *FinalLocation.ToString());
            }

            // See RTS.ActorSync.Interval: negative = value from the processor (default 0 = every frame).
            const float ActorSyncInterval = CalculateActorSyncInterval();
            const bool bNeedsActorSync = (CurrentTime - CharList[i].LastActorSyncTime) >= ActorSyncInterval;

            // See the detailed reasoning in the server branch above: skeletal units
            // draw themselves via the actor, attached Niagara effects are pulled along by the actor
            // - neither may be throttled. Plus the player's directly controlled
            // unit.
            const bool bNeedsSyncEveryFrame =
                UnitBase->bUseSkeletalMovement || UnitBase->HasActiveAttachedEffect()
                || IsCameraUnit(UnitBase);

            // [SkmDiag] See RTS.SkmDiag.
            if (UnitBase->bUseSkeletalMovement && CVarRTS_SkmDiag.GetValueOnAnyThread() != 0)
            {
                static double SD_LastReport = 0.0;
                const double SD_Now = FPlatformTime::Seconds();
                if (SD_Now - SD_LastReport > 1.0)
                {
                    SD_LastReport = SD_Now;
                }
            }

            if (bLocationChanged || bRotationChanged)
            {
                if (bNeedsSyncEveryFrame || bNeedsActorSync)
                {
                    PendingActorUpdates.Emplace(Actor, MassTransform, UnitBase->bUseSkeletalMovement, UnitBase->InstanceIndex);
                    if (!bNeedsSyncEveryFrame)
                    {
                        CharList[i].LastActorSyncTime = CurrentTime;
                    }
                }
            }
            ++ChunkUnitCount;
        }

        // SUM UP, DO NOT TAKE THE MAXIMUM.
        //
        // This used to say FMath::Max(LastFrameUnitCount, ChunkUnitCount). That was wrong: the
        // loop runs PER CHUNK, and a chunk holds about 25 entities. The maximum over the
        // chunks is therefore the largest CHUNK SIZE, not the army size - measured 25 instead of
        // 510. So the value was permanently below ActorSyncScaleStartUnits (150), the curve returned
        // an interval of 0.000 s and the throttling was never active. The measurement looked like
        // "throttling gains nothing", although it simply did not run.
        FrameUnitCount += ChunkUnitCount;
        FrameExemptCount += ChunkExemptCount;
    });

    // Only NOW is the army size known - it is the basis of the timing in the next frame.
    LastFrameUnitCount = FrameUnitCount;

    // THIS CALL WAS MISSING (restored 18.09.2026).
    //
    // It sat in the body of the [DispatchDiag] block that measured it. When removing the diagnostics
    // my brace-counting removal took the WHOLE block - including the call. The compiler
    // could not notice, it was still valid code.
    //
    // HOW IT SHOWED: only units with bUseSkeletalMovement == true stayed put.
    // ISM units are drawn via the ISM instance, which UMassUnitPlacementProcessor updates
    // independently of this - so their actor was allowed to stay put without anyone noticing.
    // With SKM the actor IS the visible thing.
    //
    // WHAT PROVED THE CAUSE: the [SkmDiag] line showed MassZiel and Vorher moving cleanly,
    // LocChanged=1, NeedsSync=1 - and the actor unchanged at the start position. That
    // ruled out the Mass simulation, the throttling and the command path.
    //
    // LESSON: a measurement that ENCLOSES what it measures must not be removed as a block.
    // Before removing, check whether there is real work in the body.
    DispatchPendingUpdates(MoveTemp(PendingActorUpdates));
}
