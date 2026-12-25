// Copyright 2022 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.


#include "Controller/PlayerController/ControllerBase.h"
#include "Core/RTSLog.h"
#include "Controller/Input/RTSKeyBindings.h"
#include "UnrealClient.h"
#include "NavigationSystem.h" // Include this for navigation functions
#include "Controller/PlayerController/CameraControllerBase.h"
#include "Core/UnitData.h"
#include "AIController.h"
#include "EngineUtils.h"
#include "Landscape.h"
#include "NavModifierVolume.h"
#include "Actors/EffectArea.h"
#include "Actors/MissileRain.h"
#include "Actors/UnitSpawnPlatform.h"
#include "Characters/Camera/ExtendedCameraBase.h"
#include "Characters/Unit/BuildingBase.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "Actors/WorkArea.h"
#include "Actors/Waypoint.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "Kismet/GameplayStatics.h"
#include "Navigation/PathFollowingComponent.h"
#include "Net/UnrealNetwork.h"
#include "NavMesh/NavMeshPath.h"
#include "Components/SkeletalMeshComponent.h"
#include "GameModes/ResourceGameMode.h"
#include "System/StoryTriggerQueueSubsystem.h"
#include "Engine/GameInstance.h"
#include "NavAreas/NavArea_Obstacle.h"
#include "NavMesh/RecastNavMesh.h"
#include "NavFilters/NavigationQueryFilter.h"
#include "AI/Navigation/NavQueryFilter.h"
#include "System/PlayerTeamSubsystem.h"
#include "MassEntitySubsystem.h"
#include "Mass/UnitMassTag.h"
#include "Mass/Abilities/CastingFallBackProcessor.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Controller/PlayerController/ExtendedControllerBase.h"
#include "GAS/GameplayAbilityBase.h"
#include "Characters/Unit/GASUnit.h"
#include "Widgets/RTSMouseCursorWidget.h"
#include "Blueprint/UserWidget.h"
#include "Engine/GameViewportClient.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"

// The material cursor is a Slate widget drawn into the frame - it trails the real mouse by the whole render latency.
// A hardware cursor (Windows draws it) has none. 1 = use Content/Slate/Cursors/<cursor asset name>.png where it exists.
static TAutoConsoleVariable<int32> CVarHardwareCursor(TEXT("rts.cursor.hardware"), 1,
	TEXT("1 = hardware mouse cursor from Content/Slate/Cursors/<CursorMaterial or CursorIcon name>.png (no lag), 0 = the software widget cursor."));


AControllerBase::AControllerBase() {
	bShowMouseCursor = true;
	DefaultMouseCursor = EMouseCursor::Crosshairs;
	bEnableClickEvents = true;
	bEnableMouseOverEvents = true;

	// Default to the built-in software cursor widget so a Material/Icon works with no companion asset.
	MouseCursorWidgetClass = URTSMouseCursorWidget::StaticClass();
}

void AControllerBase::ApplyCustomMouseCursor()
{
	// The cursor is purely local: nothing to do on a dedicated server or for remote proxies.
	if (!IsLocalController())
	{
		return;
	}

	// Keep the active cursor slot in sync with the widget we register.
	DefaultMouseCursor = MouseCursorType;
	CurrentMouseCursor = MouseCursorType;
	bShowMouseCursor = true;

	// Nothing configured -> keep the engine default cursor (crosshair).
	if (!CursorMaterial && !CursorIcon)
	{
		return;
	}

	// The same picture as a hardware cursor, if it was exported next to the content (name of the material or icon;
	// "@1.5x" / "@2x" files are picked by the monitor's DPI). Centred like the widget cursor.
	// Viewport resizes (window mode, resolution change) re-apply the cursor at the new scale.
	if (!ViewportResizedHandle.IsValid())
	{
		ViewportResizedHandle = FViewport::ViewportResizedEvent.AddUObject(this, &AControllerBase::HandleViewportResized);
	}
	const float Scale = GetEffectiveCursorScale();
	LastAppliedCursorScale = Scale;

	if (CVarHardwareCursor.GetValueOnGameThread() > 0)
	{
		const FString CursorName = CursorMaterial ? CursorMaterial->GetName() : CursorIcon->GetName();
		const FString BasePath = FString::Printf(TEXT("Slate/Cursors/%s"), *CursorName);
		auto Exists = [](const FString& Relative)
		{
			return IFileManager::Get().FileExists(*(FPaths::ProjectContentDir() / Relative + TEXT(".png")));
		};

		// Sized variants <Name>_<px>.png: the one closest to the wanted pixel size. Without them the
		// unsuffixed file (and the engine's own "@1.5x"/"@2x" pick by monitor DPI) as before.
		FString RelativePath = BasePath;
		const float WantedPixels = HardwareCursorBasePixels * Scale;
		static const int32 SizedVariants[] = { 32, 48, 64, 80, 96, 128, 160, 192 };
		float BestError = TNumericLimits<float>::Max();
		for (const int32 Pixels : SizedVariants)
		{
			const FString Candidate = FString::Printf(TEXT("%s_%d"), *BasePath, Pixels);
			const float Error = FMath::Abs(static_cast<float>(Pixels) - WantedPixels);
			if (Error < BestError && Exists(Candidate))
			{
				BestError = Error;
				RelativePath = Candidate;
			}
		}

		UGameViewportClient* ViewportClient = GetWorld() ? GetWorld()->GetGameViewport() : nullptr;
		if (ViewportClient && Exists(RelativePath)
			&& ViewportClient->SetHardwareCursor(MouseCursorType, FName(*RelativePath), FVector2D(0.5f, 0.5f)))
		{
			return;
		}
	}

	if (!MouseCursorWidgetClass)
	{
		MouseCursorWidgetClass = URTSMouseCursorWidget::StaticClass();
	}

	if (!MouseCursorWidgetInstance)
	{
		MouseCursorWidgetInstance = CreateWidget<URTSMouseCursorWidget>(this, MouseCursorWidgetClass);
	}
	if (MouseCursorWidgetInstance)
	{
		MouseCursorWidgetInstance->SetCursorImage(CursorMaterial, CursorIcon, CursorSize * Scale);
		SetMouseCursorWidget(MouseCursorType, MouseCursorWidgetInstance);
	}
}



float AControllerBase::GetEffectiveCursorScale() const
{
	float Scale = 1.f;
	if (CursorReferenceHeight > 0.f)
	{
		int32 SizeX = 0;
		int32 SizeY = 0;
		GetViewportSize(SizeX, SizeY);
		if (SizeY > 0)
		{
			Scale = FMath::Max(1.f, static_cast<float>(SizeY) / CursorReferenceHeight);
		}
	}
	if (const URTSKeyBindingSubsystem* Settings = URTSKeyBindingSubsystem::Get(this))
	{
		Scale *= Settings->GetCursorScale();
	}
	return Scale;
}

void AControllerBase::HandleViewportResized(FViewport* Viewport, uint32 /*Unused*/)
{
	if (!IsLocalController())
	{
		return;
	}
	if (!FMath::IsNearlyEqual(GetEffectiveCursorScale(), LastAppliedCursorScale, 0.01f))
	{
		ApplyCustomMouseCursor();
	}
}

void AControllerBase::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (ViewportResizedHandle.IsValid())
	{
		FViewport::ViewportResizedEvent.Remove(ViewportResizedHandle);
		ViewportResizedHandle.Reset();
	}
	Super::EndPlay(EndPlayReason);
}

bool AControllerBase::IsForeignCameraUnit(const AUnitBase* Unit) const
{
	if (!Unit)
	{
		return false;
	}

	// The parent tag also matches the numbered children (Character.CameraUnit.0/.1/...),
	// hence HasTag and not HasTagExact.
	static const FGameplayTag CameraRoot =
		FGameplayTag::RequestGameplayTag(FName("Character.CameraUnit"), /*ErrorIfNotFound=*/false);
	if (!CameraRoot.IsValid() || !Unit->UnitTags.HasTag(CameraRoot))
	{
		return false; // no CameraUnit at all -> normal selection rules, nothing changes
	}

	// Deliberately check against the ASSIGNED unit instead of reading the index from the tag again:
	// the GameMode makes the assignment and sends it to exactly this controller
	// (ServerSetCameraUnit / ClientSetCameraUnit). So the selection cannot deviate from a second,
	// independent tag evaluation.
	if (!CameraUnitWithTag)
	{
		return false; // own one not assigned yet (loading phase) -> block nothing
	}

	return CameraUnitWithTag != Unit;
}

void AControllerBase::BeginPlay() {

	Super::BeginPlay();

	ApplyCustomMouseCursor();

	InitCameraHUDGameMode();
	ToggleUnitCountDisplay(ShowUnitCount);
	LastRunSoundTime = 0.f;

	if (HasAuthority())
	{
		if (UPlayerTeamSubsystem* TeamSubsystem = GetGameInstance()->GetSubsystem<UPlayerTeamSubsystem>())
		{
			AlliedTeamsMask = TeamSubsystem->GetAlliedTeamsMask(SelectableTeamId);
		}
	}
}
void AControllerBase::InitCameraHUDGameMode()
{
	CameraBase = Cast<ACameraBase>(GetPawn());
	HUDBase = Cast<APathProviderHUD>(GetHUD());
	if (HUDBase && CameraBase)
	{
		if (HUDBase->StopLoading)
		{
			CameraBase->DeSpawnLoadingWidget();
		}
	}
	
	RTSGameMode = Cast<ARTSGameModeBase>(GetWorld()->GetAuthGameMode());

	/*
	AExtendedCameraBase* ExtendedCameraBase = Cast<AExtendedCameraBase>(GetPawn());
	if (ExtendedCameraBase)
		ExtendedCameraBase->SetupResourceWidget();
	*/
	
}

void AControllerBase::Server_EnterSpectate_Implementation(bool bRevealAll)
{
	// Runs on the authority: reach the real GameMode and hand off to its (virtual) EnterSpectate.
	bIsSpectating = true;
	ForceNetUpdate();
	if (ARTSGameModeBase* GM = Cast<ARTSGameModeBase>(GetWorld() ? GetWorld()->GetAuthGameMode() : nullptr))
	{
		GM->EnterSpectate(this, bRevealAll);
	}
}

void AControllerBase::Server_Surrender_Implementation()
{
	// Runs on the authority. TriggerWinLoseForTeam does the same as the normal
	// defeat check - including switching to spectate and the result window.
	if (ARTSGameModeBase* GM = Cast<ARTSGameModeBase>(GetWorld() ? GetWorld()->GetAuthGameMode() : nullptr))
	{
		// Surrender shows the window at once, not after the level's LoseDelay (user 03.12.2026).
		GM->bNextWinLoseImmediate = true;
		GM->TriggerWinLoseForTeam(SelectableTeamId, false);
		GM->bNextWinLoseImmediate = false;
	}
}

void AControllerBase::ToggleUnitCountDisplay(bool bEnable)
{
	if (bEnable)
	{
		// Start the timer to call DisplayFPS every 2 seconds
		GetWorldTimerManager().SetTimer(FPSTimerHandle, this, &AControllerBase::DisplayUnitCount, 2.0f, true);
	}
	else
	{
		// Stop the timer if it's running
		GetWorldTimerManager().ClearTimer(FPSTimerHandle);
	}
}

float AControllerBase::GetSoundMultiplier() const
{
	float Multiplier = SoundMultiplier;
	if (UGameInstance* GI = GetGameInstance())
	{
		if (UStoryTriggerQueueSubsystem* Queue = GI->GetSubsystem<UStoryTriggerQueueSubsystem>())
		{
			Multiplier *= Queue->GetGlobalSoundMultiplier() * Queue->GetDefaultSoundVolume();
		}
	}
	return Multiplier;
}

void AControllerBase::DisplayUnitCount()
{
	
	if (RTSGameMode)
	{
		int UnitCount = RTSGameMode->AllUnits.Num();
 	//UE_LOG(LogRTSController, Warning, TEXT("UnitCount: %d"), UnitCount);

		        // Display the message on screen:
                if (GEngine)
                {
                    // The first parameter (-1) creates a new message key.
                    // The second parameter (5.f) is the duration in seconds that the message stays on screen.
                    // The third parameter defines the text color.
                    // The last parameter is the message string, formatted to include the unit count.
                    GEngine->AddOnScreenDebugMessage(-1, 5.f, FColor::Yellow, FString::Printf(TEXT("UnitCount: %d"), UnitCount));
                }
	}

}

void AControllerBase::GetLifetimeReplicatedProps(TArray< FLifetimeProperty > & OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);

	DOREPLIFETIME(AControllerBase, CameraBase);
	DOREPLIFETIME(AControllerBase, bRTSPlayerInitialized);
	DOREPLIFETIME(AControllerBase, UseUnrealEnginePathFinding);
	DOREPLIFETIME(AControllerBase, MissileRainClass);
	DOREPLIFETIME(AControllerBase, EffectAreaClass);
	DOREPLIFETIME(AControllerBase, IsShiftPressed);
	DOREPLIFETIME(AControllerBase, AttackToggled);
	DOREPLIFETIME(AControllerBase, IsCtrlPressed);
	DOREPLIFETIME(AControllerBase, IsSpacePressed);
	DOREPLIFETIME(AControllerBase, AltIsPressed);
	DOREPLIFETIME(AControllerBase, LeftClickIsPressed);
	DOREPLIFETIME(AControllerBase, LockCameraToUnit);
	DOREPLIFETIME(AControllerBase, AIsPressedState);
	DOREPLIFETIME(AControllerBase, DIsPressedState);
	DOREPLIFETIME(AControllerBase, WIsPressedState);
	DOREPLIFETIME(AControllerBase, SIsPressedState);
	DOREPLIFETIME(AControllerBase, MiddleMouseIsPressed);
	DOREPLIFETIME(AControllerBase, SelectableTeamId);
	DOREPLIFETIME(AControllerBase, bIsSpectating);
	DOREPLIFETIME(AControllerBase, AlliedTeamsMask);
	DOREPLIFETIME(AControllerBase, UEPathfindingCornerOffset); // Added for Build
}

void AControllerBase::SetupInputComponent() {

	Super::SetupInputComponent();

}


void AControllerBase::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);


	if(HUDBase)
	if((HUDBase->CreatedGridAndDijkstra || HUDBase->StopLoading) && CameraBase)
	{
		CameraBase->BlockControls = false;
		CameraBase->DeSpawnLoadingWidget();
	}

	if(HUDBase) SelectedUnitCount = HUDBase->SelectedUnits.Num();
	
	TArray<FPathPoint> PathPoints;

	if(HUDBase && !HUDBase->DisablePathFindingOnEnemy)
	for (int32 i = 0; i < HUDBase->EnemyUnitBases.Num(); i++)
		if( HUDBase->EnemyUnitBases[i] && !HUDBase->EnemyUnitBases[i]->TeamId &&  HUDBase->EnemyUnitBases[i]->DijkstraSetPath)
		{
			SetRunLocationUseDijkstraForAI(HUDBase->EnemyUnitBases[i]->DijkstraEndPoint, HUDBase->EnemyUnitBases[i]->DijkstraStartPoint, HUDBase->EnemyUnitBases, PathPoints, i);
			HUDBase->EnemyUnitBases[i]->DijkstraSetPath = false;
		}

	
}

void AControllerBase::ShiftPressed()
{
	IsShiftPressed = true;
	// Mirror the local input up to the server so server-authoritative reads of IsShiftPressed
	// (e.g. shift-chained WorkArea placement) are correct for remote clients, not only the host.
	if (!HasAuthority())
	{
		Server_SetShiftPressed(true);
	}
}

void AControllerBase::ShiftReleased()
{
	IsShiftPressed = false;
	if (!HasAuthority())
	{
		Server_SetShiftPressed(false);
	}
}

void AControllerBase::Server_SetShiftPressed_Implementation(bool bPressed)
{
	IsShiftPressed = bPressed;
}

void AControllerBase::DrawCircleAtLocation(UWorld* World, const FVector& Location, FColor CircleColor)
{
	if (HUDBase)
	{
		HUDBase->AddClickIndicator(Location, CircleColor);
	}
}

#define COLLISION_NAVMODIFIER ECC_GameTraceChannel1


void AControllerBase::SpacePressed()
{
	IsSpacePressed = true;
}

void AControllerBase::SpaceReleased()
{
	IsSpacePressed = false;
}

void AControllerBase::ToggleUnitDetection_Implementation(AUnitBase* Unit)
{
	/*
	AUnitBase* NewSelection = nullptr;
	for (int32 i = 0; i < RTSGameMode->AllUnits.Num(); i++)
	{
		AUnitBase* Unit = Cast<AUnitBase>(RTSGameMode->AllUnits[i]);
		// Every Controller can Check his own TeamId
		if (Unit && Unit->GetUnitState() != UnitData::Dead && Unit->UnitIndex == UnitIndex)
		{
			NewSelection = Unit;
			break;
		}
	}
	
	if (NewSelection && NewSelection->UnitState != UnitData::Dead)
	{
		if(NewSelection)
			NewSelection->SetToggleUnitDetection(true);
	}*/


	if (Unit && Unit->UnitState != UnitData::Dead)
	{
		if(Unit)
			Unit->SetToggleUnitDetection(true);
	}
}


void AControllerBase::TPressed()
{
	if(!AttackToggled && SelectedUnits.Num() > 0)
	{
		AttackToggled = true;
		for (int32 i = 0; i < SelectedUnits.Num(); i++)
		{
			ToggleUnitDetection(SelectedUnits[i]);
		}
	}
}

void AControllerBase::AReleased()
{

}

void AControllerBase::JumpCamera()
{
	if (CameraBase && IsSpacePressed) //  && (IsCtrlPressed || IsSpacePressed)
	{
		FHitResult Hit;
		GetHitResultUnderCursor(ECollisionChannel::ECC_Visibility, false, Hit);
		CameraBase->JumpCamera(Hit);
	}
}


void AControllerBase::CtrlPressed() {
	IsCtrlPressed = true;
}

void AControllerBase::CtrlReleased() {
	IsCtrlPressed = false;
}

void AControllerBase::ZoomIn()
{
	if (CameraBase && IsCtrlPressed)
	{
		CameraBase->ZoomIn(1.f);
	}
}

void AControllerBase::ZoomOut()
{
	if (CameraBase && IsCtrlPressed)
	{
		CameraBase->ZoomOut(1.f);
	}
}

void AControllerBase::Multi_SetControllerTeamId_Implementation(int Id)
{
	SelectableTeamId = Id;

	if (HasAuthority())
	{
		if (UPlayerTeamSubsystem* TeamSubsystem = GetGameInstance()->GetSubsystem<UPlayerTeamSubsystem>())
		{
			AlliedTeamsMask = TeamSubsystem->GetAlliedTeamsMask(SelectableTeamId);
		}
	}

	OnRep_SelectableTeamId();
}

void AControllerBase::OnRep_AlliedTeamsMask()
{
	// Fallback: Ensure own team bit is set, but avoid accumulation if called manually 
	// or during transitions. Usually server mask already contains this bit.
	if (SelectableTeamId != -1 && (AlliedTeamsMask & (1LL << SelectableTeamId)) == 0)
	{
		AlliedTeamsMask |= (1LL << SelectableTeamId);
	}

	for (TActorIterator<AWaypoint> It(GetWorld()); It; ++It)
	{
		if (*It)
		{
			It->UpdateVisibility();
		}
	}
}

void AControllerBase::OnRep_SelectableTeamId()
{
	// Fallback: if the bit for the own team is missing, we reset the mask
	// to ONLY the own team instead of accumulating bits (prevents e.g. 6 | 16 = 22).
	if (SelectableTeamId != -1 && (AlliedTeamsMask & (1LL << SelectableTeamId)) == 0)
	{
		AlliedTeamsMask = (1LL << SelectableTeamId);
	}

	for (TActorIterator<AWaypoint> It(GetWorld()); It; ++It)
	{
		if (*It)
		{
			It->UpdateVisibility();
		}
	}
	OnTeamIdChanged.Broadcast(SelectableTeamId);
}

void AControllerBase::Multi_SetControllerDefaultWaypoint_Implementation(AWaypoint* Waypoint)
{
	if(Waypoint)
		DefaultWaypoint = Waypoint;
}



void AControllerBase::RemoveUnitToChase_Implementation(AUnitBase* DetectingUnit, AActor* OtherActor)
{

	// Check if the actor is valid, not pending kill, and its low-level memory is okay.
	if (!OtherActor || !OtherActor->IsValidLowLevel() || !IsValid(OtherActor))
	{
		return;
	}
	    
	AUnitBase* Unit = Cast<AUnitBase>(OtherActor);
	
	if (!Unit) return;
	if (!DetectingUnit) return;

	    
	// Remove the unit from the chasing list.
	if (DetectingUnit->UnitsToChase.Contains(Unit))
		DetectingUnit->UnitsToChase.RemoveSingle(Unit);

}