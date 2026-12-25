// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// UActorTransformSyncProcessor: rotation towards movement/target/ability (split from ActorTransformSyncProcessor.cpp, 22.12.2026 - no logic change).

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


// Units stuck between others (20.12.2026 user report: "rotation jitter when they get stuck"): their velocity is only
// the sum of the shoves from all sides - small and turning every frame - and the hull followed it back and forth.
// 1 = below ~60 % of the wanted speed the facing blends towards the steering direction (path direction), shoved
// backwards it keeps facing the steering direction. 0 = old behaviour (facing follows the velocity alone).
static TAutoConsoleVariable<int32> CVarRTS_StuckFacesSteering(
	TEXT("RTS.Rotate.StuckFacesSteering"), 1,
	TEXT("1 = slow / shoved units face their steering direction instead of the noisy velocity (no rotation jitter when stuck). 0 = old."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarRTS_SmoothFacing(
	TEXT("RTS.Rotate.SmoothFacing"), 1,
	TEXT("1 = facing follows the movement direction through a low-pass (time constant from the push weight, see ")
	TEXT("RTS.Rotate.TauLight/TauHeavy). 0 = old deadzone (3-9 deg) - it held the hull and then caught up in one frame: ")
	TEXT("tanks passing each other turned in 10 deg steps (measured 21.12.2026)."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarRTS_SmoothFacingTauLight(
	TEXT("RTS.Rotate.TauLight"), 0.06f,
	TEXT("Facing low-pass time constant (s) for light units (soldier, push weight 1)."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarRTS_SmoothFacingTauHeavy(
	TEXT("RTS.Rotate.TauHeavy"), 0.3f,
	TEXT("Facing low-pass time constant (s) for heavy units (push weight >= 16, tanks)."),
	ECVF_Default);

void UActorTransformSyncProcessor::RotateTowardsMovement(AUnitBase* UnitBase, const FVector& CurrentVelocity, const FVector& DesiredVelocity, const FMassCombatStatsFragment& Stats, const FMassAgentCharacteristicsFragment& Char, const FMassAIStateFragment& State, const FVector& CurrentActorLocation, float ActualDeltaTime, FTransform& InOutMassTransform) const
{
    FQuat CurrentQuat = InOutMassTransform.GetRotation();
    FRotator CurrentRot = CurrentQuat.Rotator();
    float TargetYaw = CurrentRot.Yaw;

    if (Char.RotatesToMovement && !CurrentVelocity.IsNearlyZero(50.f) && !CurrentActorLocation.Equals(State.StoredLocation, UnitBase->MovementAcceptanceRadius))
    {
        FVector LookAtDir = CurrentVelocity;
        LookAtDir.Z = 0.f;
        // Stuck / shoved: blend from the velocity to the steering direction (see CVarRTS_StuckFacesSteering).
        const FVector Desired2D(DesiredVelocity.X, DesiredVelocity.Y, 0.f);
        const float DesiredSpeed = Desired2D.Size();
        if (CVarRTS_StuckFacesSteering.GetValueOnAnyThread() != 0 && DesiredSpeed > 10.f)
        {
            const FVector DesiredDir = Desired2D / DesiredSpeed;
            const float Speed = LookAtDir.Size();
            const FVector VelDir = Speed > 1.f ? LookAtDir / Speed : DesiredDir;
            // Full velocity facing between 60 % and 120 % of the wanted speed, pure steering facing below 30 % (stuck)
            // and above 160 % (a shove from a neighbour carries it faster than it walks - measured up to 2.5x with
            // single-frame turns of 75 deg while a Vector squeezed through a block of idle units).
            const float SpeedRatio = Speed / DesiredSpeed;
            float VelocityWeight = FMath::Clamp((SpeedRatio - 0.3f) / 0.3f, 0.f, 1.f)
                * FMath::Clamp((1.6f - SpeedRatio) / 0.4f, 0.f, 1.f);
            if ((VelDir | DesiredDir) < -0.2f)
            {
                VelocityWeight = 0.f; // pushed backwards: do not turn around
            }
            LookAtDir = VelDir * VelocityWeight + DesiredDir * (1.f - VelocityWeight);
        }
        if (LookAtDir.Normalize())
        {
            FQuat DesiredQuat = LookAtDir.ToOrientationQuat();
            
            TargetYaw = DesiredQuat.Rotator().Yaw;
        }
    }

    // Deadzone like RotateTowardsTarget: small sideways nudges of the velocity (avoidance, separation) must not swing
    // the hull - every one of them turned the tank a little and the turn fed back into the next push (05.12.2026).
    // Heavy units (18.12.2026, "tanks wobble when they touch others"): the deadzone grows with the push weight
    // (3 deg for a soldier, up to 9 deg for a tank) and small corrections turn at half speed - a bump from a
    // neighbour no longer swings the hull; real turns (path corners) still go at full speed.
    const float PushWeight = Char.GetPushWeight();
    const float Heaviness = FMath::Clamp(FMath::Loge(FMath::Max(PushWeight, 1.f)) / FMath::Loge(16.f), 0.f, 1.f);
    const float DeltaToTarget = FMath::Abs(FMath::FindDeltaAngleDegrees(CurrentRot.Yaw, TargetYaw));

    // 21.12.2026 ("tanks still wobble when they pass and touch each other"): the deadzone below held the hull until the
    // error reached 9 deg and then turned it in one frame - the yaw of two passing RelayIFVs ran in 7-10 deg steps every
    // 3 frames. Instead the facing now follows through a low-pass: a bump only moves the hull a little, steadily, and a
    // real turn (path corner, swerve) still arrives, capped by the turn rate as before.
    if (Char.RotatesToMovement && CVarRTS_SmoothFacing.GetValueOnAnyThread() != 0)
    {
        const float Tau = FMath::Lerp(CVarRTS_SmoothFacingTauLight.GetValueOnAnyThread(), CVarRTS_SmoothFacingTauHeavy.GetValueOnAnyThread(), Heaviness);
        const float Delta = FMath::FindDeltaAngleDegrees(CurrentRot.Yaw, TargetYaw);
        float Step = Tau > KINDA_SMALL_NUMBER ? Delta * (1.f - FMath::Exp(-ActualDeltaTime / Tau)) : Delta;
        const float RotationSpeedDeg = Stats.RotationSpeed * Char.RotationSpeed;
        if (RotationSpeedDeg > KINDA_SMALL_NUMBER)
        {
            const float MaxStep = RotationSpeedDeg * ActualDeltaTime;
            Step = FMath::Clamp(Step, -MaxStep, MaxStep);
        }
        if (FMath::Abs(Delta) > 0.25f)
        {
            CurrentRot.Yaw = FRotator::NormalizeAxis(CurrentRot.Yaw + Step);
            InOutMassTransform.SetRotation(CurrentRot.Quaternion());
        }
        return;
    }

    if (Char.RotatesToMovement && DeltaToTarget < 3.f + 6.f * Heaviness)
    {
        TargetYaw = CurrentRot.Yaw;
    }

    if (Char.RotatesToMovement)
    {
        float RotationSpeedDeg = Stats.RotationSpeed * Char.RotationSpeed;
        if (DeltaToTarget < 30.f)
        {
            RotationSpeedDeg *= 1.f - 0.5f * Heaviness;
        }
        if (RotationSpeedDeg > KINDA_SMALL_NUMBER)
        {
            CurrentRot.Yaw = FMath::FixedTurn(CurrentRot.Yaw, TargetYaw, RotationSpeedDeg * ActualDeltaTime);
        }
        else
        {
            CurrentRot.Yaw = TargetYaw;
        }
        InOutMassTransform.SetRotation(CurrentRot.Quaternion());
    }
}

void UActorTransformSyncProcessor::RotateTowardsTarget(AUnitBase* UnitBase, FMassEntityManager& EntityManager, const FMassAITargetFragment& TargetFrag, const FMassCombatStatsFragment& Stats, const FMassAgentCharacteristicsFragment& Char, const FVector& CurrentActorLocation, float ActualDeltaTime, FTransform& InOutMassTransform, bool bPreferEnemy) const
{
    // Proceed if we have either a resolved target entity OR a valid target flag with a non-zero last known location, and rotation to enemy is enabled
    const bool bHasUsableTarget = TargetFrag.TargetEntity.IsSet() || (TargetFrag.bHasValidTarget && !TargetFrag.LastKnownLocation.IsNearlyZero()) ||
                                   TargetFrag.FriendlyTargetEntity.IsSet() || !TargetFrag.LastKnownFriendlyLocation.IsNearlyZero();

    if (!bHasUsableTarget || !Char.RotatesToEnemy)
    {
        return;
    }
    
    FVector TargetLocation = FVector::ZeroVector;
    FMassEntityHandle TargetEntity;

    if (bPreferEnemy && EntityManager.IsEntityValid(TargetFrag.TargetEntity))
    {
        TargetEntity = TargetFrag.TargetEntity;
        TargetLocation = TargetFrag.LastKnownLocation;
    }
    else if (EntityManager.IsEntityValid(TargetFrag.FriendlyTargetEntity))
    {
        TargetEntity = TargetFrag.FriendlyTargetEntity;
        TargetLocation = TargetFrag.LastKnownFriendlyLocation;
    }
    else if (EntityManager.IsEntityValid(TargetFrag.TargetEntity))
    {
        TargetEntity = TargetFrag.TargetEntity;
        TargetLocation = TargetFrag.LastKnownLocation;
    }
    else if (bPreferEnemy && !TargetFrag.LastKnownLocation.IsNearlyZero())
    {
        TargetLocation = TargetFrag.LastKnownLocation;
    }
    else if (!TargetFrag.LastKnownFriendlyLocation.IsNearlyZero())
    {
        TargetLocation = TargetFrag.LastKnownFriendlyLocation;
    }
    else if (!TargetFrag.LastKnownLocation.IsNearlyZero())
    {
        TargetLocation = TargetFrag.LastKnownLocation;
    }

    if (EntityManager.IsEntityValid(TargetEntity))
    {
        if (const FTransformFragment* TargetXform = EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetEntity))
        {
            TargetLocation = TargetXform->GetTransform().GetLocation();
        }
    }
   
    if (TargetLocation.IsNearlyZero())
    {
        return;
    }

    FVector Dir = TargetLocation - CurrentActorLocation;
    Dir.Z = 0.f;
    
    // Skip rotation if too close to target to avoid jittering/instability
    if (Dir.SizeSquared() < 25.f) // 5cm threshold
    {
        return;
    }

    if (!Dir.Normalize())
    {
        return;
    }
    
    FQuat DesiredQuat = Dir.ToOrientationQuat();

    //if (!UnitBase->bUseSkeletalMovement)
        //DesiredQuat *= UnitBase->MeshRotationOffset;
    
    float TargetYaw = DesiredQuat.Rotator().Yaw;
    FRotator CurrentRot = InOutMassTransform.GetRotation().Rotator();

    // Deadzone: If already pointing mostly towards target, don't rotate to avoid micro-adjustments/jitter
    const float YawDelta = FMath::Abs(FMath::FindDeltaAngleDegrees(CurrentRot.Yaw, TargetYaw));
    if (YawDelta < 2.5f)
    {
        return;
    }

    const float RotationSpeedDeg = Stats.RotationSpeed * Char.RotationSpeed;
    
    if (RotationSpeedDeg > KINDA_SMALL_NUMBER * 10.f)
    {
        CurrentRot.Yaw = FMath::FixedTurn(CurrentRot.Yaw, TargetYaw, RotationSpeedDeg * ActualDeltaTime);
    }
    else
    {
        CurrentRot.Yaw = TargetYaw;
    }
    
    InOutMassTransform.SetRotation(CurrentRot.Quaternion());
}

bool UActorTransformSyncProcessor::RotateTowardsAbility(AUnitBase* UnitBase, const FMassAITargetFragment& AbilityTarget, const FMassCombatStatsFragment& Stats, const FMassAgentCharacteristicsFragment& Char, const FVector& CurrentActorLocation, float ActualDeltaTime, FTransform& InOutMassTransform) const
{
    // Guard: an unset ability target location is the zero vector. Subtracting the actor
    // location would then make Dir point at world origin, spuriously yawing the BASE
    // transform (PositionedTransform). For construction/drone units that cast without a
    // real target this base-yaw is magnified by the orbit lever arm (DroneOrbitCenter)
    // into visible ISM jitter. Treat as "reached" so the caller clears bRotateTowardsAbility.
    if (AbilityTarget.AbilityTargetLocation.IsNearlyZero())
    {
        return true;
    }

    // Calculate direction from the unit to the ability's target location
    FVector Dir = AbilityTarget.AbilityTargetLocation - CurrentActorLocation;
    Dir.Z = 0.f;  // Flatten to the XY plane for rotation

    // Skip rotation if too close to target to avoid jittering
    if (Dir.SizeSquared() < 25.f)
    {
        return true;
    }

    if (!Dir.Normalize())
    {
        return true; // No direction to rotate => treat as reached to prevent stuck state
    }

    FQuat DesiredQuat = Dir.ToOrientationQuat();

    //if (!UnitBase->bUseSkeletalMovement)
    {
        //DesiredQuat *= UnitBase->MeshRotationOffset;
    }

    float TargetYaw = DesiredQuat.Rotator().Yaw;
    FRotator CurrentRot = InOutMassTransform.GetRotation().Rotator();

    // Deadzone: If already pointing mostly towards target, don't rotate
    const float YawDelta = FMath::Abs(FMath::FindDeltaAngleDegrees(CurrentRot.Yaw, TargetYaw));
    if (YawDelta < 2.5f)
    {
        return true;
    }

    const float RotationSpeedDeg = Stats.RotationSpeed * Char.RotationSpeed;

    if (RotationSpeedDeg > KINDA_SMALL_NUMBER * 10.f)
    {
        CurrentRot.Yaw = FMath::FixedTurn(CurrentRot.Yaw, TargetYaw, RotationSpeedDeg * ActualDeltaTime);
    }
    else
    {
        CurrentRot.Yaw = TargetYaw;
    }

    InOutMassTransform.SetRotation(CurrentRot.Quaternion());

    // Determine if we reached the desired facing (yaw only)
    const float FinalYawDelta = FMath::Abs(FMath::FindDeltaAngleDegrees(CurrentRot.Yaw, TargetYaw));
    const float ReachedToleranceDeg = 2.0f; // tolerance for considering rotation reached

    return FinalYawDelta <= ReachedToleranceDeg;
}
