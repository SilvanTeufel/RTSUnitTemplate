// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "System/RTSTravelHelpers.h"
#include "Core/RTSLog.h"

#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Kismet/GameplayStatics.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "Core/RTSUnitTemplateSettings.h"
#include "Widgets/LoadingWidget.h"
#include "Blueprint/UserWidget.h"


namespace
{
	/**
	  * Put the loading screen up before travelling - for ALL players.
	  *
	  * Without this the last drawn image stays until the new map is loaded:
	  * ServerTravel only sets World->NextURL, loading happens on a later
	  * TickWorldTravel, and until then the old level keeps rendering. For the story level this
	  * was measured as 10-15 seconds of frozen image (less the second time, because much is
	  * already cached). The same loop exists in ACameraControllerBase for the
	  * MapSwitch path; it was missing here.
	  */
	void ShowLoadingScreen(UWorld* WorldPtr)
	{
		if (!WorldPtr)
		{
			return;
		}

		// First the built-in way: ACameraControllerBase knows its own widget class and
		// also reaches the other players via the client RPC.
		bool bAnyoneReached = false;
		for (FConstPlayerControllerIterator It = WorldPtr->GetPlayerControllerIterator(); It; ++It)
		{
			if (ACameraControllerBase* PC = Cast<ACameraControllerBase>(It->Get()))
			{
				PC->Client_ShowTravelLoadingScreen();
				bAnyoneReached = true;
			}
		}

		if (bAnyoneReached)
		{
			return;
		}

		// Story levels run with APlayerController and AGameStateBase - there neither the
		// cast nor the GameState fallback applies. So here directly for the local player.
		const URTSUnitTemplateSettings* Settings = URTSUnitTemplateSettings::Get();
		if (!Settings || Settings->TravelLoadingWidgetClass.IsNull())
		{
			return;
		}

		UClass* WidgetClass = Settings->TravelLoadingWidgetClass.LoadSynchronous();
		if (!WidgetClass)
		{
			return;
		}

		for (FConstPlayerControllerIterator It = WorldPtr->GetPlayerControllerIterator(); It; ++It)
		{
			APlayerController* PC = It->Get();
			if (!PC || !PC->IsLocalController())
			{
				continue;
			}

			if (UUserWidget* LoadingImage = CreateWidget<UUserWidget>(PC, WidgetClass))
			{
				// High ZOrder so it lies above everything still standing from the old map.
				LoadingImage->AddToViewport(1000);
			}
		}
	}
}

bool URTSTravelHelpers::TravelToMap(const UObject* WorldContextObject, FName MapName,
                                    const FString& ExtraOptions)
{
	if (MapName.IsNone())
	{
		return false;
	}

	UWorld* WorldPtr = GEngine
		? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::LogAndReturnNull)
		: nullptr;
	if (!WorldPtr)
	{
		return false;
	}

	FString Options = ExtraOptions;
	if (!Options.IsEmpty() && !Options.StartsWith(TEXT("?")))
	{
		Options = TEXT("?") + Options;
	}

	// Only the server may travel, and only in a network game does ServerTravel take everyone along.
	// In single player (NM_Standalone) OpenLevel is the right way.
	const ENetMode Mode = WorldPtr->GetNetMode();
	const bool bNetwork = (Mode == NM_ListenServer || Mode == NM_DedicatedServer);

	if (bNetwork)
	{
		const FString Travel = MapName.ToString() + Options;
		ShowLoadingScreen(WorldPtr);
		WorldPtr->ServerTravel(Travel, /*bAbsolute=*/true);
		return true;
	}

	if (Mode == NM_Client)
	{
		// A client must not trigger the switch itself - it would leave the
		// session. The server travels, the client is taken along.
		return false;
	}

	ShowLoadingScreen(WorldPtr);
	UGameplayStatics::OpenLevel(WorldContextObject, MapName, /*bAbsolute=*/true, Options);
	return true;
}
