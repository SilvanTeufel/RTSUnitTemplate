// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// ACameraControllerBase: map travel, loading screens, win/lose, spectating (split from CameraControllerBase.cpp, 22.12.2026 - no logic change).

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


bool ACameraControllerBase::Server_TravelToMap_Validate(const FString& MapName, FName TagToEnable)
{
	// Reject only structurally malicious input; a false return disconnects the client, so keep this lenient —
	// legitimate races always carry a valid, server-authored map name. Content validation happens (softly) in
	// the implementation so a bad-but-plausible name is ignored rather than kicking the player.
	return MapName.Len() <= 512;
}

void ACameraControllerBase::Server_TravelToMap_Implementation(const FString& MapName, FName TagToEnable)
{
	// Runs on the SERVER only.
	if (!HasAuthority())
	{
		return;
	}

	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	// Guard against a duplicate travel request (e.g. host and client both press "OK" at nearly the same time).
	// We derive the "already travelling" state directly from the engine instead of a process-global static flag:
	//  - World->NextURL is set by ServerTravel and consumed by TickWorldTravel — it self-clears on success AND failure,
	//  - IsInSeamlessTravel() covers the seamless-transition window after NextURL has already been consumed.
	// This is per-world (correct scope) and can never get permanently stuck, unlike the old static bServerTravelInProgress.
	if (!World->NextURL.IsEmpty() || World->IsInSeamlessTravel())
	{
		return;
	}

	// Validate the destination up front so an invalid/garbage name can't kick off a doomed travel (which historically
	// could also latch the old guard). IsValidLongPackageName is a cheap format check (no filesystem hit).
	if (MapName.IsEmpty() || !FPackageName::IsValidLongPackageName(MapName))
	{
		return;
	}

	if (UGameInstance* GI = GetGameInstance())
	{
		if (UMapSwitchSubsystem* MapSwitchSub = GI->GetSubsystem<UMapSwitchSubsystem>())
		{
			if (TagToEnable != NAME_None)
			{
				MapSwitchSub->MarkSwitchEnabledForMap(MapName, TagToEnable);
			}
		}
	}

	// Put every player behind a loading screen BEFORE the travel starts. ServerTravel only sets
	// World->NextURL; the map is loaded on a later TickWorldTravel, and until then the old level keeps
	// rendering. Without this the player sits in the old level for the whole load.
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		if (ACameraControllerBase* PC = Cast<ACameraControllerBase>(It->Get()))
		{
			PC->Client_ShowTravelLoadingScreen();
		}
	}

	World->ServerTravel(MapName);
}

void ACameraControllerBase::RequestRestartCurrentMap()
{
	// Via Server_TravelToMap instead of travelling itself: that is the same way the
	// map buttons take, and it puts the loading screen up for ALL players before
	// the trip. As a server RPC it also works when a client presses the button -
	// a client travelling itself would leave the session.
	UWorld* WorldPtr = GetWorld();
	if (!WorldPtr)
	{
		return;
	}

	// The world package IS the map package. In PIE it carries a "UEDPIE_0_" prefix with which
	// no travel target would be found - RemovePIEPrefix removes it.
	const FString Package = UWorld::RemovePIEPrefix(WorldPtr->GetOutermost()->GetName());
	if (Package.IsEmpty())
	{
		return;
	}

	Server_TravelToMap(Package, NAME_None);
}

void ACameraControllerBase::RequestRetryNearby()
{
	Server_RetryNearby();
}

void ACameraControllerBase::Server_RetryNearby_Implementation()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	const FString MapPackage = UWorld::RemovePIEPrefix(World->GetOutermost()->GetName());
	if (MapPackage.IsEmpty())
	{
		return;
	}
	UFullProceduralMapComponent::KeepTerrainForNextLoad(World);
	Server_TravelToMap_Implementation(MapPackage, NAME_None);
}

void ACameraControllerBase::Client_ShowTravelLoadingScreen_Implementation()
{
	if (!IsLocalPlayerController())
	{
		return;
	}

	TSubclassOf<ULoadingWidget> ClassToUse = TravelLoadingWidgetClass;
	if (!ClassToUse)
	{
		// Reuse whatever the level already configured for the post-arrival loading widget, so this
		// works out of the box on every existing map.
		if (AResourceGameState* GS = GetWorld() ? GetWorld()->GetGameState<AResourceGameState>() : nullptr)
		{
			ClassToUse = GS->LoadingWidgetConfig.WidgetClass;
		}
	}

	if (!ClassToUse)
	{
		return;
	}

	if (ULoadingWidget* TravelWidget = CreateWidget<ULoadingWidget>(this, ClassToUse))
	{
		// High ZOrder so it covers the HUD that is still up from the old level.
		TravelWidget->AddToViewport(1000);
		StopAllCameraMovement();
	}
}


void ACameraControllerBase::Client_SetSpectateAvailable_Implementation(bool bAvailable)
{
	bSpectateAvailable = bAvailable;
}

void ACameraControllerBase::Client_TriggerWinLoseUI_Implementation(bool bWon, TSubclassOf<class UWinLoseWidget> InWidgetClass, const FString& InMapName, FName DestinationSwitchTagToEnable)
{
	StopAllCameraMovement();
	if (InWidgetClass)
	{
		UWinLoseWidget* WinLoseWidget = CreateWidget<UWinLoseWidget>(this, InWidgetClass);
		if (WinLoseWidget)
		{
			WinLoseWidget->SetupWidget(bWon, InMapName, DestinationSwitchTagToEnable);
			WinLoseWidget->AddToViewport();
		}
	}
}

void ACameraControllerBase::Client_InitializeWinLoseSystem_Implementation()
{
	if (AExtendedCameraBase* ExtendedCamera = Cast<AExtendedCameraBase>(GetPawn()))
	{
		ExtendedCamera->InitializeWinConditionDisplay();
	}
}

void ACameraControllerBase::Client_ShowLoadingWidget_Implementation(TSubclassOf<class ULoadingWidget> InClass, float InTotalDuration, float InServerWorldTimeStart, int32 InTriggerId)
{
	bool bIsLocal = IsLocalPlayerController();

	// If we've already processed this specific trigger, don't show it again
	if (InTriggerId != 0 && InTriggerId == LastProcessedLoadingTriggerId)
	{
		return;
	}
	
	LastProcessedLoadingTriggerId = InTriggerId;

	if (InClass && bIsLocal)
	{
		Retry_ShowLoadingWidget(InClass, InTotalDuration, InServerWorldTimeStart, InTriggerId, 0);
	}
	else if (!InClass)
	{
	}
	else if (!bIsLocal)
	{
	}
}

void ACameraControllerBase::CheckForLoadingWidget()
{
	if (!IsLocalPlayerController()) return;

	AResourceGameState* GS = GetWorld()->GetGameState<AResourceGameState>();
	if (!GS)
	{
		FTimerHandle RetryGameStateTimer;
		GetWorldTimerManager().SetTimer(RetryGameStateTimer, this, &ACameraControllerBase::CheckForLoadingWidget, 0.2f, false);
		return;
	}

	const FLoadingWidgetConfig& Config = GS->LoadingWidgetConfig;
	

	if (Config.WidgetClass && Config.Duration > 0.f && Config.ServerWorldTimeStart >= 0.f)
	{
		if (Config.TriggerId != 0 && Config.TriggerId == LastProcessedLoadingTriggerId)
		{
			return;
		}

		float CurrentServerTime = GS->GetServerWorldTimeSeconds();
		float Elapsed = CurrentServerTime - Config.ServerWorldTimeStart;

		if (Elapsed < Config.Duration)
		{
			Client_ShowLoadingWidget(Config.WidgetClass, Config.Duration, Config.ServerWorldTimeStart, Config.TriggerId);
		}
		else
		{
		}
	}
}

void ACameraControllerBase::Retry_ShowLoadingWidget(TSubclassOf<class ULoadingWidget> InClass, float InTotalDuration, float InServerWorldTimeStart, int32 InTriggerId, int32 RetryCount)
{
	if (!IsLocalPlayerController() || !InClass) return;

	ULocalPlayer* LP = GetLocalPlayer();
	// Check if LocalPlayer and its ViewportClient are ready
	if (!LP || !LP->ViewportClient)
	{
		if (RetryCount < 20)
		{
			FTimerHandle RetryTimerHandle;
			FTimerDelegate RetryDelegate;
			RetryDelegate.BindUObject(this, &ACameraControllerBase::Retry_ShowLoadingWidget, InClass, InTotalDuration, InServerWorldTimeStart, InTriggerId, RetryCount + 1);
			GetWorldTimerManager().SetTimer(RetryTimerHandle, RetryDelegate, 0.2f, false);
		}
		else
		{
			UE_LOG(LogRTSController, Error, TEXT("[DEBUG_LOG] ACameraControllerBase::Retry_ShowLoadingWidget: Failed to get LocalPlayer/Viewport after 20 retries. TriggerId=%d"), InTriggerId);
		}
		return;
	}

	if (ActiveLoadingWidget)
	{
		ActiveLoadingWidget->RemoveFromParent();
		ActiveLoadingWidget = nullptr;
	}

	ActiveLoadingWidget = CreateWidget<ULoadingWidget>(this, InClass);
	if (ActiveLoadingWidget)
	{
		ActiveLoadingWidget->SetupLoadingWidget(InTotalDuration, InServerWorldTimeStart);
		ActiveLoadingWidget->AddToViewport(9999);
	}
	else
	{
	}
}

bool ACameraControllerBase::IsLoadingScreenActive() const
{
	if (ActiveLoadingWidget && ActiveLoadingWidget->IsInViewport())
	{
		return true;
	}

	const UWorld* World = GetWorld();
	const AResourceGameState* GS = World ? World->GetGameState<AResourceGameState>() : nullptr;
	if (!GS)
	{
		return false;
	}

	const FLoadingWidgetConfig& Config = GS->LoadingWidgetConfig;
	if (!Config.WidgetClass || Config.Duration <= 0.f || Config.ServerWorldTimeStart < 0.f)
	{
		return false;
	}
	return GS->GetServerWorldTimeSeconds() < Config.ServerWorldTimeStart + Config.Duration;
}
