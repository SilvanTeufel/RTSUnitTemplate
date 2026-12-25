// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// ACustomControllerBase: performance tests and diagnostic console helpers (split from CustomControllerBase.cpp, 22.12.2026 - no logic change).

#include "Controller/PlayerController/CustomControllerBase.h"
#include "Core/RTSLog.h"
#include "GameModes/RTSGameModeBase.h"
#include "System/AbilityTemplateSubsystem.h"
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


void ACustomControllerBase::RTSPerfTestFixCamera()
{
	// Force the camera to a fixed viewpoint above the group.
	//
	// PURPOSE: the camera decides how many units are projected, drawn and processed in the
	// selection indicators - i.e. exactly the items measured here.
	// A camera moved or zoomed by hand makes two runs incomparable; exactly that is why
	// the measurements of 17.09.2026 failed (frame time unchanged although the
	// sections together had lost 3.7 ms - the spread was p5 8.8 to p95 23.6 ms).
	ACameraBase* CameraPawn = Cast<ACameraBase>(GetPawn());
	if (!CameraPawn)
	{
		return;
	}

	FVector Center = FVector::ZeroVector;
	int32 Counter = 0;
	for (AUnitBase* U : SelectedUnits)
	{
		if (IsValid(U)) { Center += U->GetActorLocation(); ++Counter; }
	}
	if (Counter == 0)
	{
		return;
	}
	Center /= Counter;

	CameraPawn->SetActorLocation(Center + FVector(0.f, 0.f, RTSPerfTestCameraHeight));
	CameraPawn->CameraDistanceToCharacter = RTSPerfTestCameraDistance;
	if (CameraPawn->SpringArm)
	{
		CameraPawn->SpringArm->TargetArmLength = RTSPerfTestCameraDistance;
		CameraPawn->SpringArm->SetRelativeRotation(CameraPawn->SpringArmRotator);
	}
}

void ACustomControllerBase::RTSPerfSpawn(int32 Count, int32 Id, float Spread)
{
	ARTSGameModeBase* GameMode = Cast<ARTSGameModeBase>(UGameplayStatics::GetGameMode(this));
	if (!GameMode)
	{
		return;
	}

	// Centroid of the existing own units. GetMassActorLocation, not GetActorLocation:
	// under throttling the actor position lags by up to 0.5 s.
	FVector Center = FVector::ZeroVector;
	int32 ExistingUnits = 0;
	for (TActorIterator<AUnitBase> It(GetWorld()); It; ++It)
	{
		AUnitBase* U = *It;
		if (IsValid(U) && U->TeamId == SelectableTeamId && U->GetUnitState() != UnitData::Dead)
		{
			Center += U->GetMassActorLocation();
			++ExistingUnits;
		}
	}
	if (ExistingUnits == 0)
	{
		return;
	}
	Center /= ExistingUnits;

	// WHICH ROW? DON'T GUESS - LOOK IT UP.
	//
	// The first attempt ran with Id 1 and reported "0 von 90 erzeugt": this id does not exist in the
	// spawn tables of this map. Without the success message the run would have been evaluated as
	// "600 units" although it stayed at 510. So the function now looks for the row
	// itself if Id is negative - and in any case writes down which ids exist at all.
	FUnitSpawnParameter SelectedRow;
	bool bRowFound = false;
	FString AvailableIds;

	for (UDataTable* Table : GameMode->UnitSpawnParameters)
	{
		if (!Table) continue;
		for (const FName& RowName : Table->GetRowNames())
		{
			const FUnitSpawnParameter* Row = Table->FindRow<FUnitSpawnParameter>(RowName, TEXT(""));
			if (!Row || !Row->UnitBaseClass) continue;

			AvailableIds += FString::Printf(TEXT("%d "), Row->Id);
			const bool bMatches = (Id < 0) ? true : (Row->Id == Id);
			if (bMatches && !bRowFound)
			{
				SelectedRow = *Row;
				bRowFound = true;
			}
		}
	}

	if (!bRowFound)
	{
		return;
	}

	int32 SpawnedCount = 0;
	for (int32 i = 0; i < Count; ++i)
	{
		// Golden angle: distributes evenly without forming rings or spokes. A
		// random offset would be worse here - the measurement should be repeatable.
		const float Angle = 2.39996323f * i;
		const float Radius = Spread * FMath::Sqrt(float(i + 1) / float(FMath::Max(Count, 1)));
		const FVector Location = Center + FVector(FMath::Cos(Angle) * Radius, FMath::Sin(Angle) * Radius, 0.f);

		// SpawnSingleUnit instead of SpawnSingleUnitFromDataTable: the latter looks up the row every time
		// and additionally attaches the result to the rally point of the nearest building -
		// both unwanted here.
		if (GameMode->SpawnSingleUnit(SelectedRow, Location, nullptr, SelectableTeamId, nullptr))
		{
			++SpawnedCount;
		}
	}

}

void ACustomControllerBase::RTSSelectAllOwn()
{
	if (!HUDBase)
	{
		return;
	}

	HUDBase->DeselectAllUnits();

	int32 SelectedCount = 0;
	for (TActorIterator<AUnitBase> It(GetWorld()); It; ++It)
	{
		AUnitBase* U = *It;
		if (!IsValid(U) || U->GetUnitState() == UnitData::Dead)
		{
			continue;
		}
		if (U->TeamId != SelectableTeamId || IsForeignCameraUnit(U))
		{
			continue;
		}
		HUDBase->SelectedUnits.AddUnique(U);
		HUDBase->SelectedUnitsSet.Add(U);
		U->SetSelected();
		++SelectedCount;
	}
	SelectedUnits = HUDBase->SelectedUnits;

}

static TAutoConsoleVariable<int32> CVarRTS_PerfTestGroups(
	TEXT("RTS.PerfTest.Gruppen"),
	1,
	TEXT("1 = alle Einheiten marschieren gemeinsam zum selben Ziel (Vorgabe). N > 1 = die Auswahl ")
	TEXT("wird in N Gruppen geteilt, N-1 davon bekommen JE EIN EIGENES Ziel sternfoermig um die ")
	TEXT("Mitte, die letzte bleibt stehen.")
	TEXT("")
	TEXT("WOFUER: die Pruefung der Chunk-Tag-Abfrage (RTS.ChunkTags.Verify) meldete 0 Deviations ")
	TEXT("bei 200.000 Vergleichen - aber nur ZWEI Tag-Kombinationen. Das ist kein Wunder, wenn alle ")
	TEXT("Einheiten dasselbe tun: sie haben dann zwangslaeufig dieselben Tags, und ein Fehler in der ")
	TEXT("Annahme 'ein Chunk = ein Archetyp' koennte sich gar nicht zeigen. Mit mehreren Gruppen ")
	TEXT("laufen Marschierende (MassStateRun) und Stehende (Idle/Patrol) GLEICHZEITIG, und die ")
	TEXT("Erkennungs- und Verfolgungstags streuen zusaetzlich. Erst dann hat die Pruefung Aussagekraft."),
	ECVF_Default);

void ACustomControllerBase::RTSPerfTest(float StandSeconds, float MarchSeconds, float Distance)
{
	RTSPerfTestDistance = Distance;
	RTSPerfTestStandSeconds = StandSeconds;
	RTSPerfTestMoveSeconds = MarchSeconds;
	RTSPerfTestStart = FPlatformTime::Seconds();
	RTSPerfTestPhase = 0;
	RTSPerfTestOrderCount = 0;

	RTSSelectAllOwn();
	RTSPerfTestFixCamera();

#if CSV_PROFILER
	// The capture belongs to the test case: starts with it and ends with Phase_Done. Before it ran via
	// "csvprofile frames=N" - but the frame count depends on the frame rate, and a run without a frame cap
	// ended in the middle of the march phase (measured 07.10.2026).
	if (FCsvProfiler::Get() && !FCsvProfiler::Get()->IsCapturing())
	{
		FCsvProfiler::Get()->BeginCapture();
		bRTSPerfTestOwnsCsvCapture = true;
	}
#endif
	CSV_EVENT_GLOBAL(TEXT("Phase_Standing"));

	GetWorldTimerManager().SetTimer(RTSPerfTestTimer, this,
		&ACustomControllerBase::RTSPerfTestTick, 1.0f, true);
}

void ACustomControllerBase::RTSPerfTestTick()
{
	const double Elapsed = FPlatformTime::Seconds() - RTSPerfTestStart;

	// ---- Phase 0: standing -----------------------------------------------------------------
	if (Elapsed < RTSPerfTestStandSeconds)
	{
		return;
	}

	// ---- Phase 2: standing again -----------------------------------------------------------
	if (Elapsed > RTSPerfTestStandSeconds + RTSPerfTestMoveSeconds)
	{
		if (RTSPerfTestPhase != 2)
		{
			RTSPerfTestPhase = 2;
			CSV_EVENT_GLOBAL(TEXT("Phase_StandingAgain"));
		}
		// After another 15 s the test case is done.
		if (Elapsed > RTSPerfTestStandSeconds + RTSPerfTestMoveSeconds + 15.0)
		{
			CSV_EVENT_GLOBAL(TEXT("Phase_Done"));
#if CSV_PROFILER
			if (bRTSPerfTestOwnsCsvCapture && FCsvProfiler::Get() && FCsvProfiler::Get()->IsCapturing())
			{
				FCsvProfiler::Get()->EndCapture();
			}
			bRTSPerfTestOwnsCsvCapture = false;
#endif
			GetWorldTimerManager().ClearTimer(RTSPerfTestTimer);
		}
		return;
	}

	// ---- Phase 1: marching -----------------------------------------------------------------
	if (RTSPerfTestPhase != 1)
	{
		RTSPerfTestPhase = 1;
		CSV_EVENT_GLOBAL(TEXT("Phase_Moving"));
	}

	const double SincePhaseStart = Elapsed - RTSPerfTestStandSeconds;
	const int32 Due = FMath::FloorToInt(SincePhaseStart / RTSPerfTestOrderInterval) + 1;
	if (RTSPerfTestOrderCount >= Due)
	{
		return;   // The next command is not due yet.
	}

	// Set the selection EVERY TIME anew - see the comment at RTSPerfTestTick.
	RTSSelectAllOwn();
	if (SelectedUnits.Num() == 0)
	{
		return;
	}

	FVector Center = FVector::ZeroVector;
	int32 Counter = 0;
	for (AUnitBase* U : SelectedUnits)
	{
		if (IsValid(U)) { Center += U->GetActorLocation(); ++Counter; }
	}
	if (Counter == 0) { return; }
	Center /= Counter;

	// Alternately there and back so the group stays in motion instead of arriving.
	const float Sign = (RTSPerfTestOrderCount % 2 == 0) ? 1.f : -1.f;
	const FVector Target = Center + FVector(RTSPerfTestDistance * Sign,
	                                     RTSPerfTestDistance * Sign * 0.6f, 0.f);

	++RTSPerfTestOrderCount;
	RTSPerfTestFixCamera();
	// Marker per command: the cost of the command itself (formation, creating the group) shows as a spike
	// exactly in this frame and can thus be separated from the ongoing marching load.
	CSV_EVENT_GLOBAL(TEXT("Order"));

	const int32 GroupCount = FMath::Max(1, CVarRTS_PerfTestGroups.GetValueOnGameThread());
	if (GroupCount <= 1)
	{
		RightClickPressedMassMinimap(Target);
		return;
	}

	// Scatter mode - see RTS.PerfTest.GroupCount. The selection is only trimmed temporarily and
	// fully restored at the end; RTSPerfTestTick sets it anew every time anyway.
	TArray<AUnitBase*> AllSelectedUnits = SelectedUnits;
	const int32 PerGroup = FMath::DivideAndRoundUp(AllSelectedUnits.Num(), GroupCount);


	// The LAST group deliberately gets no command - it provides the standing units,
	// without which there would be no Idle tags next to Run tags in the same frame.
	for (int32 g = 0; g < GroupCount - 1; ++g)
	{
		const int32 From = g * PerGroup;
		const int32 To = FMath::Min(From + PerGroup, AllSelectedUnits.Num());
		if (From >= To)
		{
			break;
		}

		SelectedUnits.Reset();
		for (int32 i = From; i < To; ++i)
		{
			if (IsValid(AllSelectedUnits[i]))
			{
				SelectedUnits.Add(AllSelectedUnits[i]);
			}
		}
		if (SelectedUnits.Num() == 0)
		{
			continue;
		}

		const float Angle = (2.f * PI * g) / float(GroupCount - 1);
		const FVector GroupTarget = Center + FVector(
			FMath::Cos(Angle) * RTSPerfTestDistance * Sign,
			FMath::Sin(Angle) * RTSPerfTestDistance * Sign, 0.f);

		RightClickPressedMassMinimap(GroupTarget);
	}

	SelectedUnits = MoveTemp(AllSelectedUnits);
}


// ================================================================================================
// STUCK SELECTION AFTER ALT+TAB (01.10.2026) - see header.
// ================================================================================================

// Selection diagnostics. Writes via FFileHelper because UE_LOG is compiled out in Shipping
// (see AstraHelix.Target.cs). One line per click - clicks are rare, costs nothing
// measurable. Default OFF since 07.10.2026 (Fab delivery); if needed "rts.selection.diag 1".
static TAutoConsoleVariable<int32> CVarSelectionDiag(
	TEXT("rts.selection.diag"),
	0,
	TEXT("1 = jede Linksklick-Auswahl und jedes Zuruecksetzen der Modifikator-Flags nach ")
	TEXT("Saved/SelectionDiag.csv schreiben. 0 = aus."),
	ECVF_Default);

void ACustomControllerBase::WriteSelectionDiag(const TCHAR* Where, const TCHAR* Outcome)
{
	if (CVarSelectionDiag.GetValueOnGameThread() == 0)
	{
		return;
	}

	// Physical key state next to the flags: exactly the difference is the finding.
	bool bAltDown = false, bCtrlDown = false, bShiftDown = false;
	if (FSlateApplication::IsInitialized())
	{
		const FModifierKeysState Mods = FSlateApplication::Get().GetModifierKeys();
		bAltDown = Mods.IsAltDown();
		bCtrlDown = Mods.IsControlDown();
		bShiftDown = Mods.IsShiftDown();
	}

	int32 AimingUnits = 0;
	for (const AUnitBase* U : SelectedUnits)
	{
		if (U && (U->CurrentSnapshot.AbilityClass || U->CurrentDraggedWorkArea))
		{
			++AimingUnits;
		}
	}

	const AExtendedCameraBase* ExtCam = Cast<AExtendedCameraBase>(CameraBase);
	const UWorld* World = GetWorld();

	const FString Line = FString::Printf(
		TEXT("%s;t=%.2f;%s;%s;Focus=%d;BlockControls=%d;TabToggled=%d;TabMode=%d;")
		TEXT("Alt=%d/%d;Ctrl=%d/%d;Shift=%d/%d;LeftClickIsPressed=%d;SelectFriendly=%d;")
		TEXT("AttackToggled=%d;SwapAttackMove=%d;UsedKeyboardAbility=%d;DraggedIndicator=%d;DraggedUnit=%d;")
		TEXT("AimingUnits=%d;HeldAbilityInputs=%d;DeselectOnNextClick=%d;FormationDrag=%d;Selected=%d;HudSelected=%d"),
		*FDateTime::Now().ToString(TEXT("%Y-%m-%d %H:%M:%S")),
		World ? World->GetTimeSeconds() : -1.f,
		Where, Outcome,
		FApp::HasFocus() ? 1 : 0,
		CameraBase ? (CameraBase->BlockControls ? 1 : 0) : -1,
		CameraBase ? (CameraBase->TabToggled ? 1 : 0) : -1,
		ExtCam ? ExtCam->TabMode : -1,
		AltIsPressed ? 1 : 0, bAltDown ? 1 : 0,
		IsCtrlPressed ? 1 : 0, bCtrlDown ? 1 : 0,
		IsShiftPressed ? 1 : 0, bShiftDown ? 1 : 0,
		LeftClickIsPressed ? 1 : 0,
		HUDBase ? (HUDBase->bSelectFriendly ? 1 : 0) : -1,
		AttackToggled ? 1 : 0,
		SwapAttackMove ? 1 : 0,
		bUsedKeyboardAbilityBeforeClick ? 1 : 0,
		CurrentDraggedAbilityIndicator ? 1 : 0,
		CurrentDraggedUnitBase ? 1 : 0,
		AimingUnits,
		HeldAbilityInputs.Num(),
		bDeselectOnNextClick ? 1 : 0,
		bFormationLineDragActive ? 1 : 0,
		SelectedUnits.Num(),
		HUDBase ? HUDBase->SelectedUnits.Num() : -1);

	const FString Path = FPaths::ProjectSavedDir() / TEXT("SelectionDiag.csv");
	FFileHelper::SaveStringToFile(
		Line + LINE_TERMINATOR,
		*Path,
		FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM,
		&IFileManager::Get(),
		EFileWrite::FILEWRITE_Append);
}

void ACustomControllerBase::RTSTestAbility(int32 Arrayindex, int32 InputIdRaw)
{
	// Determine the unit first and SAY so too: an empty selection set otherwise looks like
	// a broken ability.
	AUnitBase* GoalLocation = nullptr;
	const TCHAR* Origin = TEXT("nichts");

	if (SelectedUnits.Num() > 0 && SelectedUnits[0])
	{
		GoalLocation = SelectedUnits[0];
		Origin = TEXT("SelectedUnits[0]");
	}
	else if (CameraUnitWithTag)
	{
		GoalLocation = CameraUnitWithTag;
		Origin = TEXT("CameraUnitWithTag");
	}

	if (!GoalLocation)
	{
		return;
	}


	// A hit point in front of the unit - the throw abilities need a target.
	FHitResult TraceHit;
	TraceHit.Location = GoalLocation->GetActorLocation() + GoalLocation->GetActorForwardVector() * 800.f;
	TraceHit.ImpactPoint = TraceHit.Location;

	ActivateAbilitiesByIndex(GoalLocation, static_cast<EGASAbilityInputID>(InputIdRaw), Arrayindex, TraceHit);


	// REPLICATE THE CLICK.
	//
	// Abilities with ActivationMode AT_CLICK (grenade, CC) do nothing on activation yet -
	// they show the indicator and wait for the click. That normally goes through
	// AGASUnit::FireMouseHitAbility. Without this step the self test measures only half the
	// chain: the CC ability was active but no marker was created, and in the log that looked like
	// "the marker is never configured".
	//
	// Two ticks later so that the indicator has its start behind it.
	if (GoalLocation->ActivatedAbilityInstance)
	{
		FTimerHandle ClickHandle;
		const FHitResult Click = TraceHit;
		TWeakObjectPtr<AUnitBase> WeakTarget(GoalLocation);
		GetWorldTimerManager().SetTimer(ClickHandle, FTimerDelegate::CreateWeakLambda(this,
			[WeakTarget, Click]()
			{
				if (AUnitBase* U = WeakTarget.Get())
				{
					U->FireMouseHitAbility(Click);
				}
			}), 0.5f, false);
	}
}

namespace
{
	/**
	 * Self test of the abilities, N seconds after start. 0 = off.
	 *
	 * PURPOSE: RTSTestAbility triggers an ability without a key press, but cannot be used
	 * sensibly via -ExecCmds - that runs at startup, long before a unit is
	 * controlled. With this CVar a run measures itself:
	 *
	 *   -dpcvars=rts.ability.autotest=8,rts.ability.autotest.array=1,rts.ability.autotest.input=0
	 *
	 * This makes the ability testable without a human, and the [AbilityWeg] lines in the log
	 * say where it hangs.
	 */
	static float GAbilityAutotestSeconds = 0.f;
	static FAutoConsoleVariableRef CVarAbilityAutotest(
		TEXT("rts.ability.autotest"),
		GAbilityAutotestSeconds,
		TEXT("Sekunden nach Spielstart, nach denen RTSTestAbility automatisch laeuft. 0 = aus."),
		ECVF_Default);

	static int32 GAbilityAutotestArray = 1;
	static FAutoConsoleVariableRef CVarAbilityAutotestArray(
		TEXT("rts.ability.autotest.array"),
		GAbilityAutotestArray,
		TEXT("Arrayindex fuer den Selbsttest: 0=Default 1=Second 2=Third 3=Fourth."),
		ECVF_Default);

	static int32 GAbilityAutotestInput = 0;
	static FAutoConsoleVariableRef CVarAbilityAutotestInput(
		TEXT("rts.ability.autotest.input"),
		GAbilityAutotestInput,
		TEXT("InputID fuer den Selbsttest: 0=AbilityOne, 1=AbilityTwo ..."),
		ECVF_Default);
}

void ACustomControllerBase::StartAbilitySelfTest()
{
	if (GAbilityAutotestSeconds <= 0.f || !IsLocalController())
	{
		return;
	}


	FTimerHandle Handle;
	GetWorldTimerManager().SetTimer(Handle, FTimerDelegate::CreateWeakLambda(this, [this]()
	{
		RTSTestAbility(GAbilityAutotestArray, GAbilityAutotestInput);
	}), GAbilityAutotestSeconds, false);
}
