// Copyright 2022 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Animation/AnimInstance.h"
#include "Core/UnitData.h"
#include "Engine/DataTable.h"
#include "Kismet/GameplayStatics.h"
#include "Sound/SoundCue.h"
#include "UnitBaseAnimInstance.generated.h"

USTRUCT(BlueprintType)
struct FUnitAnimData : public FTableRowBase
{
	GENERATED_BODY()
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TEnumAsByte<UnitData::EState> AnimState = UnitData::Idle;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float BlendPoint_1 = 0.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float BlendPoint_2 = 0.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float TransitionRate_1 = 0.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float TransitionRate_2 = 0.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float Resolution_1 = 0.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float Resolution_2 = 0.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	USoundBase* Sound = nullptr;
};

/**
 * 
 */
UCLASS(transient, Blueprintable, hideCategories = AnimInstance, BlueprintType)
class RTSUNITTEMPLATE_API UUnitBaseAnimInstance : public UAnimInstance
{
	GENERATED_BODY()

public:
	UUnitBaseAnimInstance();
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		TEnumAsByte<UnitData::EState> CharAnimState;
	
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		TEnumAsByte<UnitData::EState> LastAnimState = UnitData::None;
	
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float BlendPoint_1 = 0;
	
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float BlendPoint_2 = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float CurrentBlendPoint_1 = 0;
	
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float CurrentBlendPoint_2 = 0;

	/**
	 * Short-lived DISPLAY state that overrides the unit's state in the AnimBP.
	 *
	 * What for: an ability should be able to show an animation without setting the real
	 * UnitState. A real state change would pull along the Mass state processors
	 * - and those write, among other things, the velocity. For the MassShooter, which drives
	 * its own movement, firing would stop the character.
	 *
	 * None = no override, everything runs as before. The duration limits itself so that a
	 * forgotten reset does not leave the unit permanently stuck in a pose.
	 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	TEnumAsByte<UnitData::EState> AnimStateOverride = UnitData::None;

	/**
	 * True as long as the unit is dead - for the full-body death pose in the AnimGraph.
	 *
	 * What for: the LayeredBlendPerBone blends the state machine onto the walk BlendSpace from
	 * spine_01. In death only the upper body therefore falls, the legs stay standing -
	 * the BlendSpace in the BasePose input has no death pose. With this switch the graph after
	 * the LayeredBlend switches to its own sequence node with Death_Backward,
	 * and the body falls completely.
	 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	bool bIsDeadPose = false;

	/** World time until which AnimStateOverride applies. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	float AnimStateOverrideUntil = -1.f;

	/** Sets the display state for DurationSeconds. See AnimStateOverride. */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SetAnimStateOverride(TEnumAsByte<UnitData::EState> NewState, float DurationSeconds);

	/** Remembers that the death diagnostic line has already been written for this unit. */
	bool bDeathMixPointsReported = false;

	/**
	 * Blend points for the WALK BlendSpace (legs, BasePose in the AnimGraph).
	 *
	 * Why separate from CurrentBlendPoint_1/_2: the two BlendSpaces have completely
	 * different axes.
	 *
	 *   BS_Wraith_Richtung_AH (legs)        direction -180..180, speed 0..600
	 *   BS_Wraith             (states)      0..100 / 0..100, shot is at (25, 25)
	 *
	 * A single value pair cannot serve both: if the direction block writes direction
	 * and speed into CurrentBlendPoint, the attack state samples somewhere instead of
	 * Fire_A_Slow; if you write the table values in, the legs read "speed 25 of 600"
	 * and stop. Both have been measured.
	 *
	 * Therefore: CurrentBlendPoint_1/_2 remain the STATE values (table or display state),
	 * and the direction block writes its values here. In the AnimGraph the
	 * BasePose BlendSpace hangs on these two.
	 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	float LocomotionBlendPoint_1 = 0.f;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	float LocomotionBlendPoint_2 = 0.f;

	/** Counter for the comparison measurement rts.anim.blend.diag. */
	int32 BlendDiagCounter = 0;

	
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float TransitionRate_1 = 0.5;

	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float TransitionRate_2 = 0.5;

	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float Resolution_1 = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float Resolution_2 = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	USoundBase* Sound;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	float ContinuousPlayRate = 1.0f;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	float ContinuousAnimationPosition = 0.0f;

	// ============================================================================================
	// LUX-ANPASSUNG (16.08.2026) - make Mass velocity available to the AnimBP.
	// Take along when porting into the original template.
	//
	// Background: AActor::GetVelocity() is ALWAYS zero for these units. Mass moves the
	// actor via SetActorTransform (ActorTransformSyncProcessor), nobody writes the
	// CharacterMovement velocity - a full-text search for it yields no hit. Anyone wanting to work
	// with velocity in the AnimBP had no source so far and had to compute it from
	// the position difference per frame.
	//
	// Purely additive: only new, readable values. No behavior changes, neither in RTS
	// nor in Hero mode. Filled in NativeUpdateAnimation from the FMassVelocityFragment,
	// exactly where the blend points are also pulled from the fragment.
	// ============================================================================================

	// Speed in uu/s in the XY plane (without falling/rising). For walk blends.
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	float MassSpeed = 0.0f;

	/**
	 * Is a blocking montage (reload, weapon switch) currently running? Only serves to write the
	 * diagnostic line once per occurrence instead of every frame.
	 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	bool bMontageHaltActive = false;

	/**
	 * True as long as MassSpeed was read from the velocity fragment in THIS frame.
	 *
	 * Without this check, a unit without a Mass entity (Hero mode, just destroyed
	 * entity) would keep computing with the old MassSpeed value and look permanently idle.
	 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	bool bMassSpeedValid = false;

	/**
	 * Below this speed CharAnimState reports Idle although the unit is in a
	 * movement state.
	 *
	 * Prevents walking in place: Run, Chase, PatrolRandom and the GoTo states
	 * keep their walk animation as long as the unit actually moves. If it stands
	 * (pathfinding running, target reached, blocked), it looks standing. The STATE itself
	 * remains untouched - this is purely visual.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate, meta = (ClampMin = "0.0"))
	float IdleAnimSpeedThreshold = 5.0f;

	// Full velocity vector in world coordinates. For walking direction
	// (e.g. strafe angle against the view direction).
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	FVector MassVelocity = FVector::ZeroVector;
	// ===================== ENDE LUX-ANPASSUNG =================================================

	// ============================================================================================
	// LUX-ANPASSUNG (26.08.2026) - walking direction and speed for directional BlendSpaces.
	// Take along when porting into the original template.
	//
	// Background: the system's blend points depend on the STATE - the UnitAnimationProcessor
	// sets TargetBlendPoint_1/_2 only on a state change from a DataTable row. That cannot
	// represent a movement direction: a unit walking sideways is in the
	// same state as one walking forward.
	//
	// These values derive direction and speed from MassVelocity (AActor::GetVelocity() is
	// always zero here, see the comment on MassSpeed). Purely additive: only new, readable values, no
	// change to the shared processor. Whoever does not wire them in the AnimGraph notices nothing.
	// ============================================================================================

	/**
	 * Walking direction relative to the view direction in degrees: 0 = forward, +90 = right,
	 * -90 = left, +/-180 = backward. Meant as the X axis of a directional BlendSpace.
	 *
	 * If the unit stands (speed below IdleAnimSpeedThreshold), the value stays 0 - without that
	 * the angle would jump out of the noise of the residual velocity while standing and
	 * rotate the legs in place.
	 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	float LocomotionDirection = 0.0f;

	/**
	 * Playback speed of the walk animation, coupled to the actual velocity
	 * (MassSpeed / LocomotionReferenceSpeed). Against foot sliding.
	 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	float LocomotionPlayRate = 1.0f;

	/** Speed at which the walk animation runs at rate 1.0. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate, meta = (ClampMin = "1.0"))
	float LocomotionReferenceSpeed = 600.0f;

	/** Lower and upper bound for LocomotionPlayRate, so nothing freezes or flickers. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate, meta = (ClampMin = "0.01"))
	float LocomotionMinPlayRate = 0.5f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate, meta = (ClampMin = "0.01"))
	float LocomotionMaxPlayRate = 2.0f;

	/**
	 * Feeds CurrentBlendPoint_1/_2 from LocomotionDirection/MassSpeed instead of from the
	 * state-based DataTable row.
	 *
	 * Only meant for AnimBPs whose BlendSpace has a direction axis. Default off, so that
	 * every existing unit in all three projects keeps running unchanged - the
	 * UnitAnimationProcessor is NOT touched for this.
	 *
	 * Why the redirect here and not in the AnimGraph: the existing Get nodes already read
	 * CurrentBlendPoint_1/_2: it is enough to fill these two values differently instead of
	 * re-wiring nodes (which is not possible via the tools anyway - the state graph cannot
	 * be resolved as a Blueprint).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bUseDirectionalLocomotion = false;
	// ===================== ENDE LUX-ANPASSUNG (26.08.2026) =====================================

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float ContinuousAttackSpeedMultiplier = 1.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float ContinuousAttackStartDelayMultiplier = 1.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float ContinuousAttackCycleRatio = 0.8f;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float SoundTimer = 0.f;
/*
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float ControlTimer = 0.f;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float UpdateTime = 0.1f;
	*/
	UFUNCTION()
	virtual void NativeInitializeAnimation() override;
	
	virtual void GetLifetimeReplicatedProps(TArray< FLifetimeProperty > & OutLifetimeProps) const override;
	
	UFUNCTION()
	virtual void NativeUpdateAnimation(float Deltaseconds) override;

	// Real displacement of the actor since the last update - see the idle correction in
	// NativeUpdateAnimation. Runtime only, not visible in the editor.
	FVector GlideLastPose = FVector::ZeroVector;
	bool bGlidePoseValid = false;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	class UDataTable* AnimDataTable;

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SetBlendPoints(AUnitBase* Unit, float Deltaseconds);

	FUnitAnimData* UnitAnimData;


};