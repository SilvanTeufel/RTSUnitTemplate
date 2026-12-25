// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "MassEntityTypes.h"
#include "Mass/EntityHandle.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "MassUnitVisualFragments.generated.h"

USTRUCT()
struct RTSUNITTEMPLATE_API FMassVisualTweenState
{
    GENERATED_BODY()

    UPROPERTY()
    FQuat StartRotation = FQuat::Identity;

    UPROPERTY()
    FQuat TargetRotation = FQuat::Identity;

    UPROPERTY()
    FVector StartLocation = FVector::ZeroVector;

    UPROPERTY()
    FVector TargetLocation = FVector::ZeroVector;

    UPROPERTY()
    FVector StartScale = FVector::OneVector;

    UPROPERTY()
    FVector TargetScale = FVector::OneVector;

    UPROPERTY()
    float Duration = 0.f;

    UPROPERTY()
    float Elapsed = 0.f;

    UPROPERTY()
    float EaseExp = 1.f;

    UPROPERTY()
    bool bActive = false;

    UPROPERTY()
    bool bTeleport = false;

    UPROPERTY()
    TWeakObjectPtr<UInstancedStaticMeshComponent> TargetISM;
};

// Tween of one per-instance custom data float (e.g. a wing fold amount read by the material). The value keeps
// being written after the tween ends, so a pooled instance handed to another unit does not keep a stale value.
USTRUCT()
struct RTSUNITTEMPLATE_API FMassVisualCustomDataTween
{
    GENERATED_BODY()

    UPROPERTY()
    int32 Index = INDEX_NONE;

    UPROPERTY()
    float StartValue = 0.f;

    UPROPERTY()
    float TargetValue = 0.f;

    UPROPERTY()
    float Duration = 0.f;

    UPROPERTY()
    float Elapsed = 0.f;

    UPROPERTY()
    float EaseExp = 1.f;

    UPROPERTY()
    float CurrentValue = 0.f;

    UPROPERTY()
    float WrittenValue = -1.e9f;

    UPROPERTY()
    bool bActive = false;
};

USTRUCT()
struct RTSUNITTEMPLATE_API FMassVisualTweenFragment : public FMassFragment
{
    GENERATED_BODY()

    UPROPERTY()
    FMassVisualTweenState RotationTween;

    UPROPERTY()
    FMassVisualTweenState LocationTween;

    UPROPERTY()
    FMassVisualTweenState ScaleTween;

    // Fixed slots: Mass fragments must stay trivially copyable (no TArray). A slot is free while Index == INDEX_NONE.
    static constexpr int32 MaxCustomDataTweens = 2;

    UPROPERTY()
    FMassVisualCustomDataTween CustomDataTweens[MaxCustomDataTweens];
};

USTRUCT()
struct RTSUNITTEMPLATE_API FMassUnitVisualInstance
{
    GENERATED_BODY()

    UPROPERTY()
    TWeakObjectPtr<UInstancedStaticMeshComponent> TemplateISM;

    UPROPERTY()
    TWeakObjectPtr<UInstancedStaticMeshComponent> TargetISM;

    UPROPERTY()
    int32 InstanceIndex = INDEX_NONE;

    // Offset from the actor's transform (from BP)
    UPROPERTY()
    FTransform BaseOffset = FTransform::Identity;

    // Current relative transform (BaseOffset + Tweens)
    UPROPERTY()
    FTransform CurrentRelativeTransform = FTransform::Identity;

    UPROPERTY()
    bool bWasVisible = false;

    // Relativer Transform von ProjectileSpawn zu dieser TemplateISM
    UPROPERTY()
    FTransform MuzzleOffset = FTransform::Identity;

    UPROPERTY()
    bool bHasMuzzle = false;
};

USTRUCT()
struct RTSUNITTEMPLATE_API FMassUnitVisualFragment : public FMassFragment
{
    GENERATED_BODY()

    UPROPERTY()
    TArray<FMassUnitVisualInstance> VisualInstances;

    UPROPERTY()
    bool bUseSkeletalMovement = false;
};

USTRUCT()
struct RTSUNITTEMPLATE_API FMassVisualEffectFragment : public FMassFragment
{
    GENERATED_BODY()

    UPROPERTY(Transient)
    bool bForceHidden = false;

    // Pulsate Effect
    UPROPERTY()
    bool bPulsateEnabled = false;

    UPROPERTY()
    FVector PulsateMinScale = FVector::OneVector;

    UPROPERTY()
    FVector PulsateMaxScale = FVector::OneVector;

    UPROPERTY()
    float PulsateHalfPeriod = 1.f;

    UPROPERTY()
    float PulsateElapsed = 0.f;

    UPROPERTY()
    TWeakObjectPtr<UInstancedStaticMeshComponent> PulsateTargetISM;

    // Yaw Chase Effect
    UPROPERTY()
    bool bYawChaseEnabled = false;

    UPROPERTY()
    FMassEntityHandle TargetEntity;

    UPROPERTY()
    float YawChaseOffset = 0.f;

    UPROPERTY()
    float YawChaseDuration = 0.2f;

    UPROPERTY()
    float YawChaseEaseExp = 1.f;

    UPROPERTY()
    bool bYawChaseTeleport = false;

    UPROPERTY()
    TWeakObjectPtr<UInstancedStaticMeshComponent> YawChaseTargetISM;

    // Vertex turret (UMassActorBindingComponent::VertexTurret), read lazily from the actor by
    // UMassUnitVisualTweenProcessor on server and client.
    UPROPERTY()
    bool bVertexTurretRead = false;

    UPROPERTY()
    bool bVertexTurretEnabled = false;

    UPROPERTY()
    FVector VertexTurretPivot = FVector::ZeroVector;

    UPROPERTY()
    int32 VertexTurretCustomDataIndex = 25;

    UPROPERTY()
    float VertexTurretDuration = 0.25f;

    UPROPERTY()
    float VertexTurretEaseExp = 1.f;

    UPROPERTY()
    float VertexTurretOffset = 0.f;
    bool bVertexTurretReturnToFront = false;

    // Current angle relative to the hull, degrees.
    UPROPERTY()
    float VertexTurretYaw = 0.f;

    UPROPERTY()
    float VertexTurretYawWritten = -1000.f;
    float VertexTurretNextDiagTime = 0.f; // [VertexTurretDiag] (RTS.Turret3DDiag)

    // Body sway (UMassActorBindingComponent::BodySway): hover bob / roll, start tilt, terrain wobble - the
    // material (MF_BodySway_AH) moves the whole mesh, this writes the offsets. Read with the vertex turret.
    bool bBodySwayEnabled = false;
    bool bBodySwayHover = true;
    int32 BodySwayIndex = 40;
    float BodySwayUnitScale = 1.f;      // actor units -> mesh units
    float BodySwayStandBob = 0.f, BodySwayMoveBob = 0.f, BodySwayBobCycles = 0.3f;
    float BodySwayStandRoll = 0.f, BodySwayMoveRoll = 0.f, BodySwayRollCycles = 0.2f;
    float BodySwayAccelTilt = 0.f, BodySwayMaxTilt = 6.f, BodySwayTerrainWobble = 0.f, BodySwaySpeedForFull = 300.f;
    float BodySwayDecalStandSpeed = 0.2f, BodySwayDecalMoveSpeed = 0.5f;
    float BodySwayRecoilDegrees = 0.f, BodySwayRecoilReturn = 6.f;
    float BodySwayTurnBank = 0.f, BodySwayTurnAngleForFull = 60.f;
    float BodySwayBank = 0.f;           // smoothed bank angle, degrees (+ = right side down)
    float BodySwayHeading = 0.f;        // yaw that trails the real yaw; the gap is how hard the unit turns
    bool bBodySwayYawValid = false;
    // Pitch / roll are computed in the actor frame; the material tips the mesh in its own frame. Yaw of the
    // ISM relative to the actor, as cos / sin, to turn one into the other.
    float BodySwayMeshYawCos = 1.f, BodySwayMeshYawSin = 0.f;
    FVector2f BodySwayRecoil = FVector2f::ZeroVector;      // current recoil (pitch, roll), degrees
    FVector2f BodySwayRecoilPending = FVector2f::ZeroVector; // kicks added by the projectile spawn since the last tick
    float BodySwayClock = 0.f;
    float BodySwayPhase = 0.f;          // per unit, so a group does not bob in step
    float BodySwaySpeed = 0.f;          // smoothed ground speed
    float BodySwayTilt = 0.f;           // smoothed start / stop tilt, degrees
    float BodySwayDecalPhase = 0.f;
    FVector BodySwayLastLocation = FVector::ZeroVector;
    FVector3f BodySwayWritten = FVector3f(-1.e9f);
    TWeakObjectPtr<class UMaterialInstanceDynamic> BodySwayDecalMID;
    bool bBodySwayDecalSearched = false;

    // "StateGroundDecal": a ground marker shown while the unit idles or casts (e.g. ShardInterceptor Hover/Fly switch).
    TWeakObjectPtr<class UDecalComponent> StateDecal;
    TWeakObjectPtr<class UMaterialInstanceDynamic> StateDecalMID;
    bool bStateDecalSearched = false;
    float StateDecalAlpha = 0.f;
    float StateDecalBaseIntensity = 1.f;
    /** Material OpacityScale read once (1 when the material has none); faded together with PulseIntensity. */
    float StateDecalBaseOpacity = 1.f;
    float StateDecalPhase = 0.f;
    /** Unit with ATransportUnit::LandingDustMaterial: shock-wave dust at cast start / end instead of the decal. */
    bool bStateDust = false;
    bool bStateDustCasting = false;

    // Ball turrets in 3D (UMassActorBindingComponent::VertexTurrets3D), read with the vertex turret above.
    static constexpr int32 MaxVertexTurrets3D = 4;
    int32 NumVertexTurrets3D = 0;
    int32 VertexTurrets3DFirstIndex = 28;
    float VertexTurrets3DDuration = 0.25f;
    float VertexTurrets3DHoldAim = 1.5f;
    bool bVertexTurrets3DReturnToFront = true;
    FVector VertexTurret3DPivot[MaxVertexTurrets3D] = { FVector::ZeroVector, FVector::ZeroVector, FVector::ZeroVector, FVector::ZeroVector };
    uint8 VertexTurret3DFilter[MaxVertexTurrets3D] = { 0, 0, 0, 0 }; // EMassTurretTargetFilter
    FVector2f VertexTurret3DPitchLimits[MaxVertexTurrets3D] = { FVector2f(-89.f, 89.f), FVector2f(-89.f, 89.f), FVector2f(-89.f, 89.f), FVector2f(-89.f, 89.f) };
    // FMassVertexTurret3D::bPitchBySpeed: X = pitch hovering on the spot, Y = speed for level, Z = turn duration (X = 0 and Y = 0: off).
    FVector3f VertexTurret3DSpeedPitch[MaxVertexTurrets3D] = { FVector3f::ZeroVector, FVector3f::ZeroVector, FVector3f::ZeroVector, FVector3f::ZeroVector };
    bool bVertexTurret3DSpeedPitch[MaxVertexTurrets3D] = { false, false, false, false };
    // FMassVertexTurret3D::AttachedComponents with their Blueprint relative location / rotation (turned around the
    // pivot). Fixed arrays - Mass fragments must stay trivially copyable.
    static constexpr int32 MaxTurret3DComps = 4;
    TWeakObjectPtr<class USceneComponent> VertexTurret3DComps[MaxVertexTurrets3D][MaxTurret3DComps];
    FVector VertexTurret3DCompStartLoc[MaxVertexTurrets3D][MaxTurret3DComps];
    FRotator VertexTurret3DCompStartRot[MaxVertexTurrets3D][MaxTurret3DComps];
    int32 NumVertexTurret3DComps[MaxVertexTurrets3D] = { 0, 0, 0, 0 };
    float VertexTurrets3DSpeed = 0.f;
    FVector VertexTurrets3DLastLocation = FVector::ZeroVector;
    // Current yaw / pitch (degrees, relative to the hull) and what was last written to custom data.
    FVector2f VertexTurret3DAngles[MaxVertexTurrets3D] = { FVector2f::ZeroVector, FVector2f::ZeroVector, FVector2f::ZeroVector, FVector2f::ZeroVector };
    FVector2f VertexTurret3DWritten[MaxVertexTurrets3D] = { FVector2f(-1000.f), FVector2f(-1000.f), FVector2f(-1000.f), FVector2f(-1000.f) };
    // Bit i = turret i aims at the current target (its filter matches it) - the turrets that may fire.
    uint8 VertexTurrets3DAimMask = 0;
    // Pool instance the angles were written to - a new one (pool change resets the floats) is written again.
    const UInstancedStaticMeshComponent* VertexTurrets3DISM = nullptr;
    int32 VertexTurrets3DInstance = INDEX_NONE;
    // Last aim point: a target missing for a few frames (between attacks) is held, not dropped.
    float VertexTurrets3DClock = 0.f;
    float VertexTurrets3DLastAimTime = -1000.f;
    FVector VertexTurrets3DLastAimPoint = FVector::ZeroVector;
    bool bVertexTurrets3DLastTargetFlying = false;
    float VertexTurrets3DNextDiagTime = 0.f;

    // Arm / weapon pitch (UMassActorBindingComponent::VertexAim), read with the vertex turret above.
    bool bVertexAimEnabled = false;
    bool bVertexAimOnlyWhileAttacking = true;
    FVector VertexAimPivot = FVector::ZeroVector;
    int32 VertexAimCustomDataIndex = 36;
    FVector2f VertexAimPitchLimits = FVector2f(-30.f, 60.f);
    float VertexAimDuration = 0.25f;
    float VertexAimHold = 1.0f;
    float VertexAimPitch = 0.f;
    float VertexAimPitchWritten = -1000.f;
    float VertexAimClock = 0.f;
    float VertexAimLastTime = -1000.f;
    FVector VertexAimLastPoint = FVector::ZeroVector;
    const UInstancedStaticMeshComponent* VertexAimISM = nullptr;
    int32 VertexAimInstance = INDEX_NONE;
    float VertexAimNextDiagTime = 0.f;

    UPROPERTY()
    bool bDriveValueEnabled = false;

    UPROPERTY()
    int32 DriveCustomDataIndex = 26;

    UPROPERTY()
    float DriveSpeedForFull = 300.f;

    UPROPERTY()
    float DriveValue = 0.f;

    UPROPERTY()
    float DriveValueWritten = -1.f;

    UPROPERTY()
    FVector DriveLastLocation = FVector::ZeroVector;

    // UMassActorBindingComponent::ThrusterEffects: components shown only above IgniteSpeed.
    bool bThrusterEnabled = false;
    bool bThrusterOn = false;
    bool bThrusterApplied = false;
    float ThrusterIgniteSpeed = 250.f;
    float ThrusterExtinguishSpeed = 150.f;
    float ThrusterSpeed = 0.f;
    FVector ThrusterLastLocation = FVector::ZeroVector;
    static constexpr int32 MaxThrusterComps = 4;
    TWeakObjectPtr<class USceneComponent> ThrusterComponents[MaxThrusterComps];
    int32 NumThrusterComponents = 0;

    // Hideable part (AMassUnitBase::bVertexPartVisible, e.g. a shield baked into the VAT), instance custom data 27.
    // The last written value and the instance it went to: a pool reassign resets 27, so a new instance gets it again.
    UPROPERTY()
    float VertexPartWritten = -1.f;

    const UInstancedStaticMeshComponent* VertexPartISM = nullptr;
    int32 VertexPartInstance = INDEX_NONE;

    // Continuous Rotation
    UPROPERTY()
    bool bRotationEnabled = false;

    UPROPERTY()
    FVector RotationAxis = FVector::UpVector;

    UPROPERTY()
    float RotationDegreesPerSecond = 0.f;

    UPROPERTY()
    float RotationDuration = -1.f; // Negative for infinite

    UPROPERTY()
    float RotationElapsed = 0.f;

    UPROPERTY()
    TWeakObjectPtr<UInstancedStaticMeshComponent> RotationTargetISM;

    // Oscillation
    UPROPERTY()
    bool bOscillationEnabled = false;

    UPROPERTY()
    FVector OscillationOffsetA = FVector::ZeroVector;

    UPROPERTY()
    FVector OscillationOffsetB = FVector::ZeroVector;

    UPROPERTY()
    float OscillationCyclesPerSecond = 1.f;

    UPROPERTY()
    float OscillationDuration = -1.f; // Negative for infinite

    UPROPERTY()
    float OscillationElapsed = 0.f;

    UPROPERTY()
    TWeakObjectPtr<UInstancedStaticMeshComponent> OscillationTargetISM;

    // Cast oscillation: while the unit is casting, the target ISM swings up and down between
    // CastOscLowZ and CastOscTopZ (relative to its rest position). Outside casting it glides back
    // to the rest position and stays there.
    UPROPERTY()
    bool bCastOscillationEnabled = false;

    UPROPERTY()
    float CastOscTopZ = 0.f;

    UPROPERTY()
    float CastOscLowZ = 0.f;

    UPROPERTY()
    float CastOscCyclesPerSecond = 0.25f;

    /** How fast the ISM follows the swing and returns to rest (FInterpTo speed). */
    UPROPERTY()
    float CastOscFollowSpeed = 3.f;

    UPROPERTY()
    float CastOscPhase = 0.f;

    UPROPERTY()
    float CastOscCurrentZ = 0.f;

    UPROPERTY()
    bool bCastOscWasCasting = false;

    /** Spin around the actor's up axis while working (degrees per second), on top of the ISM's own rotation. */
    UPROPERTY()
    float CastOscYawRate = 0.f;

    UPROPERTY()
    float CastOscYaw = 0.f;

    /** Swing direction in actor space (normalised); Top/Low are offsets along it. */
    UPROPERTY()
    FVector CastOscAxis = FVector::UpVector;

    /** Rocking around CastOscAxis: total range in degrees (0 = off) and cycles per second. */
    UPROPERTY()
    float CastOscSwingDegrees = 0.f;

    UPROPERTY()
    float CastOscSwingCycles = 0.2f;

    UPROPERTY()
    float CastOscSwingPhase = 0.f;

    UPROPERTY()
    float CastOscSwingAngle = 0.f;

    /** Last value written to custom data 14 (emissive blink while working). */
    UPROPERTY()
    float CastBlinkValue = 0.f;

    /** World time until which the emissive blinks after an attack (AMassUnitBase::BlinkEmissiveOnAttack). */
    UPROPERTY()
    float AttackBlinkUntil = 0.f;

    /** Casting when custom data 18 / 19 (AMassUnitBase::bCastProgressToMaterial) were last written. */
    UPROPERTY()
    bool bMaterialCastWritten = false;

    /** The cast last written (start in world time, cast time) - kept for the end, see bCastProgressToMaterial. */
    UPROPERTY()
    float MaterialCastStart = 0.f;

    UPROPERTY()
    float MaterialCastDuration = 0.f;

    /** Last values written to custom data 15 / 16 (Converter input / output resource colour code, -1 = never written). */
    UPROPERTY()
    float ConverterInCode = -1.f;

    UPROPERTY()
    float ConverterOutCode = -1.f;

    /** Last instance origin height written to custom data 17. */
    UPROPERTY()
    float ConverterBaseZ = -1.e9f;

    UPROPERTY()
    TWeakObjectPtr<UInstancedStaticMeshComponent> CastOscTargetISM;

    // Cast oscillation of a part baked into the ONE mesh (FCastOscillationSettings::bVertexInMainMesh): the motion
    // goes into custom data instead of an ISM transform. Read once from the actor with the vertex turret settings.
    bool bCastOscVertexMode = false;
    int32 CastOscVertexIndex = 37;
    float CastOscVertexUnitScale = 1.f; // actor units -> mesh units (1 / ISM scale)
    FVector3f CastOscVertexWritten = FVector3f(-1.e9f);
    const UInstancedStaticMeshComponent* CastOscVertexISM = nullptr;
    int32 CastOscVertexInstance = INDEX_NONE;

    // Dish (Random) Rotation
    UPROPERTY()
    bool bDishRotationEnabled = false;

    UPROPERTY()
    float DishSpeedMin = 0.f;

    UPROPERTY()
    float DishSpeedMax = 0.f;

    UPROPERTY()
    float DishDurationMin = 0.f;

    UPROPERTY()
    float DishDurationMax = 0.f;

    UPROPERTY()
    float DishCurrentSpeed = 0.f;

    UPROPERTY()
    float DishTimeRemaining = 0.f;

    UPROPERTY()
    float DishAccumulatedAngle = 0.f;

    UPROPERTY()
    TWeakObjectPtr<UInstancedStaticMeshComponent> DishTargetISM;

    // Drone Behavior
    UPROPERTY()
    bool bDroneEnabled = false;

    UPROPERTY()
    FVector DroneOffset = FVector::ZeroVector;

    UPROPERTY()
    FQuat DroneRotation = FQuat::Identity;

    UPROPERTY(Transient)
    FVector DroneVisualOffset = FVector::ZeroVector;

    UPROPERTY(Transient)
    FQuat DroneVisualRotation = FQuat::Identity;

    // Drone Behavior state for local simulation
    UPROPERTY()
    int32 DroneStage = 0;
    UPROPERTY()
    int32 DroneLastStage = -1;
    UPROPERTY()
    float DroneTimer = 0.f;
    UPROPERTY()
    float DroneCurrentAngle = 0.f;
    UPROPERTY()
    float DroneTargetAngle = 0.f;
    UPROPERTY()
    float DroneTargetHeight = 0.f;
    UPROPERTY()
    float DroneBuildingHeight = 300.f;
    UPROPERTY()
    FVector2D DroneOrbitRadius = FVector2D(400.f, 400.f);
    UPROPERTY()
    FVector DroneOrbitCenter = FVector::ZeroVector;
    UPROPERTY()
    float DroneOrbitSpeed = 45.f;
    UPROPERTY()
    float DroneRotationSpeed = 5.f;
    UPROPERTY()
    float DroneInterpSpeed = 2.f;
    UPROPERTY()
    float DroneAscentSpeed = 2000.f;
    UPROPERTY()
    float DroneSpawnHeight = 1500.f;
    UPROPERTY()
    float DroneSpawnPitch = -45.f;

    // Stage 3 (Vertical Move) bounce state — randomized once per entry into stage 3
    UPROPERTY(Transient)
    float DroneBounceBaseHeight = 0.f;
    UPROPERTY(Transient)
    float DroneBounceAmplitude = 0.f;
    UPROPERTY(Transient)
    float DroneBounceCycles = 0.f;
    UPROPERTY(Transient)
    float DroneBounceDuration = 0.f;

    UPROPERTY()
    FVector DroneBaseScale = FVector::OneVector;

    // Optional "DronePlane" projection. The visual instance whose TemplateISM matches this is
    // composed as a rigid child of the drone and only shown during the vertical-move stage
    // (DroneStage == 3); hidden (zero scale) otherwise. Invalid when no plane is configured.
    UPROPERTY(Transient)
    TWeakObjectPtr<UInstancedStaticMeshComponent> DronePlaneTemplateISM;

    // Irregular flicker for the DronePlane while it is visible (DroneStage == 3).
    UPROPERTY()
    bool bDronePlaneFlicker = false;

    UPROPERTY()
    float DronePlaneFlickerSpeed = 1.0f;

    // Auto-computed factor that fits the DronePlane projection to the WorkArea (server + client).
    UPROPERTY()
    FVector DronePlaneScale = FVector::OneVector;

    // Upper bound on the DronePlane fit factor (synced from the actor).
    UPROPERTY()
    float MaxDronePlaneScale = 10.0f;
};

template<>
struct TMassFragmentTraits<FMassUnitVisualFragment>
{
	enum
	{
		AuthorAcceptsItsNotTriviallyCopyable = true,
	};
};
