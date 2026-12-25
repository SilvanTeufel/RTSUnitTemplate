// Copyright 2022 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "Characters/Unit/SpeakingUnit.h"
#include "Controller/Input/EnhancedInputComponentBase.h"
#include "Containers/Ticker.h"
#include "CameraControllerBase.generated.h"

class ULoadingWidget;

USTRUCT(BlueprintType)
struct FLoadingWidgetConfig
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadWrite, Category = "RTSUnitTemplate")
	TSubclassOf<class ULoadingWidget> WidgetClass = nullptr;

	UPROPERTY(BlueprintReadWrite, Category = "RTSUnitTemplate")
	float Duration = 0.f;

	UPROPERTY(BlueprintReadWrite, Category = "RTSUnitTemplate")
	int32 TriggerId = 0;

	UPROPERTY(BlueprintReadWrite, Category = "RTSUnitTemplate")
	float ServerWorldTimeStart = -1.f;
};

/**
 * 
 */
UCLASS()
class RTSUNITTEMPLATE_API ACameraControllerBase : public ACustomControllerBase
{
	GENERATED_BODY()
	
	public:
	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

	UFUNCTION(Server, Reliable, WithValidation)
	void Server_TravelToMap(const FString& MapName, FName TagToEnable = NAME_None);


	UFUNCTION(Server, Reliable, WithValidation)
	void Server_UpdateCameraUnitMovement(const FVector& TargetLocation);

	UPROPERTY(EditAnywhere, Category = "RTS|Network")
	float CameraUnitUpdateInterval = 0.15f; // 150ms for unit movement

	UPROPERTY(EditAnywhere, Category = "RTS|Network")
	float CameraSyncInterval = 0.1f; // 100ms for camera sync

	// Interne Timer
	float CameraUnitUpdateTimer = 0.0f;
	float CameraSyncTimer = 0.0f;

	// Cache for the last position to avoid redundant packets
	FVector LastSyncedCameraLocation = FVector::ZeroVector;
	
	FVector LastCameraUnitMovementLocation = FVector::ZeroVector;

	UPROPERTY()
	class ULoadingWidget* ActiveLoadingWidget = nullptr;

	/**
	 * True while the start-of-match loading screen is up: its widget is on screen, or the loading
	 * window configured in the GameState has not run out yet (covers the moment before the widget
	 * arrives on a client). Screen-edge scrolling stays off during that time.
	 */
	bool IsLoadingScreenActive() const;

	int32 LastProcessedLoadingTriggerId = -1;

	UFUNCTION(Client, Reliable)
	void Client_TriggerWinLoseUI(bool bWon, TSubclassOf<class UWinLoseWidget> InWidgetClass, const FString& InMapName, FName DestinationSwitchTagToEnable);

	UFUNCTION(Client, Reliable)
	void Client_InitializeWinLoseSystem();

	FTimerHandle WinLoseTimerHandle;

	/**
	 * Has victory or defeat already been decided for this player?
	 *
	 * Only maintained on the server - all players are available there; on a client
	 * the other PlayerControllers don't even exist. The answer to "may I spectate?" is therefore
	 * made server-side and passed back via Client_SetSpectateAvailable.
	 */
	bool bWinLoseResolved = false;

	/** Server world time at which this player's match ended (win or defeat); -1 = still playing.
	 *  UGameTimerWidget freezes the match clock here. */
	UPROPERTY(Replicated, BlueprintReadOnly, Category = "RTSUnitTemplate|WinLose")
	float MatchEndServerTime = -1.f;

	/** Kill count of this player's team at the end of the match; -1 = still playing. */
	UPROPERTY(Replicated, BlueprintReadOnly, Category = "RTSUnitTemplate|WinLose")
	int32 MatchEndKills = -1;

	/**
	 * May this player switch to spectator mode?
	 *
	 * true means: at least one other player is in the match for whom no
	 * win/lose condition has triggered yet - so there is still something to see. The spectate button in
	 * the WinLose widget reads this value and otherwise stays greyed out.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "RTSUnitTemplate|Spectator")
	bool bSpectateAvailable = false;

	/**
	 * The defeat window (surrender / you lost) hidden by its Spectate button. Esc while spectating shows it again
	 * instead of the Esc menu - after a defeat that window is the player's menu.
	 */
	UPROPERTY(Transient)
	TWeakObjectPtr<class UWinLoseWidget> SpectateReturnWidget;

	/** Sets bSpectateAvailable on the owning client. Sent shortly before the WinLose widget. */
	UFUNCTION(Client, Reliable)
	void Client_SetSpectateAvailable(bool bAvailable);

	UFUNCTION(Client, Reliable)
	void Client_ShowLoadingWidget(TSubclassOf<class ULoadingWidget> InClass, float InTotalDuration, float InServerWorldTimeStart, int32 InTriggerId);

	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate")
	void CheckForLoadingWidget();

	/**
	 * Shown the INSTANT a level travel is kicked off. ServerTravel only sets World->NextURL; the engine
	 * finishes the frame and loads the new map on a later TickWorldTravel, so without this the player
	 * keeps staring at the old level for the whole load. Covers that gap; the map change tears the
	 * widget down on its own. This is separate from Client_ShowLoadingWidget, which runs AFTER arrival.
	 */
	UFUNCTION(Client, Reliable)
	void Client_ShowTravelLoadingScreen();

	/**
	 * Restarts the CURRENT map and takes all other players along.
	 *
	 * To be called from the widget - regardless of host or client. A client must not travel
	 * itself (it would leave the session), so the request goes over as a server RPC
	 * and the server does the ServerTravel. Without this detour, pressing the Restart
	 * button on a client simply does nothing.
	 */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Travel")
	void RequestRestartCurrentMap();

	/** "Retry nearby": restart the current map with the same landscape (same seed, same landscape/PCG materials). */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Travel")
	void RequestRetryNearby();

	UFUNCTION(Server, Reliable)
	void Server_RetryNearby();

	/** Widget used by Client_ShowTravelLoadingScreen. Falls back to the GameState's
	 *  LoadingWidgetConfig.WidgetClass when left unset, so existing levels need no extra setup. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	TSubclassOf<class ULoadingWidget> TravelLoadingWidgetClass = nullptr;

	void Retry_ShowLoadingWidget(TSubclassOf<class ULoadingWidget> InClass, float InTotalDuration, float InServerWorldTimeStart, int32 InTriggerId, int32 RetryCount);

	ACameraControllerBase();

public:
	virtual void BeginPlay() override;
	virtual void SetupInputComponent() override;
	virtual void Tick(float DeltaSeconds) override;

	/** Hands every key to the camera's key layout (AExtendedCameraBase::HandleBoundKey) after the normal input ran. */
	virtual bool InputKey(const FInputKeyEventArgs& Params) override;

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
		void SetCameraUnitWithTag(FGameplayTag Tag, int TeamId);

	UFUNCTION(Client, Reliable)
	void ClientSetCameraUnit(AUnitBase* CameraUnit, int TeamId);

	UFUNCTION(Server, Reliable)
	void ServerSetCameraUnit(AUnitBase* CameraUnit, int TeamId);
	
	UFUNCTION(NetMulticast, Reliable)
	void Multi_SetCameraOnly();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
		void MoveCamToLocation(ACameraBase* Camera, const FVector& DestinationLocation);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
		bool CheckSpeakingUnits();
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
		void SetCameraState(TEnumAsByte<CameraData::CameraState> NewCameraState);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void GetViewPortScreenSizes(int x);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	FVector GetCameraPanDirection();

	// Edge scrolling and HUD buttons (GetCameraPanDirection): when was the mouse last over a
	// button, when did it enter the edge zone, and the result of the last Slate test per mouse position.
	double EdgeLastOverButtonTime = -1.0;
	double EdgeZoneEnterTime = -1.0;
	FVector2D EdgeLastTestedMouse = FVector2D(-1.0, -1.0);
	bool bEdgeLastOverButton = false;

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	FVector CalculateUnitsAverage(float DeltaTime);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void GetAutoCamWaypoints();
	
	UPROPERTY(BlueprintReadWrite, Category = "RTSUnitTemplate")
	int UnitCountInRange;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	int UnitCountToZoomOut = 20;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	int UnitZoomScaler = 10;

	/**
	 * Smoothed version of UnitCountInRange, only for the zoom target of the AutoCam.
	 * The raw number jumps every frame in a battle; used directly it makes the
	 * zoom target jitter by UnitZoomScaler * fluctuation.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "RTSUnitTemplate")
	float SmoothedUnitCountInRange = 0.f;

	/** How quickly SmoothedUnitCountInRange follows. Small = calmer, more sluggish. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	float UnitCountSmoothingSpeed = 1.5f;
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SetCameraAveragePosition(ACameraBase* Camera, float DeltaTime);
	
	UPROPERTY(BlueprintReadWrite, Category = RTSUnitTemplate)
	float CalcControlTimer;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float OrbitAndMovePauseTime = 5.f;
	
	UPROPERTY(BlueprintReadWrite, Category = RTSUnitTemplate)
	float OrbitLocationControlTimer;

	UPROPERTY(BlueprintReadWrite, Category = RTSUnitTemplate)
	int OrbitRotatorIndex = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TArray <FVector> OrbitPositions = { FVector(0.f), FVector(3000.f, 3000.f, 0.f) };
	
	UPROPERTY(EditAnywhere,BlueprintReadWrite, Category = RTSUnitTemplate)
	TArray <float> OrbitRadiuses = { 3000.f, 1000.f};
	
	UPROPERTY(EditAnywhere,BlueprintReadWrite, Category = RTSUnitTemplate)
	TArray <float> OrbitTimes = { 5.f, 5.f};

	UPROPERTY(EditAnywhere,BlueprintReadWrite, Category = RTSUnitTemplate)
	float UnitCountOrbitTimeMultiplyer = 0.5f;
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CameraBaseMachine(float DeltaTime);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void StopAllCameraMovement();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CameraState_UseScreenEdges();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CameraState_MoveWASD(float DeltaTime);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CameraState_ZoomIn();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CameraState_ZoomOut();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CameraState_ScrollZoomIn();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CameraState_ScrollZoomOut();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CameraState_ZoomOutPosition();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CameraState_ZoomInPosition();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CameraState_HoldRotateLeft();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CameraState_HoldRotateRight();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CameraState_RotateLeft();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CameraState_RotateRight();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CameraState_LockOnCharacter();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CameraState_LockOnCharacterWithTag(float DeltaTime);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CameraState_LockOnSpeaking();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CameraState_ZoomToNormalPosition();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CameraState_ZoomToThirdPerson();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CameraState_ThirdPerson();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CameraState_RotateToStart();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CameraState_MoveToPosition(float DeltaTime);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CameraState_OrbitAtPosition();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CameraState_MoveToClick(float DeltaTime);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CameraState_LockOnActor();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CameraState_OrbitAndMove(float DeltaTime);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void RotateCam(float DeltaTime);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void MoveCamToPosition(float DeltaSeconds, FVector Destination);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void MoveCamToClick(float DeltaSeconds, FVector Destination);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void MoveCam(float DeltaSeconds, FVector Destination);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void OrbitAtLocation(FVector Destination, float OrbitSpeed);
	
	UFUNCTION(BlueprintCallable, meta = (DisplayName = "ToggleLockCamToCharacter", Keywords = "TopDownRTSCamLib ToggleLockCamToCharacter"), Category = RTSUnitTemplate)
	void ToggleLockCamToCharacter();
	
	UFUNCTION(BlueprintCallable, meta = (DisplayName = "LockCamToSpecificUnit", Keywords = "TopDownRTSCamLib LockCamToSpecificUnit"), Category = RTSUnitTemplate)
	void LockCamToSpecificUnit(AUnitBase* SUnit);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	ASpeakingUnit* SpeakingUnit;
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void LockCamToCharacter(int Index);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void LockCamToCharacterWithTag(float DeltaTime);
	
	UFUNCTION(Server, Reliable, Category = RTSUnitTemplate)
	void Server_MoveInDirection(FVector Direction, float DeltaTime);

	UFUNCTION(Server, Unreliable)
	void Server_SyncCameraPosition(FVector NewPosition);

	UFUNCTION(Server, Reliable, Category = RTSUnitTemplate)
	void Server_RotateCamera(float Direction, float Add, bool stopCam);

	UFUNCTION(Server, Reliable)
	void Server_MoveCamToPosition(float DeltaSeconds, FVector Destination);

	UFUNCTION(Server, Reliable)
	void Server_SetCameraLocation(FVector NewLocation);

	UFUNCTION(Server, Reliable)
	void Server_MoveCamToClick(float DeltaSeconds, FVector Destination);

	UFUNCTION(Server, Reliable)
	void Server_MoveCam(float DeltaSeconds, FVector Destination);

	UFUNCTION(Server, Reliable)
	void Server_RotateSpringArm(bool Invert);

	UFUNCTION(Server, Reliable)
	void Server_ZoomIn(float Value, bool Stop);

	UFUNCTION(Server, Reliable)
	void Server_ZoomOut(float Value, bool Stop);

	UFUNCTION(Server, Reliable)
	void Server_ZoomInToPosition(float Distance, FVector OptionalLocation);

	UFUNCTION(Server, Reliable)
	void Server_ZoomOutToPosition(float Distance, FVector OptionalLocation);

	UFUNCTION(Server, Reliable)
	void Server_ZoomInToThirdPerson(FVector SelectedActorLocation);

	UFUNCTION(Server, Reliable)
	void Server_ZoomOutAutoCam(float Position);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void LockZDistanceToCharacter();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SetCameraZDistance(int Index);
	
	UPROPERTY(BlueprintReadWrite, Category = RTSUnitTemplate)
	bool LockCameraToCharacter = false;

	UPROPERTY(BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bIsCameraMovementHaltedByUI = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool RotateBehindCharacterIfLocked = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool CameraUnitMouseFollow = true;

	// ============================================================================================
	// Gently swing the camera behind the CameraUnit (22.08.2026)
	//
	// Meant for the case CameraUnitMouseFollow == false, where the unit is controlled
	// directly: the camera then pulls behind it on its own once the player has not rotated it for a while.
	// If the player rotates (Q/E), following pauses and only resumes after
	// RotateCamBehindDelayAfterManual - otherwise the automation would fight the input.
	//
	// Default is OFF so the behavior of existing projects does not change.
	// AstraHelix turns it on in its controller Blueprints.
	//
	// Difference to RotateBehindCharacterIfLocked: that one rotates in fixed steps
	// (AddCamRotation * 2) with a 10 degree dead zone and is tied to LockCameraToCharacter.
	// Here RotateCamYawTowards removes a fraction of the remaining difference, so it eases
	// out gently instead of moving uniformly.
	// ============================================================================================

	/** Rotate the camera behind the CameraUnit on its own as long as the player is not rotating. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Kamera hinter Einheit")
	bool bRotateCamBehindCharacter = false;

	/** How quickly it follows (1/s). Larger = tighter following. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Kamera hinter Einheit", meta = (ClampMin = "0.1", UIMin = "0.5", UIMax = "10.0"))
	float RotateCamBehindSpeed = 3.0f;

	/** Wait time after a manual rotation before the camera follows again (seconds). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Kamera hinter Einheit", meta = (ClampMin = "0.0", UIMin = "0.0", UIMax = "10.0"))
	float RotateCamBehindDelayAfterManual = 1.5f;

	/** Dead zone in degrees - below it nothing is corrected, so the camera does not jitter. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Kamera hinter Einheit", meta = (ClampMin = "0.0", UIMin = "0.0", UIMax = "20.0"))
	float RotateCamBehindDeadzone = 2.0f;

	/**
	 * Offset added to the unit's view direction, in degrees.
	 *
	 * Which spring arm yaw means "behind the unit" depends on how the SpringArm
	 * is set up in the respective camera Blueprint. If the camera is IN FRONT of the unit
	 * instead of behind it after enabling, 180 is the right value.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Kamera hinter Einheit", meta = (ClampMin = "-180.0", ClampMax = "180.0"))
	float RotateCamBehindYawOffset = 0.0f;

	/** Remaining wait time after a manual rotation. Not editable, runs at runtime. */
	float RotateCamBehindCooldown = 0.f;

	/**
	 * No automatic swing behind the unit while the cursor is over a UI button (unit selector etc.) - the camera turning
	 * under the cursor made the buttons hard to hit (user 08.12.2026).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Kamera hinter Einheit")
	bool bPauseRotateBehindOverUIButtons = true;

	// ============================================================================================
	// Steering the CameraUnit with the right mouse button (08.12.2026, Prologue)
	//
	// Direct control (WASD moves the unit relative to the camera) plus the automatic swing behind the unit made the
	// unit circle: steering right turned the unit, the camera followed, "right" turned with it. Now: while the right
	// mouse button is held, horizontal mouse movement turns the heading and WASD moves relative to that heading; the
	// camera does not swing on its own meanwhile. After the release the camera swings onto the heading and WASD
	// follows the camera again once it got there. The cursor stays where it was pressed. The right click itself
	// issues no move order in this mode (an ability indicator is still cancelled).
	// ============================================================================================

	/** Right mouse button held + mouse left/right steers the CameraUnit (direct control or camera lock). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|CameraUnit Steering")
	bool bSteerCameraUnitWithRightMouse = false;

	/** Degrees of heading per pixel of mouse movement. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|CameraUnit Steering", meta = (ClampMin = "0.01", UIMax = "2.0"))
	float CameraUnitSteerDegreesPerPixel = 0.25f;

	/** How fast the camera swings onto the heading after the release (1/s). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|CameraUnit Steering", meta = (ClampMin = "0.1", UIMax = "10.0"))
	float CameraUnitSteerReleaseSwingSpeed = 2.0f;

	/** True when a right click belongs to the steering and must not become a move order. */
	bool IsCameraUnitSteerMode() const;

	/** True while the cursor is over a button of the UI. */
	bool IsCursorOverUIButton() const;

protected:
	/** Steering state (runtime). */
	bool bCameraUnitSteering = false;
	bool bCameraUnitSteerHeadingHeld = false;
	float CameraUnitSteerYaw = 0.f;
	FVector2D CameraUnitSteerAnchor = FVector2D::ZeroVector;

	/** Reads the right mouse button and the mouse movement; true while the heading (not the camera) leads WASD. */
	bool UpdateCameraUnitSteering(float DeltaTime);

public:

	// ============================================================================================
	// LUX-ANPASSUNG 1/3 - WASD controls the CameraUnit (16.08.2026)
	// Must move along when porting into the original template. See REAPPLY_AFTER_PLUGIN_SWAP.md.
	// ============================================================================================
	// Applies when a CameraUnit is set AND CameraUnitMouseFollow == false.
	// Then WASD controls the UNIT (instead of panning the camera) and the camera stays
	// above it. Movement goes through the same MoveTarget/client prediction
	// fragment as mouse following, so navigation and replication work unchanged.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Lux Direktsteuerung")
	bool bUnitDirectControl = true;

	// How far ahead of the unit the movement target lies.
	// Do NOT choose too small: when the unit reaches its target, it stops because of
	// IntentAtGoal = Stand and only continues at the next update - that stutters.
	// The value must be > MovementAcceptanceRadius (50) and > distance per update
	// (BaseRunSpeed * UnitDirectMoveUpdateInterval, i.e. ~700*0.03 = 21 uu).
	// A short tap still stays short, because releasing stops hard.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Lux Direktsteuerung")
	float UnitDirectMoveLookAhead = 500.f;

	// Own, shorter interval than CameraUnitUpdateInterval: with mouse following the
	// target drifts slowly, with WASD every direction change must be tracked promptly.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Lux Direktsteuerung")
	float UnitDirectMoveUpdateInterval = 0.03f;

	// How fast the camera follows the unit (VInterpTo speed).
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Lux Direktsteuerung")
	float UnitDirectCamFollowSpeed = 8.f;

	// Coasting distance when releasing the key, in uu. The unit gets a target this far
	// ahead and is braked there by the Mass arrival logic - this gives it some
	// inertia instead of stopping abruptly. 0 = hard stop as before.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Lux Direktsteuerung")
	float UnitDirectStopGlide = 90.f;

	// Stops the unit HARD (Stand + Speed 0) instead of letting it
	// "walk" to its current location. Without this it kept rolling after release, because
	// Server_UpdateCameraUnitMovement internally calls UpdateMoveTarget with full BaseRunSpeed
	// and the StopMovement tag only takes effect with a delay (Defer).
	UFUNCTION(Server, Reliable)
	void Server_StopCameraUnitDirect();

	float UnitDirectMoveTimer = 0.f;
	float UnitDirectHoldTime = 0.f;
	bool bUnitDirectWasMoving = false;

	// ============================================================================================
	// LUX-ANPASSUNG 5/5 - client prediction for direct control (16.08.2026)
	// Silvan: "The movement of the CameraUnit (W,A,S,D) with MouseFollow = false is EXTREMELY laggy
	// on the client ... On the server it is fine."
	// Cause: the WASD path ONLY sent Server_UpdateCameraUnitMovement. On the client
	// the unit therefore only moved after the server had set the MoveTarget AND
	// replicated the new position back - i.e. full roundtrip plus replication time per
	// direction change. The normal right-click command does not have this problem, because it
	// additionally predicts locally in ACustomControllerBase::ApplyMovePredictionToUnit
	// (FMassClientPredictionFragment). That is exactly what this function adds for WASD.
	// ============================================================================================
	// bStartingMove: only true in the FIRST tick of a movement. Setting the movement state and
	// Mass tag belongs there - executed every frame it makes the controls sluggish.
	void ApplyDirectMovePredictionLocally(const FVector& Target, bool bStopping, bool bStartingMove = false);

	// Last WASD movement direction in world coordinates - for the local coasting on release.
	FVector LastUnitDirectWorldDir = FVector::ZeroVector;

	// For the measured speed of the client animation (see ApplyDirectMovePredictionLocally).
	FVector LastPredictionLocation = FVector::ZeroVector;
	float LastPredictionTime = 0.f;

	// Only for the start diagnostics (see [StartDiag] in the .cpp).
	float DiagnosticStartTime = 0.f;
	FVector DiagnosticStartLocation = FVector::ZeroVector;
	// ===================== ENDE LUX-ANPASSUNG 1/3 =============================================

	// ============================================================================================
	// LUX-ANPASSUNG (28.08.2026) - a click while aiming belongs to the aiming ability.
	// Must move along when porting into the original template. See REAPPLY_AFTER_PLUGIN_SWAP.md.
	//
	// If the target indicator of an ability with bIndicatorClicksAdvanceAbility is up, the
	// left click of direct control forwards to FireAbilityMouseHit (ClickCount++) instead of
	// restarting AbilityOne. Return true = the click is consumed, the caller must do nothing else.
	// ============================================================================================
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Lux Direktsteuerung")
	bool LuxTryAdvanceIndicatorAbilityWithClick();
	// ===================== ENDE LUX-ANPASSUNG =================================================

	UPROPERTY(BlueprintReadWrite, meta = (DisplayName = "CamIsRotatingRight", Keywords = "TopDownRTSCamLib CamIsRotatingRight"), Category = RTSUnitTemplate)
	bool CamIsRotatingRight = false;

	UPROPERTY(BlueprintReadWrite, meta = (DisplayName = "CamIsRotatingLeft", Keywords = "TopDownRTSCamLib CamIsRotatingLeft"), Category = RTSUnitTemplate)
	bool CamIsRotatingLeft = false;

	UPROPERTY(BlueprintReadWrite, meta = (DisplayName = "CamIsZoomingInState", Keywords = "TopDownRTSCamLib CamIsZoomingInState"), Category = RTSUnitTemplate)
	int CamIsZoomingInState = 0;

	UPROPERTY(BlueprintReadWrite, meta = (DisplayName = "CamIsZoomingOutState", Keywords = "TopDownRTSCamLib CamIsZoomingOutState"), Category = RTSUnitTemplate)
	int CamIsZoomingOutState = 0;

	UPROPERTY(BlueprintReadWrite, meta = (DisplayName = "ZoomOutToPosition", Keywords = "TopDownRTSCamLib ZoomOutToPosition"), Category = RTSUnitTemplate)
	bool ZoomOutToPosition = false;

	UPROPERTY(BlueprintReadWrite, meta = (DisplayName = "ZoomInToPosition", Keywords = "TopDownRTSCamLib ZoomInToPosition"), Category = RTSUnitTemplate)
	bool ZoomInToPosition = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool AutoCamPlayerOnly = true;

	UPROPERTY(BlueprintReadWrite, meta = (DisplayName = "HoldZoomOnLockedCharacter", Keywords = "TopDownRTSCamLib HoldZoomOnLockedCharacter"), Category = RTSUnitTemplate)
	bool HoldZoomOnLockedCharacter = false;
	
	/** Focus state of the last frame - see the safeguard in CameraBaseMachine. */
	bool bHadFocusLastFrame = true;

	UPROPERTY(BlueprintReadWrite, meta = (DisplayName = "ScrollZoomCount", Keywords = "TopDownRTSCamLib ScrollZoomCount"), Category = RTSUnitTemplate)
	float ScrollZoomCount = 0.f;
	
	// --- Talent points on a timer (02.09.2026) -------------------------------------------
	// Previously talent points only came on level up. So that the talent tree is playable
	// at all, every own unit gets points at fixed intervals.

	/** Time between two grants in seconds. 0 = off. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Talents")
	float TalentPointInterval = 60.f;

	/**
	 * How many points each own unit gets per grant.
	 *
	 * Lowered to 1 on 19.09.2026 (previously 5). With a 60 s interval so many points
	 * accumulated that the attribute tree lost its point - there was never a
	 * reason to make a choice.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Talents")
	int32 TalentPointsPerInterval = 1;

	/**
	 * Wait time until the FIRST grant. After that the interval is TalentPointInterval.
	 *
	 * Without it, 60 seconds pass after game start without a single point - from outside
	 * indistinguishable from "granting is broken".
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate, meta = (ClampMin = "0.1"))
	float TalentPointFirstDelay = 10.f;

	/**
	 * Points of the FIRST grant (01.11.2026). 0 = like every other grant (TalentPointsPerInterval).
	 * The first point can only go into the center of the tree anyway - see bAutoInvestFirstTalentPoint.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Talents", meta = (ClampMin = "0"))
	int32 TalentFirstGrantPoints = 1;

	/**
	 * Invest the first grant into the root node automatically - without a talent pause. Only applies
	 * when there is exactly ONE open root node; otherwise the pause happens as usual.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Talents")
	bool bAutoInvestFirstTalentPoint = true;

	/** How long the overlay stays up. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Talents")
	float TalentPointToastSeconds = 4.f;

	/** Distance from the top. The resource bar sits at the very top, the hint below it. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Talents")
	float TalentPointToastTopPadding = 96.f;

	/** Server-side: distributes the points and notifies the owner. */
	void GrantPeriodicTalentPoints();

	/** Shows the hint on the owner. */
	UFUNCTION(Client, Reliable)
	void Client_ShowTalentPointToast(int32 Points, int32 UnitCount);

	/** Red warning in the middle of the screen (e.g. "Not enough Energy"), WarningToastSeconds long. */
	UFUNCTION(Client, Reliable, BlueprintCallable, Category = "RTSUnitTemplate|Warning")
	void Client_ShowWarningToast(const FText& Text);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Warning")
	float WarningToastSeconds = 3.5f;

	/** Distance from the top of the screen. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Warning")
	float WarningToastTopPadding = 150.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Warning")
	FLinearColor WarningToastColor = FLinearColor(1.f, 0.12f, 0.08f, 1.f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Warning")
	int32 WarningToastFontSize = 26;

	/** Missing font = engine default font. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Warning")
	FSoftObjectPath WarningToastFontPath = FSoftObjectPath(TEXT("/Game/AIGenerated/Fonts/ChakraPetch-SemiBold_Font.ChakraPetch-SemiBold_Font"));

	// --- Talent pause (01.11.2026) ---------------------------------------------------------
	// New point for the attribute tree: the game pauses, the tree opens, a countdown runs
	// at the top center. Chosen (all waiting teams) or time up -> tree closes,
	// continue. If the player opens the tree themselves, there is no pause.
	// Coordinated by AUpgradeGameState (RequestTalentPause).

	/** Pause on a new attribute tree point. Console switch: RTS.Talents.PauseOnPoint. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Talents")
	bool bPauseOnTalentPoint = true;

	/** This is how long the player has to choose (real time). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Talents", meta = (ClampMin = "1.0"))
	float TalentPauseSeconds = 30.f;

	/**
	 * If another player's grant is due within at most this many seconds, they get
	 * their point right away - so all teams choose in the SAME pause instead of one after another.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Talents", meta = (ClampMin = "0.0"))
	float TalentPauseMergeWindow = 5.f;

	/**
	 * Music that keeps playing during the talent pause (a normal pause still stops it).
	 * Class names without prefix, subclasses count too - so RTSUnitTemplate needs no
	 * GameCassette module.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Talents")
	TArray<FName> TalentPauseMusicActorClasses = { FName(TEXT("CassetteActor")) };

	/** Distance of the countdown from the top. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Talents")
	float TalentPauseTimerTopPadding = 140.f;

	/** Pause starts (or is already running): show countdown; bOpenTree -> open attribute tree. */
	UFUNCTION(Client, Reliable)
	void Client_BeginTalentPause(float Seconds, bool bOpenTree);

	/** Pause is over: remove countdown and - if the pause opened it - close the tree. */
	UFUNCTION(Client, Reliable)
	void Client_EndTalentPause();

	/** Other pauses that keep the music running (start loadout selection): call BEFORE the game pauses. */
	UFUNCTION(Client, Reliable)
	void Client_SetPauseMusicKeepsPlaying(bool bKeepPlaying);

	/** Server-side after the grant: trigger the pause if the player has something to choose. */
	void MaybeStartTalentPause();

	/**
	 * True while the talent pause waits for this player's choice: the attribute tree cannot be closed then (no
	 * close button, no Tab) - leaving it early left the game paused, blurred and counting down.
	 */
	bool IsTalentPauseHoldingTree() const;

	/** Invests into the team's only open root node. true if it was booked. */
	bool AutoInvestTalentRoot();

	/**
	 * Public so the diagnostic RTS.Talents.Status can check whether the timer
	 * is running at all. That was exactly what could not be seen from outside when no points arrived.
	 */
	FTimerHandle TalentPointTimerHandle;

private:
	/** Retry while the loading screen is still up. */
	FTimerHandle TalentPauseRetryHandle;

	/** First grant already done? (see TalentFirstGrantPoints) */
	bool bTalentFirstGrantDone = false;

	/**
	 * Client-side overlays (talent point toast, warning toast, talent pause countdown, pause music) with their runtime
	 * state - moved into a component on 22.12.2026. Created on first use, not replicated, not part of any Blueprint.
	 */
	UPROPERTY(Transient)
	TObjectPtr<class UTalentPauseOverlayComponent> TalentOverlay;
	class UTalentPauseOverlayComponent* EnsureTalentOverlay();

	// Helper functions for scroll zoom logic
	void HandleScrollZoomIn();
	void HandleScrollZoomOut();

};
