// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "DeathVFXBudgetSubsystem.generated.h"

/**
 * Caps the optional second death explosion (APerformanceUnit::LayeredDeadVFX).
 *
 * One death = one base effect + one layered explosion. That doubles the translucent overdraw of a death, which is
 * harmless for single vehicles and buildings but not for a nuke that kills a hundred units in one frame. Within a
 * sliding window only MaxPerWindow layered explosions are allowed (rts.DeathVFX.LayerBudget / LayerWindow); the
 * deaths beyond that play only their base effect. Local per machine - it is purely cosmetic.
 */
UCLASS()
class RTSUNITTEMPLATE_API UDeathVFXBudgetSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	/** True if one more layered explosion may play now; counts it if so. */
	bool TryConsume();

private:
	/** World times of the layered explosions inside the current window (oldest first). */
	TArray<float> RecentSpawns;
};
