// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.


#include "Controller/PlayerController/CustomControllerBase.h"
#include "Core/RTSLog.h"
#include "GameModes/RTSGameModeBase.h"
#include "System/AbilityTemplateSubsystem.h"
// LUX-ANPASSUNG (16.08.2026): for the narrowly scoped direct control exception in
// CorrectSetUnitMoveTarget_Implementation (shooting while running).
#include "Controller/PlayerController/CameraControllerBase.h"

#include "EngineUtils.h"
#include "Landscape.h"
#include "Core/RTSGround.h"
#include "Characters/Camera/ExtendedCameraBase.h"
#include "AI/RLAgent.h"
#include "MassEntitySubsystem.h"     // Needed for FMassEntityManager, UMassEntitySubsystem
#include "MassNavigationFragments.h"
#include "ProfilingDebugging/CsvProfiler.h" // Needed for the engine's FMassMoveTargetFragment
#include "MassMovementFragments.h"  // Needed for EMassMovementAction, FMassVelocityFragment
#include "MassEntityManager.h"  // For FMassEntityManager::FlushCommands
#include "MassExecutor.h"          // Provides Defer() method context typically
#include "MassCommandBuffer.h"      // Needed for FMassDeferredSetCommand, AddFragmentInstance, PushCommand
#include "MassCommonFragments.h"
#include "Mass/UnitNavigationFragments.h"  // For FUnitNavigationPathFragment reset on client prediction
#include "Core/RTSUnitUtils.h"      // IsEntityUsable - guards the fragment access in RunUnitsAndSetWaypointsMass
#include "MassReplicationFragments.h" // For FMassNetworkIDFragment
#include "Mass/Replication/RTSWorldCacheSubsystem.h" // For MarkSkipMoveForNetID
#include "NavModifierVolume.h"
#include "Actors/FogActor.h"
#include "Engine/World.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/GameViewportClient.h" // UGameViewportClient, for the drag-release focus check
#include "UnrealClient.h"              // FViewport::HasFocus
#include "Mass/Signals/MySignals.h"
#include "Mass/UnitMassTag.h"
#include "Mass/Formation/UnitFormationSubsystem.h"
#include "Actors/MinimapActor.h"
#include "Actors/EffectArea.h"
#include "Characters/Unit/BuildingBase.h"
#include "NavigationSystem.h"
#include "NavFilters/NavigationQueryFilter.h"
#include "NavAreas/NavArea_Null.h"
#include "NavAreas/NavArea_Obstacle.h"
#include "NavMesh/RecastNavMesh.h"
#include "System/PlayerTeamSubsystem.h"
#include "System/LogisticsSubsystem.h"
#include "TimerManager.h"
#include "Templates/Function.h"
#include "GAS/GameplayAbilityBase.h"
#include "AbilitySystemComponent.h"
#include "Characters/Unit/UnitBase.h"
#include "Characters/Unit/SpeakingUnit.h"
#include "System/UnitVisualManager.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "GameplayTagContainer.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "Characters/Unit/GASUnit.h"
#include "Actors/WorkArea.h"
#include "GAS/AttributeSetBase.h"
#include "Blueprint/UserWidget.h"
#include "Framework/Application/SlateApplication.h" // real modifier state for HealStaleModifierFlags
#include "Misc/App.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "HAL/FileManager.h"
#include "Widgets/UnitStatsTooltipWidget.h"
#include "Blueprint/WidgetLayoutLibrary.h"
#include "Blueprint/SlateBlueprintLibrary.h"
#include "Blueprint/GameViewportSubsystem.h"
#include "Widgets/TaggedUnitSelector.h"


void ACustomControllerBase::BeginPlay()
{
	Super::BeginPlay();
	
	// Self-test of abilities when rts.ability.autotest is set. Without the CVar nothing happens.
	StartAbilitySelfTest();

	if (UWorld* World = GetWorld())
	{
		MinimapSearchEndTime = World->GetTimeSeconds() + 10.0f;
	}
}

void ACustomControllerBase::Multi_SetMyTeamUnits_Implementation(const TArray<AActor*>& AllUnits)
{

	if (!IsLocalController()) return;

	if (!HUDBase)
	{
		return;
	}

	// Clear the current selection before filtering again
	HUDBase->DeselectAllUnits();
	int32 FilteredCount = 0;

	if (!bSelectOwnUnitsOnMatchStart)
	{
		SelectedUnits = HUDBase->SelectedUnits;
		return;
	}

	for (int32 i = 0; i < AllUnits.Num(); i++)
	{
		AUnitBase* Unit = Cast<AUnitBase>(AllUnits[i]);
		// !IsForeignCameraUnit: the start selection would otherwise take the CameraUnits of the other players
		// along, because they are in the same team (see AControllerBase::IsForeignCameraUnit).
		if (Unit && Unit->GetUnitState() != UnitData::Dead && Unit->TeamId == SelectableTeamId
			&& !IsForeignCameraUnit(Unit))
		{
			// Add directly to the HUD array, since SetUnitSelected would empty the list
			HUDBase->SelectedUnits.AddUnique(Unit);
			HUDBase->SelectedUnitsSet.Add(Unit);
			Unit->SetSelected();
			FilteredCount++;
		}
	}

	// Synchronize the controller list with the HUD list
	SelectedUnits = HUDBase->SelectedUnits;


	AExtendedCameraBase* Camera = Cast<AExtendedCameraBase>(GetPawn());
	if (Camera)
	{
		Camera->SetupResourceWidget(this);
	}
}

void ACustomControllerBase::Multi_SetCamLocation_Implementation(FVector NewLocation)
{
	//if (!IsLocalController()) return;
	
	AExtendedCameraBase* Camera = Cast<AExtendedCameraBase>(CameraBase);
	if (Camera)
		Camera->SetActorLocation(NewLocation);
}

void ACustomControllerBase::AgentInit_Implementation()
{
	// Only execute for the local controller (Client RPC). Server-spawned AI controllers without owning client will skip here.
	if (!IsLocalController())
	{
		return;
	}

	ARLAgent* Camera = Cast<ARLAgent>(CameraBase);
	if (Camera)
	{
		Camera->AgentInitialization();
	}
	else
	{
	}
}

void ACustomControllerBase::FlushPressedKeys()
{
	// Super cleans up the held ability keys (AExtendedControllerBase::FlushPressedKeys).
	Super::FlushPressedKeys();
	ResetModifierKeyFlags(TEXT("FlushPressedKeys"));
}

void ACustomControllerBase::ResetModifierKeyFlags(const TCHAR* Reason)
{
	if (!IsHumanLocalPlayer())
	{
		return;
	}

	const bool bAnySet = AltIsPressed || IsCtrlPressed || IsShiftPressed || LeftClickIsPressed
		|| (HUDBase && HUDBase->bSelectFriendly);
	if (!bAnySet)
	{
		return;
	}

	WriteSelectionDiag(Reason, TEXT("ResetModifierFlags"));

	AltIsPressed = false;
	IsCtrlPressed = false;
	if (IsShiftPressed)
	{
		// Via ShiftReleased so that the server mirror (Server_SetShiftPressed) follows.
		ShiftReleased();
	}

	// An open left click on focus loss: the release arrives just as little as with Alt.
	// Without this branch bSelectFriendly would stay true and the rectangle selection would rebuild
	// the selection every frame from the old frame - a second form of "selection stuck".
	// LeftClickReleasedMass accesses HUDBase unchecked - without a HUD only clear the flag.
	if (!HUDBase)
	{
		LeftClickIsPressed = false;
	}
	else if (LeftClickIsPressed || HUDBase->bSelectFriendly)
	{
		LeftClickReleasedMass();
	}
}

void ACustomControllerBase::HealStaleModifierFlags(const TCHAR* Where, bool bRequireFocus)
{
	if (!IsHumanLocalPlayer() || !FSlateApplication::IsInitialized() || (bRequireFocus && !FApp::HasFocus()))
	{
		return;
	}

	const FModifierKeysState Mods = FSlateApplication::Get().GetModifierKeys();
	const bool bStaleAlt = AltIsPressed && !Mods.IsAltDown();
	const bool bStaleCtrl = IsCtrlPressed && !Mods.IsControlDown();
	const bool bStaleShift = IsShiftPressed && !Mods.IsShiftDown();
	if (!bStaleAlt && !bStaleCtrl && !bStaleShift)
	{
		return;
	}

	// If this fires, FlushPressedKeys did NOT catch the case - then there is another
	// cause, and the line before it in the CSV shows which key it was.
	WriteSelectionDiag(Where, TEXT("HealStaleModifierFlags"));

	if (bStaleAlt)
	{
		AltIsPressed = false;
	}
	if (bStaleCtrl)
	{
		IsCtrlPressed = false;
	}
	if (bStaleShift)
	{
		ShiftReleased();
	}
}

void ACustomControllerBase::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	if (!IsLocalController() || !bFormationLineDragActive)
	{
		return;
	}

	// A menu or the loading screen taking over mid-gesture must not leave a stuck line.
	if (!CameraBase || CameraBase->BlockControls || CameraBase->TabToggled)
	{
		CancelFormationLineDrag();
		return;
	}

	// A box-select started with the other button rewrites SelectedUnits and deselects the group
	// the line was drawn for. Drop the gesture rather than issue it to whatever got boxed.
	if (HUDBase && HUDBase->bSelectFriendly)
	{
		CancelFormationLineDrag();
		return;
	}

	// Deliberately NOT TraceMouseToGround: the ray against the landscape hits earlier on raised ground,
	// which moves the point towards the camera and shifts the drawn line with the
	// terrain height. The plane at start height keeps the line exactly under the cursor.
	FVector MouseGround;
	if (TraceMouseToHorizontalPlane(FormationLinePlaneZ, MouseGround))
	{
		UpdateFormationLineDrag(MouseGround);
	}

	// UpdateFormationLineDrag cancels the gesture if the selection collapsed.
	if (!bFormationLineDragActive)
	{
		return;
	}

	if (HUDBase)
	{
		TArray<AUnitBase*> PreviewUnits;
		TArray<FVector> PreviewPath;
		TArray<FVector> PreviewSlots;
		if (IsFormationLineDragValid() && BuildFormationLineOrder(PreviewUnits, PreviewPath, PreviewSlots))
		{
			// Exactly what FinishFormationLineDrag will issue - same helper, same inputs.
			HUDBase->UpdateFormationPath(PreviewPath, PreviewSlots);
		}
		else
		{
			// Below the threshold the gesture is still just a click - show nothing yet.
			HUDBase->ClearFormationLine();
		}
	}

	// The right mouse button has no release event in this project: InputTag.RightClick_Released is
	// declared but never registered in AddAllTags, so a BindActionByTag for it would silently never
	// fire. Polling here is what makes the right-drag possible without authoring a new InputAction,
	// an IMC_Controls row, a ControlAsset row and a native-tag registration.
	//
	// This tests the button's LEVEL, not a falling edge. Input is dispatched in PlayerTick, before
	// AActor::Tick, so a press+release inside one frame (an ordinary fast click, or any long frame)
	// would never be observed as "down" and an edge could therefore never fire - the drag would
	// latch forever with a dashed line trailing the cursor. On the level test that case simply ends
	// the gesture on the next tick with Start == End, which IsFormationLineDragValid rejects, so it
	// degrades cleanly to a plain click.
	//
	// The left button is polled too. Its release does call LeftClickReleasedMass, but that path
	// early-returns while BlockControls is set, which would otherwise leave the drag latched.
	const bool bOwningButtonDown = IsInputKeyDown(bFormationLineDragFromRightMouse ? EKeys::RightMouseButton
	                                                                              : EKeys::LeftMouseButton);
	if (bOwningButtonDown)
	{
		return;
	}

	// Alt-Tab / clicking another window makes UGameViewportClient::LostFocus call FlushPressedKeys,
	// which releases every held key. That looks identical to a real release, so without this check
	// switching away mid-drag would COMMIT an order the player never confirmed. Focus is only
	// consulted here, at the moment of release, so a normal drag is unaffected.
	bool bViewportFocused = true;
	if (UWorld* World = GetWorld())
	{
		if (UGameViewportClient* ViewportClient = World->GetGameViewport())
		{
			if (FViewport* Viewport = ViewportClient->Viewport)
			{
				bViewportFocused = Viewport->HasFocus();
			}
		}
	}

	if (!bViewportFocused)
	{
		CancelFormationLineDrag();
		return;
	}

	FinishFormationLineDrag(bFormationLineDragFromRightMouse);
}

void ACustomControllerBase::RequestSetTeam(int32 NewTeamId)
{
	// On the client, we call the server RPC.
	// We don't need to check Role here, as calling a Server RPC from the server
	// will just execute the function locally.
	Server_SetPendingTeam(NewTeamId);
}


void ACustomControllerBase::Server_SetPendingTeam_Implementation(int32 TeamId)
{
	// This code now runs ONLY ON THE SERVER.
	UPlayerTeamSubsystem* TeamSubsystem = GetGameInstance()->GetSubsystem<UPlayerTeamSubsystem>();
	if (TeamSubsystem)
	{
		// Because this is running on the server, it's updating the
		// server's authoritative version of the subsystem.
		TeamSubsystem->SetTeamForPlayer(this, TeamId);
	}

	// Reset Minimap Cache for new team
	CachedMinimapActor = nullptr;
}
