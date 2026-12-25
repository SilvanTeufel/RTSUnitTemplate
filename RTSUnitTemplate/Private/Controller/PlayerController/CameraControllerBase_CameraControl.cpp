// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// ACameraControllerBase: camera movement, rotation, zoom, lock-on and their server RPCs (split from CameraControllerBase.cpp, 22.12.2026 - no logic change).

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
#include "Mass/Signals/MySignals.h" // LUX-ANPASSUNG (16.08.2026): UnitSignals::Run for the local prediction
#include "Steering/MassSteeringFragments.h" // FMassSteeringFragment for the start diagnostic
#include "Mass/UnitNavigationFragments.h" // DIAGNOSTIC (17.08.2026): path status on key press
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



void ACameraControllerBase::SetCameraUnitWithTag_Implementation(FGameplayTag Tag, int TeamId)
{
	
	ARTSGameModeBase* GameMode = Cast<ARTSGameModeBase>(GetWorld()->GetAuthGameMode());

	if (GameMode)
	{
		bool bFound = false;
		for (int32 i = 0; i < GameMode->AllUnits.Num(); i++)
		{
			AUnitBase* Unit = Cast<AUnitBase>(GameMode->AllUnits[i]);
			
			if (Unit && Unit->UnitTags.HasTagExact(Tag) && Unit->TeamId == TeamId)
			{
				ServerSetCameraUnit(Unit, TeamId);
				ClientSetCameraUnit(Unit, TeamId);
				bFound = true;
			}
		}

		if (!bFound)
		{
			// LUX-ANPASSUNG: fall back to the TeamId.
			// The tag is built from the player index (Character.CameraUnit.<Index>), the team
			// comes from the PlayerStart. In a lobby with several players the two no longer
			// have to match - whoever joins second and picks team 1 would otherwise look for
			// CameraUnit.1 in team 1 and find nothing. So: if the exact tag finds nothing,
			// any CameraUnit of the same team is enough.
			const FGameplayTag BasisTag = FGameplayTag::RequestGameplayTag(FName(TEXT("Character.CameraUnit")), false);
			if (BasisTag.IsValid())
			{
				for (int32 i = 0; i < GameMode->AllUnits.Num(); i++)
				{
					AUnitBase* Unit = Cast<AUnitBase>(GameMode->AllUnits[i]);
					if (Unit && Unit->TeamId == TeamId && Unit->UnitTags.HasTag(BasisTag))
					{
						ServerSetCameraUnit(Unit, TeamId);
						ClientSetCameraUnit(Unit, TeamId);
						bFound = true;
						break;
					}
				}
			}
		}

	}
	else
	{
	}
}

void ACameraControllerBase::ServerSetCameraUnit_Implementation(AUnitBase* CameraUnit, int TeamId)
{
	if (TeamId != SelectableTeamId) return;
	
	CameraUnitWithTag = CameraUnit;
				
	CameraBase = Cast<ACameraBase>(GetPawn());

	if(CameraBase)
		CameraBase->SetCameraState(CameraData::LockOnCharacterWithTag);
}

void ACameraControllerBase::Multi_SetCameraOnly_Implementation()
{
	CameraBase = Cast<ACameraBase>(GetPawn());
}

void ACameraControllerBase::ClientSetCameraUnit_Implementation(AUnitBase* CameraUnit, int TeamId)
{
	
	if (TeamId != SelectableTeamId) return;


	CameraUnitWithTag = CameraUnit;
				
	CameraBase = Cast<ACameraBase>(GetPawn());

	if(CameraBase)
		CameraBase->SetCameraState(CameraData::LockOnCharacterWithTag);
}

void ACameraControllerBase::MoveCamToLocation(ACameraBase* Camera, const FVector& DestinationLocation)
{
	if (!Camera || !Camera->GetCharacterMovement() || !Camera->GetController())
	{
		return;
	}

	// Check if we have a valid AI controller for the unit
	AAIController* AIController = Cast<AAIController>(Camera->GetController());
	if (!AIController)
	{
		return;
	}
	
}

bool ACameraControllerBase::CheckSpeakingUnits()
{
	ARTSGameModeBase* GameMode = Cast<ARTSGameModeBase>(GetWorld()->GetAuthGameMode());

	
	if(GameMode)
	for (int32 i = 0; i < GameMode->SpeakingUnits.Num(); i++)
	{
		if(GameMode->SpeakingUnits[i]->LockCamOnUnit)
		{
			SpeakingUnit = GameMode->SpeakingUnits[i];
			SetCameraState(CameraData::LockOnSpeaking);
			return true;
		}
	}
	SpeakingUnit = nullptr;
	return false;
}

void ACameraControllerBase::SetCameraState(TEnumAsByte<CameraData::CameraState> NewCameraState)
{
	
	CameraBase->SetCameraState(NewCameraState);
}

void ACameraControllerBase::GetViewPortScreenSizes(int x)
{
	switch (x)
	{
	case 1:
		GetViewportSize(CameraBase->ScreenSizeX, CameraBase->ScreenSizeY);
		break;
	case 2:
		if (GEngine && GEngine->GameViewport)
		{
			FViewport* Viewport = GEngine->GameViewport->Viewport;
			FIntPoint Size = Viewport->GetSizeXY();
			CameraBase->ScreenSizeX = Size.X;
			CameraBase->ScreenSizeY = Size.Y;
		}
		break;
	}
}

namespace
{
	// Is the mouse over an interactive HUD element? The Slate path under the pointer contains
	// every ancestor, so a button with an image or text inside is detected over the image too.
	bool IsCursorOverClickableWidget()
	{
		if (!FSlateApplication::IsInitialized())
		{
			return false;
		}
		static const FName ClickableTypes[] = {
			TEXT("SButton"), TEXT("SCheckBox"), TEXT("SSlider"), TEXT("SSpinBox<float>"), TEXT("SComboButton"),
			TEXT("SEditableText"), TEXT("SEditableTextBox"), TEXT("SMultiLineEditableText") };

		FSlateApplication& Slate = FSlateApplication::Get();
		const FWidgetPath Path = Slate.LocateWindowUnderMouse(Slate.GetCursorPos(), Slate.GetInteractiveTopLevelWindows());
		for (int32 Index = Path.Widgets.Num() - 1; Index >= 0; --Index)
		{
			const FName Type = Path.Widgets[Index].Widget->GetType();
			for (const FName& Clickable : ClickableTypes)
			{
				if (Type == Clickable)
				{
					return Path.Widgets[Index].Widget->IsEnabled();
				}
			}
		}
		return false;
	}
}

FVector ACameraControllerBase::GetCameraPanDirection() {
	float MousePosX = 0;
	float MousePosY = 0;
	float CamDirectionX = 0;
	float CamDirectionY = 0;

	// WITHOUT A VALID MOUSE POSITION THERE IS NO SCROLLING.
	//
	// That was the cause of the stuck camera: GetMousePosition returns false as soon as the
	// pointer leaves the window or focus is lost (Alt-Tab, menu, captured cursor).
	// The return value used to be discarded, MousePosX/Y stayed at their 0 - and
	// 0 <= Margin is true. The camera then scrolled up-left permanently without
	// anyone moving the mouse or holding a key.
	if (!GetMousePosition(MousePosX, MousePosY))
	{
		return FVector::ZeroVector;
	}

	// Fetch the window size every time: if the window was enlarged after start (e.g.
	// started small, then fullscreen), the right and bottom edge were otherwise in mid-screen.
	GetViewPortScreenSizes(CameraBase->GetViewPortScreenSizesState);

	// As in ACameraBase::MoveInDirection: the view direction is pawn rotation PLUS
	// SpringArm rotation. With only the relative part, edge scrolling goes the wrong
	// way with a rotated start (Xeno PlayerStarts are at yaw 180).
	const float WorldYaw = CameraBase->GetActorRotation().Yaw + CameraBase->SpringArmRotator.Yaw;
	const float CosYaw = FMath::Cos(WorldYaw*PI/180);
	const float SinYaw = FMath::Sin(WorldYaw*PI/180);
	
	// TWO EDGES AT ONCE.
	//
	// There used to be an assignment in every branch here. In a corner, however, TWO branches
	// run, and the second one erased the result of the first - in the upper left corner the
	// last checked edge simply won, the camera only moved up instead of up AND left.
	// Accumulate instead of assigning, and normalize at the end so the diagonal is not faster
	// than a straight edge (otherwise it would be faster by a factor of sqrt 2).
	// HUD BUTTONS AT THE EDGE (reported 12.11.2026: the ResourceWidget buttons are so close
	// to the edge that approaching them pushes the camera away).
	// - Over a button only the outermost margin counts (MarginOverButtons).
	// - If the mouse enters the edge zone coming from a button, it only scrolls after a short
	//     dwell time - slipping past the button is not a scroll request.
	// The Slate test only runs near the edge and only when the mouse has moved.
	float Margin = CameraBase->Margin;
	const auto InZone = [&](float Width)
	{
		return MousePosX <= Width || MousePosY <= Width
			|| MousePosX >= CameraBase->ScreenSizeX - 1 - Width || MousePosY >= CameraBase->ScreenSizeY - 1 - Width;
	};
	const double Now = FPlatformTime::Seconds();
	const bool bInEdgeZone = InZone(Margin);
	if (CameraBase->MarginOverButtons < Margin && InZone(Margin + 120.f))
	{
		const FVector2D Mouse(MousePosX, MousePosY);
		if (Mouse != EdgeLastTestedMouse)
		{
			EdgeLastTestedMouse = Mouse;
			bEdgeLastOverButton = IsCursorOverClickableWidget();
		}
		if (bEdgeLastOverButton)
		{
			EdgeLastOverButtonTime = Now;
			Margin = FMath::Max(0.f, CameraBase->MarginOverButtons);
		}
	}
	else
	{
		EdgeLastTestedMouse = FVector2D(-1.0, -1.0);
		bEdgeLastOverButton = false;
	}

	// The clock does not run over the button - only leaving it towards the edge "enters" the edge.
	if (!bInEdgeZone || bEdgeLastOverButton)
	{
		EdgeZoneEnterTime = -1.0;
	}
	else if (EdgeZoneEnterTime < 0.0)
	{
		EdgeZoneEnterTime = Now;
	}
	if (!bEdgeLastOverButton && bInEdgeZone && EdgeLastOverButtonTime >= 0.0
		&& EdgeZoneEnterTime - EdgeLastOverButtonTime < 0.3
		&& Now - EdgeZoneEnterTime < CameraBase->EdgeScrollDelayAfterButton)
	{
		return FVector::ZeroVector;
	}

	if (MousePosX <= Margin)
	{
		CamDirectionY += -CosYaw;
		CamDirectionX += SinYaw;
	}
	if (MousePosY <= Margin)
	{
		CamDirectionX += CosYaw;
		CamDirectionY += SinYaw;
	}
	if (MousePosX >= CameraBase->ScreenSizeX - 1 - Margin)
	{
		CamDirectionY += CosYaw;
		CamDirectionX += -SinYaw;
	}
	if (MousePosY >= CameraBase->ScreenSizeY - 1 - Margin)
	{
		CamDirectionX += -CosYaw;
		CamDirectionY += -SinYaw;
	}

	// Opposite edges cancel each other - that is intended and yields zero.
	return FVector(CamDirectionX, CamDirectionY, 0).GetSafeNormal();
}

void ACameraControllerBase::SetCameraZDistance(int Index)
{
	if(SelectedUnits.Num() && SelectedUnits[Index])
	{
		float Distance = (CameraBase->GetActorLocation().Z - SelectedUnits[0]->GetActorLocation().Z);

		if(Distance >= 50.f)
		{
			CameraBase->CameraDistanceToCharacter = Distance;
			
		}else
		{
			CameraBase->CameraDistanceToCharacter = 50.f;
		}
	}
}

void ACameraControllerBase::RotateCam(float DeltaTime)
{
	if (!CameraBase || CameraBase->BlockControls) return;
	if(!MiddleMouseIsPressed) return;
	
	//FHitResult Hit;
	//GetHitResultUnderCursor(ECollisionChannel::ECC_Visibility, false, Hit);

	if(CameraBase)
	{
		float MouseX, MouseY;
		if (GetMousePosition(MouseX, MouseY))
		{
			CameraBase->RotateFree(FVector(MouseX, MouseY, 0.f));
		}
	}
}

FVector ACameraControllerBase::CalculateUnitsAverage(float DeltaTime) {
	
	FVector SumPosition(0, 0, 0);
	int32 UnitCount = 0;
	TArray <AActor*> Units;
	UGameplayStatics::GetAllActorsOfClass(GetWorld(), AUnitBase::StaticClass(), Units);
	
	
	int32 UnitsInRangeCount = 0;
	// Count Units within the specified Radius
	
	
	for (AActor* Unit : Units) {
		if (Unit) {
			FVector UnitLocation = Unit->GetActorLocation();
			AUnitBase* UnitBase = Cast<AUnitBase>(Unit);
			if(AutoCamPlayerOnly)
			{
				if(UnitBase->IsPlayer)
					if (FVector::Dist(UnitLocation, OrbitPositions[OrbitRotatorIndex]) <= OrbitRadiuses[OrbitRotatorIndex]) {
						UnitsInRangeCount++;
						SumPosition += UnitLocation;
						UnitCount++;
					}

			}
			else
			{
				if (FVector::Dist(UnitLocation, OrbitPositions[OrbitRotatorIndex]) <= OrbitRadiuses[OrbitRotatorIndex]) {
					UnitsInRangeCount++;
					SumPosition += UnitLocation;
					UnitCount++;
				}
			}
		}
	}
	float UnitTimePart = UnitsInRangeCount*UnitCountOrbitTimeMultiplyer;
	float MaxTime = OrbitTimes[OrbitRotatorIndex] + UnitTimePart;

	if(OrbitLocationControlTimer >= MaxTime)
	{
		OrbitRotatorIndex++;
		OrbitLocationControlTimer = 0.f;
	}
	UnitCountInRange = UnitsInRangeCount;
	
	if(OrbitRotatorIndex >= OrbitPositions.Num())
		OrbitRotatorIndex = 0;

	
	Units.Empty();

	if (UnitCount == 0) return OrbitPositions[OrbitRotatorIndex];
	return SumPosition / UnitCount;
}

void ACameraControllerBase::GetAutoCamWaypoints()
{
	TArray<AActor*> Waypoints;
	UGameplayStatics::GetAllActorsOfClass(GetWorld(), AAutoCamWaypoint::StaticClass(), Waypoints);

	//TArray<AAutoCamWaypoint*> Waypoints;
	AAutoCamWaypoint* StartWaypoint = nullptr;
    
	// Find the first Waypoint that has a NextWaypoint assigned
	for (AActor* ActorWaypoint : Waypoints)
	{
		AAutoCamWaypoint* Waypoint = Cast<AAutoCamWaypoint>(ActorWaypoint);
		
		if (Waypoint && Waypoint->NextWaypoint)
		{
			StartWaypoint = Waypoint;
			break;
		}
	}
    
	// If a valid StartWaypoint is found, setup the orbit positions
	if (StartWaypoint)
	{
		OrbitPositions.Empty(); // Clear existing waypoints
		OrbitTimes.Empty();
		
		AAutoCamWaypoint* CurrentWaypoint = StartWaypoint;
		do
		{
			OrbitPositions.Add(CurrentWaypoint->GetActorLocation());
			OrbitTimes.Add(CurrentWaypoint->OrbitTime);
			CurrentWaypoint = CurrentWaypoint->NextWaypoint;
		} 
		while (CurrentWaypoint && CurrentWaypoint != StartWaypoint); // Continue until loop completes or returns to start
	}
	
}

void ACameraControllerBase::SetCameraAveragePosition(ACameraBase* Camera, float DeltaTime) {

	FVector CameraPosition = CalculateUnitsAverage(DeltaTime);

	Camera->SetActorLocation(FVector(CameraPosition.X, CameraPosition.Y, Camera->GetActorLocation().Z)); // Z coordinate stays unchanged
}

void ACameraControllerBase::StopAllCameraMovement()
{
	WIsPressedState = 0;
	SIsPressedState = 0;
	AIsPressedState = 0;
	DIsPressedState = 0;
	CamIsRotatingLeft = false;
	CamIsRotatingRight = false;
	CamIsZoomingInState = 0;
	CamIsZoomingOutState = 0;
	ZoomOutToPosition = false;
	ZoomInToPosition = false;
	ScrollZoomCount = 0.f;
	MiddleMouseIsPressed = false;
	// Held ability keys are input state too: blocking controls stops their release from arriving.
	ClearHeldAbilityInputs();
	// Same for modifiers (01.10.2026): after Alt+Tab AltIsPressed otherwise stayed true and every
	// left click aborted abilities instead of selecting. See CustomControllerBase.h.
	ResetModifierKeyFlags(TEXT("StopAllCameraMovement"));

	if (CameraBase)
	{
		CameraBase->BlockControls = true;
		// The tracked scroll speed has to be stopped as well. Otherwise the camera keeps
		// rolling a bit after losing focus although "stop everything" was meant.
		CameraBase->ResetPanVelocity();
		// A rotation still winding down would keep MoveWASD from handing back to the edge scrolling.
		CameraBase->CurrentRotationValue = 0.f;
		if (CameraBase->GetCharacterMovement())
		{
			CameraBase->GetCharacterMovement()->StopMovementImmediately();
		}
	}
}

void ACameraControllerBase::Server_MoveCamToPosition_Implementation(float DeltaSeconds, FVector Destination)
{
	if (!CameraBase)
	{
		return;
	}

	const FVector CamLocation = CameraBase->GetActorLocation();

	Destination = FVector(Destination.X, Destination.Y, CamLocation.Z);

	const float Distance = FVector::Distance(CamLocation, Destination);
	const FVector ADirection = (Destination - CamLocation).GetSafeNormal();

	if (Distance <= 1000.f && CameraBase->MovePositionCamSpeed > 200.f)
		CameraBase->MovePositionCamSpeed -= CameraBase->MovePositionCamSpeed > 200.0f? 10.f : 0.f;
	else
		CameraBase->MovePositionCamSpeed += CameraBase->MovePositionCamSpeed < 1000.0f? 10.f : 0.f;

	CameraBase->AddActorWorldOffset(ADirection * CameraBase->MovePositionCamSpeed * DeltaSeconds);

	if (Distance <= 50.f) {
		CameraBase->SetCameraState(CameraData::OrbitAtPosition);
	}
}

void ACameraControllerBase::Server_SetCameraLocation_Implementation(FVector NewLocation)
{
	if (CameraBase)
	{
		CameraBase->SetActorLocation(NewLocation);
	}
}

void ACameraControllerBase::MoveCamToPosition(float DeltaSeconds, FVector Destination)
{
	if (!CameraBase)
	{
		return;
	}

	// Client-side prediction - local execution for immediate response
	if (IsLocalController())
	{
		const FVector CamLocation = CameraBase->GetActorLocation();

		Destination = FVector(Destination.X, Destination.Y, CamLocation.Z);

		const float Distance = FVector::Distance(CamLocation, Destination);
		const FVector ADirection = (Destination - CamLocation).GetSafeNormal();

		// The ramp ran per frame (+-10), but the movement itself per second. So on a
		// fast machine the camera accelerated much more abruptly. Normalized to 60 FPS
		// so the configured curve is preserved.
		const float RampStep = 10.f * CameraBase->GetFrameScale();
		if (Distance <= 1000.f && CameraBase->MovePositionCamSpeed > 200.f)
			CameraBase->MovePositionCamSpeed -= CameraBase->MovePositionCamSpeed > 200.0f? RampStep : 0.f;
		else
			CameraBase->MovePositionCamSpeed += CameraBase->MovePositionCamSpeed < 1000.0f? RampStep : 0.f;

		CameraBase->AddActorWorldOffset(ADirection * CameraBase->MovePositionCamSpeed * DeltaSeconds);

		if (Distance <= 50.f) {
			CameraBase->SetCameraState(CameraData::OrbitAtPosition);
		}
	}

	// Server RPC (only if client)
	if (IsLocalController() && !HasAuthority())
	{
		Server_MoveCamToPosition(DeltaSeconds, Destination);
	}
}

void ACameraControllerBase::Server_MoveCamToClick_Implementation(float DeltaSeconds, FVector Destination)
{
	if (!CameraBase)
	{
		return;
	}

	const FVector CamLocation = CameraBase->GetActorLocation();

	Destination = FVector(Destination.X, Destination.Y, CamLocation.Z);

	const float Distance = FVector::Distance(CamLocation, Destination);
	const FVector ADirection = (Destination - CamLocation).GetSafeNormal();

	CameraBase->MovePositionCamSpeed += CameraBase->MovePositionCamSpeed < 2000.0f? 200.f : 0.f;

	CameraBase->AddActorWorldOffset(ADirection * CameraBase->MovePositionCamSpeed * DeltaSeconds);

	if (Distance <= 50.f) {
		CameraBase->SetCameraState(CameraData::LockOnActor);
	}
}

void ACameraControllerBase::MoveCamToClick(float DeltaSeconds, FVector Destination)
{
	if (!CameraBase)
	{
		return;
	}

	// Client-Side Prediction
	if (IsLocalController())
	{
		const FVector CamLocation = CameraBase->GetActorLocation();

		Destination = FVector(Destination.X, Destination.Y, CamLocation.Z);

		const float Distance = FVector::Distance(CamLocation, Destination);
		const FVector ADirection = (Destination - CamLocation).GetSafeNormal();

		CameraBase->MovePositionCamSpeed += CameraBase->MovePositionCamSpeed < 2000.0f? 200.f : 0.f;

		CameraBase->AddActorWorldOffset(ADirection * CameraBase->MovePositionCamSpeed * DeltaSeconds);

		if (Distance <= 50.f) {
			CameraBase->SetCameraState(CameraData::LockOnActor);
		}
	}

	// Server RPC (only if client)
	if (IsLocalController() && !HasAuthority())
	{
		Server_MoveCamToClick(DeltaSeconds, Destination);
	}
}

void ACameraControllerBase::Server_MoveCam_Implementation(float DeltaSeconds, FVector Destination)
{
	if (!CameraBase)
	{
		return;
	}

	const FVector CamLocation = CameraBase->GetActorLocation();

	Destination = FVector(Destination.X, Destination.Y, CamLocation.Z);

	const float Distance = FVector::Distance(CamLocation, Destination);
	if (Distance <= 50.f) return;

	const FVector ADirection = (Destination - CamLocation).GetSafeNormal();

	if (Distance <= 1000.f && CameraBase->MovePositionCamSpeed > 200.f)
		CameraBase->MovePositionCamSpeed -= CameraBase->MovePositionCamSpeed > 200.0f? 10.f : 0.f;
	else
		CameraBase->MovePositionCamSpeed += CameraBase->MovePositionCamSpeed < 1000.0f? 10.f : 0.f;

	CameraBase->AddActorWorldOffset(ADirection * CameraBase->MovePositionCamSpeed * DeltaSeconds);
}

void ACameraControllerBase::MoveCam(float DeltaSeconds, FVector Destination)
{
	if (!CameraBase)
	{
		return;
	}

	// Client-Side Prediction
	if (IsLocalController())
	{
		const FVector CamLocation = CameraBase->GetActorLocation();

		Destination = FVector(Destination.X, Destination.Y, CamLocation.Z);

		const float Distance = FVector::Distance(CamLocation, Destination);
		if (Distance <= 50.f) return;

		const FVector ADirection = (Destination - CamLocation).GetSafeNormal();

		// Acceleration ramp per second instead of per frame - see MoveCamToPosition.
		// This is the ramp the AutoCam uses when following the centroid of the
		// battle; it was the reason for the jerky start.
		const float RampStep = 10.f * CameraBase->GetFrameScale();
		if (Distance <= 1000.f && CameraBase->MovePositionCamSpeed > 200.f)
			CameraBase->MovePositionCamSpeed -= CameraBase->MovePositionCamSpeed > 200.0f? RampStep : 0.f;
		else
			CameraBase->MovePositionCamSpeed += CameraBase->MovePositionCamSpeed < 1000.0f? RampStep : 0.f;

		CameraBase->AddActorWorldOffset(ADirection * CameraBase->MovePositionCamSpeed * DeltaSeconds);
	}

	// Server RPC (only if client)
	if (IsLocalController() && !HasAuthority())
	{
		Server_MoveCam(DeltaSeconds, Destination);
	}
}

void ACameraControllerBase::ToggleLockCamToCharacter()
{
	if(IsCtrlPressed)
	{
		LockCameraToCharacter = !LockCameraToCharacter;

		// With an active CameraUnit the camera is already in LockOnCharacterWithTag (the mouse-follow state).
		// Do NOT switch the camera state out of it here: nothing ever re-enters LockOnCharacterWithTag (it is
		// only set at login), so leaving it would permanently kill the mouse-follow. Instead we keep that state
		// and let LockCamToCharacterWithTag read LockCameraToCharacter to center the camera over the unit while
		// it keeps following the mouse.
		if (CameraUnitWithTag)
			return;

		if(LockCameraToCharacter)
			CameraBase->SetCameraState(CameraData::LockOnCharacter);
		else
		{
			CameraBase->SetCameraState(CameraData::UseScreenEdges);
		}
	}
}


void ACameraControllerBase::LockCamToSpecificUnit(AUnitBase* SUnit)
{
	ASpeakingUnit* Unit = Cast<ASpeakingUnit>(SUnit);
	
	if( Unit)
	{
		FVector SelectedActorLocation = Unit->GetMassActorLocation();
		
		CameraBase->LockOnUnit(Unit);

		CamIsRotatingLeft = true;

		if (IsLocalController() && CameraBase)
		{
			CameraBase->RotateCamera(1.0f, CameraBase->AddCamRotationSpeaking/100, false);
		}

		if(CamIsZoomingInState)
		{
			if (IsLocalController())
			{
				CameraBase->ZoomIn(1.f);
			}
		}
		else if(CamIsZoomingOutState)
		{
			if (IsLocalController())
			{
				CameraBase->ZoomOut(1.f);
			}
		}
		else if(ZoomOutToPosition)
		{
			if (IsLocalController())
			{
				CameraBase->ZoomOutToPosition(CameraBase->ZoomOutPosition, SelectedActorLocation);
			}
		}
		else if(ZoomInToPosition)
		{
			bool bZoomComplete = false;
			if (IsLocalController())
			{
				bZoomComplete = CameraBase->ZoomInToPosition(CameraBase->ZoomPosition, SelectedActorLocation);
			}

			if(bZoomComplete) ZoomInToPosition = false;
		}
		else if(CameraBase->IsCharacterDistanceTooHigh(Unit->SpeakZoomPosition, SelectedActorLocation))
		{
			if (IsLocalController())
			{
				CameraBase->ZoomInToPosition(Unit->SpeakZoomPosition, SelectedActorLocation);
				CameraBase->CameraDistanceToCharacter = (CameraBase->GetActorLocation().Z - Unit->GetMassActorLocation().Z);
			}
		}

	}else
	{ 
		LockCameraToCharacter = !LockCameraToCharacter;
		CameraBase->SetCameraState(CameraData::ZoomInPosition);
	}
}

void ACameraControllerBase::LockCamToCharacter(int Index)
{
	if( SelectedUnits.Num() && SelectedUnits[Index])
	{
		AUnitBase* TargetUnit = SelectedUnits[Index];
		FVector TargetLocation = TargetUnit->GetMassActorLocation();

		// --- Interpolation Logic ---
		if(CameraBase)
		{
			const float DeltaTime = GetWorld()->GetDeltaSeconds();
			const float InterpSpeed = 5.0f;

			FVector DesiredCameraLocation = FVector(TargetLocation.X, TargetLocation.Y, CameraBase->GetActorLocation().Z);

			FVector NewCameraLocation = FMath::VInterpTo(CameraBase->GetActorLocation(), DesiredCameraLocation, DeltaTime, InterpSpeed);

			// Client-Side Prediction
			if (IsLocalController())
			{
				CameraBase->SetActorLocation(NewCameraLocation);
			}

			// Server RPC (only if client)
			if (IsLocalController() && !HasAuthority())
			{
				Server_SetCameraLocation(NewCameraLocation);
			}
		}
		// --- End Interpolation Logic ---


		if(ScrollZoomCount > 0.f)
		{
			CameraBase->SetCameraState(CameraData::ScrollZoomIn);
		}else if(ScrollZoomCount < 0.f)
		{
			CameraBase->SetCameraState(CameraData::ScrollZoomOut);
		}

		if(RotateBehindCharacterIfLocked)
		{
			float CameraYaw = FMath::Fmod(static_cast<float>(CameraBase->SpringArmRotator.Yaw) + 360.f, 360.f);
			float ActorYaw = FMath::Fmod(static_cast<float>(SelectedUnits[Index]->GetActorRotation().Yaw) + 360.f, 360.f);
			float DeltaYaw = FMath::Fmod(FMath::Fmod(static_cast<float>(ActorYaw + 180.f), 360.f) - CameraYaw + 540.f, 360.f) - 180.f;

			if(!FMath::IsNearlyEqual(CameraYaw, ActorYaw, 10.f))
			{
				float RotationDirection = (DeltaYaw > 0) ? -1.0f : 1.0f;

				if (IsLocalController() && CameraBase)
				{
					CameraBase->RotateCamera(RotationDirection, CameraBase->AddCamRotation*2, false);
				}
			}
		}

		if(CamIsRotatingRight)
		{
			CamIsRotatingLeft = false;
			if (IsLocalController() && CameraBase)
			{
				CameraBase->RotateCamera(-1.0f, CameraBase->AddCamRotation, false);
			}
		}

		if(CamIsRotatingLeft)
		{
			CamIsRotatingRight = false;
			if (IsLocalController() && CameraBase)
			{
				CameraBase->RotateCamera(1.0f, CameraBase->AddCamRotation, false);
			}
		}
	}else
	{
		LockCameraToCharacter = !LockCameraToCharacter;
		CameraBase->SetCameraState(CameraData::ZoomInPosition);
	}
}

void ACameraControllerBase::Server_MoveInDirection_Implementation(FVector Direction, float DeltaTime)
{

	if (CameraBase)
	{
		CameraBase->MoveInDirection(Direction, DeltaTime);
	}
	else
	{
		UE_LOG(LogRTSController, Error, TEXT("CameraBase is NULL in Server_MoveInDirection!"));
	}
}

void ACameraControllerBase::Server_SyncCameraPosition_Implementation(FVector NewPosition)
{
	if (CameraBase)
		CameraBase->SetActorLocation(NewPosition);
}

void ACameraControllerBase::Server_RotateCamera_Implementation(float Direction, float Add, bool stopCam)
{
	if (CameraBase)
	{
		CameraBase->RotateCamera(Direction, Add, stopCam);
	}
}

void ACameraControllerBase::Server_RotateSpringArm_Implementation(bool Invert)
{
	if (CameraBase)
	{
		CameraBase->RotateSpringArm(Invert);
	}
}

void ACameraControllerBase::Server_ZoomIn_Implementation(float Value, bool Stop)
{
	if (CameraBase)
	{
		CameraBase->ZoomIn(Value, Stop);
	}
}

void ACameraControllerBase::Server_ZoomOut_Implementation(float Value, bool Stop)
{
	if (CameraBase)
	{
		CameraBase->ZoomOut(Value, Stop);
	}
}

void ACameraControllerBase::Server_ZoomInToPosition_Implementation(float Distance, FVector OptionalLocation)
{
	if (CameraBase)
	{
		CameraBase->ZoomInToPosition(Distance, OptionalLocation);
	}
}

void ACameraControllerBase::Server_ZoomOutToPosition_Implementation(float Distance, FVector OptionalLocation)
{
	if (CameraBase)
	{
		CameraBase->ZoomOutToPosition(Distance, OptionalLocation);
	}
}

void ACameraControllerBase::Server_ZoomInToThirdPerson_Implementation(FVector SelectedActorLocation)
{
	if (CameraBase)
	{
		CameraBase->ZoomInToThirdPerson(SelectedActorLocation);
	}
}

void ACameraControllerBase::Server_ZoomOutAutoCam_Implementation(float Position)
{
	if (CameraBase)
	{
		CameraBase->ZoomOutAutoCam(Position);
	}
}

void ACameraControllerBase::LockCamToCharacterWithTag(float DeltaTime)
{
	CameraUnitUpdateTimer -= DeltaTime;
	CameraSyncTimer -= DeltaTime;
	// Right mouse steering (Prologue): true = WASD runs along CameraUnitSteerYaw instead of the camera's yaw.
	const bool bSteerHeadingLeads = UpdateCameraUnitSteering(DeltaTime);

	if (CameraUnitWithTag)
        {
        	bool bCanMove = true;
			if (bIsCameraMovementHaltedByUI)
			{
				bCanMove = false;
			}
        	FMassEntityManager* EntityManager = nullptr;
        	FMassEntityHandle EntityHandle;
        	bool bHasCastingTag = false;
        	if (CameraUnitWithTag->GetMassEntityData(EntityManager, EntityHandle) && EntityManager)
        	{
        		bHasCastingTag = DoesEntityHaveTag(*EntityManager, EntityHandle, FMassStateCastingTag::StaticStruct());
        	}

        	// ORIGINAL, unchanged: still applies to the mouse-follow mode.
        	if (bHasCastingTag ||
				CameraUnitWithTag->GetUnitState() == UnitData::Casting ||
				CameraUnitWithTag->ActivatedAbilityInstance != nullptr ||
				CurrentDraggedAbilityIndicator != nullptr)
        	{
        		bCanMove = false;
        	}

        	// ====================================================================================
        	// LUX-ANPASSUNG 2/3 - own lock rule ONLY for direct control (16.08.2026)
        	// Applies only with CameraUnit + CameraUnitMouseFollow == false; the
        	// behaviour of all other modes stays untouched (`bCanMove` above unchanged).
        	// Difference: here ONLY a real cast stops movement. A merely running ability
        	// (shooting) or a dragged indicator must not stop the movement.
        	// ====================================================================================
        	// ------------------------------------------------------------------------------------
        	// LUX-ANPASSUNG (28.08.2026) - abilities that should hold the unit in place.
        	// Silvan: "While the character performs grenades and CC ability it should not
        	// be able to move."
        	//
        	// bStopMovementOnActivation is already THE switch in the template for whether a
        	// running ability allows movement - it is read exactly like that in three other places
        	// (GameplayAbilityBase, ExtendedControllerBase, CustomControllerBase) and is
        	// off for the shot, on for grenade/CC. So far it only stopped the unit ONCE on
        	// activation: direct control sets a new move target every frame, so
        	// it walked on immediately. So read it here additionally as a permanent lock.
        	//
        	// On the client there is no instance - there the replicated snapshot carries the
        	// class; the CDO is enough because the flag is a setting.
        	// ------------------------------------------------------------------------------------
        	const UGameplayAbilityBase* LuxRunningForMove = CameraUnitWithTag->ActivatedAbilityInstance
        		? CameraUnitWithTag->ActivatedAbilityInstance
        		: (CameraUnitWithTag->CurrentSnapshot.AbilityClass
        			? CameraUnitWithTag->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>()
        			: nullptr);
        	const bool bLuxAbilityHoldsUnit = LuxRunningForMove && LuxRunningForMove->bStopMovementOnActivation;

        	const bool bCanMoveDirect = !bIsCameraMovementHaltedByUI
        		&& !bHasCastingTag
        		&& CameraUnitWithTag->GetUnitState() != UnitData::Casting
        		&& !bLuxAbilityHoldsUnit;
        	// ===================== ENDE LUX-ANPASSUNG 2/3 ==========================================
        	
        	// Calculate movement direction based on input states
        	// Only add direction when state is 1 (active press), not 2 (decelerate)
        	FVector MoveDirection = FVector::ZeroVector;

        	// ====================================================================================
        	// LUX-ANPASSUNG 2b/3 - the lock that prevented shooting while walking.
        	// This block builds the direction vector. It hung on the ORIGINAL bCanMove, which
        	// contains "ActivatedAbilityInstance != nullptr" - so during the shot the
        	// direction was always zero, no matter what comes further below. Measured: WTaste=1 (key
        	// detected) but Eingabe=0 (direction empty) and 0 calls of
        	// Server_UpdateCameraUnitMovement.
        	// In direct control therefore bCanMoveDirect applies (only a real cast locks),
        	// in every other mode bCanMove, unchanged.
        	// Original: if(bCanMove)
        	// ====================================================================================
        	const bool bCanBuildDirection = (bUnitDirectControl && !CameraUnitMouseFollow)
        		? bCanMoveDirect
        		: bCanMove;

        	if(bCanBuildDirection)
        	{
	        	if(WIsPressedState == 1)
	        	{
	        		MoveDirection.X += 1.0f; // Forward
	        	}
	        	if(SIsPressedState == 1)
	        	{
	        		MoveDirection.X -= 1.0f; // Backward
	        	}
	        	if(AIsPressedState == 1)
	        	{
	        		MoveDirection.Y -= 1.0f; // Left
	        	}
	        	if(DIsPressedState == 1)
	        	{
	        		MoveDirection.Y += 1.0f; // Right
	        	}
        	}

        	// ====================================================================================
        	// LUX-ANPASSUNG 1/3 - switch for direct control (16.08.2026)
        	// A CameraUnit is set and it does NOT follow the mouse: then WASD moves the
        	// unit itself, and the camera stays above it - a camera pan would be
        	// wrong here because the camera is meant to follow the unit.
        	// ====================================================================================
        	const bool bDirectUnitControl = bUnitDirectControl && !CameraUnitMouseFollow;

        	// When locked over the CameraUnit (Ctrl+G toggles LockCameraToCharacter), keep the camera centered
        	// on the unit instead of WASD-panning, so the unit can keep following the mouse while the camera stays
        	// above it. We deliberately stay in CameraData::LockOnCharacterWithTag (see ToggleLockCamToCharacter).
        	if (LockCameraToCharacter || bDirectUnitControl)
        	{
        		if (IsLocalController() && CameraBase)
        		{
        			const FVector UnitLoc = CameraUnitWithTag->GetMassActorLocation();
        			const FVector DesiredCamLoc = FVector(UnitLoc.X, UnitLoc.Y, CameraBase->GetActorLocation().Z);
        			// With direct control the camera follows more tightly, otherwise it lags visibly
        			// behind the self-controlled unit.
        			const float FollowSpeed = bDirectUnitControl ? UnitDirectCamFollowSpeed : 5.0f;
        			const FVector NewCamLoc = FMath::VInterpTo(CameraBase->GetActorLocation(), DesiredCamLoc, DeltaTime, FollowSpeed);
        			CameraBase->SetActorLocation(NewCamLoc);

        			// Keep the server in sync (client-only); mirrors the WASD-pan sync below.
        			if (!HasAuthority() && CameraSyncTimer <= 0.f && !CameraBase->GetActorLocation().Equals(LastSyncedCameraLocation, 25.0f))
        			{
        				Server_SyncCameraPosition(NewCamLoc);
        				LastSyncedCameraLocation = NewCamLoc;
        				CameraSyncTimer = CameraSyncInterval;
        			}
        		}
        	}
        	// Execute movement locally for immediate response (Client-Side Prediction)
        	else
        	{
        		// Execute locally for all local controllers (Client and Server)
        		// Also runs with zero input so the pan velocity can decelerate to a stop.
        		if (IsLocalController() && CameraBase)
        		{
        			CameraBase->MoveInDirection(MoveDirection, DeltaTime);

        			// Send the new camera position to the server (unreliable for performance)
        			if (!HasAuthority() && CameraSyncTimer <= 0.f && !CameraBase->GetActorLocation().Equals(LastSyncedCameraLocation, 25.0f))
        			{
        				Server_SyncCameraPosition(CameraBase->GetActorLocation());
        				LastSyncedCameraLocation = CameraBase->GetActorLocation();
        				CameraSyncTimer = CameraSyncInterval;
        			}
        		}
        	}

        	if (bDirectUnitControl)
        	{
        		// ================================================================================
        		// LUX-ANPASSUNG 3/3 - WASD moves the unit (16.08.2026)
        		// Instead of a physics force, the Mass move target is placed a bit AHEAD of the unit
        		// and continuously updated. This is the same path that mouse-following uses
        		// (Server_UpdateCameraUnitMovement -> MoveTargetFragment on
        		// the server, ClientPredictionFragment on the client), so navigation,
        		// avoidance and replication keep working unchanged. A direct force
        		// would bypass both and diverge on clients.
        		// ================================================================================
        		UnitDirectMoveTimer -= DeltaTime;

        		// ================================================================================
        		// LUX-ANPASSUNG 7/7 (17.08.2026) - aim direction has to reach the server.
        		// Silvan: "When I play on the client the rotation does not arrive at the server."
        		//
        		// The unit turns towards the mouse; so far the mouse position needed for that is sent to
        		// the server EXCLUSIVELY by UMassRotateToMouseProcessor::Execute - and that
        		// bails out again in line 1:
        		//     if (EntityQuery.GetNumMatchingEntities() == 0) return;
        		// The query requires FMassRotateToMouseTag. As long as no entity on the CLIENT
        		// carries this tag, UpdateMouseLocationWithThrottling is never called, the
        		// server keeps a stale ReplicatedMouseLocation and turns the unit
        		// somewhere else. The client turns correctly locally - both pull against each other,
        		// that is the wobble while walking and shooting.
        		//
        		// The mouse position no longer depends on the tag here: whoever controls a unit directly
        		// is aiming. Sending stays throttled (20 Hz or >15 units of movement), so
        		// no extra network traffic compared to the old path arises.
        		// ================================================================================
        		if (!HasAuthority() && IsLocalController())
        		{
        			FHitResult MouseHit;
        			if (GetHitResultUnderCursor(ECC_Visibility, false, MouseHit))
        			{
        				UpdateMouseLocationWithThrottling(MouseHit.Location);
        			}
        		}

        		const FVector UnitLoc = CameraUnitWithTag->GetMassActorLocation();


        		// ================================================================================
        		// LUX-ANPASSUNG 4/4 - lift the movement lock while aiming for THIS unit.
        		// FMassStopWhileAimingTag is set in two places: in GameplayAbilityBase
        		// (where the exception applies correctly) and in
        		// AExtendedControllerBase::BatchSetRotateToMouseTagLocally - the local mirror,
        		// which does not know the ability yet (measured: "Ctrl: setzeSperre=1
        		// Instanz=0"). Instead of guessing there, the lock is removed again here
        		// as long as the running ability explicitly allows movement. That covers
        		// both paths and stays limited to the directly controlled CameraUnit.
        		// ================================================================================
        		{
        			const UGameplayAbilityBase* LuxRunning = CameraUnitWithTag->ActivatedAbilityInstance
        				? CameraUnitWithTag->ActivatedAbilityInstance
        				: (CameraUnitWithTag->CurrentSnapshot.AbilityClass
        					? CameraUnitWithTag->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>()
        					: nullptr);

        			if (LuxRunning && !LuxRunning->bStopMovementOnActivation)
        			{
        				FMassEntityManager* EM = nullptr;
        				FMassEntityHandle EH;
        				if (CameraUnitWithTag->GetMassEntityData(EM, EH) && EM
        					&& DoesEntityHaveTag(*EM, EH, FMassStopWhileAimingTag::StaticStruct()))
        				{
        					EM->Defer().RemoveTag<FMassStopWhileAimingTag>(EH);
        				}
        			}
        		}
        		// ===================== ENDE LUX-ANPASSUNG 4/4 =======================================
        		// bCanMoveDirect instead of bCanMove: only here the relaxed lock rule applies.
        		const bool bHasInput = bCanMoveDirect && !MoveDirection.IsNearlyZero();

        		if (bHasInput && IsLocalController() && CameraBase)
        		{
        			// Rotate the input into world coordinates - exactly like ACameraBase::MoveInDirection,
        			// so WASD feels identical with a rotated camera.
        			FVector Dir = MoveDirection.GetSafeNormal();
        			const float YawRad = (bSteerHeadingLeads ? CameraUnitSteerYaw : CameraBase->SpringArmRotator.Yaw) * PI / 180.f;
        			const float CosYaw = FMath::Cos(YawRad);
        			const float SinYaw = FMath::Sin(YawRad);

        			FVector WorldDir;
        			WorldDir.X = Dir.X * CosYaw - Dir.Y * SinYaw;
        			WorldDir.Y = Dir.X * SinYaw + Dir.Y * CosYaw;
        			WorldDir.Z = 0.f;

        			// The target MUST be clearly further away than the unit covers between two
        			// updates (~700 uu/s * interval) and than its acceptance radius
        			// (MovementAcceptanceRadius, 50). Otherwise it reaches the target, stops because of
        			// IntentAtGoal = Stand and starts again on the next update -
        			// exactly that felt "laggy". A ramp to small values stood here
        			// at first and was the cause; a tap is instead resolved by the
        			// hard stop on release (Server_StopCameraUnitDirect).
        			UnitDirectHoldTime += DeltaTime;
        			const FVector Target = UnitLoc + WorldDir * UnitDirectMoveLookAhead;
        			LastUnitDirectWorldDir = WorldDir; // for coasting on release

        			// LUX-ANPASSUNG 5/5 - predict locally EVERY frame, not only at the RPC rate.
        			// The RPC stays throttled (bandwidth), the local response must not be:
        			// otherwise the unit on the client depends on roundtrip + replication.
        			if (!HasAuthority())
        			{
        				// !bUnitDirectWasMoving == first tick of this movement.
        				ApplyDirectMovePredictionLocally(Target, false, !bUnitDirectWasMoving);
        			}

        			if (UnitDirectMoveTimer <= 0.f)
        			{
        				LastCameraUnitMovementLocation = Target;
        				Server_UpdateCameraUnitMovement(Target);
        				UnitDirectMoveTimer = UnitDirectMoveUpdateInterval;
        			}
        			bUnitDirectWasMoving = true;
        		}
        		else if (bUnitDirectWasMoving)
        		{
        			// Key released: stop HARD (Stand + speed 0). The detour via
        			// Server_UpdateCameraUnitMovement(UnitLoc) let the unit coast,
        			// because UpdateMoveTarget is set with full BaseRunSpeed there.
        			LastCameraUnitMovementLocation = UnitLoc;

        			// LUX-ANPASSUNG 5/5 - predict the same coast target locally that the server
        			// is about to set. Without it the unit on the client only stops once the
        			// stop comes back from the server - it would visibly overshoot.
        			if (!HasAuthority())
        			{
        				const FVector GlideTarget =
        					(UnitDirectStopGlide > 1.f && !LastUnitDirectWorldDir.IsNearlyZero())
        						? UnitLoc + LastUnitDirectWorldDir * UnitDirectStopGlide
        						: UnitLoc;
        				ApplyDirectMovePredictionLocally(GlideTarget, true);
        			}

        			Server_StopCameraUnitDirect();
        			UnitDirectMoveTimer = 0.f;
        			UnitDirectHoldTime = 0.f;
        			bUnitDirectWasMoving = false;
        		}
        		else
        		{
        			UnitDirectHoldTime = 0.f;
        		}
        		// ===================== ENDE LUX-ANPASSUNG 3/3 ======================================
        	}
        	else if (APawn* ControlledPawn = GetPawn())
        	{
        		const bool bIsLocal = IsLocalController();
        		FVector MoveTargetLocation;

        		if (bCanMove)
        		{
        			MoveTargetLocation = ControlledPawn->GetActorLocation();
        			if (CameraUnitMouseFollow && bIsLocal)
        			{
        				FHitResult Hit;
        				if (GetHitResultUnderCursor(ECC_Visibility, false, Hit))
        				{
        					MoveTargetLocation = Hit.Location;
        				}
        			}
        		}
        		else
        		{
        			// STOP: Use current unit location
        			MoveTargetLocation = CameraUnitWithTag->GetMassActorLocation();
        		}

        		if (CameraUnitUpdateTimer <= 0.f && !MoveTargetLocation.Equals(LastCameraUnitMovementLocation, 50.0f))
        		{
        			if (!CameraUnitMouseFollow || bIsLocal || !bCanMove)
        			{
        				LastCameraUnitMovementLocation = MoveTargetLocation;
        				Server_UpdateCameraUnitMovement(MoveTargetLocation);
        				CameraUnitUpdateTimer = CameraUnitUpdateInterval;
        			}
        		}
        	}
        	
        	if (ScrollZoomCount > 0.f)
            {

        		HandleScrollZoomIn();
            }
            else if (ScrollZoomCount < 0.f)
            {
            	HandleScrollZoomOut();
            }
        	
     
        	
            // ====================================================================================
            // Swing the camera gently behind the unit (22.08.2026)
            //
            // Applies only with direct control (CameraUnitMouseFollow == false): with mouse follow
            // the pointer determines the view direction, an automatic turn would work
            // against the aiming there.
            //
            // While the player is rotating himself (Q/E), following pauses and only starts again
            // after RotateCamBehindDelayAfterManual - otherwise the automatic would immediately undo
            // every manual rotation.
            // ====================================================================================
            if (bRotateCamBehindCharacter && !CameraUnitMouseFollow && CameraUnitWithTag)
            {
                const bool bPlayerTurnsSelf = CamIsRotatingLeft || CamIsRotatingRight;
                // Steering with the right mouse button / swinging onto its heading, or the cursor on a UI button:
                // no automatic swing (08.12.2026).
                const bool bSteerOrUI = bSteerHeadingLeads
                	|| (bPauseRotateBehindOverUIButtons && IsLocalController() && IsCursorOverUIButton());

                if (bSteerOrUI)
                {
                }
                else if (bPlayerTurnsSelf)
                {
                    RotateCamBehindCooldown = RotateCamBehindDelayAfterManual;
                }
                else if (RotateCamBehindCooldown > 0.f)
                {
                    RotateCamBehindCooldown = FMath::Max(0.f, RotateCamBehindCooldown - DeltaTime);
                }
                else if (IsLocalController() && CameraBase)
                {
                    const float TargetYaw = CameraUnitWithTag->GetMassActorRotation().Yaw + RotateCamBehindYawOffset;
                    CameraBase->RotateCamYawTowards(TargetYaw, RotateCamBehindSpeed, DeltaTime, RotateCamBehindDeadzone);
                }
            }

            if (RotateBehindCharacterIfLocked)
            {
                float CameraYaw = FMath::Fmod(static_cast<float>(CameraBase->SpringArmRotator.Yaw) + 360.f, 360.f);
                float ActorYaw = FMath::Fmod(static_cast<float>(CameraUnitWithTag->GetMassActorRotation().Yaw) + 360.f, 360.f);
                float DeltaYaw = FMath::Fmod(FMath::Fmod(static_cast<float>(ActorYaw + 180.f), 360.f) - CameraYaw + 540.f, 360.f) - 180.f;

                if (!FMath::IsNearlyEqual(CameraYaw, ActorYaw, 10.f))
                {
                    float RotationDirection = (DeltaYaw > 0) ? -1.0f : 1.0f;

                    if (IsLocalController() && CameraBase)
                    {
                        CameraBase->RotateCamera(RotationDirection, CameraBase->AddCamRotation * 2, false);
                    }
                }
            }

            if (CamIsRotatingRight)
            {
                CamIsRotatingLeft = false;
                if (IsLocalController() && CameraBase)
                {
                    CameraBase->RotateCamera(-1.0f, CameraBase->AddCamRotation, false);
                }
            }

            if (CamIsRotatingLeft)
            {
                CamIsRotatingRight = false;
                if (IsLocalController() && CameraBase)
                {
                    CameraBase->RotateCamera(1.0f, CameraBase->AddCamRotation, false);
                }
            }
          
        }
        else
        {
        }

}


void ACameraControllerBase::LockZDistanceToCharacter()
{
	if(ZoomInToPosition == false &&
		ZoomOutToPosition == false &&
		CamIsZoomingInState == 0 &&
		CamIsZoomingOutState == 0 &&
		CameraBase &&
		SelectedUnits.Num())
	{
		
		const FVector SelectedActorLocation = SelectedUnits[0]->GetActorLocation();
		const FVector CameraBaseLocation = CameraBase->GetActorLocation();
		
		const float NewCameraDistanceToCharacter = (CameraBaseLocation.Z - SelectedActorLocation.Z);
		float ZChange = CameraBase->CameraDistanceToCharacter - NewCameraDistanceToCharacter;
		
		const float CosYaw = FMath::Cos(CameraBase->SpringArmRotator.Yaw*PI/180);
		const float SinYaw = FMath::Sin(CameraBase->SpringArmRotator.Yaw*PI/180);
		const FVector NewPawnLocation = FVector(SelectedActorLocation.X - CameraBase->CameraDistanceToCharacter * 0.7*CosYaw, SelectedActorLocation.Y - CameraBase->CameraDistanceToCharacter * 0.7*SinYaw, CameraBaseLocation.Z+ZChange);

		// Client-Side Prediction
		if (IsLocalController())
		{
			CameraBase->SetActorLocation(NewPawnLocation);
			CameraBase->CameraDistanceToCharacter = (CameraBase->GetActorLocation().Z - SelectedUnits[0]->GetActorLocation().Z);
		}

		// Server RPC (only if client)
		if (IsLocalController() && !HasAuthority())
		{
			Server_SetCameraLocation(NewPawnLocation);
		}
	}
}
