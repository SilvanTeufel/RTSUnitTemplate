// Copyright 2022 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Character.h"
#include "Blueprint/AIBlueprintHelperLibrary.h"
#include "UObject/ConstructorHelpers.h"
#include "Camera/CameraComponent.h"
#include "Components/DecalComponent.h"
#include "Components/CapsuleComponent.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/SpringArmComponent.h"
#include "HeadMountedDisplayFunctionLibrary.h"
#include "Controller/Input/InputConfig.h"
#include "InputActionValue.h"
#include "Materials/Material.h"
#include "Engine/World.h"
#include "Characters/Unit/UnitBase.h"
#include "Components/WidgetComponent.h"
#include "Core/UnitData.h"
#include "InputMappingContext.h"
#include "CameraBase.generated.h"


UCLASS()
class RTSUNITTEMPLATE_API ACameraBase : public ACharacter
{
	GENERATED_BODY()

public:
	// Sets default values for this character's properties
	//ACameraBase(const FObjectInitializer& ObjectInitializer);

	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

	UCapsuleComponent* GetCameraBaseCapsule() const {
		return GetCapsuleComponent();
	}

	FVector PreviousMouseLocation;
	bool bLockCameraZRotation = true;


	// In your ACameraBase.h within the class declaration:
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera Limits")
	FVector2D CameraPositionMin = FVector2D(-10000.0f, -10000.0f); // Example minimum limits for X and Y

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera Limits")
	FVector2D CameraPositionMax = FVector2D(10000.0f, 10000.0f); 

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera Limits")
	bool UseNavBoundMinMax = true;
protected:
	// Called when the game starts or when spawned
	virtual void BeginPlay() override;

	virtual void PawnClientRestart() override;

	/** (Re)adds MappingContext to the owning local player's Enhanced Input subsystem. Idempotent. */
	virtual void ApplyInputMappingContext();

public:
	UPROPERTY(EditDefaultsOnly, Category = "Input")
	UInputConfig* InputConfig;

	UPROPERTY(Replicated, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool BlockControls = true;

	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool TabToggled = false;
public:
	// Called every frame
	virtual void Tick(float DeltaTime) override;
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
		void SetActorBasicLocation();
	
	UFUNCTION(BlueprintCallable, meta = (DisplayName = "CreateCameraComp", Keywords = "RTSUnitTemplate CreateCameraComp"), Category = RTSUnitTemplate)
		void CreateCameraComp();

	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "RootScene", Keywords = "RTSUnitTemplate RootScene"), Category = RTSUnitTemplate)
		USceneComponent* RootScene;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "SpringArm", Keywords = "RTSUnitTemplate SpringArm"), Category = RTSUnitTemplate)
		USpringArmComponent* SpringArm;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "SpringArmRotator", Keywords = "RTSUnitTemplate SpringArmRotator"), Category = RTSUnitTemplate)
		FRotator SpringArmRotator = FRotator(-50, 0, 0);

	// ---- Angle on held key, then back -------------------------------------
	//
	// Meant for a short look: hold the key, adjust the angle freely, release -
	// and the camera finds its way back to its starting angle by itself. The starting angle is
	// remembered on PRESS, not hardwired: whoever permanently set up their camera differently
	// before gets their own angle back and not that of the default.

	/** Is the return currently running? Read only. */
	UPROPERTY(BlueprintReadOnly, Category = RTSUnitTemplate)
	bool bIsReturningCameraAngle = false;

	/** Is the key currently held? Read only. */
	UPROPERTY(BlueprintReadOnly, Category = RTSUnitTemplate)
	bool bIsAdjustingCameraAngle = false;

	/** Pitch degrees per mouse unit while held. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float AngleAdjustPitchSpeed = 0.35f;

	/** Yaw degrees per mouse unit while held. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float AngleAdjustYawSpeed = 0.35f;

	/** Limits for the pitch while adjusting, so the camera does not flip over. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float AngleAdjustMinPitch = -85.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float AngleAdjustMaxPitch = -5.f;

	/**
	 * Reverses the direction of the vertical axis while adjusting (middle mouse button held).
	 *
	 * Off (default): mouse UP raises the view, mouse down lowers it.
	 * On: exactly the other way around.
	 *
	 * A switch and not fixed in code because the preference can then be changed without a new build -
	 * a build requires closing the editor every time.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bInvertCameraAnglePitch = false;

	/** Speed of the return in degrees per second. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float AngleReturnSpeed = 180.f;

	/**
	 * How fast the angle follows the mouse target (exponential, unit 1/s).
	 *
	 * The stutter came from every mouse delta landing immediately and unfiltered in the angle -
	 * but mouse deltas arrive in bursts. Now only a TARGET moves with the mouse, and the
	 * visible angle runs after the target. Exponential, because that starts softly and
	 * ends softly by itself, without an acceleration calculation of its own.
	 *
	 * Larger = more direct and harder, smaller = softer and more sluggish. Below about 8 it starts to
	 * feel mushy; 0 turns smoothing off completely.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float AngleAdjustInterpSpeed = 14.f;

	/**
	 * Does the angle return to the starting angle when the key is released?
	 *
	 * Attached to the middle mouse button because free rotation is already there (RotateFree) -
	 * so no new input action is needed. Off means: free rotation stays a permanent
	 * adjustment, as before.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bReturnCameraAngleOnRelease = true;

	/** Key pressed: remembers the current angle and enables adjusting. */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void BeginCameraAngleAdjust();

	/** Key released: starts the return to the remembered angle. */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void EndCameraAngleAdjust();

	/** Mouse movement while held. */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void AddCameraAngleInput(float PitchInput, float YawInput);

private:
	/** The angle remembered on press, target of the return. */
	FRotator SavedCameraAngle = FRotator::ZeroRotator;

	/** The target moving with the mouse. The visible angle follows it smoothed. */
	FRotator TargetCameraAngle = FRotator::ZeroRotator;

	/** Tracked scroll speed for PanMoveCameraSmoothed. */
	FVector CurrentPanVelocity = FVector::ZeroVector;

	/** Performs the return; called from Tick. */
	void TickCameraAngleReturn(float DeltaTime);

	/** Moves the visible angle towards the mouse target; called from Tick. */
	void TickCameraAngleSmoothing(float DeltaTime);

public:

	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "CameraComp", Keywords = "RTSUnitTemplate CameraComp"), Category = RTSUnitTemplate)
		UCameraComponent* CameraComp;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "MappingContext", Keywords = "TopDownRTSCamLib MappingContext"), Category = TopDownRTSCamLib)
		UInputMappingContext* MappingContext;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "MappingPriority", Keywords = "TopDownRTSCamLib MappingPriority"), Category = TopDownRTSCamLib)
		int32 MappingPriority;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "CameraDistanceToCharacter", Keywords = "TopDownRTSCamLib CameraDistanceToCharacter"), Category = TopDownRTSCamLib)
		float CameraDistanceToCharacter = 1500.f;

	UFUNCTION( BlueprintCallable, meta = (DisplayName = "PanMoveCamera", Keywords = "RTSUnitTemplate PanMoveCamera"), Category = RTSUnitTemplate)
		void PanMoveCamera(const FVector& NewPanDirection);

	/**
	 * Like PanMoveCamera, but with acceleration and deceleration.
	 *
	 * The jerky feel at the screen edge came from the hard on/off: as soon as the mouse touched
	 * the edge, the camera started at full speed, and on leaving it stopped
	 * abruptly. Here a speed that follows the target is tracked instead.
	 */
	UFUNCTION( BlueprintCallable, Category = RTSUnitTemplate)
		void PanMoveCameraSmoothed(const FVector& NewPanDirection, float DeltaTime);

	/** Sets the tracked scroll speed to zero immediately. */
	UFUNCTION( BlueprintCallable, Category = RTSUnitTemplate)
		void ResetPanVelocity();

	/**
	 * Acceleration at the screen edge (1/s). Larger = faster up to speed.
	 * At 0 edge scrolling behaves as before again, i.e. without acceleration.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		float EdgeScrollAcceleration = 9.f;

	/**
	 * Deceleration when the mouse leaves the edge (1/s). Deliberately higher than the acceleration -
	 * a long glide afterwards feels like a control bug, not like softness.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		float EdgeScrollDeceleration = 14.f;

	/**
	 * Edge scrolling moves the camera with the WASD code (MoveInDirection: CamSpeed, AccelerationRate,
	 * DecelerationRate, ground trace, bounds, server sync). The old path (PanMoveCameraSmoothed) tied the speed
	 * to the camera actor's height, which follows the ground - the scrolling surged and shook while WASD ran
	 * smooth (reported 15.11.2026). Off = the old path with EdgeScrollCamSpeed/EdgeScrollAcceleration.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		bool bEdgeScrollLikeWASD = true;

	/**
	 * Edge scrolling speed as a share of CamSpeed (only with bEdgeScrollLikeWASD). 1.8: the old path ran at
	 * EdgeScrollCamSpeed 200 x camera height 600 x 0.06 = ~7200 uu/s against CamSpeed 4000 (measured in
	 * Level_6_Survive, 15.11.2026) - the edge keeps the speed players are used to.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate, meta = (ClampMin = "0.05"))
		float EdgeScrollSpeedScale = 1.8f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "Margin", Keywords = "RTSUnitTemplate Margin"), Category = RTSUnitTemplate)
		float Margin = 15;

	/**
	 * Edge width for edge scrolling while the mouse is over a button (or another
	 * operable element) of the HUD. Buttons at the screen edge - e.g. in the ResourceWidget - could
	 * otherwise not be hit without the camera moving away. Pushed all the way to the edge it still
	 * scrolls.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		float MarginOverButtons = 2.f;

	/**
	 * If the mouse comes from a button (at most 0.3 s ago) into the edge zone, scrolling starts only
	 * after this dwell time (seconds). Moving past the button would otherwise immediately move the
	 * camera - the ResourceWidget's buttons are only a few pixels below the edge.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		float EdgeScrollDelayAfterButton = 0.4f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "ScreenSizeX", Keywords = "RTSUnitTemplate ScreenSizeX"), Category = RTSUnitTemplate)
		int32 ScreenSizeX;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "ScreenSizeY", Keywords = "RTSUnitTemplate ScreenSizeY"), Category = RTSUnitTemplate)
		int32 ScreenSizeY;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "GetViewPortScreenSizesState", Keywords = "RTSUnitTemplate GetViewPortScreenSizesState"), Category = RTSUnitTemplate)
		int GetViewPortScreenSizesState = 1;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		FVector CurrentCamSpeed = FVector(0.0f, 0.0f, 0.0f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		float CamActorRespawnZLocation = 250.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		float ForceRespawnZLocation = -100.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		float AccelerationRate = 10000.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		float DecelerationRate = 25000.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		float CamSpeed = 5000.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		float ZoomSpeed = 120.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		float FastZoomSpeed = 250.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		float AutoZoomSpeed = 25.f;

	/**
	 * Factor by which the camera's per-frame steps are normalised to 60 FPS.
	 *
	 * Zoom, rotation and movement acceleration were originally added per frame,
	 * not per second - so the camera ran many times faster on a fast machine.
	 * At 60 FPS this yields 1.0, so the existing values keep exactly their configured
	 * effect; at 200 FPS 0.3, at 30 FPS 2.0.
	 * Capped upwards so a single hitch does not fling the camera away.
	 */
	float GetFrameScale() const;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		float ZoomAccelerationRate = 10.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		float ZoomDecelerationRate = 15.0f;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "EdgeScrollCamSpeed", Keywords = "RTSUnitTemplate EdgeScrollCamSpeed"), Category = RTSUnitTemplate)
		float EdgeScrollCamSpeed = 200.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		float SpringArmMinRotator = -10.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		float SpringArmMaxRotator = -50.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		float SpringArmStartRotator = 500.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		float SpringArmRotatorSpeed = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		float SpringArmRotatorMaxSpeed = 0.4f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		float SpringArmRotatorAcceleration = 0.05f;
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
		void RotateSpringArm(bool Invert = false);
	
	UFUNCTION(BlueprintCallable, meta = (DisplayName = "ZoomIn", Keywords = "RTSUnitTemplate ZoomIn"), Category = RTSUnitTemplate)
		void ZoomIn(float ZoomMultiplier, bool Decelerate = false);

	UFUNCTION(BlueprintCallable, meta = (DisplayName = "ZoomOut", Keywords = "RTSUnitTemplate ZoomOut"), Category = RTSUnitTemplate)
		void ZoomOut(float ZoomMultiplier, bool Decelerate = false);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
		void AdjustSpringArmRotation(float Difference, float& OutRotationValue);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
		void RotateSpringArmPitchFree(bool Invert);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
		void RotateSpringArmYawFree(bool Invert);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
		bool RotateFree(FVector MouseLocation);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
		bool RotateCamera(float Direction, float Add, bool stopCam = false);

	/**
	 * Smoothly rotates the spring arm to a target yaw, always taking the shorter way.
	 *
	 * Deliberately NOT via RotateCamera: that ramps up to a fixed step via CurrentRotationValue
	 * and then keeps rotating uniformly - good for held keys, but it overshoots a target
	 * and oscillates. Here instead a share of the remaining difference is removed per second:
	 * fast for large deviation, gently fading out
	 * just before the target.
	 *
	 * @param TargetYaw    Target yaw in world degrees.
	 * @param InterpSpeed  How quickly to follow (1/s). 0 = no movement.
	 * @param DeltaTime    Elapsed time; the rotation is thus frame-rate independent.
	 * @param Toleranz     Below which remaining difference the target counts as reached (degrees).
	 * @return true once the remaining difference is below the tolerance.
	 */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
		bool RotateCamYawTowards(float TargetYaw, float InterpSpeed, float DeltaTime, float Tolerance = 0.5f);
	
	UFUNCTION(BlueprintCallable, meta = (DisplayName = "RotateCamLeft", Keywords = "RTSUnitTemplate RotateCamLeft"), Category = TopDownRTSCamLib)
		bool RotateCamLeftTo(float Position, float Add);

	UFUNCTION(BlueprintCallable, meta = (DisplayName = "RotateCamRight", Keywords = "RTSUnitTemplate RotateCamRight"), Category = TopDownRTSCamLib)
		bool RotateCamRightTo(float Position, float Add);

	UFUNCTION(BlueprintCallable, meta = (DisplayName = "JumpCamera", Keywords = "RTSUnitTemplate JumpCamera"), Category = RTSUnitTemplate)
		void JumpCamera(FHitResult Hit);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
		bool ZoomOutAutoCam(float Distance, const FVector SelectedActorPosition = FVector(0.f,0.f,0.f));

	UFUNCTION(BlueprintCallable, meta = (DisplayName = "ZoomOutToPosition", Keywords = "RTSUnitTemplate ZoomOutToPosition"), Category = RTSUnitTemplate)
		bool ZoomOutToPosition(float Distance, const FVector SelectedActorPosition = FVector(0.f,0.f,0.f));
	
	UFUNCTION(BlueprintCallable, meta = (DisplayName = "ZoomInToPosition", Keywords = "RTSUnitTemplate ZoomInToPosition"), Category = RTSUnitTemplate)
		bool ZoomInToPosition(float Distance, const FVector SelectedActorPosition = FVector(0.f,0.f,0.f));

	UFUNCTION(BlueprintCallable, meta = (DisplayName = "LockOnUnit", Keywords = "RTSUnitTemplate LockOnUnit"), Category = RTSUnitTemplate)
		void LockOnUnit(AUnitBase* Unit);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
		void LockOnActor(AActor* Actor);
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "ZoomOutPosition", Keywords = "RTSUnitTemplate ZoomOutPosition"), Category = RTSUnitTemplate)
		float ZoomOutPosition = 10000.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "ZoomPosition", Keywords = "RTSUnitTemplate ZoomPosition"), Category = RTSUnitTemplate)
		float ZoomPosition = 75.f; // 1500.f

	/** While a build area is dragged the camera zooms in to ZoomPosition x this (1 = as far as ZoomPosition).
	 *  Above 1 the camera stays further out, so more of the surroundings stays visible while placing. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate, meta = (ClampMin = "0.1"))
		float BuildZoomPositionScale = 1.5f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "PitchValue", Keywords = "RTSUnitTemplate PitchValue"), Category = RTSUnitTemplate)
		float PitchValue = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "YawValue", Keywords = "RTSUnitTemplate YawValue"), Category = RTSUnitTemplate)
		float YawValue = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		float CurrentRotationValue = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		float RotationIncreaser = 0.01f;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		float RollValue = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		bool AutoLockOnSelect = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		bool DisableEdgeScrolling = false;
	
	UFUNCTION(BlueprintCallable, meta = (DisplayName = "ZoomThirdPersonPosition", Keywords = "TopDownRTSCamLib ZoomThirdPersonPosition"), Category = RTSUnitTemplate)
		bool IsCharacterDistanceTooLow(float Distance, const FVector SelectedActorPosition = FVector(0.f,0.f,0.f));

	UFUNCTION(BlueprintCallable, meta = (DisplayName = "IsCharacterDistanceTooHigh", Keywords = "TopDownRTSCamLib IsCharacterDistanceTooHigh"), Category = RTSUnitTemplate)
		bool IsCharacterDistanceTooHigh(float Distance, const FVector SelectedActorPosition);
	
	UFUNCTION(BlueprintCallable, meta = (DisplayName = "ZoomThirdPersonPosition", Keywords = "TopDownRTSCamLib ZoomThirdPersonPosition"), Category = RTSUnitTemplate)
		bool ZoomInToThirdPerson(const FVector SelectedActorPosition = FVector(0.f,0.f,0.f));

	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "ZoomThirdPersonPosition", Keywords = "TopDownRTSCamLib ZoomThirdPersonPosition"), Category = RTSUnitTemplate)
		float ZoomThirdPersonPosition = 600.f;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "CamRotationOffset", Keywords = "TopDownRTSCamLib CamRotationOffset"), Category = RTSUnitTemplate)
		float CamRotationOffset = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "AddCamRotation", Keywords = "TopDownRTSCamLib AddCamRotation"), Category = RTSUnitTemplate)
		float AddCamRotation = 0.75f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
		float AddCamRotationSpeaking = 0.75f;
	
	UPROPERTY(EditAnywhere, meta = (DisplayName = "CameraAngles", Keywords = "TopDownRTSCamLib CameraAngles"), Category = RTSUnitTemplate)
		float CameraAngles[4] = { 0.f, 90.f, 180.f, 270.f };

	UPROPERTY(BlueprintReadWrite, meta = (DisplayName = "RotationDegreeStep", Keywords = "TopDownRTSCamLib RotationDegreeStep"), Category = RTSUnitTemplate)
		float RotationDegreeStep = 90.f;
	
	bool IsCameraInAngle()
	{
		if(SpringArmRotator.Yaw == 360.f) SpringArmRotator.Yaw = 0.f;
		bool IsInAngle = false;
		for( int i = 0; i < 4 ; i++)
		{
			if(SpringArmRotator.Yaw == CameraAngles[i]) IsInAngle = true;
		}
		return IsInAngle;
	}
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void MoveInDirection(FVector Direction, float DeltaTime);

	/**
	 * Player setting (ESC > Controls): speed of the camera with the keys (bEdge false) or at the screen edge (true),
	 * a factor on CamSpeed, 0.25..3. Saved in GameUserSettings [RTSUnitTemplate] CameraKeySpeed / CameraEdgeSpeed.
	 */
	static float GetUserPanSpeed(bool bEdge);
	static void SetUserPanSpeed(bool bEdge, float Value);

	/** MoveInDirection with CamSpeed scaled (the edge scrolling uses it with EdgeScrollSpeedScale). */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void MoveInDirectionScaled(FVector Direction, float DeltaTime, float SpeedScale);
	
	UPROPERTY(BlueprintReadWrite, meta = (DisplayName = "StartTime", Keywords = "TopDownRTSCamLib StartTime"), Category = RTSUnitTemplate)
		float StartTime = 0.f;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "CameraState", Keywords = "TopDownRTSTemplate CameraState"), Category = RTSUnitTemplate)
		TEnumAsByte<CameraData::CameraState> CameraState = CameraData::UseScreenEdges;

	UFUNCTION(BlueprintCallable, meta = (DisplayName = "SetCameraState", Keywords = "TopDownRTSCamLib SetCameraState"), Category = RTSUnitTemplate)
		void SetCameraState(TEnumAsByte<CameraData::CameraState> NewCameraState);

	UFUNCTION(BlueprintCallable, meta = (DisplayName = "GetCameraState", Keywords = "TopDownRTSCamLib GetCameraState"), Category = RTSUnitTemplate)
		TEnumAsByte<CameraData::CameraState> GetCameraState();



	// Orbit
	UFUNCTION(BlueprintCallable, meta = (DisplayName = "OrbitCamLeft", Keywords = "RTSUnitTemplate OrbitCamLeft"), Category = TopDownRTSCamLib)
	bool OrbitCamLeft(float Add);
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FVector OrbitLocation = FVector(0.0f, 0.0f, 0.0f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float OrbitRotationValue = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float OrbitIncreaser = 0.0001f; //0.0001f;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float OrbitSpeed = 0.033f; //0.0010f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float MovePositionCamSpeed = 1.0f;
	// Control Widget

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool SwapScroll = false;

	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	UUserWidget* ControlWidget;
	
	UFUNCTION(BlueprintCallable, meta = (DisplayName = "HideControlWidget", Keywords = "RTSUnitTemplate HideControlWidget"), Category = RTSUnitTemplate)
		void HideControlWidget();

	UFUNCTION(BlueprintCallable, meta = (DisplayName = "ShowControlWidget", Keywords = "RTSUnitTemplate ShowControlWidget"), Category = RTSUnitTemplate)
		void ShowControlWidget();

	//UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
		//void SetControlWidgetLocation();
	
	/////// Loading Widget ////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, meta = (DisplayName = "LoadingWidgetComp", Keywords = "RTSUnitTemplate LoadingWidgetComp"), Category = RTSUnitTemplate)
	class UWidgetComponent* LoadingWidgetComp;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "LoadingWidgetRotation", Keywords = "RTSUnitTemplate LoadingWidgetRotation"), Category = RTSUnitTemplate)
	FRotator LoadingWidgetRotation = FRotator(50.f, 180, 0.f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "LoadingWidgetLocation", Keywords = "RTSUnitTemplate LoadingWidgetLocation"), Category = RTSUnitTemplate)
	FVector LoadingWidgetLocation = FVector(150.f, 000.0f, -150.0f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (DisplayName = "LoadingWidgetHideLocation", Keywords = "RTSUnitTemplate LoadingWidgetHideLocation"), Category = RTSUnitTemplate)
	FVector LoadingWidgetHideLocation = FVector(300.f, -2200.0f, -250.0f);

	UFUNCTION(BlueprintCallable, meta = (DisplayName = "HideLoadingWidget", Keywords = "RTSUnitTemplate HideLoadingWidget"), Category = RTSUnitTemplate)
		void DeSpawnLoadingWidget();
	
	UFUNCTION(BlueprintCallable, meta = (DisplayName = "SpawnLoadingWidget", Keywords = "RTSUnitTemplate SpawnLoadingWidget"), Category = RTSUnitTemplate)
		void SpawnLoadingWidget();
	
	//////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////


};
