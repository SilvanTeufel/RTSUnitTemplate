// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// ACameraControllerBase: camera state machine (CameraState_* handlers) (split from CameraControllerBase.cpp, 22.12.2026 - no logic change).

#include "Controller/PlayerController/CameraControllerBase.h"
#include "Core/RTSLog.h"
#include "GameStates/UpgradeGameState.h"
#include "System/RTSTravelHelpers.h"
#include "Characters/Camera/ExtendedCameraBase.h"
#include "DrawDebugHelpers.h"
#include "Framework/Application/SlateApplication.h"
#include "Engine/World.h"
#include "UnrealClient.h"
#include "Characters/Unit/UnitBase.h" // Include UnitBase for the RPC
#include "Widgets/WinLoseWidget.h"
#include "Widgets/LoadingWidget.h"
#include "GameModes/RTSGameModeBase.h"
#include "Procedural/FullProceduralMapComponent.h"
#include "GameStates/ResourceGameState.h"
#include "Blueprint/UserWidget.h"
#include "Net/UnrealNetwork.h"
#include "TimerManager.h"
#include "Containers/Ticker.h"
#include "Engine/GameViewportClient.h"
#include "MassEntityManager.h"
#include "MassCommonFragments.h"
#include "MassMovementFragments.h" // LUX-ANPASSUNG (16.08.2026): FMassVelocityFragment for coasting
#include "MassEntityTypes.h"
#include "Mass/UnitMassTag.h"
#include "GAS/GameplayAbilityBase.h"
#include "Mass/Signals/MySignals.h" // LUX-ANPASSUNG (16.08.2026): UnitSignals::Run for local prediction
#include "Steering/MassSteeringFragments.h" // FMassSteeringFragment for the start diagnostics
#include "Mass/UnitNavigationFragments.h" // DIAGNOSTICS (17.08.2026): path status when releasing
#include "Engine/GameInstance.h"
#include "System/MapSwitchSubsystem.h"
#include "Misc/PackageName.h"
#include "InputKeyEventArgs.h"
#include "AIController.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "Actors/AutoCamWaypoint.h"
#include "Actors/AbilityIndicator.h" // LUX-ANPASSUNG (28.08.2026): indicator position as throw target
#include "Engine/GameViewportClient.h" // Include the header for UGameViewportClient
#include "Characters/Unit/LevelUnit.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Mass/MassActorBindingComponent.h"
#include "MassEntitySubsystem.h"
#include "EngineUtils.h"
#include "AI/RLAgent.h"
#include "HAL/PlatformTime.h"
#include "GameFramework/PlayerState.h"
#include "Components/AudioComponent.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Text/STextBlock.h"
#include "Styling/CoreStyle.h"
#include "Engine/Engine.h"
#include "Kismet/GameplayStatics.h"
#include "Framework/Application/SlateApplication.h"


void ACameraControllerBase::CameraBaseMachine(float DeltaTime)
{
	if(!CameraBase) return;

	// SAFEGUARD AGAINST STUCK MOVEMENT ON FOCUS LOSS.
	//
	// If the game leaves the foreground (Alt-Tab, window moved, dialog in front), the
	// release of a key no longer arrives - the key state stays pressed and the camera
	// keeps moving even when the user touches nothing anymore. On coming back it looks
	// like a camera that is "stuck in one direction".
	//
	// On the FIRST frame without focus stop everything once. Not again after that, so a
	// background window does not reach into the controls every frame.
	const bool bHasFocus = FApp::HasFocus();
	if (!bHasFocus && bHadFocusLastFrame)
	{
		StopAllCameraMovement();
	}
	bHadFocusLastFrame = bHasFocus;

	if (CameraBase && SelectedUnits.Num() && LockCameraToUnit)
	{
		CameraBase->LockOnUnit(SelectedUnits[0]);
		LockCameraToCharacter = true;
	}

	if(CameraBase->BlockControls) return;
	
	if(CameraBase)
	{
		switch (CameraBase->GetCameraState())
		{
		case CameraData::UseScreenEdges:
			CameraState_UseScreenEdges();
			break;
		case CameraData::MoveWASD:
			CameraState_MoveWASD(DeltaTime);
			break;
		case CameraData::ZoomIn:
			CameraState_ZoomIn();
			break;
		case CameraData::ZoomOut:
			CameraState_ZoomOut();
			break;
		case CameraData::ScrollZoomIn:
			CameraState_ScrollZoomIn();
			break;
		case CameraData::ScrollZoomOut:
			CameraState_ScrollZoomOut();
			break;
		case CameraData::ZoomOutPosition:
			CameraState_ZoomOutPosition();
			break;
		case CameraData::ZoomInPosition:
			CameraState_ZoomInPosition();
			break;
		case CameraData::HoldRotateLeft:
			CameraState_HoldRotateLeft();
			break;
		case CameraData::HoldRotateRight:
			CameraState_HoldRotateRight();
			break;
		case CameraData::RotateLeft:
			CameraState_RotateLeft();
			break;
		case CameraData::RotateRight:
			CameraState_RotateRight();
			break;
		case CameraData::LockOnCharacter:
			CameraState_LockOnCharacter();
			break;
		case CameraData::LockOnCharacterWithTag:
			CameraState_LockOnCharacterWithTag(DeltaTime);
			break;
		case CameraData::LockOnSpeaking:
			CameraState_LockOnSpeaking();
			break;
		case CameraData::ZoomToNormalPosition:
			CameraState_ZoomToNormalPosition();
			break;
		case CameraData::ZoomToThirdPerson:
			CameraState_ZoomToThirdPerson();
			break;
		case CameraData::ThirdPerson:
			CameraState_ThirdPerson();
			break;
		case CameraData::RotateToStart:
			CameraState_RotateToStart();
			break;
		case CameraData::MoveToPosition:
			CameraState_MoveToPosition(DeltaTime);
			break;
		case CameraData::OrbitAtPosition:
			CameraState_OrbitAtPosition();
			break;
		case CameraData::MoveToClick:
			CameraState_MoveToClick(DeltaTime);
			break;
		case CameraData::LockOnActor:
			CameraState_LockOnActor();
			break;
		case CameraData::OrbitAndMove:
			CameraState_OrbitAndMove(DeltaTime);
			break;
		default:
			CameraBase->SetCameraState(CameraData::UseScreenEdges);
			break;
		}
	}
}

void ACameraControllerBase::CameraState_UseScreenEdges()
{
	// Get DeltaTime here instead of as a parameter: the function is BlueprintCallable, a
	// changed signature would break existing Blueprint calls.
	const float FrameTime = GetWorld() ? GetWorld()->GetDeltaSeconds() : 0.f;

	// Keep feeding with zero even with edge scrolling disabled, so that a still running
	// residual velocity rolls out cleanly instead of staying frozen.
	// No edge scrolling while the loading screen is up: the mouse resting at a screen edge during
	// loading would otherwise drag the camera away from the start position (05.10.2026).
	const bool bEdgeScrollOff = CameraBase->DisableEdgeScrolling || IsLoadingScreenActive();
	if (CameraBase->bEdgeScrollLikeWASD)
	{
		// Same motion as WASD: GetCameraPanDirection is a world direction, MoveInDirection wants the
		// camera-local one (X forward, Y right) - rotate it back by the view yaw.
		FVector LocalDirection = FVector::ZeroVector;
		if (!bEdgeScrollOff)
		{
			const FVector WorldDirection = GetCameraPanDirection();
			const float WorldYaw = FMath::DegreesToRadians(CameraBase->GetActorRotation().Yaw + CameraBase->SpringArmRotator.Yaw);
			const float CosYaw = FMath::Cos(WorldYaw);
			const float SinYaw = FMath::Sin(WorldYaw);
			LocalDirection = FVector(WorldDirection.X * CosYaw + WorldDirection.Y * SinYaw,
				-WorldDirection.X * SinYaw + WorldDirection.Y * CosYaw, 0.f);
		}
		if (IsLocalController())
		{
			// Fed with zero too, so a running pan decelerates instead of stopping dead.
			CameraBase->MoveInDirectionScaled(LocalDirection, FrameTime, CameraBase->EdgeScrollSpeedScale * ACameraBase::GetUserPanSpeed(true));
			const bool bIsPanning = !FMath::IsNearlyZero(CameraBase->CurrentCamSpeed.X) || !FMath::IsNearlyZero(CameraBase->CurrentCamSpeed.Y);
			if (!HasAuthority() && bIsPanning)
			{
				Server_SyncCameraPosition(CameraBase->GetActorLocation());
			}
		}
	}
	else
	{
		const FVector EdgeScrollTarget = bEdgeScrollOff
			? FVector::ZeroVector
			: GetCameraPanDirection() * CameraBase->EdgeScrollCamSpeed;

		CameraBase->PanMoveCameraSmoothed(EdgeScrollTarget, FrameTime);
	}

	if(AIsPressedState || DIsPressedState || WIsPressedState || SIsPressedState) CameraBase->SetCameraState(CameraData::MoveWASD);
	else if(LockCameraToCharacter) CameraBase->SetCameraState(CameraData::LockOnCharacter);

	if (SelectedUnits.Num() == 0 || !SelectedUnits[0])
	{
		return;
	}

	AWorkArea* DraggedWorkArea = SelectedUnits[0]->CurrentDraggedWorkArea;
	if (!DraggedWorkArea)
	{
		return;
	}

	// Placing a building: zoom in less far than for a normal zoom-in (BuildZoomPositionScale).
	const float BuildZoomDistance = CameraBase->ZoomPosition * CameraBase->BuildZoomPositionScale;
	if (IsLocalController())
	{
		CameraBase->ZoomInToPosition(BuildZoomDistance);
	}
	if (IsLocalController() && !HasAuthority())
	{
		Server_ZoomInToPosition(BuildZoomDistance, FVector::ZeroVector);
	}
}

void ACameraControllerBase::CameraState_MoveWASD(float DeltaTime)
{
	LockCameraToCharacter = false;

	FVector MoveDirection = FVector::ZeroVector;

	if(WIsPressedState == 1)
	{
		MoveDirection.X += 1.0f;
	}
	if(SIsPressedState == 1)
	{
		MoveDirection.X -= 1.0f;
	}
	if(AIsPressedState == 1)
	{
		MoveDirection.Y -= 1.0f;
	}
	if(DIsPressedState == 1)
	{
		MoveDirection.Y += 1.0f;
	}

	if (IsLocalController() && CameraBase)
	{
		// Also called with zero input so the pan velocity can decelerate to a stop (AccelerationRate/DecelerationRate on CameraBase).
		CameraBase->MoveInDirection(MoveDirection, DeltaTime);

		const bool bIsPanning = !FMath::IsNearlyZero(CameraBase->CurrentCamSpeed.X) || !FMath::IsNearlyZero(CameraBase->CurrentCamSpeed.Y);
		// Send the new position to the server (not the movement!)
		// The server only stores it but does not overwrite the client position
		if (!HasAuthority() && bIsPanning)
		{
			Server_SyncCameraPosition(CameraBase->GetActorLocation());
		}
	}

	if(CamIsRotatingLeft)
	{
		if (IsLocalController() && CameraBase)
		{
			CameraBase->RotateCamera(1.0f, CameraBase->AddCamRotation, !CamIsRotatingLeft);
		}
	}

	if(CamIsRotatingRight)
	{
		if (IsLocalController() && CameraBase)
		{
			CameraBase->RotateCamera(-1.0f, CameraBase->AddCamRotation, !CamIsRotatingRight);
		}
	}

	// A rotation key released while in this state left CurrentRotationValue above zero: RotateCamera (which
	// winds it down) only runs while a rotation key is held, so the check below never passed again and the
	// camera stayed in MoveWASD for good - no edge scrolling any more (15.11.2026: hold W, tap Q, let go of Q
	// first). Without a held rotation key there is no rotation left to finish.
	if (!CamIsRotatingLeft && !CamIsRotatingRight)
	{
		CameraBase->CurrentRotationValue = 0.f;
	}

	// Stay in the WASD state while the camera is still coasting so the deceleration keeps ticking.
	const bool bPanVelocityZero = FMath::IsNearlyZero(CameraBase->CurrentCamSpeed.X) && FMath::IsNearlyZero(CameraBase->CurrentCamSpeed.Y);
	if(MoveDirection.IsNearlyZero() && bPanVelocityZero && CameraBase->CurrentRotationValue == 0.0f)
	{
		CameraBase->SetCameraState(CameraData::UseScreenEdges);
	}

	if (SelectedUnits.Num() == 0 || !SelectedUnits[0])
	{
		return;
	}

	AWorkArea* DraggedWorkArea = SelectedUnits[0]->CurrentDraggedWorkArea;
	if (!DraggedWorkArea)
	{
		return;
	}

	// Placing a building: zoom in less far than for a normal zoom-in (BuildZoomPositionScale).
	const float BuildZoomDistance = CameraBase->ZoomPosition * CameraBase->BuildZoomPositionScale;
	if (IsLocalController())
	{
		CameraBase->ZoomInToPosition(BuildZoomDistance);
	}
	if (IsLocalController() && !HasAuthority())
	{
		Server_ZoomInToPosition(BuildZoomDistance, FVector::ZeroVector);
	}
}

void ACameraControllerBase::CameraState_ZoomIn()
{
	if(CamIsZoomingInState == 1)
	{
		if (IsLocalController())
		{
			CameraBase->ZoomIn(1.f);
		}
	}
	if(CamIsZoomingInState == 2)
	{
		if (IsLocalController())
		{
			CameraBase->ZoomIn(1.f, true);
		}
	}
	if(CamIsZoomingInState != 1 && CameraBase->CurrentCamSpeed.Z == 0.f) CamIsZoomingInState = 0;

	if(CamIsZoomingInState != 1 && CamIsZoomingOutState == 1)SetCameraState(CameraData::ZoomOut);

	if(LockCameraToCharacter) CameraBase->SetCameraState(CameraData::LockOnCharacter);
	else if(!CamIsZoomingInState) CameraBase->SetCameraState(CameraData::UseScreenEdges);
}

void ACameraControllerBase::CameraState_ZoomOut()
{
	if(CamIsZoomingOutState == 1)
	{
		if (IsLocalController())
		{
			CameraBase->ZoomOut(1.f);
		}
	}
	if(CamIsZoomingOutState == 2)
	{
		if (IsLocalController())
		{
			CameraBase->ZoomOut(1.f, true);
		}
	}
	if(CamIsZoomingOutState != 1 && CameraBase->CurrentCamSpeed.Z == 0.f) CamIsZoomingOutState = 0;

	if(CamIsZoomingOutState != 1 && CamIsZoomingInState == 1)SetCameraState(CameraData::ZoomIn);

	if(LockCameraToCharacter) CameraBase->SetCameraState(CameraData::LockOnCharacter);
	else if(!CamIsZoomingOutState) CameraBase->SetCameraState(CameraData::UseScreenEdges);
}

void ACameraControllerBase::HandleScrollZoomIn()
{
	if(ScrollZoomCount > 0.f)
	{
		if (IsLocalController())
		{
			CameraBase->ZoomIn(1.f);
			CameraBase->RotateSpringArm(false);
		}

		SetCameraZDistance(0);
	}
	if(ScrollZoomCount <= 0.f)
	{
		if (IsLocalController())
		{
			CameraBase->ZoomIn(1.f, true);
			CameraBase->RotateSpringArm(false);
		}

		SetCameraZDistance(0);
	}

	if(ScrollZoomCount > 0.f)
		ScrollZoomCount -= 0.25f;
}

void ACameraControllerBase::HandleScrollZoomOut()
{
	if(ScrollZoomCount < 0.f)
	{
		if (IsLocalController())
		{
			CameraBase->ZoomOut(1.f);
			CameraBase->RotateSpringArm(true);
		}

		SetCameraZDistance(0);
	}
	if(ScrollZoomCount >= 0.f)
	{
		if (IsLocalController())
		{
			CameraBase->ZoomOut(1.f, true);
			CameraBase->RotateSpringArm(true);
		}

		SetCameraZDistance(0);
	}

	if(ScrollZoomCount < 0.f)
		ScrollZoomCount += 0.25f;
}

void ACameraControllerBase::CameraState_ScrollZoomIn()
{
	HandleScrollZoomIn();

	if(ScrollZoomCount < 0.f && CameraBase->CurrentCamSpeed.Z == 0.f)
	{
		CameraBase->SetCameraState(CameraData::ScrollZoomOut);
	}else if(ScrollZoomCount == 0.f && CameraBase->CurrentCamSpeed.Z == 0.f)
	{
		if(LockCameraToCharacter) CameraBase->SetCameraState(CameraData::LockOnCharacter);
		else if(!CamIsZoomingInState) CameraBase->SetCameraState(CameraData::UseScreenEdges);
	}

	if(LockCameraToCharacter)
	{
		LockCamToCharacter(0);
	}
}

void ACameraControllerBase::CameraState_ScrollZoomOut()
{
	HandleScrollZoomOut();

	if(ScrollZoomCount > 0.f && CameraBase->CurrentCamSpeed.Z == 0.f)
	{
		CameraBase->SetCameraState(CameraData::ScrollZoomIn);
	}else if(ScrollZoomCount == 0.f && CameraBase->CurrentCamSpeed.Z == 0.f)
	{
		if(LockCameraToCharacter) CameraBase->SetCameraState(CameraData::LockOnCharacter);
		else if(!CamIsZoomingOutState) CameraBase->SetCameraState(CameraData::UseScreenEdges);
	}

	if(LockCameraToCharacter)
	{
		LockCamToCharacter(0);
	}
}

void ACameraControllerBase::CameraState_ZoomOutPosition()
{
	ZoomOutToPosition = true;

	if (IsLocalController())
	{
		CameraBase->ZoomOutToPosition(CameraBase->ZoomOutPosition);
	}
}

void ACameraControllerBase::CameraState_ZoomInPosition()
{
	ZoomOutToPosition = false;
	ZoomInToPosition = true;

	bool bZoomComplete = false;
	if (IsLocalController())
	{
		bZoomComplete = CameraBase->ZoomInToPosition(CameraBase->ZoomPosition);
	}

	if(bZoomComplete)
	{
		SetCameraZDistance(0);
		ZoomInToPosition = false;
		if(LockCameraToCharacter) CameraBase->SetCameraState(CameraData::LockOnCharacter);
		else CameraBase->SetCameraState(CameraData::UseScreenEdges);
	}
}

void ACameraControllerBase::CameraState_HoldRotateLeft()
{
	CamIsRotatingRight = false;
	if(LockCameraToCharacter)
	{
		CameraBase->CurrentRotationValue = 0.f;
		CameraBase->SetCameraState(CameraData::LockOnCharacter);
	}

	if (IsLocalController() && CameraBase)
	{
		CameraBase->RotateCamera(1.0f, CameraBase->AddCamRotation, !CamIsRotatingLeft);
	}

	if(!CamIsRotatingLeft && CameraBase->CurrentRotationValue == 0.f)
	{
		CameraBase->CurrentRotationValue = 0.f;
		CameraBase->SetCameraState(CameraData::UseScreenEdges);
	}
}

void ACameraControllerBase::CameraState_HoldRotateRight()
{
	CamIsRotatingLeft = false;

	if(LockCameraToCharacter)
	{
		CameraBase->CurrentRotationValue = 0.f;
		CameraBase->SetCameraState(CameraData::LockOnCharacter);
	}

	if (IsLocalController() && CameraBase)
	{
		CameraBase->RotateCamera(-1.0f, CameraBase->AddCamRotation, !CamIsRotatingRight);
	}

	if(!CamIsRotatingRight  && CameraBase->CurrentRotationValue == 0.f)
	{
		CameraBase->CurrentRotationValue = 0.f;
		CameraBase->SetCameraState(CameraData::UseScreenEdges);
	}
}

void ACameraControllerBase::CameraState_RotateLeft()
{
	CamIsRotatingRight = false;
	CamIsRotatingLeft = true;

	if(LockCameraToCharacter) CameraBase->SetCameraState(CameraData::LockOnCharacter);

	bool bRotationComplete = false;
	if (IsLocalController() && CameraBase)
	{
		bRotationComplete = CameraBase->RotateCamera(1.0f, CameraBase->AddCamRotation, false);
	}

	if(bRotationComplete)
	{
		CamIsRotatingLeft = false;
		if(!LockCameraToCharacter)CameraBase->SetCameraState(CameraData::UseScreenEdges);
	}
}

void ACameraControllerBase::CameraState_RotateRight()
{
	CamIsRotatingLeft = false;
	CamIsRotatingRight = true;

	if(LockCameraToCharacter) CameraBase->SetCameraState(CameraData::LockOnCharacter);

	bool bRotationComplete = false;
	if (IsLocalController() && CameraBase)
	{
		bRotationComplete = CameraBase->RotateCamera(-1.0f, CameraBase->AddCamRotation, false);
	}

	if(bRotationComplete)
	{
		CamIsRotatingRight = false;
		if(!LockCameraToCharacter)CameraBase->SetCameraState(CameraData::UseScreenEdges);
	}
}

void ACameraControllerBase::CameraState_LockOnCharacter()
{
	// Edge scrolling died for good once the lock was on (reported 15.11.2026): this state never reads the
	// screen edges, and with nothing selected it does nothing at all - only WASD left it (MoveWASD clears
	// LockCameraToCharacter). Now the lock ends as soon as there is nothing to follow or the mouse asks for
	// an edge scroll, the same way WASD ends it.
	const bool bNothingToFollow = SelectedUnits.Num() == 0 || !SelectedUnits[0];
	const bool bEdgeScrollWanted = CameraBase && !CameraBase->DisableEdgeScrolling && !IsLoadingScreenActive()
		&& !GetCameraPanDirection().IsNearlyZero();
	if (bNothingToFollow || bEdgeScrollWanted)
	{
		LockCameraToCharacter = false;
		LockCameraToUnit = false;
		if (CameraBase)
		{
			CameraBase->SetCameraState(CameraData::UseScreenEdges);
		}
		return;
	}
	LockCamToCharacter(0);
}

void ACameraControllerBase::CameraState_LockOnCharacterWithTag(float DeltaTime)
{
	LockCamToCharacterWithTag(DeltaTime);
}

void ACameraControllerBase::CameraState_LockOnSpeaking()
{
	if(SpeakingUnit)
		LockCamToSpecificUnit(SpeakingUnit);
	else
		SetCameraState(CameraData::ZoomToNormalPosition);
}

void ACameraControllerBase::CameraState_ZoomToNormalPosition()
{
	bool bZoomComplete = false;
	if (IsLocalController())
	{
		bZoomComplete = CameraBase->ZoomOutToPosition(CameraBase->ZoomPosition);
	}

	if(bZoomComplete)
	{
		bool bRotationComplete = false;

		if (IsLocalController() && CameraBase)
		{
			bRotationComplete = CameraBase->RotateCamera(-1.0f, CameraBase->AddCamRotation, false);
		}

		if(bRotationComplete)
		{
			CamIsRotatingRight = false;
			CamIsRotatingLeft = false;
			if(!LockCameraToCharacter)CameraBase->SetCameraState(CameraData::UseScreenEdges);
			else CameraBase->SetCameraState(CameraData::LockOnCharacter);
		}
	};
}

void ACameraControllerBase::CameraState_ZoomToThirdPerson()
{
	if( SelectedUnits.Num())
	{
		FVector SelectedActorLocation = SelectedUnits[0]->GetActorLocation();

		CameraBase->LockOnUnit(SelectedUnits[0]);
		if (!CameraBase->IsCameraInAngle())
		{
			if (IsLocalController() && CameraBase)
			{
				CameraBase->RotateCamera(-1.0f, CameraBase->AddCamRotation, false);
			}
		}
		else
		{
			bool bZoomComplete = false;
			if (IsLocalController())
			{
				bZoomComplete = CameraBase->ZoomInToThirdPerson(SelectedActorLocation);
			}

			if(bZoomComplete)
			{
				LockCameraToCharacter = false;
				CameraBase->CameraDistanceToCharacter = (CameraBase->GetActorLocation().Z - SelectedUnits[0]->GetActorLocation().Z);
				CameraBase->SetCameraState(CameraData::ThirdPerson);
			}
		}

	}
}

void ACameraControllerBase::CameraState_ThirdPerson()
{
	if( SelectedUnits.Num())
	{
		float YawActor = SelectedUnits[0]->GetActorRotation().Yaw;
		float YawCamera = CameraBase->GetActorRotation().Yaw;

		CameraBase->LockOnUnit(SelectedUnits[0]);

		if(YawCamera-YawActor < -90)
			CameraBase->RotateCamRightTo(YawActor, CameraBase->AddCamRotation/3);
		else if(YawCamera-YawActor > 90)
			CameraBase->RotateCamRightTo(YawActor, CameraBase->AddCamRotation/3);
		else if(YawCamera-YawActor < -25)
			CameraBase->RotateCamLeftTo(YawActor, CameraBase->AddCamRotation/3);
		else if(YawCamera-YawActor > 25)
			CameraBase->RotateCamRightTo(YawActor, CameraBase->AddCamRotation/3);
	}
}

void ACameraControllerBase::CameraState_RotateToStart()
{
	if (FMath::IsNearlyEqual(CameraBase->SpringArmRotator.Yaw, CameraBase->CameraAngles[0], CameraBase->RotationIncreaser))
		CameraBase->SetCameraState(CameraData::MoveToPosition);

	if (IsLocalController() && CameraBase)
	{
		CameraBase->RotateCamera(1.0f, CameraBase->AddCamRotation/3, false);
	}
}

void ACameraControllerBase::CameraState_MoveToPosition(float DeltaTime)
{
	MoveCamToPosition(DeltaTime, CameraBase->OrbitLocation);
}

void ACameraControllerBase::CameraState_OrbitAtPosition()
{
	CamIsRotatingLeft = true;
	CameraBase->OrbitCamLeft(CameraBase->OrbitSpeed);

	if(AIsPressedState || DIsPressedState || WIsPressedState || SIsPressedState)
	{
		CamIsRotatingLeft = false;
		CameraBase->SetCameraState(CameraData::MoveWASD);
	}
}

void ACameraControllerBase::CameraState_MoveToClick(float DeltaTime)
{
	if(ClickedActor)
		MoveCamToClick(DeltaTime, ClickedActor->GetActorLocation());
}

void ACameraControllerBase::CameraState_LockOnActor()
{
	CameraBase->LockOnActor(ClickedActor);
}

void ACameraControllerBase::CameraState_OrbitAndMove(float DeltaTime)
{
	CamIsRotatingLeft = true;
	CameraBase->OrbitCamLeft(CameraBase->OrbitSpeed);

	CalcControlTimer += DeltaTime;
	OrbitLocationControlTimer += DeltaTime;


	if(CalcControlTimer >= OrbitAndMovePauseTime)
	{
		FVector CameraPosition = CalculateUnitsAverage(DeltaTime);
		CameraBase->OrbitLocation = FVector(CameraPosition.X, CameraPosition.Y, CameraBase->GetActorLocation().Z);
		CalcControlTimer = 0.f;
	}

	MoveCam(DeltaTime, CameraBase->OrbitLocation);

	// UnitCountInRange fluctuates constantly in a running battle (measured 49..57 within
	// five seconds). Because the zoom target was computed directly from it every frame, it
	// permanently wandered back and forth by UnitZoomScaler * fluctuation - with scaler 45 by about
	// 360 units. That was the visible zoom judder, not the zoom speed.
	// Therefore the count is smoothed over time here and only the smoothed value is used.
	SmoothedUnitCountInRange = FMath::FInterpTo(
		SmoothedUnitCountInRange, static_cast<float>(UnitCountInRange),
		DeltaTime, UnitCountSmoothingSpeed);

	if(SmoothedUnitCountInRange >= UnitCountToZoomOut)
	{
		if (IsLocalController())
		{
			CameraBase->ZoomOutAutoCam(CameraBase->ZoomPosition+UnitZoomScaler*SmoothedUnitCountInRange);
		}
	}
	else
	{
		if (IsLocalController())
		{
			CameraBase->ZoomInToPosition(CameraBase->ZoomPosition);
		}
	}

	if(AIsPressedState || DIsPressedState || WIsPressedState || SIsPressedState)
	{
		CamIsRotatingLeft = false;
		CameraBase->SetCameraState(CameraData::MoveWASD);
	}
}



void ACameraControllerBase::OrbitAtLocation(FVector Destination, float OrbitSpeed)
{
	CameraBase->OrbitLocation = Destination;
	CameraBase->OrbitSpeed = OrbitSpeed;
	CameraBase->OrbitRotationValue = 0.f;
	AIsPressedState = 0;
	DIsPressedState = 0;
	WIsPressedState = 0;
	SIsPressedState = 0;
	CameraBase->SetCameraState(CameraData::RotateToStart);
}
