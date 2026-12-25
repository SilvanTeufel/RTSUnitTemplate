// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// ACameraControllerBase: periodic talent points and the server side of the talent pause (split from CameraControllerBase.cpp,
// 22.12.2026 - no logic change). The client overlays (toasts, countdown, pause music) live in UTalentPauseOverlayComponent.

#include "Controller/PlayerController/CameraControllerBase.h"
#include "Components/TalentPauseOverlayComponent.h"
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
#include "MassMovementFragments.h" // LUX-ANPASSUNG (16.08.2026): FMassVelocityFragment for coasting to a stop
#include "MassEntityTypes.h"
#include "Mass/UnitMassTag.h"
#include "GAS/GameplayAbilityBase.h"
#include "Mass/Signals/MySignals.h" // LUX-ANPASSUNG (16.08.2026): UnitSignals::Run for the local prediction
#include "Steering/MassSteeringFragments.h" // FMassSteeringFragment for the start diagnostic
#include "Mass/UnitNavigationFragments.h" // DIAGNOSTIC (17.08.2026): path status at the moment of release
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


// Points per grant, adjustable at runtime.
//
// The field TalentPointsPerInterval on the controller remains the default and is settable per
// project in the Blueprint (AstraHelix 1, other projects may differ). This CVar overrides
// it without touching a Blueprint - meant for balancing in the running
// game and for measurement runs: -dpcvars=rts.talents.pointsperinterval=5
// Negative = off, then the field applies.
static TAutoConsoleVariable<int32> CVarTalentPointsPerInterval(
	TEXT("rts.talents.pointsperinterval"),
	-1,
	TEXT("Punkte je Vergabe fuer den Attributbaum. Negativ = Vorgabe des Controllers benutzen."),
	ECVF_Default);

void ACameraControllerBase::GrantPeriodicTalentPoints()
{
	if (!HasAuthority() || TalentPointsPerInterval <= 0)
	{
		return;
	}

	// At game start the own team number is still -1; the player only gets it shortly
	// after. Measured on 10.09.2026: the grant after 10 s therefore went nowhere. Instead of
	// skipping a whole round, try again soon.
	if (SelectableTeamId < 0)
	{
		FTimerHandle FollowUp;
		GetWorldTimerManager().SetTimer(FollowUp, this,
			&ACameraControllerBase::GrantPeriodicTalentPoints, 2.f, false);
		return;
	}

	int32 Recipient = 0;
	int32 WithTree = 0;

	// Balance of BOTH pools after the grant. Exactly on this hangs the question whether the points of
	// the tree stay: the talent pool is continuously drained by AutoLevelUp(), the pool of
	// the tree must no longer be. As a time series over the match this can be read off
	// without further effort.
	int32 InventoryTalent = 0;

	// The inflow of the attribute tree: ONCE per tick for the whole team, not per unit.
	const int32 CVarPoints = CVarTalentPointsPerInterval.GetValueOnGameThread();
	int32 PointsThisInterval = (CVarPoints >= 0) ? CVarPoints : TalentPointsPerInterval;

	// The first grant is small and goes - if wanted - right into the center (see below).
	const bool bFirstGrant = !bTalentFirstGrantDone;
	bTalentFirstGrantDone = true;
	if (bFirstGrant && TalentFirstGrantPoints > 0)
	{
		PointsThisInterval = TalentFirstGrantPoints;
	}

	int32 InventoryTree = 0;
	if (AUpgradeGameState* GameStateRef = GetWorld() ? GetWorld()->GetGameState<AUpgradeGameState>() : nullptr)
	{
		GameStateRef->GrantTeamAttributeTreePoints(SelectableTeamId, PointsThisInterval);
		InventoryTree = GameStateRef->GetTeamAttributeTreePoints(SelectableTeamId);
	}
	else
	{
	}

	for (TActorIterator<ALevelUnit> It(GetWorld()); It; ++It)
	{
		ALevelUnit* Unit = *It;
		if (!IsValid(Unit) || Unit->TeamId != SelectableTeamId)
		{
			continue;
		}
		// DELIBERATELY NO LONGER: Unit->LevelData.TalentPoints += TalentPointsPerInterval;
		//
		// The attribute tree has nothing to do with LevelData - it keeps its own pool.
		// But the line fed the pot that AutoLevelUp() drains in the regeneration tick (every
		// second), via InvestPointIntoStamina() and siblings. Their
		// GameplayEffects are aggregated modifiers: on every application GAS
		// recomputes CurrentValue = BaseValue + sum of modifiers and thereby discards everything that
		// UAttributeSetBase::SetAttributeHealth wrote directly via SetCurrentValue - i.e.
		// all regeneration in between.
		//
		// Measured on 17.09.2026, same unit, two grants:
		//   MaxHealth 100 -> 110 | Health  51.8 -> 60.0
		//   MaxHealth 110 -> 120 | Health 110.0 -> 70.0
		// Health lands on BaseValue + N*10 regardless of the previous value. So the health bars that
		// popped up every minute reported real damage - 40 points, every minute, on
		// every own unit.
		//
		// Whoever wants to feed the TalentChooser periodically again needs a separate
		// switch for it - but only once the investment effects are set to Instant.

		// Only the attribute tree's OWN pool now.
		//
		// Two separate counters, not a shared one: the TalentChooser gets its points
		// unchanged as before, and the tree gets its own, which AutoLevelUp() cannot
		// reach. Previously there was only the one pot - self-upgrading drained it, and the
		// tree permanently showed 0 points.
		// NO Unit->GrantAttributeTreePoints anymore.
		//
		// Since 20.09.2026 the inflow is with the TEAM (see below, before the loop). Until then
		// EVERY own unit got the same amount here - as a shared pot the
		// income would have grown linearly with army size, and whoever has more units
		// would have filled the tree faster on the side.
		++Recipient;

		InventoryTalent += Unit->LevelData.TalentPoints;

		// Count how many units carry an attribute tree at all. Without this table
		// UAttributeTreeWidget never gets a target unit and stays empty - from outside it looks
		// like "no points are arriving".
		if (Unit->AttributeTreeDataTable)
		{
			++WithTree;
		}
	}

	if (Recipient > 0)
	{

		Client_ShowTalentPointToast(PointsThisInterval, Recipient);
		// The first point can only go into the center - nobody has to pause the game for that.
		if (!(bFirstGrant && bAutoInvestFirstTalentPoint && AutoInvestTalentRoot()))
		{
			MaybeStartTalentPause();
		}
	}
	else
	{
		// Do not silently do nothing: with team number -1 or a wrong number the
		// grant goes nowhere, and from outside that looks the same as "there are no points".
	}
}

UTalentPauseOverlayComponent* ACameraControllerBase::EnsureTalentOverlay()
{
	if (!TalentOverlay)
	{
		TalentOverlay = NewObject<UTalentPauseOverlayComponent>(this, TEXT("TalentOverlay"));
		TalentOverlay->RegisterComponent();
	}
	return TalentOverlay;
}

void ACameraControllerBase::Client_ShowTalentPointToast_Implementation(int32 Points, int32 UnitCount)
{
	if (UTalentPauseOverlayComponent* Overlay = EnsureTalentOverlay())
	{
		Overlay->ShowTalentPointToast(Points, UnitCount);
	}
}

static TAutoConsoleVariable<int32> CVarTalentPauseOnPoint(
	TEXT("RTS.Talents.PauseOnPoint"),
	1,
	TEXT("1 = bei einem neuen Attributbaum-Punkt das Spiel anhalten und den Baum oeffnen, 0 = aus."),
	ECVF_Default);

void ACameraControllerBase::MaybeStartTalentPause()
{
	UWorld* World = GetWorld();
	if (!HasAuthority() || !World || !bPauseOnTalentPoint || TalentPauseSeconds <= 0.f
		|| CVarTalentPauseOnPoint.GetValueOnGameThread() == 0)
	{
		return;
	}
	// Only choose real players - no bot, no RL agent.
	if (!PlayerState || PlayerState->IsABot() || (GetPawn() && GetPawn()->IsA(ARLAgent::StaticClass())))
	{
		return;
	}
	// The first grant falls into the loading screen (measured 01.11.2026: point at 12 s, loading
	// screen still up) - the player would see neither tree nor countdown. Only pause after that.
	if (IsLoadingScreenActive())
	{
		World->GetTimerManager().SetTimer(TalentPauseRetryHandle, this, &ACameraControllerBase::MaybeStartTalentPause, 1.f, false);
		return;
	}
	AUpgradeGameState* GameStateRef = World->GetGameState<AUpgradeGameState>();
	if (!GameStateRef || GameStateRef->GetTeamAttributeTreePoints(SelectableTeamId) <= 0)
	{
		return;
	}
	// If the tree is fully built, there is nothing to choose - then no pause either.
	bool bInvestable = false;
	for (TActorIterator<ALevelUnit> It(World); It && !bInvestable; ++It)
	{
		bInvestable = IsValid(*It) && It->TeamId == SelectableTeamId && It->HasInvestableAttributeTreeNode();
	}
	if (!bInvestable)
	{
		return;
	}

	const bool bWasActive = GameStateRef->IsTalentPauseActive();
	GameStateRef->RequestTalentPause(this, TalentPauseSeconds);
	if (bWasActive || !GameStateRef->IsTalentPauseActive())
	{
		return;
	}

	// If another player's grant is about to happen, grant it along right away: otherwise the
	// game pauses a second time right after this pause (their tick was paused too).
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		ACameraControllerBase* Other = Cast<ACameraControllerBase>(It->Get());
		if (!Other || Other == this || Other->SelectableTeamId == SelectableTeamId
			|| !World->GetTimerManager().IsTimerActive(Other->TalentPointTimerHandle))
		{
			continue;
		}
		if (World->GetTimerManager().GetTimerRemaining(Other->TalentPointTimerHandle) <= TalentPauseMergeWindow)
		{
			World->GetTimerManager().SetTimer(Other->TalentPointTimerHandle, Other,
				&ACameraControllerBase::GrantPeriodicTalentPoints, Other->TalentPointInterval, true);
			Other->GrantPeriodicTalentPoints();
		}
	}
}

bool ACameraControllerBase::AutoInvestTalentRoot()
{
	UWorld* World = GetWorld();
	AUpgradeGameState* GameStateRef = World ? World->GetGameState<AUpgradeGameState>() : nullptr;
	const UDataTable* Table = GameStateRef ? GameStateRef->FindTeamAttributeTreeTable(SelectableTeamId) : nullptr;
	AExtendedCameraBase* Camera = Cast<AExtendedCameraBase>(GetPawn());
	if (!HasAuthority() || !Table || !Camera)
	{
		return false;
	}

	FName Root = NAME_None;
	int32 OpenRoots = 0;
	for (const FName& RowName : Table->GetRowNames())
	{
		const FAttributeTreeNodeRow* Row = Table->FindRow<FAttributeTreeNodeRow>(RowName, TEXT("AutoInvestTalentRoot"), false);
		if (Row && Row->PrevId.IsNone()
			&& GameStateRef->GetTeamAttributeTreeNodePoints(SelectableTeamId, RowName) < FMath::Max(1, Row->MaxPoints))
		{
			Root = RowName;
			++OpenRoots;
		}
	}
	if (OpenRoots != 1)
	{
		return false;
	}

	// The same path as a click in the tree - on the server the RPC runs directly.
	const int32 Before = GameStateRef->GetTeamAttributeTreePoints(SelectableTeamId);
	Camera->Server_InvestTeamAttributeTreeNode(Root);
	const bool bBooked = GameStateRef->GetTeamAttributeTreePoints(SelectableTeamId) < Before;
	return bBooked;
}

void ACameraControllerBase::Client_SetPauseMusicKeepsPlaying_Implementation(bool bKeepPlaying)
{
	if (UTalentPauseOverlayComponent* Overlay = EnsureTalentOverlay())
	{
		Overlay->SetPauseMusicKeepsPlaying(bKeepPlaying);
	}
}

void ACameraControllerBase::Client_BeginTalentPause_Implementation(float Seconds, bool bOpenTree)
{
	if (UTalentPauseOverlayComponent* Overlay = EnsureTalentOverlay())
	{
		Overlay->BeginTalentPause(Seconds, bOpenTree);
	}
}

bool ACameraControllerBase::IsTalentPauseHoldingTree() const
{
	// No overlay yet = no talent pause was ever started on this client.
	return TalentOverlay && TalentOverlay->IsTalentPauseHoldingTree();
}

void ACameraControllerBase::Client_EndTalentPause_Implementation()
{
	if (UTalentPauseOverlayComponent* Overlay = EnsureTalentOverlay())
	{
		Overlay->EndTalentPause();
	}
}

void ACameraControllerBase::Client_ShowWarningToast_Implementation(const FText& Text)
{
	if (UTalentPauseOverlayComponent* Overlay = EnsureTalentOverlay())
	{
		Overlay->ShowWarningToast(Text);
	}
}
