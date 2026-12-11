// Copyright 2022 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.


#include "Controller/PlayerController/ControllerBase.h"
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
#include "Mass/Abilitys/CastingFallBackProcessor.h"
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
			UE_LOG(LogTemp, Log, TEXT("[Cursor] Hardware cursor %s (scale %.2f, wanted %.0f px)."), *RelativePath, Scale, WantedPixels);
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

	// Der Elterntag matcht auch die nummerierten Kinder (Character.CameraUnit.0/.1/...),
	// deshalb HasTag und nicht HasTagExact.
	static const FGameplayTag KameraWurzel =
		FGameplayTag::RequestGameplayTag(FName("Character.CameraUnit"), /*ErrorIfNotFound=*/false);
	if (!KameraWurzel.IsValid() || !Unit->UnitTags.HasTag(KameraWurzel))
	{
		return false; // gar keine CameraUnit -> normale Auswahlregeln, nichts aendert sich
	}

	// Bewusst gegen die ZUGEWIESENE Einheit pruefen statt den Index erneut aus dem Tag zu lesen:
	// die Zuweisung macht der GameMode und schickt sie an genau diesen Controller
	// (ServerSetCameraUnit / ClientSetCameraUnit). So kann die Auswahl nicht von einer zweiten,
	// eigenstaendigen Tag-Auswertung abweichen.
	if (!CameraUnitWithTag)
	{
		return false; // eigene noch nicht zugewiesen (Ladephase) -> nichts sperren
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
	
	if (!RTSGameMode)
	{
		UE_LOG(LogTemp, Warning, TEXT("!!!!!DONT Found GameMode Inside ControllerBase!!!!"));
	}
}

void AControllerBase::Server_EnterSpectate_Implementation(bool bRevealAll)
{
	// Runs on the authority: reach the real GameMode and hand off to its (virtual) EnterSpectate.
	if (ARTSGameModeBase* GM = Cast<ARTSGameModeBase>(GetWorld() ? GetWorld()->GetAuthGameMode() : nullptr))
	{
		GM->EnterSpectate(this, bRevealAll);
	}
}

void AControllerBase::Server_Surrender_Implementation()
{
	// Laeuft auf der Autoritaet. TriggerWinLoseForTeam macht dasselbe, was auch die normale
	// Niederlagepruefung tut - inklusive Spectate-Umschaltung und Ergebnisfenster.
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
 	//UE_LOG(LogTemp, Warning, TEXT("UnitCount: %d"), UnitCount);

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

void AControllerBase::SelectUnit(int Index)
{
	
	if (SelectedUnits[Index] == nullptr) return;
	
	CurrentUnitWidgetIndex = Index;
	HUDBase->DeselectAllUnits();
	HUDBase->SetUnitSelected( SelectedUnits[Index], bIsAi);
	SelectedUnits = HUDBase->SelectedUnits; 

	AExtendedCameraBase* ExtendedCameraBase = Cast<AExtendedCameraBase>(CameraBase);

	if(ExtendedCameraBase && SelectedUnits[0])
	{
		ExtendedCameraBase->UpdateSelectorWidget();
	}
}

void AControllerBase::ReplaceSelectedUnit(AUnitBase* OldUnit, AUnitBase* NewUnit)
{
	if (!IsValid(NewUnit) || !HUDBase) return;

	// OldUnit darf null sein. Beim Bauabschluss ist die Baustelle bereits abgeraeumt, wenn das
	// Gebaeude entsteht - der Aufrufer hat dort vorher gemerkt, dass sie ausgewaehlt war, und
	// buergt damit fuer die Ersetzung. Mit einer gueltigen OldUnit wird hier selbst geprueft,
	// damit nicht jedes fertige Gebaeude irgendwo auf der Karte die Auswahl an sich reisst.
	if (OldUnit)
	{
		if (!HUDBase->SelectedUnits.Contains(OldUnit)) return;
		RemoveUnitFromSelection(OldUnit);
	}

	if (!HUDBase->SelectedUnits.Contains(NewUnit))
	{
		HUDBase->SetUnitSelected(NewUnit);
	}
	SelectedUnits = HUDBase->SelectedUnits;

	if (AExtendedCameraBase* ExtendedCameraBase = Cast<AExtendedCameraBase>(CameraBase))
	{
		ExtendedCameraBase->UpdateSelectorWidget();
	}
}

namespace
{
	/** Does Building stand where the site's build area is, and is it the building that area builds? */
	bool IsBuildingOfSite(const ABuildingBase* Building, const FVector& SiteLocation, const UClass* BuildingClass)
	{
		return Building && BuildingClass && Building->GetClass()->IsChildOf(BuildingClass)
			&& FVector::Dist2D(Building->GetActorLocation(), SiteLocation) < 300.f;
	}
}

void AControllerBase::RememberFinishedConstruction(const AConstructionUnit* Site)
{
	if (!Site || !HUDBase || !IsLocalController() || !HUDBase->SelectedUnits.Contains(Site))
	{
		return;
	}
	// The site's own replicated key, not its WorkArea: that may be gone already (DestroyAfterBuild, a drone site
	// outlives it) or never have reached this client.
	UClass* BuildingClass = Site->GetSiteBuildingClass();
	const FVector Location = Site->GetSiteLocation();
	const double Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
	UE_LOG(LogTemp, Log, TEXT("[SelHandover] site %s left (net %d, work area %d, building class %s) at (%.0f, %.0f)."), *Site->GetName(),
		int32(GetNetMode()), IsValid(Site->WorkArea) ? 1 : 0, *GetNameSafe(BuildingClass), Location.X, Location.Y);
	RemoveUnitFromSelection(const_cast<AConstructionUnit*>(Site));
	if (!BuildingClass)
	{
		return;
	}
	PendingBuildSelections.Add({ Location, BuildingClass, Now });
	// The building may already stand (the server spawned it before the site went, or it replicated first).
	TryResolvePendingBuildSelections();
}

void AControllerBase::OnBuildingAppeared(ABuildingBase* Building)
{
	if (!IsValid(Building) || !HUDBase || !IsLocalController())
	{
		return;
	}
	// The site is still there (a drone site lingers, or the building replicated first): swap it out.
	for (AUnitBase* Selected : TArray<AUnitBase*>(HUDBase->SelectedUnits))
	{
		const AConstructionUnit* Site = Cast<AConstructionUnit>(Selected);
		if (IsValid(Site) && IsBuildingOfSite(Building, Site->GetSiteLocation(), Site->GetSiteBuildingClass()))
		{
			const FVector SiteLocation = Site->GetSiteLocation();
			PendingBuildSelections.RemoveAll([&](const FPendingBuildSelection& P) { return FVector::Dist2D(P.Location, SiteLocation) < 1.f; });
			UE_LOG(LogTemp, Log, TEXT("[SelHandover] %s replaces its selected site %s."), *Building->GetName(), *Site->GetName());
			ReplaceSelectedUnit(const_cast<AConstructionUnit*>(Site), Building);
			return;
		}
	}
	// The site already left the selection when it was removed.
	TryResolvePendingBuildSelections();
}

void AControllerBase::TryResolvePendingBuildSelections()
{
	UWorld* World = GetWorld();
	if (!World || !HUDBase)
	{
		PendingBuildSelections.Reset();
		return;
	}
	const double Now = World->GetTimeSeconds();
	for (int32 i = PendingBuildSelections.Num() - 1; i >= 0; --i)
	{
		const FPendingBuildSelection Pending = PendingBuildSelections[i];
		ABuildingBase* Found = nullptr;
		for (TActorIterator<ABuildingBase> It(World); It && !Found; ++It)
		{
			if (IsValid(*It) && It->GetUnitState() != UnitData::Dead && IsBuildingOfSite(*It, Pending.Location, Pending.BuildingClass.Get()))
			{
				Found = *It;
			}
		}
		if (!Found && Now - Pending.Time <= 15.0)
		{
			continue;
		}
		PendingBuildSelections.RemoveAt(i);
		// Only into an empty selection: what the player selected in the meantime stays.
		const bool bSelect = Found && HUDBase->SelectedUnits.Num() == 0;
		UE_LOG(LogTemp, Log, TEXT("[SelHandover] %s after %.2f s%s."), Found ? *FString::Printf(TEXT("found %s"), *Found->GetName()) : TEXT("no building"),
			Now - Pending.Time, bSelect ? TEXT(" - selected") : (Found ? TEXT(" - selection not empty, left as it is") : TEXT("")));
		if (bSelect)
		{
			ReplaceSelectedUnit(nullptr, Found);
		}
	}
	if (PendingBuildSelections.Num() == 0)
	{
		GetWorldTimerManager().ClearTimer(PendingSelectionTimer);
	}
	else if (!GetWorldTimerManager().IsTimerActive(PendingSelectionTimer))
	{
		GetWorldTimerManager().SetTimer(PendingSelectionTimer, this, &AControllerBase::TryResolvePendingBuildSelections, 0.2f, true);
	}
}

void AControllerBase::RemoveUnitFromSelection(AUnitBase* Unit)
{
	if (!Unit || !HUDBase) return;

	// Stirbt eine BAUSTELLE, waehrend sie ausgewaehlt ist, und steht ihr Gebaeude bereits, dann
	// gehoert die Auswahl auf das Gebaeude. Der Zeiger liegt an der WorkArea (AWorkArea::Building).
	// Hier VOR dem Entfernen lesen - danach kann der Aktor schon abgeraeumt sein.
	AUnitBase* Nachfolger = nullptr;
	if (const AConstructionUnit* Baustelle = Cast<AConstructionUnit>(Unit))
	{
		if (IsValid(Baustelle->WorkArea) && IsValid(Baustelle->WorkArea->Building))
		{
			Nachfolger = Baustelle->WorkArea->Building;
		}
	}

	const int32 UnitIndex = HUDBase->SelectedUnits.Find(Unit);
	HUDBase->SelectedUnits.Remove(Unit);
	HUDBase->SelectedUnitsSet.Remove(Unit);
	SelectedUnits = HUDBase->SelectedUnits;

	if (Nachfolger && UnitIndex != INDEX_NONE && !HUDBase->SelectedUnits.Contains(Nachfolger))
	{
		HUDBase->SetUnitSelected(Nachfolger);
		SelectedUnits = HUDBase->SelectedUnits;
	}

	if (UnitIndex != INDEX_NONE)
	{
		if (UnitIndex < CurrentUnitWidgetIndex)
		{
			CurrentUnitWidgetIndex--;
		}
		else if (UnitIndex == CurrentUnitWidgetIndex)
		{
			CurrentUnitWidgetIndex = HUDBase->SelectedUnits.Num() > 0
				? FMath::Clamp(CurrentUnitWidgetIndex, 0, HUDBase->SelectedUnits.Num() - 1)
				: 0;
		}
	}
}

void AControllerBase::LeftClickAMoveUEPF_Implementation(AUnitBase* Unit, FVector Location)
{
	// Zuschauer duerfen anwaehlen, aber nicht befehlen (siehe IsSpectatorController).
	if (IsSpectatorController()) return;

	if (!Unit) return;

	if (Unit->IsAnyAbilityActive())
	{
		if (Unit->CurrentSnapshot.AbilityClass)
		{
			UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
			if (AbilityCDO && !AbilityCDO->AbilityCanBeCanceled) return;
		}

		CancelCurrentAbility(Unit);
	}
	
	SetUnitState_Replication(Unit,1);
	MoveToLocationUEPathFinding(Unit, Location);
	Unit->SetRdyForTransport(false);
}

void AControllerBase::LeftClickAMove_Implementation(AUnitBase* Unit, FVector Location)
{
	// Zuschauer duerfen anwaehlen, aber nicht befehlen (siehe IsSpectatorController).
	if (IsSpectatorController()) return;

	if (!Unit) return;

	if (Unit->IsAnyAbilityActive())
	{
		if (Unit->CurrentSnapshot.AbilityClass)
		{
			UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
			if (AbilityCDO && !AbilityCDO->AbilityCanBeCanceled) return;
		}

		CancelCurrentAbility(Unit);
	}
	
	SetUnitState_Replication(Unit,1);
	Unit->RunLocationArray.Empty();
	Unit->RunLocationArrayIterator = 0;
	SetRunLocation(Unit, Location);
	Unit->SetRdyForTransport(false);
}


void AControllerBase::LeftClickAttack_Implementation(AUnitBase* Unit, FVector Location, AUnitBase* TargetUnit)
{
	// Zuschauer duerfen anwaehlen, aber nicht befehlen (siehe IsSpectatorController).
	if (IsSpectatorController()) return;

	if (Unit && Unit->UnitState != UnitData::Dead) {
	
		// Das vom Client aufgeloeste Ziel hat Vorrang - siehe den Parameter im Header. Nur wenn
		// keines mitkam, bleibt es bei der alten Spur; die liest hier allerdings den Cursor des
		// Servers und taugt deshalb nur im Einzelspieler oder auf dem Host.
		FHitResult Hit_Pawn;
		if (!TargetUnit)
		{
			GetHitResultUnderCursor(ECollisionChannel::ECC_Pawn, false, Hit_Pawn);
		}

		if (TargetUnit || Hit_Pawn.bBlockingHit)
		{
			AUnitBase* UnitBase = TargetUnit ? TargetUnit : Cast<AUnitBase>(Hit_Pawn.GetActor());
					
			if(UnitBase && !UnitBase->TeamId)
			{
				/// Focus Enemy Units ///
				Unit->UnitToChase = UnitBase;
				Unit->SetRdyForTransport(false);
				SetUnitState_Replication(Unit, 3);
				
			}else if(UseUnrealEnginePathFinding)
			{
					
				if (Unit && Unit->UnitState != UnitData::Dead)
				{
					LeftClickAMoveUEPF(Unit, Location);
				}
					
			}else
			{
				LeftClickAMove(Unit, Location);
			}
		}else if(UseUnrealEnginePathFinding)
		{
			if (Unit &&Unit->UnitState != UnitData::Dead)
			{
				/// A-Move Units ///
				LeftClickAMoveUEPF(Unit, Location);
			}
					
		}
			
	}
}


void AControllerBase::FireAbilityMouseHit_Implementation(AUnitBase* Unit, const FHitResult& InHitResult)
{
	// Zuschauer duerfen anwaehlen, aber nicht befehlen (siehe IsSpectatorController).
	if (IsSpectatorController()) return;

	if (Unit)
	{
		if (AGASUnit* GASUnit = Cast<AGASUnit>(Unit))
		{
			// Use separate throttle for mouse hits to avoid blocking new activations
			if (!IsLocalController() && GetWorld()->GetTimeSeconds() - GASUnit->LastMouseHitRequestTime < GASUnit->AbilityReactivationThrottle)
			{
				return;
			}
			GASUnit->LastMouseHitRequestTime = GetWorld()->GetTimeSeconds();

			// Derselbe Zwang wie beim Zielmarker: bTargetLandscapeOnly zieht den Klickpunkt
			// senkrecht auf das Gelaende. Ohne das zeigt der Marker den Boden, gelandet wird
			// aber auf dem Dach der Einheit, ueber der die Maus stand.
			FHitResult Ziel = InHitResult;
			if (AExtendedControllerBase* ExtPC = Cast<AExtendedControllerBase>(this))
			{
				if (Unit->CurrentSnapshot.AbilityClass)
				{
					if (const UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>())
					{
						FVector AufDemBoden;
						if (AbilityCDO->bTargetLandscapeOnly && ExtPC->SnapPointToLandscape(InHitResult.Location, AufDemBoden))
						{
							Ziel.Location = AufDemBoden;
							Ziel.ImpactPoint = AufDemBoden;
						}
					}
				}
			}
			GASUnit->FireMouseHitAbility(Ziel);
		}
	}
}

void AControllerBase::LeftClickSelect_Implementation()
{
	FHitResult Hit_IPoint;
	GetHitResultUnderCursor(ECollisionChannel::ECC_Visibility, false, Hit_IPoint);

	bool Deselect = true;
	for (int32 i = 0; i < SelectedUnits.Num(); i++)
	{
		if(SelectedUnits[i])
		{
			if (SelectedUnits[i]->IsAnyAbilityActive())
			{
				if (AGASUnit* GASUnit = Cast<AGASUnit>(SelectedUnits[i]))
				{
					// Client-side throttle to ensure consistency between host and client
					if (GetWorld()->GetTimeSeconds() - GASUnit->LastMouseHitRequestTime < GASUnit->AbilityReactivationThrottle)
					{
						Deselect = false;
						continue;
					}
					GASUnit->LastMouseHitRequestTime = GetWorld()->GetTimeSeconds();
				}
				FireAbilityMouseHit(SelectedUnits[i], Hit_IPoint);
				Deselect = false;
			}else
			{
				SelectedUnits[i]->SetDeselected();
			}
		}
	}

	if (Deselect)
		SelectedUnits.Empty();

}

namespace
{
	// At least one ability on the unit's first page can be used (same key gate the ability buttons and
	// the keyboard use - bDisabled, disable/enable keys, extension unlocks).
	bool HasEnabledDefaultAbility(const AUnitBase* Unit)
	{
		if (!Unit)
		{
			return false;
		}
		for (const TSubclassOf<UGameplayAbilityBase>& AbilityClass : Unit->DefaultAbilities)
		{
			const UGameplayAbilityBase* CDO = AbilityClass ? AbilityClass->GetDefaultObject<UGameplayAbilityBase>() : nullptr;
			if (CDO && UGameplayAbilityBase::IsAbilityKeyGateOpenForUnit(CDO, Unit))
			{
				return true;
			}
		}
		return false;
	}
}

int AControllerBase::GetHighestPriorityWidgetIndex()
{
	// Which unit's ability page is shown after a NEW selection. Units whose abilities are all disabled
	// (e.g. VoltRunner while its Mine is locked) only come second: the page goes to a unit the player can
	// actually use (e.g. Vector / Multishot). Scrolling there by hand still works - this only runs on a
	// selection change, never after a manual switch. If no unit has a usable ability, the old rule applies.
	int32 BestIndex = 0;
	int32 MaxAbilities = -1;
	int32 BestEnabledIndex = INDEX_NONE;
	int32 MaxEnabledAbilities = -1;

	for (int32 i = 0; i < SelectedUnits.Num(); i++)
	{
		if (!SelectedUnits[i] || SelectedUnits[i]->IsWorker) continue;
		// If this is the special CameraUnitWithTag, return immediately
		if (SelectedUnits[i] == CameraUnitWithTag)
		{
			return i;
		}

		// Calculate total number of abilities
		int32 TotalAbilities = 0;
		TotalAbilities += SelectedUnits[i]->DefaultAbilities.Num();
		TotalAbilities += SelectedUnits[i]->SecondAbilities.Num();
		TotalAbilities += SelectedUnits[i]->ThirdAbilities.Num();
		TotalAbilities += SelectedUnits[i]->FourthAbilities.Num();

		// Update BestIndex if this unit has more abilities
		// (or if equal, pick the last one among them)
		if (TotalAbilities >= MaxAbilities)
		{
			BestIndex = i;
			MaxAbilities = TotalAbilities;
		}
		if (TotalAbilities >= MaxEnabledAbilities && HasEnabledDefaultAbility(SelectedUnits[i]))
		{
			BestEnabledIndex = i;
			MaxEnabledAbilities = TotalAbilities;
		}
	}

	return BestEnabledIndex != INDEX_NONE ? BestEnabledIndex : BestIndex;
}


void AControllerBase::SetWidgets(int Index)
{
	if (!HUDBase->SelectedUnits.Num()) return;
	
	SelectedUnits = HUDBase->SelectedUnits;

	AExtendedCameraBase* ExtendedCameraBase = Cast<AExtendedCameraBase>(CameraBase);
	
	if (SelectedUnits.IsValidIndex(Index) && SelectedUnits.Num() && SelectedUnits[Index] && ExtendedCameraBase) {
	
		AUnitBase* UnitBase = Cast<AUnitBase>(SelectedUnits[Index]);
		
		if(UnitBase)
		{
			CurrentUnitWidgetIndex = Index;
			ExtendedCameraBase->SetUserWidget(UnitBase);
			ExtendedCameraBase->SetSelectorWidget(Index, UnitBase);
			return;
		}
	}
	
	ExtendedCameraBase->SetUserWidget(nullptr);
	
}

void AControllerBase::SetRunLocation_Implementation(AUnitBase* Unit, const FVector& DestinationLocation)
{
	Unit->SetRunLocation(DestinationLocation);
}

void AControllerBase::MoveToLocationUEPathFinding_Implementation(AUnitBase* Unit, const FVector& DestinationLocation)
{
	
	if(!HasAuthority())
	{
		return;
	}
	
	if (!Unit)
	{
		return;
	}


	// Enable avoidance on the movement component
	UCharacterMovementComponent* MovementComp = Unit->GetCharacterMovement();

	if (!MovementComp)
	{
		return;
	}

	

	// Check if we have a valid AI controller for the unit
	AAIController* AIController = Cast<AAIController>(Unit->GetController());
	if (!AIController)
	{
		return;
	}

	// Check if we have a valid navigation system
	UNavigationSystemV1* NavSystem = UNavigationSystemV1::GetCurrent(GetWorld());
	if (!NavSystem)
	{
		return;
	}

	// Workaround because avoidance is not working.
	// Do a LineTrace to the Destination. If the Linetrace hits a Pawn then:
	// Start a Timer which executes the rest of the code NavPath + MoveRequest in 3 Seconds.
	// Calc a new Calculation 90° to the Location of the Destionation
	// and Execute the Rest of the Code with the Calculated Location
	
		
	SetRunLocation(Unit, DestinationLocation);
	Unit->UEPathfindingUsed = true;
	Unit->SetUEPathfinding = true;
	// Move the unit to the destination location using the navigation system
	/*
	FAIMoveRequest MoveRequest;
	MoveRequest.SetGoalLocation(DestinationLocation);
	MoveRequest.SetAcceptanceRadius(5.0f); // Set an acceptance radius for reaching the destination
	MoveRequest.SetUsePathfinding(true); // Ensure pathfinding is used
	MoveRequest.SetCanStrafe(false); // Example setting, adjust as needed
	MoveRequest.SetAllowPartialPath(false); // Example setting, adjust as needed


	FNavPathSharedPtr NavPath;
	
	AIController->MoveTo(MoveRequest, &NavPath);
	
	if(NavPath)
	{
		FNavMeshPath* NavMeshPath = NavPath->CastPath<FNavMeshPath>();
		if (NavMeshPath)
		{
			NavMeshPath->OffsetFromCorners(UEPathfindingCornerOffset);
		}
	}
	*/
}

void AControllerBase::SetUnitState_Multi_Implementation(AUnitBase* Unit, int State)
{
	if(Unit)
		switch (State)
		{
	case 0:
		Unit->SetUnitState(UnitData::Idle);
			break;

	case 1:
		Unit->SetUnitState(UnitData::Run);
			break;

	case 2:
		Unit->SetUnitState(UnitData::Attack);
			break;
		
	case 3:
		Unit->SetUnitState(UnitData::Chase);
			break;
			// ... other cases

	default:
		// Handle invalid state
			break;
		}
}

void AControllerBase::SetUnitState_Replication_Implementation(AUnitBase* Unit, int State)
{

	if(Unit)
	switch (State)
	{
	case 0:
		Unit->SetUnitState(UnitData::Idle);
		break;

	case 1:
		Unit->SetUnitState(UnitData::Run);
		break;

	case 2:
		Unit->SetUnitState(UnitData::Attack);
		break;
		
	case 3:
		Unit->SetUnitState(UnitData::Chase);
		break;
		// ... other cases

		default:
			// Handle invalid state
			break;
	}
}

void AControllerBase::SetToggleUnitDetection_Implementation(AUnitBase* Unit, bool State)
{
	Unit->SetToggleUnitDetection(State);
	//Unit->UnitsToChase.Empty();
	//Unit->UnitToChase = nullptr;
}
void AControllerBase::RightClickRunShift_Implementation(AUnitBase* Unit, FVector Location)
{
	if (!Unit) return;

	if (Unit->IsAnyAbilityActive())
	{
		if (Unit->CurrentSnapshot.AbilityClass)
		{
			UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
			if (AbilityCDO && !AbilityCDO->AbilityCanBeCanceled) return;
		}
		CancelCurrentAbility(Unit);
	}

	// Queue waypoint via Mass fragment for Mass units
	if (Unit->bIsMassUnit)
	{
		if (UMassEntitySubsystem* MassSubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>())
		{
			FMassEntityManager& EntityManager = MassSubsystem->GetMutableEntityManager();
			const FMassEntityHandle EHandle = Unit->MassActorBindingComponent ? Unit->MassActorBindingComponent->GetMassEntityHandle() : FMassEntityHandle();
			if (EntityManager.IsEntityValid(EHandle))
			{
				if (FMassUnitPathFragment* PathFrag = EntityManager.GetFragmentDataPtr<FMassUnitPathFragment>(EHandle))
				{
					if (PathFrag->Waypoints.Num() < 10)
					{
						PathFrag->Waypoints.Add(Location);
						PathFrag->bIgnoreEnemiesDuringPath = true;
						PathFrag->bAttackMoveDuringPath = false;
						PathFrag->bAttackToggled = false;
						EntityManager.Defer().RemoveTag<FMassStateDetectTag>(EHandle);
						UE_LOG(LogTemp, Warning, TEXT("[RightClickRunShift] Appended WP=%s (Total=%d) for %s. (IgnoreEnemies=1)"), *Location.ToString(), PathFrag->Waypoints.Num(), *GetNameSafe(Unit));
					}
					else
					{
						UE_LOG(LogTemp, Warning, TEXT("[RightClickRunShift] Path limit reached (10) for %s. Ignoring waypoint."), *GetNameSafe(Unit));
					}
				}
			}
		}
		// Ensure state switches to Run (batch will set MoveTarget for first point if needed)
		SetUnitState_Replication(Unit, 1);
		Unit->SetToggleUnitDetection(false);
		return;
	}

	// Fallback for non-mass units: keep legacy immediate run behavior
	SetRunLocation(Unit, Location);
	Unit->UEPathfindingUsed = false;
	SetUnitState_Replication(Unit, 1);
	Unit->SetToggleUnitDetection(false);
}

void AControllerBase::RightClickRunUEPF_Implementation(AUnitBase* Unit, FVector Location, bool CancelAbility)
{
	// Zuschauer duerfen anwaehlen, aber nicht befehlen (siehe IsSpectatorController).
	if (IsSpectatorController()) return;

	if (!Unit) return;
	
	if (Unit->IsAnyAbilityActive())
	{
		if (Unit->CurrentSnapshot.AbilityClass)
		{
			UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
			if (AbilityCDO && !AbilityCDO->AbilityCanBeCanceled) return;
		}

		if (CancelAbility) CancelCurrentAbility(Unit);
	}
	
	MoveToLocationUEPathFinding(Unit, Location);
	SetUnitState_Replication(Unit, 1);
	SetToggleUnitDetection(Unit, false);
	Unit->SetRdyForTransport(false);
}

void AControllerBase::RightClickRunDijkstraPF_Implementation(AUnitBase* Unit, FVector Location, int Counter)
{
	// Zuschauer duerfen anwaehlen, aber nicht befehlen (siehe IsSpectatorController).
	if (IsSpectatorController()) return;


	if (!Unit) return;

	if (Unit->IsAnyAbilityActive())
	{
		if (Unit->CurrentSnapshot.AbilityClass)
		{
			UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
			if (AbilityCDO && !AbilityCDO->AbilityCanBeCanceled) return;
		}

		CancelCurrentAbility(Unit);
	}
	
	TArray<FPathPoint> PathPoints;

	FVector UnitLocation = Unit->GetMassActorLocation();
	
	if(Unit->GetUnitState() != UnitData::Run)
		Unit->SetWalkSpeed(0.f);

	Unit->UEPathfindingUsed = false;
	SetUnitState_Replication(Unit,1);
	Unit->RunLocationArray.Empty();
	Unit->RunLocationArrayIterator = 0;
	SetRunLocation(Unit, Location);
	Unit->SetToggleUnitDetection(false);
	Unit->SetRdyForTransport(false);

	float Range = FVector::Dist(UnitLocation, Location);
 
	if(!HUDBase->DisablePathFindingOnFriendly && Range >= HUDBase->RangeThreshold && !HUDBase->IsLocationInNoPathFindingAreas(Location))
		SetRunLocationUseDijkstra(Location, UnitLocation, SelectedUnits, PathPoints, Counter);
}

AWaypoint* AControllerBase::CreateAWaypoint(FVector NewWPLocation, AUnitBase* OwnerUnit)
{
	UWorld* World = GetWorld();


	if (World && WaypointClass && OwnerUnit)
	{
		// Ist schon ein Wegpunkt da, wird er VERSETZT statt ein zweiter erzeugt.
		//
		// Jedes Versetzen des Sammelpunkts am Gebaeude legte bisher einen neuen Wegpunkt an; die
		// alten blieben als unsichtbarer Muell in der Welt stehen und zogen weiterhin Einheiten an,
		// die noch auf sie zeigten. Nur wenn sich MEHRERE Einheiten denselben Wegpunkt teilen, waere
		// das Verschieben ein Eingriff bei den anderen - dann bleibt es beim Neuanlegen.
		if (AWaypoint* Vorhanden = OwnerUnit->NextWaypoint)
		{
			if (IsValid(Vorhanden) && Vorhanden->GetAssignedUnitCount() <= 1)
			{
				Vorhanden->SetActorLocation(NewWPLocation);
				// Erneut zuweisen: das haelt die Buchfuehrung des Wegpunkts konsistent, falls der
				// Aufrufer den Zeiger zwischendurch getauscht hat.
				OwnerUnit->SetWaypoint(Vorhanden);
				return Vorhanden;
			}
		}

		// Define the spawn parameters
		FActorSpawnParameters SpawnParams;
		SpawnParams.Owner = this;
		SpawnParams.Instigator = GetInstigator();

		// Use deferred spawning to set TeamId before replication and BeginPlay
		AWaypoint* NewWaypoint = World->SpawnActorDeferred<AWaypoint>(
			WaypointClass,
			FTransform(FRotator::ZeroRotator, NewWPLocation),
			this,
			GetInstigator(),
			ESpawnActorCollisionHandlingMethod::AlwaysSpawn
		);

		if (NewWaypoint)
		{
			// Assign the team ID from the owning unit (building or construction site)
			NewWaypoint->TeamId = OwnerUnit->TeamId;

			// Finish spawning
			NewWaypoint->FinishSpawning(FTransform(FRotator::ZeroRotator, NewWPLocation));

			// Assign the new waypoint to the unit. SetWaypoint registers AddAssignedUnit for
			// buildings (preserving the old behavior) and does a raw assign for construction
			// sites, so a transient site never lingers in the waypoint's AssignedUnits set
			// across the build handoff.
			OwnerUnit->SetWaypoint(NewWaypoint);
			return NewWaypoint;
		}
	}

	return nullptr;
}

void AControllerBase::UnregisterWaypointFromBuilding(ABuildingBase* Building)
{
	if (Building && Building->NextWaypoint)
	{
		AWaypoint* WP = Building->NextWaypoint;
		WP->RemoveAssignedUnit(Building);
		if (HasAuthority() && WP->GetAssignedUnitCount() <= 0)
		{
			WP->Destroy(true, true);
		}
		Building->NextWaypoint = nullptr;
	}
}


void AControllerBase::SetBuildingWaypoint(FVector NewWPLocation, AUnitBase* Unit, AWaypoint*& BuildingWaypoint, bool& PlayWaypointSound, bool& Success)
{
	Success = false;

	if (!Unit) return;

	// --- Construction sites (AConstructionUnit): a rally waypoint gated on the finished
	// building's HasWaypoint, mirrored onto the WorkArea so the build-complete handoff
	// (HandleSpawnBuildingRequest) passes it to the finished building. ---
	if (Unit->bIsConstructionUnit)
	{
		PlayWaypointSound = false;
		AConstructionUnit* Site = Cast<AConstructionUnit>(Unit);
		if (!Site || !Site->WorkArea || !Site->WorkArea->BuildingClass) return;

		const ABuildingBase* BuildingCDO = Site->WorkArea->BuildingClass->GetDefaultObject<ABuildingBase>();
		if (!BuildingCDO || !BuildingCDO->HasWaypoint)
		{
			// Consume the click like the building !HasWaypoint case (no waypoint created).
			Success = true;
			return;
		}

		PlayWaypointSound = true;
		Success = true;

		if (HasAuthority())
		{
			NewWPLocation.Z += RelocateWaypointZOffset;

			// One independent rally waypoint per site (no cross-site sharing, no AddAssignedUnit),
			// so the transient site never keeps the waypoint alive after the build handoff.
			if (IsValid(Site->NextWaypoint))
			{
				Site->NextWaypoint->SetActorLocation(NewWPLocation);
			}
			else
			{
				CreateAWaypoint(NewWPLocation, Site);
			}

			// Mirror onto the WorkArea so the finished building inherits this waypoint.
			Site->WorkArea->NextWaypoint = Site->NextWaypoint;

			Multi_SetBuildingWaypoint(NewWPLocation, Unit, Site->NextWaypoint, PlayWaypointSound);
		}
		return;
	}

	// OPTIMIZATION: Use flag instead of Cast
	if (!Unit->bIsBuilding) return;

	ABuildingBase* BuildingBase = static_cast<ABuildingBase*>(Unit);
	
	PlayWaypointSound = false;
	if (BuildingBase->CanMove) return;
	if (!BuildingBase->HasWaypoint)
	{
		Success = true;
		return;
	}
	
	PlayWaypointSound = true;
	Success = true;
	
	if (HasAuthority())
	{
		NewWPLocation.Z += RelocateWaypointZOffset;
		
		// BuildingWaypoint ist ein AUSGABEparameter, kein Zwischenspeicher: Server_SetBuildingWaypoint
		// uebergibt bei JEDEM Klick nullptr. Der alte Zweig "!BuildingWaypoint && ungleich NextWaypoint"
		// traf damit immer zu, zerstoerte ueber UnregisterWaypointFromBuilding den vorhandenen Wegpunkt
		// und legte einen neuen an - bei jedem einzelnen Klick. Nur die Sammelfahrt
		// (Server_Batch_SetBuildingWaypoints) reicht hier absichtlich einen gemeinsamen Wegpunkt durch.
		if (!BuildingWaypoint)
		{
			// Eigener, mit niemandem geteilter Wegpunkt: versetzen.
			if (IsValid(BuildingBase->NextWaypoint) && BuildingBase->NextWaypoint->GetAssignedUnitCount() <= 1)
			{
				BuildingBase->NextWaypoint->SetActorLocation(NewWPLocation);
				BuildingWaypoint = BuildingBase->NextWaypoint;
			}
			else
			{
				// Geteilt oder gar keiner da - dann darf er nicht verschoben werden.
				if (BuildingBase->NextWaypoint) UnregisterWaypointFromBuilding(BuildingBase);

				BuildingWaypoint = CreateAWaypoint(NewWPLocation, BuildingBase);
			}
		}
		else if (BuildingWaypoint != BuildingBase->NextWaypoint)
		{
			if (BuildingBase->NextWaypoint) UnregisterWaypointFromBuilding(BuildingBase);

			BuildingBase->NextWaypoint = BuildingWaypoint;
			BuildingWaypoint->AddAssignedUnit(BuildingBase);
		}
		else
		{
			BuildingBase->NextWaypoint->SetActorLocation(NewWPLocation);
		}
					
		Multi_SetBuildingWaypoint(NewWPLocation, Unit, BuildingWaypoint, PlayWaypointSound);
	}
}

void AControllerBase::Multi_SetBuildingWaypoint_Implementation(FVector NewWPLocation, AUnitBase* Unit, AWaypoint* BuildingWaypoint, bool bPlaySound)
{
	if (!HasAuthority())
	{
		// Applies to finished buildings and construction sites alike. SetWaypoint registers
		// AddAssignedUnit only for buildings; construction sites get a raw assign.
		if (Unit && (Unit->bIsBuilding || Unit->bIsConstructionUnit))
		{
			Unit->SetWaypoint(BuildingWaypoint);
			if (IsValid(Unit->NextWaypoint))
			{
				Unit->NextWaypoint->SetActorLocation(NewWPLocation);
			}
		}
	}
}

void AControllerBase::Server_SetBuildingWaypoint_Implementation(FVector NewWPLocation, AUnitBase* Unit)
{
	AWaypoint* TempWaypoint = nullptr;
	bool TempPlaySound = false;
	bool bSuccess = false;
	SetBuildingWaypoint(NewWPLocation, Unit, TempWaypoint, TempPlaySound, bSuccess);
}

void AControllerBase::Server_Batch_SetBuildingWaypoints_Implementation(const TArray<FVector>& NewWPLocations, const TArray<AUnitBase*>& Units)
{
	AWaypoint* SharedWaypoint = nullptr;
	bool TempPlaySound = false;
	bool bSuccess = false;
	for (int32 i = 0; i < Units.Num(); ++i)
	{
		if (Units.IsValidIndex(i) && NewWPLocations.IsValidIndex(i))
		{
			SetBuildingWaypoint(NewWPLocations[i], Units[i], SharedWaypoint, TempPlaySound, bSuccess);
		}
	}
}



void AControllerBase::CycleGridFormationShape()
{
	if (FormationCycleShapes.Num() == 0)
	{
		return;
	}

	// Find where we currently are in the cycle. A shape that was picked in the details panel but
	// left out of FormationCycleShapes reports INDEX_NONE, and we then start the cycle at entry 0
	// rather than doing nothing.
	const int32 CurrentIndex = FormationCycleShapes.IndexOfByKey(GridFormationShape);
	const int32 NextIndex = (CurrentIndex == INDEX_NONE) ? 0 : (CurrentIndex + 1) % FormationCycleShapes.Num();

	SetGridFormationShape(FormationCycleShapes[NextIndex]);
}

void AControllerBase::SetGridFormationShape(EGridShape NewShape)
{
	if (GridFormationShape == NewShape)
	{
		return;
	}

	GridFormationShape = NewShape;

	// The slot offsets are cached per selection and only rebuilt when the selection changes,
	// so without this the shape swap would not show up until the player re-selected.
	ForceFormationRecalculation();

	// Single notification point for every source of a shape change, so the picker widget's
	// highlight can never drift from the hotkey.
	OnGridFormationShapeChanged.Broadcast(NewShape);

	// Keep the server's copy in step for its off-navmesh re-solve (see the header).
	if (!HasAuthority())
	{
		Server_SetGridFormationShape(NewShape);
	}
}

void AControllerBase::Server_SetGridFormationShape_Implementation(EGridShape NewShape)
{
	// Set directly rather than going through SetGridFormationShape, which would RPC back.
	GridFormationShape = NewShape;
	ForceFormationRecalculation();
	OnGridFormationShapeChanged.Broadcast(NewShape);
}

FText AControllerBase::GetGridFormationShapeText() const
{
	if (const UEnum* EnumPtr = StaticEnum<EGridShape>())
	{
		return EnumPtr->GetDisplayNameTextByValue(static_cast<int64>(GridFormationShape));
	}
	return FText::GetEmpty();
}

int32 AControllerBase::ComputeGridSize(int32 NumUnits) const
{
	switch (GridFormationShape)
	{
	case EGridShape::VerticalLine:
		return 1; // Single column
	case EGridShape::Square:
	case EGridShape::Staggered:
	default:
		// Circle/HalfCircle/Triangle never route through the grid path (see ComputeSlotOffsets),
		// but BuildCostMatrix still calls this, so keep returning a valid non-zero divisor.
		return FMath::Max(1, FMath::CeilToInt(FMath::Sqrt(static_cast<float>(FMath::Max(NumUnits, 1)))));
	}
}

FVector AControllerBase::CalculateGridOffset(int32 Row, int32 Col) const
{
	switch (GridFormationShape)
	{
	case EGridShape::Staggered:
		{
			const float XOffset = (Row % 2 == 0) 
				? Col * GridSpacing
				: Col * GridSpacing + GridSpacing * 0.5f;
			return FVector(XOffset, Row * GridSpacing, 0.f);
		}
            
	case EGridShape::VerticalLine:
		return FVector(0.f, Row * GridSpacing, 0.f);
            
	case EGridShape::Square:
	default:
		return FVector(Col * GridSpacing, Row * GridSpacing, 0.f);
	}
}

void AControllerBase::DrawCircleAtLocation(UWorld* World, const FVector& Location, FColor CircleColor)
{
	if (HUDBase)
	{
		HUDBase->AddClickIndicator(Location, CircleColor);
	}
}

#define COLLISION_NAVMODIFIER ECC_GameTraceChannel1
static TAutoConsoleVariable<int32> CVarRTS_TraceRunComplex(
	TEXT("RTS.TraceRunComplex"),
	0,
	TEXT("Bodenspur des Bewegungsbefehls gegen die KOMPLEXE Kollision fuehren (1) oder die einfache (0). ")
	TEXT("Die komplexe Stufe kostete gemessen ein Vielfaches; 0 ist die Vorgabe."),
	ECVF_Default);

void AControllerBase::UpdateTraceIgnoreList()
{
	UWorld* Welt = GetWorld();
	if (!Welt)
	{
		return;
	}

	const uint64 Bild = GFrameCounter;
	if (TraceIgnoreListFrame == Bild && TraceIgnoredActors.Num() > 0)
	{
		return;   // In diesem Bild schon gebaut.
	}

	TraceIgnoredActors.Reset();
	for (TActorIterator<AWorkArea> It(Welt); It; ++It)
	{
		TraceIgnoredActors.Add(*It);
	}

	// Die Einheiten stehen BEWUSST NICHT mehr drin.
	//
	// Die Spur laeuft ueber LineTraceSingleByObjectType mit ausschliesslich ECC_WorldStatic.
	// Einheiten tragen ECC_Pawn (AUnitBase-Konstruktor), koennen von dieser Abfrage also gar
	// nicht getroffen werden - sie zu ignorieren war wirkungslos und trotzdem teuer: jede
	// einzelne Spur musste ihre Trefferkandidaten gegen alle 510 Eintraege pruefen, und die
	// Spur laeuft einmal JE EINHEIT. Gemessen am 17.09.2026 auf LevelSix mit 510 Einheiten:
	// 212-248 ms allein fuer die Bodenspuren eines einzigen Rechtsklicks, gegenueber 1-2 ms
	// fuer die Gitterberechnung und 0,5 ms fuer alles Uebrige.
	TraceIgnoreListFrame = Bild;
}

FVector AControllerBase::TraceRunLocation(FVector RunLocation, bool& HitNavModifier)
{
    // Setup trace start and end positions. A 2000-unit trace (1000 up, 1000 down) is robust.
    FVector TraceStart = RunLocation + FVector(0, 0, 1000.0f);
    FVector TraceEnd = RunLocation - FVector(0, 0, 1000.0f);

    // --- SETUP FOR OBJECT QUERY ---
    // This is the core change. We specify WHICH KINDS of objects we want to hit.
    FCollisionObjectQueryParams ObjectQueryParams;
    ObjectQueryParams.AddObjectTypesToQuery(ECC_WorldStatic);          // For Landscape, static meshes, etc.
   // ObjectQueryParams.AddObjectTypesToQuery(COLLISION_NAVMODIFIER);   // For our custom NavModifier volumes.
    // ---

    FCollisionQueryParams QueryParams;
    // Ueber eine CVar schaltbar, weil der Unterschied nur auf dem Landscape auffaellt: die
    // komplexe Kollision ist dort die hochaufgeloeste Heightfield-Stufe und kostet ein
    // Vielfaches der einfachen. Vorgabe aus - siehe die Messung in UpdateTraceIgnoreList().
    QueryParams.bTraceComplex = (CVarRTS_TraceRunComplex.GetValueOnAnyThread() != 0);

    // Die Liste wird hoechstens einmal je Bild gebaut - siehe UpdateTraceIgnoreList().
    // Vorher standen hier zwei TActorIterator-Schleifen, die bei jedem der 510 Aufrufe eines
    // Rechtsklicks die komplette Aktorliste der Welt durchliefen.
    UpdateTraceIgnoreList();
    QueryParams.AddIgnoredActors(TraceIgnoredActors);

    FHitResult HitResult;

    // Perform the trace using LineTraceSingleByObject with our combined object query.
    if (GetWorld()->LineTraceSingleByObjectType(HitResult, TraceStart, TraceEnd, ObjectQueryParams, QueryParams))
    {
        // The trace hit something. Set the location to the impact point.
        RunLocation = HitResult.ImpactPoint;

        // Now, we must identify WHAT we hit.
        ANavModifierVolume* NavModifierVolume = Cast<ANavModifierVolume>(HitResult.GetActor());
        if (NavModifierVolume)
        {
           // SUCCESS: We hit our specific volume.
           //UE_LOG(LogTemp, Warning, TEXT("TraceRunLocation successfully hit a NavModifierVolume: %s"), *NavModifierVolume->GetName());
           HitNavModifier = true;
        }
        else
        {
           // The cast failed, so it must be a WorldStatic object (Landscape, etc.).
           //UE_LOG(LogTemp, Log, TEXT("TraceRunLocation hit a WorldStatic object: %s"), *HitResult.GetActor()->GetName());
           HitNavModifier = false;
        }

        // Optional: Draw a debug line to see the successful trace
        //DrawDebugLine(GetWorld(), TraceStart, HitResult.ImpactPoint, FColor::Green, false, 4.0f, 0, 1.0f);
    }
    else
    {
        // The trace hit nothing (e.g., traced into an empty sky or pit).
        // The original RunLocation is returned, and HitNavModifier is false.
        HitNavModifier = false;
        //UE_LOG(LogTemp, Warning, TEXT("TraceRunLocation failed to hit any valid object."));

        // Optional: Draw a debug line to see the failed trace
        //DrawDebugLine(GetWorld(), TraceStart, TraceEnd, FColor::Red, false, 4.0f, 0, 1.0f);
    }

    return RunLocation;
}

bool AControllerBase::IsLocationInDirtyArea(const FVector& Location) const
{
	UWorld* World = GetWorld();
	if (!World) return false;

	const UNavigationSystemV1* NavSys = FNavigationSystem::GetCurrent<UNavigationSystemV1>(World);
	if (!NavSys) return false;

	FNavLocation NavLoc;
	if (!NavSys->ProjectPointToNavigation(Location, NavLoc, FVector(10.f, 10.f, 100.f)))
	{
		return false; // separate "not on navmesh" handling lives at call sites
	}

	const ANavigationData* NavData = NavSys->GetNavDataForProps(FNavAgentProperties());
	const ARecastNavMesh* Recast = Cast<ARecastNavMesh>(NavData);
	if (!Recast)
	{
		return false;
	}

	const uint32 PolyAreaID = Recast->GetPolyAreaID(NavLoc.NodeRef);
	const UClass* PolyAreaClass = Recast->GetAreaClass(PolyAreaID);
	return PolyAreaClass && PolyAreaClass->IsChildOf(UNavArea_Obstacle::StaticClass());
}

/*
FVector AControllerBase::TraceRunLocation(FVector RunLocation, bool& HitNavModifier)
{
	// Setup trace start and end positions (adjust as needed).
	FVector TraceStart = RunLocation + FVector(0, 0, 1000);
	FVector TraceEnd = RunLocation - FVector(0, 0, 1000);

	FCollisionQueryParams QueryParams;
	
	// Add all AWorkArea actors to the ignore list.
	for (TActorIterator<AWorkArea> It(GetWorld()); It; ++It)
	{
		QueryParams.AddIgnoredActor(*It);
	}

	// Add all AUnitBase actors to the ignore list.
	for (TActorIterator<AUnitBase> It(GetWorld()); It; ++It)
	{
		QueryParams.AddIgnoredActor(*It);
	}

	FHitResult HitResult;
	QueryParams.bTraceComplex = true;
	
	if (GetWorld()->LineTraceSingleByChannel(HitResult, TraceStart, TraceEnd, ECC_Visibility, QueryParams))
	{
		// Set NewWPLocation to the impact point from the trace.
		RunLocation = HitResult.ImpactPoint;

		ANavModifierVolume* NavModifierVolume = Cast<ANavModifierVolume>(HitResult.GetActor());
		if (NavModifierVolume)
		{
			UE_LOG(LogTemp, Warning, TEXT("Successfully hit a NavModifierVolume"));
			HitNavModifier = true;
		}
		else
		{
			UE_LOG(LogTemp, Warning, TEXT("Hit actor is not a NavModifierVolume"));
			HitNavModifier = false;
		}
	}

	return RunLocation;
}
*/

void AControllerBase::RunUnitsAndSetWaypoints(FHitResult Hit)
{
	int32 NumUnits = SelectedUnits.Num();
	//int32 GridSize = FMath::CeilToInt(FMath::Sqrt((float)NumUnits));
	const int32 GridSize = ComputeGridSize(NumUnits);
	AWaypoint* BWaypoint = nullptr;

	bool PlayWaypointSound = false;
	bool PlayRunSound = false;
	
	TArray<AUnitBase*> BuildingUnits;
	TArray<FVector>    BuildingLocs;

	for (int32 i = 0; i < SelectedUnits.Num(); i++) {
		if (SelectedUnits[i] != CameraUnitWithTag)
		if (SelectedUnits[i] && SelectedUnits[i]->UnitState != UnitData::Dead) {
			
			//FVector RunLocation = Hit.Location + FVector(i / 2 * 100, i % 2 * 100, 0.f);
			int32 Row = i / GridSize;     // Row index
			int32 Col = i % GridSize;     // Column index

			//FVector RunLocation = Hit.Location + FVector(Col * 100, Row * 100, 0.f);  // Adjust x and y positions equally for a square grid
			FVector RunLocation = Hit.Location + CalculateGridOffset(Row, Col);

			bool HitNavModifier;
			RunLocation = TraceRunLocation(RunLocation, HitNavModifier);
			if (HitNavModifier) continue;
			// If dirty, adjust to nearest projected non-dirty point instead of skipping
			// if (IsLocationInDirtyArea(RunLocation))
			{
				if (UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(GetWorld()))
				{
					FNavLocation CenterNav;
					bool bOnNav = NavSys->ProjectPointToNavigation(RunLocation, CenterNav, FVector(600.f, 600.f, 5000.f));
					bool bAdjusted = false;
					if (bOnNav)
					{
						static const float Radii[] = {150.f, 300.f, 600.f, 900.f};
						static const int32 Slices = 12;
						for (float R : Radii)
						{
							for (int32 s = 0; s < Slices; ++s)
							{
								const float Angle = (2 * PI) * (float(s) / float(Slices));
								const FVector Candidate = RunLocation + FVector(FMath::Cos(Angle), FMath::Sin(Angle), 0.f) * R;
								FNavLocation CandNav;
								if (NavSys->ProjectPointToNavigation(Candidate, CandNav, FVector(600.f, 600.f, 5000.f)))
								{
									// Accept first projected candidate that is not marked as obstacle area
									const ANavigationData* NavData = NavSys->GetNavDataForProps(FNavAgentProperties());
									if (const ARecastNavMesh* Recast = Cast<ARecastNavMesh>(NavData))
									{
										const uint32 AreaID = Recast->GetPolyAreaID(CandNav.NodeRef);
										const UClass* AreaClass = Recast->GetAreaClass(AreaID);
										if (!(AreaClass && AreaClass->IsChildOf(UNavArea_Obstacle::StaticClass())))
										{
											RunLocation = CandNav.Location;
											bAdjusted = true;
											break;
										}
									}
								}
							}
							if (bAdjusted == false)
							{
								continue; // give up this slot
							}
						}
					}
					else
					{
						continue; // cannot project at all
					}
				}
			}
			
			ABuildingBase* BuildingBase = (SelectedUnits[i] && SelectedUnits[i]->bIsBuilding) ? static_cast<ABuildingBase*>(SelectedUnits[i]) : nullptr;
			if (BuildingBase && !BuildingBase->CanMove)
			{
				BuildingUnits.Add(SelectedUnits[i]);
				BuildingLocs.Add(RunLocation);
				if (BuildingBase->HasWaypoint) PlayWaypointSound = true;
			}
			else if (IsShiftPressed) {
				DrawCircleAtLocation(GetWorld(), RunLocation, FColor::Green);
				RightClickRunShift(SelectedUnits[i], RunLocation); // _Implementation
				PlayRunSound = true;
			}else if(UseUnrealEnginePathFinding)
			{
				DrawCircleAtLocation(GetWorld(), RunLocation, FColor::Green);
				RightClickRunUEPF(SelectedUnits[i], RunLocation, true); // _Implementation
				PlayRunSound = true;
			}
			else {
				DrawCircleAtLocation(GetWorld(), RunLocation, FColor::Green);
				RightClickRunDijkstraPF(SelectedUnits[i], RunLocation, i); // _Implementation
				PlayRunSound = true;
			}
		}
	}

	if (BuildingUnits.Num() > 0)
	{
		Server_Batch_SetBuildingWaypoints(BuildingLocs, BuildingUnits);
	}

	if (WaypointSound && PlayWaypointSound)
	{
		UGameplayStatics::PlaySound2D(this, WaypointSound, GetSoundMultiplier());
	}

	if (RunSound && PlayRunSound)
	{
		const float CurrentTime = GetWorld()->GetTimeSeconds();
		if (CurrentTime - LastRunSoundTime >= RunSoundDelayTime) // Check if 3 seconds have passed
		{
			UGameplayStatics::PlaySound2D(this, RunSound, GetSoundMultiplier());
			LastRunSoundTime = CurrentTime; // Update the timestamp
		}
	}
}

void AControllerBase::SetRunLocationUseDijkstra(FVector HitLocation, FVector UnitLocation, TArray <AUnitBase*> Units, TArray<FPathPoint>& PathPoints, int i)
{
	HUDBase->SetNextDijkstraTo(Units, HitLocation);
	FHitResult LineHit;
	FVector LineEndLocation = FVector(HitLocation.X, HitLocation.Y, HitLocation.Z+10.f);
	GetWorld()->LineTraceSingleByChannel(LineHit, UnitLocation, LineEndLocation, HUDBase->TraceChannelProperty, HUDBase->QueryParams);
	
	float ZDistance_B = abs(Units[i]->Next_DijkstraPMatrixes.CenterPoint.Z - HitLocation.Z);
		
	if(LineHit.bBlockingHit && Units[i]->Next_DijkstraPMatrixes.Matrix.Num())
	{
		if(i == 0 && HUDBase->UseDijkstraOnlyOnFirstUnit)
		{
			if(ZDistance_B > 150.f) HUDBase->SetDijkstraWithClosestZDistance(Units[i], HitLocation.Z);
			PathPoints = HUDBase->GetPathReUseDijkstra( Units[i]->Next_DijkstraPMatrixes.Matrix, HitLocation, UnitLocation);
		}

		if(!HUDBase->UseDijkstraOnlyOnFirstUnit)
		{
			if(ZDistance_B > 150.f) HUDBase->SetDijkstraWithClosestZDistance(Units[i], HitLocation.Z);
			PathPoints = HUDBase->GetPathReUseDijkstra( Units[i]->Next_DijkstraPMatrixes.Matrix, HitLocation, UnitLocation);
		}
					
		if(PathPoints.Num())
		{
			SetRunLocation(Units[i], PathPoints[0].Point + FVector(i / 2 * 50, i % 2 * 50, 0.f));		
			for(int k = 1; k < PathPoints.Num(); k++)
			{
				Units[i]->RunLocationArray.Add(PathPoints[k].Point);
			}
						
			Units[i]->RunLocationArray.Add(HitLocation + FVector(i / 2 * 50, i % 2 * 50, 0.f));
		}
	}
}

void AControllerBase::SetRunLocationUseDijkstraForAI(FVector HitLocation, FVector UnitLocation, TArray <AUnitBase*> Units, TArray<FPathPoint>& PathPoints, int i)
{
	FHitResult LineHit;
	FVector LineEndLocation = FVector(HitLocation.X, HitLocation.Y, HitLocation.Z+10.f);
	GetWorld()->LineTraceSingleByChannel(LineHit, UnitLocation, LineEndLocation, HUDBase->TraceChannelProperty, HUDBase->QueryParams);
		
	if(LineHit.bBlockingHit && Units[i]->Next_DijkstraPMatrixes.Matrix.Num())
	{
		
		PathPoints = HUDBase->GetPathReUseDijkstra( Units[i]->Next_DijkstraPMatrixes.Matrix, HitLocation, UnitLocation);
					
		if(PathPoints.Num())
		{
			SetRunLocation(Units[i], PathPoints[0].Point);			
			for(int k = 1; k < PathPoints.Num(); k++)
			{
				Units[i]->RunLocationArray.Add(PathPoints[k].Point);
			}
						
			Units[i]->RunLocationArray.Add(HitLocation);
			Units[i]->FollowPath = true;
		}
	}else
	{
		Units[i]->FollowPath = false;
	}
}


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


void AControllerBase::StrgPressed() {
	IsCtrlPressed = true;
}

void AControllerBase::StrgReleased() {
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


void AControllerBase::SpawnMissileRain(int TeamId, FVector Location) // FVector TargetLocation
{
	if (!MissileRainClass) return;

		FTransform Transform;
		Transform.SetLocation(Location);
		Transform.SetRotation(FQuat(FRotator::ZeroRotator)); // FRotator::ZeroRotator

		
		const auto MyMissileRain = Cast<AMissileRain>
							(UGameplayStatics::BeginDeferredActorSpawnFromClass
							(this, MissileRainClass, Transform,  ESpawnActorCollisionHandlingMethod::AlwaysSpawn));

	if (MyMissileRain != nullptr)
	{
			MyMissileRain->TeamId = TeamId;

			UGameplayStatics::FinishSpawningActor(MyMissileRain, Transform);
	}
	
}

AEffectArea* AControllerBase::SpawnEffectArea(int TeamId, FVector Location, FVector Scale, TSubclassOf<class AEffectArea> EAClass, AUnitBase* ActorToLockOn)
{
	if (!EAClass) return nullptr;
	
	FQuat VisualRotationOffset = FQuat::Identity;
	FVector AreaSpawnLocation = Location;

	UWorld* World = GetWorld();
	if (World)
	{
		FHitResult HitResult;
		FVector TraceStart = Location + FVector(0, 0, 1000);
		FVector TraceEnd = Location - FVector(0, 0, 1000);
		FCollisionQueryParams TraceParams(SCENE_QUERY_STAT(EffectAreaTrace), true);

		if (World->LineTraceSingleByChannel(HitResult, TraceStart, TraceEnd, ECC_WorldStatic, TraceParams))
		{
			AreaSpawnLocation.Z = HitResult.ImpactPoint.Z;
			VisualRotationOffset = AEffectArea::CalculateGroundRotationOffset(HitResult.ImpactNormal, FVector::ForwardVector);
		}
	}

	FTransform Transform;
	Transform.SetLocation(AreaSpawnLocation);
	Transform.SetRotation(FQuat::Identity);

		
	const auto MyEffectArea = Cast<AEffectArea>
						(UGameplayStatics::BeginDeferredActorSpawnFromClass
						(this, EAClass, Transform,  ESpawnActorCollisionHandlingMethod::AlwaysSpawn));
	
	if (MyEffectArea != nullptr)
	{
		MyEffectArea->TeamId = TeamId;
		MyEffectArea->VisualRotationOffset = VisualRotationOffset;

		if(ActorToLockOn)
		{
			MyEffectArea->AttachToComponent(ActorToLockOn->GetMesh(), FAttachmentTransformRules::SnapToTargetNotIncludingScale, FName("rootSocket"));
		}
		
		UGameplayStatics::FinishSpawningActor(MyEffectArea, Transform);
	}
	
	return MyEffectArea;
}

void AControllerBase::DeQueAbility_Implementation(AUnitBase* UnitBase, int ButtonIndex)
{
	UnitBase->DequeueAbility(ButtonIndex);
}

void AControllerBase::CancelCurrentAbility_Implementation(AUnitBase* UnitBase)
{
    // Indicator Cleanup (Server-side)
    if (AExtendedControllerBase* ExtPC = Cast<AExtendedControllerBase>(this))
    {
        if (AGASUnit* GASUnit = Cast<AGASUnit>(UnitBase))
        {
            if (GASUnit->CurrentSnapshot.AbilityClass)
            {
                UGameplayAbilityBase* AbilityCDO = GASUnit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
                if (AbilityCDO && AbilityCDO->AbilityIndicatorClass)
                {
                    ExtPC->HandleAbilityIndicatorEnd(UnitBase);
                }
            }
        }
    }

    // Mass-specific cleanup
    if (AMassUnitBase* MassUnit = Cast<AMassUnitBase>(UnitBase))
    {
        FMassEntityManager* EntityManager;
        FMassEntityHandle EntityHandle;
        if (MassUnit->GetMassEntityData(EntityManager, EntityHandle))
        {
            // Remove the fallback tag first, so the watchdog doesn't interfere
            EntityManager->Defer().RemoveTag<FMassCastingFallbackTag>(EntityHandle);
        }
        
        // Use SwitchEntityTagByState to correctly swap all mass tags (Casting -> Idle)
        MassUnit->SwitchEntityTagByState(UnitData::Idle, MassUnit->UnitStatePlaceholder);
    }
    else
    {
        // Fallback for non-mass units
        UnitBase->SetUnitState(UnitData::Idle);
    }

	UnitBase->UnitControlTimer = 0;
	UnitBase->CancelCurrentAbility();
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
	// Fallback: Wenn das Bit für das eigene Team fehlt, setzen wir die Maske 
	// auf NUR das eigene Team zurück, statt Bits zu akkumulieren (verhindert z.B. 6 | 16 = 22).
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