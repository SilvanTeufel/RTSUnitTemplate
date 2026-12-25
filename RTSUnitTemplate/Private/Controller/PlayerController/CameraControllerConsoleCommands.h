// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class ACameraControllerBase;
class UWorld;

// Self-tests of the camera controller console commands (defined in CameraControllerBase_ConsoleCommands.cpp).
// BeginPlay (CameraControllerBase.cpp) starts them when their console variables ask for it (22.12.2026 split).
namespace CameraControllerConsole
{
	void RunAttributeTreeTestOff(UWorld* World, FOutputDevice& Ar, const TArray<FString>& Args, ACameraControllerBase* InPC = nullptr);
	void TempoTest(const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar);
}
