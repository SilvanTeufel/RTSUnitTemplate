// Copyright 2023 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Characters/Camera/CameraBase.h"
#include "Misc/ConfigCacheIni.h"
#include "Blueprint/AIBlueprintHelperLibrary.h"
#include "Controller/Input/EnhancedInputComponentBase.h"
#include "Controller/Input/GameplayTags.h"
#include "EnhancedInputSubsystems.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "AIController.h"
#include "Landscape.h"
#include "Core/RTSGround.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "UnrealEngine.h"
#include "Engine/GameViewportClient.h"
#include "Kismet/KismetMathLibrary.h"
#include "Net/UnrealNetwork.h"
#include "NavMesh/NavMeshBoundsVolume.h"
#include "EngineUtils.h"


void ACameraBase::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(ACameraBase, BlockControls);
}

// Called when the game starts or when spawned
void ACameraBase::BeginPlay()
{
	Super::BeginPlay();

	if (UseNavBoundMinMax)
	{
		for (TActorIterator<ANavMeshBoundsVolume> It(GetWorld()); It; ++It)
		{
			if (ANavMeshBoundsVolume* NavVolume = *It)
			{
				FVector Origin;
				FVector Extent;
				NavVolume->GetActorBounds(false, Origin, Extent);

				CameraPositionMin = FVector2D(Origin.X - Extent.X, Origin.Y - Extent.Y);
				CameraPositionMax = FVector2D(Origin.X + Extent.X, Origin.Y + Extent.Y);
				break;
			}
		}
	}
	
	ApplyInputMappingContext();

}

void ACameraBase::ApplyInputMappingContext()
{
	APlayerController* PlayerController = Cast<APlayerController>(GetController());
	if (!PlayerController)
	{
		return;
	}

	// Get the Enhanced Input Local Player Subsystem from the Local Player related to our Player Controller.
	if (UEnhancedInputLocalPlayerSubsystem* Subsystem = ULocalPlayer::GetSubsystem<UEnhancedInputLocalPlayerSubsystem>(PlayerController->GetLocalPlayer()))
	{
		if (MappingContext)
		{
			// Safe re-add: remove first (idempotent, no-op if not present) then add so a mid-match
			// (re)possession restores the mapping without clobbering any other contexts the project added.
			Subsystem->RemoveMappingContext(MappingContext);
			Subsystem->AddMappingContext(MappingContext, MappingPriority);
		}
	}
}

void ACameraBase::PawnClientRestart()
{
	Super::PawnClientRestart();
	ApplyInputMappingContext();
}

void ACameraBase::SetActorBasicLocation()
{
	FVector ActorLocation = GetActorLocation();

	if(ActorLocation.Z < ForceRespawnZLocation)
	SetActorLocation(FVector(ActorLocation.X, ActorLocation.Y, CamActorRespawnZLocation));
}
// Called every frame
void ACameraBase::Tick(float DeltaTime)
{
	Super::Tick(DeltaTime);
	SetActorBasicLocation();
	TickCameraAngleSmoothing(DeltaTime);
	TickCameraAngleReturn(DeltaTime);
}

void ACameraBase::BeginCameraAngleAdjust()
{
	// Remember the CURRENT angle, not the default from the Blueprint: whoever deliberately set
	// their camera differently before should return exactly there.
	// If a return move is still running, it is cancelled - but the remembered target stays,
	// otherwise a quick re-grab would freeze the starting angle halfway.
	if (!bIsAdjustingCameraAngle && !bIsReturningCameraAngle)
	{
		SavedCameraAngle = SpringArmRotator;
	}
	// The target starts where the camera currently is - otherwise it would jump to an
	// old target when pressed.
	TargetCameraAngle = SpringArmRotator;
	bIsReturningCameraAngle = false;
	bIsAdjustingCameraAngle = true;
}

void ACameraBase::EndCameraAngleAdjust()
{
	if (!bIsAdjustingCameraAngle)
	{
		return;
	}
	bIsAdjustingCameraAngle = false;
	bIsReturningCameraAngle = true;
}

void ACameraBase::AddCameraAngleInput(float PitchInput, float YawInput)
{
	if (!bIsAdjustingCameraAngle || !SpringArm)
	{
		return;
	}

	// Only move the TARGET. TickCameraAngleSmoothing drags the visible angle along - so a mouse
	// delta arriving in bursts no longer hits the picture directly.
	TargetCameraAngle.Pitch = FMath::Clamp(TargetCameraAngle.Pitch + PitchInput * AngleAdjustPitchSpeed,
		AngleAdjustMinPitch, AngleAdjustMaxPitch);
	TargetCameraAngle.Yaw += YawInput * AngleAdjustYawSpeed;

	// Without smoothing pass it straight through, so the property at 0 really gives the old,
	// immediate behaviour.
	if (AngleAdjustInterpSpeed <= 0.f)
	{
		SpringArmRotator = TargetCameraAngle;
		SpringArm->SetRelativeRotation(SpringArmRotator);
	}
}

void ACameraBase::TickCameraAngleSmoothing(float DeltaTime)
{
	if (!bIsAdjustingCameraAngle || !SpringArm || AngleAdjustInterpSpeed <= 0.f)
	{
		return;
	}

	// Each axis individually: interpolating FRotator as a whole runs the wrong way round on yaw
	// as soon as the difference exceeds 180 degrees.
	const FRotator Diff = (TargetCameraAngle - SpringArmRotator).GetNormalized();
	if (FMath::Abs(Diff.Pitch) < 0.01f && FMath::Abs(Diff.Yaw) < 0.01f)
	{
		return;
	}

	const float Alpha = FMath::Clamp(AngleAdjustInterpSpeed * DeltaTime, 0.f, 1.f);
	SpringArmRotator.Pitch += Diff.Pitch * Alpha;
	SpringArmRotator.Yaw   += Diff.Yaw   * Alpha;
	SpringArm->SetRelativeRotation(SpringArmRotator);
}

void ACameraBase::TickCameraAngleReturn(float DeltaTime)
{
	if (!bIsReturningCameraAngle || !SpringArm)
	{
		return;
	}

	// Return via the shortest path. Interpolating FRotator directly runs the wrong way round on yaw
	// as soon as the difference is greater than 180 degrees - therefore normalize the difference
	// and drive each axis individually at a fixed speed. Fixed speed instead of damping, because
	// damping only approaches the target asymptotically and the return then never ends
	// cleanly.
	const float Step = FMath::Max(0.f, AngleReturnSpeed * DeltaTime);

	FRotator Diff = (SavedCameraAngle - SpringArmRotator).GetNormalized();
	const float Remaining = FMath::Max3(FMath::Abs(Diff.Pitch), FMath::Abs(Diff.Yaw), FMath::Abs(Diff.Roll));

	if (Remaining <= Step || Remaining < 0.05f)
	{
		SpringArmRotator = SavedCameraAngle;
		bIsReturningCameraAngle = false;
	}
	else
	{
		SpringArmRotator.Pitch += FMath::Clamp(Diff.Pitch, -Step, Step);
		SpringArmRotator.Yaw   += FMath::Clamp(Diff.Yaw,   -Step, Step);
		SpringArmRotator.Roll  += FMath::Clamp(Diff.Roll,  -Step, Step);
	}

	SpringArm->SetRelativeRotation(SpringArmRotator);
}

void ACameraBase::CreateCameraComp()
{
	RootScene = RootComponent;

	SpringArm = CreateDefaultSubobject<USpringArmComponent>(TEXT("SpringArm"));
	SpringArm->SetupAttachment(GetCameraBaseCapsule()); // RootScene // GetCapsuleComponent()
	SpringArm->bDoCollisionTest = false;
	SpringArm->bUsePawnControlRotation = false;
	SpringArm->SetRelativeRotation(SpringArmRotator);
	SpringArm->SetIsReplicated(true);

	CameraComp = CreateDefaultSubobject<UCameraComponent>(TEXT("CameraComp"));
	CameraComp->SetupAttachment(SpringArm);
}


void ACameraBase::PanMoveCamera(const FVector& NewPanDirection) {
	if (NewPanDirection != FVector::ZeroVector) {
		AddActorWorldOffset(NewPanDirection * GetActorLocation().Z * 0.001);
	}
}

void ACameraBase::ResetPanVelocity()
{
	CurrentPanVelocity = FVector::ZeroVector;
}

void ACameraBase::PanMoveCameraSmoothed(const FVector& NewPanDirection, float DeltaTime)
{
	// Without ramp-up values fall back to the old path. This keeps the behaviour unchanged for
	// everyone who does not want smoothing.
	if (EdgeScrollAcceleration <= 0.f && EdgeScrollDeceleration <= 0.f)
	{
		PanMoveCamera(NewPanDirection);
		return;
	}

	// Follow faster when braking than when accelerating: the camera should stop quickly
	// when the mouse leaves the edge.
	const bool  bIsBraking = NewPanDirection.IsNearlyZero();
	const float Rate  = bIsBraking ? EdgeScrollDeceleration : EdgeScrollAcceleration;
	const float Alpha = (Rate <= 0.f) ? 1.f : FMath::Clamp(Rate * DeltaTime, 0.f, 1.f);

	CurrentPanVelocity += (NewPanDirection - CurrentPanVelocity) * Alpha;

	// Cut off remainders, otherwise the camera creeps forever due to the exponential approach.
	if (bIsBraking && CurrentPanVelocity.SizeSquared() < 1.f)
	{
		CurrentPanVelocity = FVector::ZeroVector;
		return;
	}

	// Normalized to 60 frames per second: the old path computed without DeltaTime, so it was
	// frame rate dependent. The factor keeps the familiar speed at 60 fps and makes it
	// equally fast below and above.
	AddActorWorldOffset(CurrentPanVelocity * GetActorLocation().Z * 0.001 * DeltaTime * 60.f);
}

void ACameraBase::RotateSpringArm(bool Invert)
{
	if(!SpringArm) return;

	if(!Invert && SpringArm->TargetArmLength < SpringArmStartRotator)
	{
		// Zoom in: rotate up (pitch gets larger)

		// Check whether we are already at or above the limit
		if(SpringArmRotator.Pitch >= SpringArmMinRotator)
		{
			SpringArmRotator.Pitch = SpringArmMinRotator;
			SpringArmRotatorSpeed = 0.f;
			SpringArm->SetRelativeRotation(SpringArmRotator);
			return;
		}

		// Initialize Speed if negative
		if(SpringArmRotatorSpeed <= 0.f)
			SpringArmRotatorSpeed = 0.f;	

		// Accelerate
		if(SpringArmRotatorSpeed < SpringArmRotatorMaxSpeed)
			SpringArmRotatorSpeed += SpringArmRotatorAcceleration;

		float NewPitch = SpringArmRotator.Pitch + SpringArmRotatorSpeed;

		// Clamp gently to the minimum
		if(NewPitch >= SpringArmMinRotator)
		{
			SpringArmRotator.Pitch = SpringArmMinRotator;
			SpringArmRotatorSpeed = 0.f;
		}
		else
		{
			SpringArmRotator.Pitch = NewPitch;
		}

		SpringArm->SetRelativeRotation(SpringArmRotator);
	}
	else if(Invert)
	{
		// Zoom out: rotate down (pitch gets smaller)

		// Check whether we are already at or below the limit
		if(SpringArmRotator.Pitch <= SpringArmMaxRotator)
		{
			SpringArmRotator.Pitch = SpringArmMaxRotator;
			SpringArmRotatorSpeed = 0.f;
			SpringArm->SetRelativeRotation(SpringArmRotator);
			return;
		}

		// Initialize Speed if positive
		if(SpringArmRotatorSpeed >= 0.f)
			SpringArmRotatorSpeed = 0.f;	

		// Accelerate (negative)
		if(SpringArmRotatorSpeed > -SpringArmRotatorMaxSpeed)
			SpringArmRotatorSpeed -= SpringArmRotatorAcceleration;

		float NewPitch = SpringArmRotator.Pitch + SpringArmRotatorSpeed;

		// Clamp gently to the maximum
		if(NewPitch <= SpringArmMaxRotator)
		{
			SpringArmRotator.Pitch = SpringArmMaxRotator;
			SpringArmRotatorSpeed = 0.f;
		}
		else
		{
			SpringArmRotator.Pitch = NewPitch;
		}

		SpringArm->SetRelativeRotation(SpringArmRotator);
	}
	else
	{
		// Stop the rotation
		SpringArmRotatorSpeed = 0.f;
		SpringArm->SetRelativeRotation(SpringArmRotator);
	}
	
}
 
void ACameraBase::ZoomOut(float ZoomMultiplier, bool Decelerate) {

	if(!Decelerate && CurrentCamSpeed.Z >= ZoomSpeed*(-1))
		CurrentCamSpeed.Z -= 0.1f*ZoomAccelerationRate;
	else if(Decelerate && CurrentCamSpeed.Z < 0.f)
		CurrentCamSpeed.Z += 0.1f*ZoomDecelerationRate;
	else if(Decelerate)
		CurrentCamSpeed.Z = 0.f;
	
	float zoomAmount = 0.3f * (-1) * CurrentCamSpeed.Z * ZoomMultiplier;
	
	if(SpringArm)
		SpringArm->TargetArmLength += zoomAmount;
	
}

void ACameraBase::ZoomIn(float ZoomMultiplier, bool Decelerate) {

	if(!Decelerate && CurrentCamSpeed.Z <= ZoomSpeed)
		CurrentCamSpeed.Z += 0.1f*ZoomAccelerationRate;
	else if(Decelerate && CurrentCamSpeed.Z > 0.f)
		CurrentCamSpeed.Z -= 0.1f*ZoomDecelerationRate;
	else if(Decelerate)
		CurrentCamSpeed.Z = 0.f;


	float zoomAmount = 0.3f * (-1) * CurrentCamSpeed.Z * ZoomMultiplier;

	
	
	if(SpringArm && SpringArm->TargetArmLength > 100.f)
		SpringArm->TargetArmLength += zoomAmount;
	
}


void ACameraBase::AdjustSpringArmRotation(float Difference, float& OutRotationValue)
{
	if (Difference > 0) // if Difference is positive
	{
			OutRotationValue += RotationIncreaser*100;
	}
	else 
	{
			OutRotationValue -= RotationIncreaser*100;
	}
}


void ACameraBase::RotateSpringArmPitchFree(bool Invert)
{
	if(!Invert && SpringArmRotator.Pitch <= SpringArmMinRotator && SpringArm->TargetArmLength < SpringArmStartRotator)
	{
		SpringArmRotator.Pitch += 1.5f;
		SpringArm->SetRelativeRotation(SpringArmRotator);
	}else if(Invert && SpringArmRotator.Pitch >= SpringArmMaxRotator)
	{
		SpringArmRotator.Pitch -= 1.5f;
		SpringArm->SetRelativeRotation(SpringArmRotator);
	}else
	{
		SpringArmRotatorSpeed = 0.f;
	}
	
}

void ACameraBase::RotateSpringArmYawFree(bool Invert)
{
	if(!Invert)
	{
		SpringArmRotator.Yaw += 1.5f;
		SpringArm->SetRelativeRotation(SpringArmRotator);
	}
	else if(Invert)
	{
		SpringArmRotator.Yaw -= 1.5f;
		SpringArm->SetRelativeRotation(SpringArmRotator);
	}
	else
	{
		SpringArmRotatorSpeed = 0.f;
	}
}

bool ACameraBase::RotateFree(FVector MouseLocation)
{
	// Assume PreviousMouseLocation is a member variable that tracks the last mouse position
	FVector Delta = MouseLocation - PreviousMouseLocation;

	// While angle adjustment is running, BOTH axes go through AddCameraAngleInput.
	// The old path below could practically never move the pitch: RotateSpringArmPitchFree
	// additionally requires TargetArmLength < SpringArmStartRotator for tilting up and
	// Pitch >= SpringArmMaxRotator for lowering. In the normal zoom range neither of the two
	// conditions is met, so only turning left and right remained.
	if (bIsAdjustingCameraAngle)
	{
		// Small dead zone against jitter - but not 100 pixels as in the old path, otherwise the
		// angle cannot be set sensitively.
		const float AngleDeadZone = 1.f;
		const float YawInput   = FMath::Abs(Delta.X) > AngleDeadZone ? Delta.X : 0.f;
		const float PitchRaw   = FMath::Abs(Delta.Y) > AngleDeadZone ? Delta.Y : 0.f;
		// Basic direction: mouse up raises the view. The sign is here and not in
		// AddCameraAngleInput, so the key binding does not flip the angle math along.
		const float PitchInput = bInvertCameraAnglePitch ? PitchRaw : -PitchRaw;

		AddCameraAngleInput(PitchInput, YawInput);

		// Baseline to the CURRENT mouse position. The old path only moved it one
		// normalized step further; the delta therefore stayed large and the camera kept
		// turning although the mouse stood still.
		PreviousMouseLocation = MouseLocation;
		return !Delta.IsNearlyZero();
	}
	FVector Direction = Delta.GetSafeNormal();
	// Determine rotation direction based on mouse movement
	// Here, I assume horizontal rotation. You might need to adjust for vertical rotation
	float MindDelta = 100.f;
	
	if (Delta.Y > MindDelta) {
		// Mouse moved right
		RotateSpringArmPitchFree(false); // Rotate in one direction
	} else if (Delta.Y < -MindDelta) {
		// Mouse moved left
		RotateSpringArmPitchFree(true); // Rotate in the opposite direction
	}

	if (Delta.X > MindDelta) {
		// Mouse moved right
		RotateSpringArmYawFree(true); // Rotate in one direction
	} else if (Delta.X < -MindDelta) {
		// Mouse moved left
		RotateSpringArmYawFree(false); // Rotate in the opposite direction
	}
	
	// Update the previous mouse position for the next call
	PreviousMouseLocation += Direction;
	// You might want to return true if rotation happened, or false otherwise
	return Delta.X != 0;
}


float ACameraBase::GetFrameScale() const
{
	const UWorld* World = GetWorld();
	if (!World)
	{
		return 1.f;
	}
	// Normalized to 60 FPS so all already tuned camera values keep their effect.
	// Cap at 3 (= 20 FPS): a loading hitch should not catapult the camera away.
	return FMath::Clamp(World->GetDeltaSeconds() * 60.f, 0.f, 3.f);
}

bool ACameraBase::RotateCamera(float Direction, float Add, bool stopCam)
{
	// Direction: 1.0f = Left, -1.0f = Right

	// All of this ran per FRAME instead of per second: ramp and applied yaw therefore depend
	// on the frame rate, Q/E turns noticeably faster on a fast machine than on
	// a slow one. GetFrameScale() normalizes to 60 FPS, so the tuned values
	// (RotationIncreaser, AddCamRotation) keep exactly their previous effect.
	const float FrameScale = GetFrameScale();

	if(stopCam && CurrentRotationValue > 0.f)
	{
		if(FMath::IsNearlyEqual(CurrentRotationValue, 0.f, RotationIncreaser*3*FrameScale))
			CurrentRotationValue = 0.0000f;
		else
			CurrentRotationValue -= RotationIncreaser*3*FrameScale;
	}
	else if(CurrentRotationValue < Add)
	{
		CurrentRotationValue += RotationIncreaser*FrameScale;
	}

	// Apply rotation based on direction
	SpringArmRotator.Yaw += CurrentRotationValue * Direction * FrameScale;

	// The former "round yaw to whole degrees while turning fast" has been removed:
	// at high frame rate the yaw increment per frame is smaller than 1 degree, rounding
	// then swallowed it completely and made the rotation jump in 1 degree steps -
	// exactly the visible stutter. The Fmod normalization below keeps the value in range anyway.

	// Normalize Yaw to [0, 360)
	if (SpringArmRotator.Yaw >= 360.f) 
		SpringArmRotator.Yaw = FMath::Fmod(SpringArmRotator.Yaw, 360.f);
	if (SpringArmRotator.Yaw < 0.f) 
		SpringArmRotator.Yaw = 360.f + FMath::Fmod(SpringArmRotator.Yaw, 360.f);

	if(SpringArm)
		SpringArm->SetRelativeRotation(SpringArmRotator);

	// Check if we've reached a camera angle
	if (FMath::IsNearlyEqual(SpringArmRotator.Yaw, CameraAngles[0], RotationIncreaser) ||
		FMath::IsNearlyEqual(SpringArmRotator.Yaw, CameraAngles[1], RotationIncreaser) ||
		FMath::IsNearlyEqual(SpringArmRotator.Yaw, CameraAngles[2], RotationIncreaser) ||
		FMath::IsNearlyEqual(SpringArmRotator.Yaw, CameraAngles[3], RotationIncreaser))
	{
		return true;
	}

	return false;
}

bool ACameraBase::RotateCamYawTowards(float TargetYaw, float InterpSpeed, float DeltaTime, float Tolerance)
{
	if (InterpSpeed <= 0.f || DeltaTime <= 0.f)
	{
		return false;
	}

	// UnwindDegrees returns the difference in the range [-180, 180] - so the camera always
	// takes the shorter way and does not turn a full circle when target and actual are
	// on both sides of the 0/360 jump.
	const float DiffValue = FMath::UnwindDegrees(TargetYaw - static_cast<float>(SpringArmRotator.Yaw));

	if (FMath::Abs(DiffValue) <= Tolerance)
	{
		return true;
	}

	// Share of the remaining difference reduced in this tick. Limiting to 1
	// prevents overshooting with large DeltaTime values (loading pauses, breakpoints).
	const float Share = FMath::Clamp(InterpSpeed * DeltaTime, 0.f, 1.f);
	SpringArmRotator.Yaw += DiffValue * Share;

	// Normalize to [0, 360) - the same convention as in RotateCamera.
	if (SpringArmRotator.Yaw >= 360.f)
		SpringArmRotator.Yaw = FMath::Fmod(SpringArmRotator.Yaw, 360.f);
	if (SpringArmRotator.Yaw < 0.f)
		SpringArmRotator.Yaw = 360.f + FMath::Fmod(SpringArmRotator.Yaw, 360.f);

	if (SpringArm)
	{
		SpringArm->SetRelativeRotation(SpringArmRotator);
	}

	return false;
}

bool ACameraBase::OrbitCamLeft(float Add)
{


	if(OrbitRotationValue < Add)
		OrbitRotationValue += OrbitIncreaser;
	
	SpringArmRotator.Yaw += OrbitRotationValue;


	
	if (SpringArmRotator.Yaw >= 360) SpringArmRotator.Yaw = 0.f;

	SpringArm->SetRelativeRotation(SpringArmRotator);
	
	if (FMath::IsNearlyEqual(SpringArmRotator.Yaw, CameraAngles[0], OrbitIncreaser) ||
	FMath::IsNearlyEqual(SpringArmRotator.Yaw, CameraAngles[3], OrbitIncreaser) ||
	FMath::IsNearlyEqual(SpringArmRotator.Yaw, CameraAngles[2], OrbitIncreaser) ||
	FMath::IsNearlyEqual(SpringArmRotator.Yaw, CameraAngles[1], OrbitIncreaser))
	{
		return true;
	}
		
	
	return false;
}

bool ACameraBase::RotateCamLeftTo(float Position, float Add)
{
	if (abs(SpringArmRotator.Yaw - Position) <= 1.f) return true;
	
	SpringArmRotator.Yaw += Add;
	if (SpringArmRotator.Yaw == 360) SpringArmRotator.Yaw = 0.f;
	if (SpringArmRotator.Yaw > CameraAngles[3]+RotationDegreeStep) SpringArmRotator.Yaw -= CameraAngles[3]+RotationDegreeStep;

	SpringArm->SetRelativeRotation(SpringArmRotator);
	
	return false;
}

bool ACameraBase::RotateCamRightTo(float Position, float Add)
{
	
	if (abs(SpringArmRotator.Yaw - Position) <= 1.f) return true;
	
	SpringArmRotator.Yaw -= Add;
	if (SpringArmRotator.Yaw == -1) SpringArmRotator.Yaw = 359.f;
	if (SpringArmRotator.Yaw < CameraAngles[0]) SpringArmRotator.Yaw += CameraAngles[3]+RotationDegreeStep;

	SpringArm->SetRelativeRotation(SpringArmRotator);
	
	return false;
}

bool ACameraBase::ZoomOutAutoCam(float Distance, const FVector SelectedActorPosition)
{


	if (SpringArm && SpringArm->TargetArmLength - SelectedActorPosition.Z < Distance)
	{
		// was a per-frame step: at high frame rate the AutoCam zoomed correspondingly faster
		SpringArm->TargetArmLength += (AutoZoomSpeed/10) * GetFrameScale();

		return false;
	}

	return true;
}

bool ACameraBase::ZoomOutToPosition(float Distance, const FVector SelectedActorPosition)
{


	if (SpringArm && SpringArm->TargetArmLength - SelectedActorPosition.Z < Distance)
	{
			SpringArm->TargetArmLength += FastZoomSpeed * GetFrameScale();

		return false;
	}

	return true;
}

bool ACameraBase::ZoomInToPosition(float Distance, const FVector SelectedActorPosition)
{

	if (SpringArm && SpringArm->TargetArmLength > 100.f && SpringArm->TargetArmLength - SelectedActorPosition.Z > Distance)
	{

		// Zooming in was the hardest per-frame step of all (250 per frame): at 200 FPS
		// that is 50000 units per second, hence it looked jerky instead of smooth.
		SpringArm->TargetArmLength -= FastZoomSpeed * GetFrameScale();

		return false;
	}
	return true;
}

void ACameraBase::LockOnUnit(AUnitBase* Unit)
{
	if (Unit && Unit->GetUnitState() != UnitData::Dead) {
		FVector ActorLocation = Unit->GetMassActorLocation();

		float ZLocation = GetActorLocation().Z;

		if(abs(ZLocation-ActorLocation.Z) >= 100.f) ZLocation = ActorLocation.Z;
		
		SetActorLocation(FVector(ActorLocation.X, ActorLocation.Y, ZLocation));
	}else
	{
		SetCameraState(CameraData::UseScreenEdges);
	}
}

void ACameraBase::LockOnActor(AActor* Actor)
{
	if (Actor) {
		FVector ActorLocation = Actor->GetActorLocation();
		
		SetActorLocation(FVector(ActorLocation.X, ActorLocation.Y, GetActorLocation().Z));
	}else
	{
		SetCameraState(CameraData::UseScreenEdges);
	}
}

bool ACameraBase::IsCharacterDistanceTooLow(float Distance, const FVector SelectedActorPosition)
{
	if (!SpringArm) return false;

	float currentDistance = SpringArm->TargetArmLength + GetActorLocation().Z;
	if (currentDistance - SelectedActorPosition.Z < Distance)
	{
		return true;
	}
	return false;
}

bool ACameraBase::IsCharacterDistanceTooHigh(float Distance, const FVector SelectedActorPosition)
{
	if (!SpringArm) return false;

	float currentDistance = SpringArm->TargetArmLength + GetActorLocation().Z;
	if (currentDistance - SelectedActorPosition.Z > Distance)
	{
		return true;
	}
	return false;
}

bool ACameraBase::ZoomInToThirdPerson(const FVector SelectedActorPosition)
{

	if (SpringArm && SpringArm->TargetArmLength > 100.f && SpringArm->TargetArmLength - SelectedActorPosition.Z > ZoomThirdPersonPosition) {

		SpringArm->TargetArmLength -= FastZoomSpeed;
		
		return false;
	}
	return true;
}

void ACameraBase::HideControlWidget()
{
	if (ControlWidget)
		ControlWidget->SetVisibility(ESlateVisibility::Collapsed);
}

void ACameraBase::ShowControlWidget()
{
	if (ControlWidget)
	{
		ControlWidget->SetVisibility(ESlateVisibility::Visible);
	}
}

void ACameraBase::DeSpawnLoadingWidget()
{
	if (LoadingWidgetComp)
	{
		LoadingWidgetComp->DestroyComponent();
	}
}

void ACameraBase::SpawnLoadingWidget()
{
	FTransform SpellTransform;
	SpellTransform.SetLocation(FVector(500, 0, 0));
	SpellTransform.SetRotation(FQuat(FRotator::ZeroRotator));


	if (LoadingWidgetComp) {
		FRotator NewRotation = LoadingWidgetRotation;
		FQuat QuatRotation = FQuat(NewRotation);
		LoadingWidgetComp->SetRelativeRotation(QuatRotation, false, 0, ETeleportType::None);
		LoadingWidgetComp->SetRelativeLocation(LoadingWidgetLocation);
	}
}


void ACameraBase::SetCameraState(TEnumAsByte<CameraData::CameraState> NewCameraState)
{
	CameraState = NewCameraState;
}

TEnumAsByte<CameraData::CameraState> ACameraBase::GetCameraState()
{
	return CameraState;
}

void ACameraBase::JumpCamera(FHitResult Hit)
{
	FVector ActorLocation = GetActorLocation();

	const float CosYaw = FMath::Cos(SpringArmRotator.Yaw*PI/180);
	const float SinYaw = FMath::Sin(SpringArmRotator.Yaw*PI/180);
	const FVector NewPawnLocation = FVector(Hit.Location.X - ActorLocation.Z * 0.7*CosYaw,  Hit.Location.Y - ActorLocation.Z * 0.7*SinYaw, ActorLocation.Z);

	SetActorLocation(NewPawnLocation);
}

namespace
{
	float GUserPanSpeed[2] = { -1.f, -1.f };	// keys, edge; < 0 = not read yet
	const TCHAR* UserPanSpeedKey(bool bEdge) { return bEdge ? TEXT("CameraEdgeSpeed") : TEXT("CameraKeySpeed"); }
}

float ACameraBase::GetUserPanSpeed(bool bEdge)
{
	float& Value = GUserPanSpeed[bEdge ? 1 : 0];
	if (Value < 0.f)
	{
		Value = 1.f;
		if (GConfig)
		{
			GConfig->GetFloat(TEXT("RTSUnitTemplate"), UserPanSpeedKey(bEdge), Value, GGameUserSettingsIni);
		}
		Value = FMath::Clamp(Value, 0.25f, 3.f);
	}
	return Value;
}

void ACameraBase::SetUserPanSpeed(bool bEdge, float Value)
{
	GUserPanSpeed[bEdge ? 1 : 0] = FMath::Clamp(Value, 0.25f, 3.f);
	if (GConfig)
	{
		GConfig->SetFloat(TEXT("RTSUnitTemplate"), UserPanSpeedKey(bEdge), GUserPanSpeed[bEdge ? 1 : 0], GGameUserSettingsIni);
		GConfig->Flush(false, GGameUserSettingsIni);
	}
}

void ACameraBase::MoveInDirection(FVector Direction, float DeltaTime)
{
	MoveInDirectionScaled(Direction, DeltaTime, GetUserPanSpeed(false));
}

void ACameraBase::MoveInDirectionScaled(FVector Direction, float DeltaTime, float SpeedScale)
{
	const bool bHasInput = !Direction.IsNearlyZero();

	// CurrentCamSpeed.X/Y carries the world-space pan velocity between frames (Z belongs to the zoom).
	FVector PanVelocity(CurrentCamSpeed.X, CurrentCamSpeed.Y, 0.f);

	if (!bHasInput && PanVelocity.IsNearlyZero())
	{
		CurrentCamSpeed.X = 0.f;
		CurrentCamSpeed.Y = 0.f;
		return;
	}

	FVector DesiredVelocity = FVector::ZeroVector;
	if (bHasInput)
	{
		// Normalize the direction
		Direction.Normalize();

		// The view direction is pawn rotation PLUS SpringArm rotation - the SpringArm sits
		// relative to the actor. Previously only the relative part went in here; as soon as a
		// PlayerStart was rotated (the Xeno starts are at yaw 180), the view pointed
		// one way and movement the other - controls felt
		// inverted. With the world rotation it is correct on every map.
		const float WorldYaw = GetActorRotation().Yaw + SpringArmRotator.Yaw;
		const float CosYaw = FMath::Cos(WorldYaw * PI / 180.f);
		const float SinYaw = FMath::Sin(WorldYaw * PI / 180.f);

		// Transform the input direction based on camera rotation
		// Forward/Backward uses Cos/Sin, Left/Right uses Sin/Cos with appropriate signs
		FVector WorldDirection;
		WorldDirection.X = Direction.X * CosYaw - Direction.Y * SinYaw;
		WorldDirection.Y = Direction.X * SinYaw + Direction.Y * CosYaw;
		WorldDirection.Z = 0.f;

		DesiredVelocity = WorldDirection * CamSpeed * FMath::Max(SpeedScale, 0.05f);
	}

	// Ramp towards the desired velocity (units/s^2): AccelerationRate while a key is held,
	// DecelerationRate once the input is released and the camera coasts to a stop.
	// The ramp scales with the speed: a faster setting reaches its speed in the same short time (09.12.2026: the keys
	// started too sluggishly).
	const float RampRate = (bHasInput ? AccelerationRate : DecelerationRate) * FMath::Max(SpeedScale, 0.25f);
	PanVelocity = FMath::VInterpConstantTo(PanVelocity, DesiredVelocity, DeltaTime, RampRate);
	CurrentCamSpeed.X = PanVelocity.X;
	CurrentCamSpeed.Y = PanVelocity.Y;

	if (PanVelocity.IsNearlyZero())
	{
		return;
	}

	FVector ProposedLocation = GetActorLocation() + (PanVelocity * DeltaTime);

	// Perform line trace for Z adjustment
	const float TraceVerticalRange = 3000.f;
	const FVector TraceStart = ProposedLocation + FVector(0, 0, TraceVerticalRange);
	const FVector TraceEnd = ProposedLocation - FVector(0, 0, TraceVerticalRange);

	FHitResult HitResult;
	FCollisionQueryParams QueryParams;
	QueryParams.AddIgnoredActor(this);

	bool bHit = GetWorld()->LineTraceSingleByChannel(HitResult, TraceStart, TraceEnd, ECC_WorldStatic, QueryParams);
	if (bHit)
	{
		AActor* HitActor = HitResult.GetActor();
		if (RTSGround::IsGround(HitActor))
		{
			if (ProposedLocation.Z < HitResult.Location.Z)
			{
				float OldZ = ProposedLocation.Z;
				ProposedLocation.Z = HitResult.Location.Z + 10.f;
			}
		}
	}

	// Apply boundary clamping if limits are set
	if (CameraPositionMin.X != 0.f || CameraPositionMax.X != 0.f)
	{
		FVector BeforeClamp = ProposedLocation;
		ProposedLocation.X = FMath::Clamp(ProposedLocation.X, CameraPositionMin.X, CameraPositionMax.X);
		ProposedLocation.Y = FMath::Clamp(ProposedLocation.Y, CameraPositionMin.Y, CameraPositionMax.Y);
	}
	
	SetActorLocation(ProposedLocation);
}


