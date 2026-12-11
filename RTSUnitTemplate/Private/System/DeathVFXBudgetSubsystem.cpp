// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "System/DeathVFXBudgetSubsystem.h"

#include "Engine/World.h"
#include "HAL/IConsoleManager.h"

namespace DeathVFXBudget
{
	static int32 GLayerBudget = 16;
	static FAutoConsoleVariableRef CVarLayerBudget(
		TEXT("rts.DeathVFX.LayerBudget"),
		GLayerBudget,
		TEXT("Death explosions (Death VFX) allowed per window (rts.DeathVFX.LayerWindow). 0 = never, <0 = unlimited."));

	static float GLayerWindow = 0.5f;
	static FAutoConsoleVariableRef CVarLayerWindow(
		TEXT("rts.DeathVFX.LayerWindow"),
		GLayerWindow,
		TEXT("Length of the window in seconds for rts.DeathVFX.LayerBudget."));
}

bool UDeathVFXBudgetSubsystem::TryConsume()
{
	if (DeathVFXBudget::GLayerBudget < 0)
	{
		return true;
	}
	const UWorld* World = GetWorld();
	if (!World || DeathVFXBudget::GLayerBudget == 0)
	{
		return false;
	}
	const float Now = World->GetTimeSeconds();
	const float Window = FMath::Max(0.01f, DeathVFXBudget::GLayerWindow);
	RecentSpawns.RemoveAll([Now, Window](float T) { return Now - T >= Window || T > Now; });
	if (RecentSpawns.Num() >= DeathVFXBudget::GLayerBudget)
	{
		return false;
	}
	RecentSpawns.Add(Now);
	return true;
}
