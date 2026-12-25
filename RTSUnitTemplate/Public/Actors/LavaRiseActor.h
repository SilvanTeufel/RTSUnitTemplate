// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "LavaRiseActor.generated.h"

class AUnitBase;

/**
 * Lets an existing lava surface rise slowly after a waiting time and kills everything
 * it reaches.
 *
 * The actor does not move geometry itself but raises ANOTHER actor (LavaActor,
 * assigned in the level). That is intentional: the lava in Level_7 is a pooled ISM with many
 * instances - raising the carrier actor moves all instances at once, while
 * rebuilding the instances would have lost their arrangement.
 */
UCLASS()
class RTSUNITTEMPLATE_API ALavaRiseActor : public AActor
{
	GENERATED_BODY()

public:
	ALavaRiseActor();

	/** The actor whose Z is raised (the lava surface). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lava")
	TObjectPtr<AActor> LavaActor = nullptr;

	/** The rise only starts after this many seconds of game time. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lava", meta = (ClampMin = "0.0"))
	float StartDelaySeconds = 240.f;

	/** INITIAL rise in Unreal units per second. With RiseAcceleration it grows from here. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lava", meta = (ClampMin = "0.0"))
	float RiseSpeed = 12.f;

	/** Increase of the rise speed per second (uu/s^2). 0 = uniform as before.
	 *  Counted from the ONSET of the rise, not from level start - otherwise the lava would
	 *  have accumulated its acceleration already during the waiting time and would start off immediately. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lava", meta = (ClampMin = "0.0"))
	float RiseAcceleration = 0.f;

	/** Upper limit for the rise speed. 0 = no limit. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lava", meta = (ClampMin = "0.0"))
	float MaxRiseSpeed = 0.f;

	/** Length of a rise phase before the lava takes a pause. 0 = continuous, no pauses. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lava", meta = (ClampMin = "0.0"))
	float RisePhaseSeconds = 0.f;

	/** Shortest pause in seconds. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lava", meta = (ClampMin = "0.0"))
	float PauseSecondsMin = 30.f;

	/** Longest pause in seconds. Each pause is rolled between Min and Max. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lava", meta = (ClampMin = "0.0"))
	float PauseSecondsMax = 40.f;

	/** Increment to the rise speed after EVERY pause (uu/s). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lava", meta = (ClampMin = "0.0"))
	float SpeedBoostPerPause = 0.f;

	/** Is a pause running right now? Readable in game. */
	UPROPERTY(VisibleInstanceOnly, BlueprintReadOnly, Category = "Lava")
	bool bInPause = false;

	/** Sum of all pause increments so far. RiseSpeed itself stays untouched so that the
	 *  value set in the editor is not altered at runtime. */
	UPROPERTY(VisibleInstanceOnly, BlueprintReadOnly, Category = "Lava")
	float PauseBonus = 0.f;

	/** Rise time elapsed so far - readable in game, to check the acceleration. */
	UPROPERTY(VisibleInstanceOnly, BlueprintReadOnly, Category = "Lava")
	float RiseTime = 0.f;

	/** How far the lava may rise in total. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lava", meta = (ClampMin = "0.0"))
	float MaxRise = 900.f;

	/** Distance between two killing passes. Going over all units every tick
	 *  would be a waste - the lava rises slowly enough. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lava", meta = (ClampMin = "0.05"))
	float KillCheckInterval = 0.5f;

	/** How deep a unit's FOOT must lie below the surface to count as
	 *  swallowed. 0 = it dies as soon as the visible lava reaches its feet.
	 *
	 *  Previously the capsule center was compared and additionally buffered by 40 - together about
	 *  128 units by which the damage lagged behind the visible surface. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lava")
	float KillDepth = 0.f;

	/** Only hit units of these teams. Empty = all. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lava")
	TArray<int32> OnlyTeamIds;

	/** Rise already covered - visible in game, so one can check the state. */
	UPROPERTY(VisibleInstanceOnly, BlueprintReadOnly, Category = "Lava")
	float RisenSoFar = 0.f;

	virtual void Tick(float DeltaSeconds) override;

protected:
	virtual void BeginPlay() override;

private:
	float TimeSinceCheck = 0.f;
	float PhaseTime = 0.f;
	float CurrentPauseDuration = 0.f;

	/** Kills all units lying below the lava surface. */
	void KillEngulfed(float SurfaceZ);
};
