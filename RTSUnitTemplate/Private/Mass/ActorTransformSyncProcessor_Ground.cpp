// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// UActorTransformSyncProcessor: ground and height handling (split from ActorTransformSyncProcessor.cpp, 22.12.2026 - no logic change).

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


/**
 * @brief Adjusts the entity's vertical position to snap to the ground or maintain flying height.
 * @param UnitBase The unit actor, used for component and type info.
 * @param CharFragment The characteristics fragment, for flight data and storing ground location.
 * @param CurrentActorLocation The current world location of the actor/instance.
 * @param ActualDeltaTime The current frame's delta time, for interpolation.
 * @param MassTransform The entity's transform fragment, which will be updated with the correct scale.
 * @param InOutFinalLocation The location being calculated, its Z value will be modified by this function.
 */
void UActorTransformSyncProcessor::HandleGroundAndHeight(const AUnitBase* UnitBase, FMassAgentCharacteristicsFragment& CharFragment, const FVector& CurrentActorLocation, const float ActualDeltaTime, FTransform& MassTransform, FVector& InOutFinalLocation, bool bIsDead) const
{
    float HeightOffset = 0.f;
    const float CurrentZ = UnitBase->bUseSkeletalMovement ? CurrentActorLocation.Z : CharFragment.PositionedTransform.GetLocation().Z;

    // Determine height offset and scale based on unit type
    MassTransform.SetScale3D(UnitBase->GetActorScale3D());
    HeightOffset = UnitBase->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();

    // ABuildingBase::bKeepSpawnHeight: stands on another building - the ground below is not its ground.
    if (CharFragment.bKeepSpawnHeight)
    {
        return;
    }

    // Air units: ease the height offset from the separation pass (AirAvoidOffsetTarget, updated every 0.1 s)
    // every frame, so two overlapping flyers drift above / below each other instead of stepping.
    float AirAvoidZ = 0.f;
    if (CharFragment.bIsFlying)
    {
        const float AirTarget = bIsDead ? 0.f : CharFragment.AirAvoidOffsetTarget;
        CharFragment.AirAvoidOffset = FMath::FInterpTo(CharFragment.AirAvoidOffset, AirTarget, ActualDeltaTime, 3.f);
        AirAvoidZ = CharFragment.AirAvoidOffset;
    }
    /*else
    {
        
        const FTransform& ISMTransform = UnitBase->ISMComponent->GetComponentTransform();
        MassTransform.SetScale3D(ISMTransform.GetScale3D());
        HeightOffset = ISMTransform.GetScale3D().Z / 2.0f;
        if (UnitBase->MassActorBindingComponent->bAddCapsuleHalfHeightToIsm)
        {
            HeightOffset += UnitBase->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
        }
        
    */

    // ================================================================================================
    // LUX-ANPASSUNG (28.08.2026) - rescue when a unit falls through the map.
    // Silvan: "Against falling through the map we still need a better fix that puts the
    // character back at the right position. At the moment it stutters."
    //
    // The stutter comes from the previous behaviour: the unit was PULLED up bit by bit with
    // FInterpConstantTo while the camera followed it - and in the same tick
    // the ground check pulled it down again. A rescue is not a motion sequence but
    // a correction: it has to be set HARD, in one frame.
    //
    // It only triggers when really nothing carries it any more - either without ground long enough
    // (FallRescueAfterSeconds) or below a height nobody comes back from
    // (FallRescueBelowZ). Short groundless moments at edges and ramps stay untouched.
    //
    // The target is the last position WITH confirmed ground, not the start position: LastGroundLocation
    // alone is only a height and would put the unit up again at the same XY spot - i.e. in the hole.
    // Without ever having seen ground the rescue does not apply at all; the first safe
    // position is set on the first ground contact, usually right at spawn.
    // ================================================================================================
    if (!CharFragment.bIsFlying && !bIsDead && CharFragment.bHasSafeLocation)
    {
        const bool bToDeep  = CurrentZ < FallRescueBelowZ;
        const bool bToLong = FallRescueAfterSeconds > 0.f
                           && CharFragment.TimeWithoutGround >= FallRescueAfterSeconds;

        if (bToDeep || bToLong)
        {

            InOutFinalLocation = CharFragment.LastSafeLocation;                       // hard, without interpolation
            CharFragment.LastGroundLocation = CharFragment.LastSafeLocation.Z - HeightOffset;
            CharFragment.TimeWithoutGround = 0.f;

            // Straighten the tilt, keep the view direction.
            const FRotator CurrentRotationValue = MassTransform.GetRotation().Rotator();
            MassTransform.SetRotation(FRotator(0.f, CurrentRotationValue.Yaw, 0.f).Quaternion());
            return;
        }
    }
    // ===================== ENDE LUX-ANPASSUNG ==========================================================

    // --- Ground/Height Adjustment Logic ---
    FHitResult Hit;
    FCollisionQueryParams Params;
    Params.AddIgnoredActor(UnitBase);
    FCollisionObjectQueryParams ObjectParams(ECC_WorldStatic);

    const FVector TraceStart = FVector(InOutFinalLocation.X, InOutFinalLocation.Y, InOutFinalLocation.Z + 1000.0f);
    const FVector TraceEnd = FVector(InOutFinalLocation.X, InOutFinalLocation.Y, InOutFinalLocation.Z - 2000.0f);

    // DIAGNOSTIC (stays until called off): In levels whose walkable surfaces are far
    // above zero, units permanently hang below the terrain. Measured was
    // a stable height of exactly 0+capsule half height - that points to the branch "no
    // ground hit". This line shows whether the trace really finds nothing and what it
    // hits, if anything.
    //
    // 30.08.2026 REBUILT, CONTENT UNCHANGED. Before, the block stood BEFORE the actual trace,
    // with the guard "CurrentZ < 500 && !bIsFlying" - and for that ran a SECOND,
    // complete LineTrace. The comment promised "only in the error case", but on maps whose
    // ground is near zero (Level_AITest_Xeno: Z=7), EVERY ground unit meets the
    // condition on EVERY tick. Measured in three matches: 177 lines in the fast one against 6706 in the slow one,
    // i.e. 21000 against 805000 passes - with equal compute time the matches processed completely
    // different amounts of GAME TIME (t=1499 vs. t=352 vs. t=164), so every per-match metric
    // was measured over periods of different length.
    //
    // Now the line depends on the result of the REAL trace: it only appears when the ground
    // was actually not found - exactly the error case it is meant to describe. The
    // second trace is dropped without replacement, the statement stays the same.
    // Volume filter in a helper function - a volume is never ground, reason below.
    auto TraceGround = [&](const FVector& TraceFrom, const FVector& TraceTo) -> bool
    {
        bool bHit = GetWorld()->LineTraceSingleByObjectType(Hit, TraceFrom, TraceTo, ObjectParams, Params);
        for (int32 Attempt = 0; bHit && Attempt < 4; ++Attempt)
        {
            AActor* HitVolumeActor = Hit.GetActor();
            if (!IsValid(HitVolumeActor) || !HitVolumeActor->IsA(AVolume::StaticClass()))
            {
                break;
            }
            Params.AddIgnoredActor(HitVolumeActor);
            bHit = GetWorld()->LineTraceSingleByObjectType(Hit, TraceFrom, TraceTo, ObjectParams, Params);
        }
        return bHit;
    };

    bool bGroundFound = TraceGround(TraceStart, TraceEnd);

    // [BodenPruef] Proves THAT the height adjustment runs - see RTS.SkmDiag.
    // The call of this function had disappeared completely for a while (the diagnostic block that measured it
    // took it along when it was removed). Units then stayed in the air and no longer walked up
    // ramps. This line shows input and output side by side so that "the call
    // is there" is not confused with "the height is adjusted".
    const float BP_StartZ = InOutFinalLocation.Z;
    if (CVarRTS_SkmDiag.GetValueOnAnyThread() != 0)
    {
        static double BP_LastReport = 0.0;
        const double BP_Now = FPlatformTime::Seconds();
        if (BP_Now - BP_LastReport > 2.0)
        {
            BP_LastReport = BP_Now;
        }
    }

    if (!bGroundFound && !CharFragment.bIsFlying)
    {
        static int32 GroundDiagCounter = 0;
    }

    // Flyers (07.12.2026): a WorkArea (build preview, WorldStatic) or another unit under a flyer is not its ground -
    // at their edges the trace toggled between roof and ground and the flyer bobbed up and down. Buildings stay
    // ground (flyers rise over them). A rejected hit is handled like "no hit" (keeps LastGroundLocation).
    if (bGroundFound && CharFragment.bIsFlying && !bIsDead)
    {
        const AActor* FlyHitActor = Hit.GetActor();
        if (IsValid(FlyHitActor) && (FlyHitActor->IsA(AWorkArea::StaticClass())
            || (FlyHitActor->IsA(AUnitBase::StaticClass()) && !FlyHitActor->IsA(ABuildingBase::StaticClass()))))
        {
            bGroundFound = false;
        }
    }

    // Flyers sink slower than they rise: a ground height that flickers (roof edge, uneven terrain) then reads as a
    // small drift instead of an up/down flip.
    auto FlyerInterpSpeed = [&](float InterpSpeed, float TargetZ) -> float
    {
        const float Speed = InterpSpeed * 100.f;
        return (!bIsDead && TargetZ < CurrentZ) ? Speed * FlyerDescentSpeedFactor : Speed;
    };

    if (bGroundFound)
    {

        const AActor* HitActor = Hit.GetActor();
        const float DeltaZ = Hit.ImpactPoint.Z - CurrentZ;

        // DIAGNOSTIC (stays until called off) - "CameraUnit walks into the terrain and gets stuck".
        // Measured on 01.09.: actor Z frozen at 88, ground at the same spot 176, i.e.
        // 88 units BELOW the terrain; state Run, not a single lock tag set. So the
        // query does include the unit - yet the height is not tracked.
        // This line reports ONLY the error case (hit discarded), including WHAT was
        // hit: the suspicion is that the trace does not find the ground but runs into geometry
        // right at the start point (Z+1000).
        if (!CharFragment.bIsFlying && !bIsDead
            && !(IsValid(HitActor) && !HitActor->IsA(AUnitBase::StaticClass())
                 && DeltaZ <= (HeightOffset + 100.f)))
        {
            static double LastGroundReport = 0.0;
            const double NowTime = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
        }

        if (IsValid(HitActor) && !HitActor->IsA(AUnitBase::StaticClass()) && DeltaZ <= (HeightOffset+100.f) && !CharFragment.bIsFlying) // && DeltaZ <= HeightOffset
        {
            CharFragment.LastGroundLocation = Hit.ImpactPoint.Z;
            const float TargetZ = Hit.ImpactPoint.Z + HeightOffset;


            // LUX-ANPASSUNG (28.08.2026) - this is the ONLY branch with confirmed ground under the
            // unit. Exactly here - and only here - the rescue anchor is updated.
            CharFragment.LastSafeLocation = FVector(InOutFinalLocation.X, InOutFinalLocation.Y, TargetZ);
            CharFragment.bHasSafeLocation = true;
            CharFragment.TimeWithoutGround = 0.f;

            InOutFinalLocation.Z = FMath::FInterpConstantTo(CurrentZ, TargetZ, ActualDeltaTime, VerticalInterpSpeed * 100.f);

            if (CharFragment.GroundAlignment)
            {
                // Pitch-only slope alignment: align the forward axis to the projection on the ground plane,
                // rotating exclusively around the right axis (no roll), yaw is preserved.
                const FVector SurfaceUp = Hit.ImpactNormal.GetSafeNormal();

                // Yaw-only basis from the current rotation
                const FRotator CurrentRot = MassTransform.GetRotation().Rotator();
                const FRotator YawOnlyRot(0.f, CurrentRot.Yaw, 0.f);
                const FQuat BaseYawQuat = YawOnlyRot.Quaternion();

                const FVector YawForward = BaseYawQuat.GetForwardVector(); // already without pitch/roll
                const FVector RightAxis = BaseYawQuat.GetRightVector();

                FVector SlopeForward = FVector::VectorPlaneProject(YawForward, SurfaceUp).GetSafeNormal();

                if (!SlopeForward.IsNearlyZero())
                {
                    // Signed angle around the right axis between YawForward and SlopeForward
                    const FVector Cross = FVector::CrossProduct(YawForward, SlopeForward);
                    const float Sin = FVector::DotProduct(Cross, RightAxis);
                    const float Cos = FVector::DotProduct(YawForward, SlopeForward);
                    const float PitchAngleRad = FMath::Atan2(Sin, Cos);

                    const FQuat PitchQuat(RightAxis, PitchAngleRad);
                    const FQuat DesiredQuat = PitchQuat * BaseYawQuat;

                    // Interpolation to the target rotation (only pitch changes)
                    const float GroundSlopeRotationSpeedDegrees = 360.0f; // possibly configure as UPROPERTY
                    const FQuat NewRotQuat = FMath::QInterpConstantTo(
                        MassTransform.GetRotation(),
                        DesiredQuat,
                        ActualDeltaTime,
                        FMath::DegreesToRadians(GroundSlopeRotationSpeedDegrees)
                    );
                    MassTransform.SetRotation(NewRotQuat);
                }
            }
            else
            {
                // Revert pitch and roll to zero (level) if GroundAlignment is disabled
                FRotator CurrentRotation = MassTransform.GetRotation().Rotator();
                FRotator DesiredRotator(0.f, CurrentRotation.Yaw, 0.f); // Only keep yaw
                const float GroundSlopeRotationSpeedDegrees = 360.0f;
                FQuat NewRotQuat = FMath::QInterpConstantTo(
                    MassTransform.GetRotation(),
                    DesiredRotator.Quaternion(),
                    ActualDeltaTime,
                    FMath::DegreesToRadians(GroundSlopeRotationSpeedDegrees)
                );
                MassTransform.SetRotation(NewRotQuat);
            }
        }
        else if (!CharFragment.bIsFlying) // Not on a valid ground hit, but not flying (e.g., walking off a ledge, or on another unit)
        {
            // The ground hit was discarded above because it is too far ABOVE the unit.
            // This rule prevents units from snapping up onto cliffs or bridges -
            // but it also blocks the way back: once a unit has got below the terrain,
            // it then holds on to a stale LastGroundLocation and never comes
            // up again. In levels whose walkable surfaces are far above the zero level
            // (labyrinth: paths at Z=900), ALL units stayed invisible
            // below the ground; in the prologue it is not noticeable because the ground there
            // is at Z=0 anyway.
            // Under a bridge or in a tunnel there is solid geometry BELOW the
            // unit and the height is right. If it hangs in the void, it has slipped through
            // the terrain - only this case is corrected.
            // Only the LANDSCAPE counts here as proof of "below the terrain". The first
            // attempt accepted every hit except AUnitBase - but the visible representation
            // hangs on a visual manager and not on the unit actor, so the
            // trace hit its own representation and raised the unit step by step (measured:
            // actor at 910, mesh at 1500-1826 instead of 988).
            // LUX-ANPASSUNG (28.08.2026) - the downward probe is now ALWAYS needed: it is
            // also the proof of "hangs in the void" and thus the condition under which the
            // fall clock runs. On another unit, under a bridge or in a
            // tunnel there is solid geometry below - there the clock must NOT run, otherwise
            // a perfectly healthy unit would be yanked away.
            FHitResult GroundBelow;
            const FVector DownwardStart(InOutFinalLocation.X, InOutFinalLocation.Y, CurrentZ - 5.f);
            const FVector DownwardEnd(InOutFinalLocation.X, InOutFinalLocation.Y, CurrentZ - 10000.f);
            const bool bGroundBelow = GetWorld()->LineTraceSingleByObjectType(
                GroundBelow, DownwardStart, DownwardEnd, ObjectParams, Params);

            if (IsValid(HitActor) && RTSGround::IsGround(HitActor) && Hit.ImpactPoint.Z > CurrentZ)
            {
                if (!bGroundBelow)
                {
                    CharFragment.LastGroundLocation = Hit.ImpactPoint.Z;
                }
            }

            if (bGroundBelow) CharFragment.TimeWithoutGround = 0.f;
            else                CharFragment.TimeWithoutGround += ActualDeltaTime;

            const float TargetZ = CharFragment.LastGroundLocation + HeightOffset;


            InOutFinalLocation.Z = FMath::FInterpConstantTo(CurrentZ, TargetZ, ActualDeltaTime, VerticalInterpSpeed * 100.f);

            // Revert pitch and roll to zero (level) if not on valid ground
            FRotator CurrentRotation = MassTransform.GetRotation().Rotator();
            FRotator DesiredRotator(0.f, CurrentRotation.Yaw, 0.f); // Only keep yaw
            const float GroundSlopeRotationSpeedDegrees = 360.0f;
            FQuat NewRotQuat = FMath::QInterpConstantTo(
                MassTransform.GetRotation(),
                DesiredRotator.Quaternion(),
                ActualDeltaTime,
                FMath::DegreesToRadians(GroundSlopeRotationSpeedDegrees)
            );
            MassTransform.SetRotation(NewRotQuat);
        }
        else if (IsValid(HitActor) && CharFragment.bIsFlying) // Flying, but a hit occurred (e.g., flying over terrain)
        {
            const float TargetZ = bIsDead ? Hit.ImpactPoint.Z + HeightOffset : Hit.ImpactPoint.Z + CharFragment.FlyHeight + AirAvoidZ;
            const float InterpSpeed = bIsDead ? VerticalDeadInterpSpeed : VerticalInterpSpeed;

            
            InOutFinalLocation.Z = FMath::FInterpConstantTo(CurrentZ, TargetZ, ActualDeltaTime, FlyerInterpSpeed(InterpSpeed, TargetZ));
            CharFragment.LastGroundLocation = Hit.ImpactPoint.Z;

            // For flying units, maintain flat pitch/roll unless specific flight controls dictate otherwise
            FRotator CurrentRotation = MassTransform.GetRotation().Rotator();
            
            if (bIsDead && CharFragment.VerticalDeathRotationMultiplier > 0.f && CurrentZ > TargetZ + 1.f)
            {
                const float DeltaYaw = CharFragment.VerticalDeathRotationMultiplier * ActualDeltaTime;
                CurrentRotation.Yaw += DeltaYaw;
                //UE_LOG(LogRTSMass, Warning, TEXT("DeathSpin TraceHit TRIGGERED: Multiplier=%.2f DeltaYaw=%.2f NewYaw=%.2f"), CharFragment.VerticalDeathRotationMultiplier, DeltaYaw, CurrentRotation.Yaw);
            }
            
            FRotator DesiredRotator(0.f, CurrentRotation.Yaw, 0.f); // Only keep yaw
            const float GroundSlopeRotationSpeedDegrees = 360.0f; // Or a specific flying rotation speed
            FQuat NewRotQuat = FMath::QInterpConstantTo(
                MassTransform.GetRotation(),
                DesiredRotator.Quaternion(),
                ActualDeltaTime,
                FMath::DegreesToRadians(FMath::Max(GroundSlopeRotationSpeedDegrees, CharFragment.VerticalDeathRotationMultiplier))
            );
            MassTransform.SetRotation(NewRotQuat);
        }
    }
    else // No ground hit detected (e.g., entirely in air)
    {
        if (CharFragment.bIsFlying)
        {
            const float TargetZ = bIsDead ? CharFragment.LastGroundLocation + HeightOffset : CharFragment.LastGroundLocation + CharFragment.FlyHeight + AirAvoidZ;
            const float InterpSpeed = bIsDead ? VerticalDeadInterpSpeed : VerticalInterpSpeed;

            InOutFinalLocation.Z = FMath::FInterpConstantTo(CurrentZ, TargetZ, ActualDeltaTime, FlyerInterpSpeed(InterpSpeed, TargetZ));

            // Revert pitch and roll to zero (level) and handle death rotation
            FRotator CurrentRotation = MassTransform.GetRotation().Rotator();
            if (bIsDead && CharFragment.VerticalDeathRotationMultiplier > 0.f && CurrentZ > TargetZ + 1.f)
            {
                const float DeltaYaw = CharFragment.VerticalDeathRotationMultiplier * ActualDeltaTime;
                CurrentRotation.Yaw += DeltaYaw;
            }

            FRotator DesiredRotator(0.f, CurrentRotation.Yaw, 0.f);
            const float GroundSlopeRotationSpeedDegrees = 360.0f;
            FQuat NewRotQuat = FMath::QInterpConstantTo(
                MassTransform.GetRotation(),
                DesiredRotator.Quaternion(),
                ActualDeltaTime,
                FMath::DegreesToRadians(FMath::Max(GroundSlopeRotationSpeedDegrees, CharFragment.VerticalDeathRotationMultiplier))
            );
            MassTransform.SetRotation(NewRotQuat);
        }
        else // Not flying and no ground hit (e.g., falling or airborne)
        {
            // LUX-ANPASSUNG (28.08.2026) - the trace covers 1000 above to 2000 below the unit.
            // If it finds nothing there, there is provably void below: the fall clock runs.
            CharFragment.TimeWithoutGround += ActualDeltaTime;

            InOutFinalLocation.Z = CharFragment.LastGroundLocation + HeightOffset;

            // Revert pitch and roll to zero (level)
            FRotator CurrentRotation = MassTransform.GetRotation().Rotator();
            FRotator DesiredRotator(0.f, CurrentRotation.Yaw, 0.f); // Only keep yaw
            const float GroundSlopeRotationSpeedDegrees = 360.0f;
            FQuat NewRotQuat = FMath::QInterpConstantTo(
                MassTransform.GetRotation(),
                DesiredRotator.Quaternion(),
                ActualDeltaTime,
                FMath::DegreesToRadians(GroundSlopeRotationSpeedDegrees)
            );
            MassTransform.SetRotation(NewRotQuat);
        }
    }
    if (CVarRTS_SkmDiag.GetValueOnAnyThread() != 0 && !FMath::IsNearlyEqual(BP_StartZ, InOutFinalLocation.Z, 0.01f))
    {
        static double BP_LastChange = 0.0;
        const double BP_Now2 = FPlatformTime::Seconds();
        if (BP_Now2 - BP_LastChange > 2.0)
        {
            BP_LastChange = BP_Now2;
        }
    }

}
