// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "BossWaveSpawner.generated.h"

class AUnitBase;

/**
 * Places a boss into the world at fixed intervals and makes it stronger
 * with every wave. Meant for endless survival: the game does not end at a wave number
 * but because the bosses become too strong at some point.
 *
 * The spawner runs only on the server; the units replicate by themselves.
 */
UCLASS()
class RTSUNITTEMPLATE_API ABossWaveSpawner : public AActor
{
	GENERATED_BODY()

public:
	ABossWaveSpawner();

	/**
	 * Boss classes. With bRandomBossOrder each boss appears once per round, in random
	 * order (reshuffled each round); without it the list is gone through in order.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|BossWave")
	TArray<TSubclassOf<AUnitBase>> BossClasses;

	/** Distance between two bosses in seconds. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|BossWave")
	float IntervalSeconds = 300.f;

	/** Waiting time until the first boss. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|BossWave")
	float FirstWaveDelay = 300.f;

	/** Level of the first boss. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|BossWave")
	int32 StartLevel = 5;

	/** Each further boss grows by this many levels. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|BossWave")
	int32 LevelPerWave = 3;

	/** Upper limit so the values do not run to infinity. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|BossWave")
	int32 MaxLevel = 200;

	/** Team of the bosses. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|BossWave")
	int32 TeamId = 2;

	/** How many bosses per wave. Does not grow - the strength comes via the level. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|BossWave")
	int32 BossesPerWave = 1;

	/**
	 * Escort units that come with every boss wave.
	 *
	 * Left empty nothing changes - the spawner then only places bosses as before. Meant
	 * against the reported lull: after the first boss hardly any enemies came because the
	 * GameMode's wave tables had run through and only the boss kept coming.
	 *
	 * The escorts get the same level as the wave's boss, so they grow stronger with it.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|BossWave")
	TArray<TSubclassOf<AUnitBase>> EscortClasses;

	/** Escorts in the FIRST boss wave. 0 = none. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|BossWave")
	int32 EscortsPerWave = 0;

	/** How many escorts are added per further wave. 0 = the number stays the same. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|BossWave")
	int32 EscortsAddedPerWave = 0;

	/** Upper limit so a long match does not choke on the number of units. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|BossWave")
	int32 MaxEscortsPerWave = 40;

	/** Scatter around the spawner (uu). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|BossWave")
	float SpawnRadius = 800.f;

	/** Waypoint tag the bosses get (empty = none). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|BossWave")
	FString WaypointTag;

	/**
	 * Random boss order (02.11.2026). Before, the first boss was always list entry 0 -
	 * reported: "at minute 10 it was always the kraken boss".
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|BossWave")
	bool bRandomBossOrder = true;

	/** Disable without removing the actor. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|BossWave")
	bool bEnabled = true;

	/** Waves started so far. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Replicated, Category = "RTSUnitTemplate|BossWave")
	int32 WaveIndex = 0;

	/** Level of the next wave - for HUD displays. */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|BossWave")
	int32 GetNextWaveLevel() const;

	/** Starts the next wave immediately, independent of the timer. */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "RTSUnitTemplate|BossWave")
	void SpawnWaveNow();

	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

protected:
	virtual void BeginPlay() override;

public:
	/**
	 * A boss class that comes again starts at least at the level its last one had reached (it levels up by
	 * killing), not only at the wave level.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|BossWave")
	bool bKeepEarnedLevel = true;

private:
	FTimerHandle WaveTimer;

	/** Bosses this spawner placed, to read the level they reached. */
	TArray<TWeakObjectPtr<AUnitBase>> SpawnedBosses;

	/** Highest level reached per boss class. */
	TMap<TObjectPtr<UClass>, int32> EarnedLevels;

	void RememberEarnedLevels();

	FTimerHandle LevelTimer;

	void SpawnWave();

	/** Naechster Index in BossClasses (Mischbeutel, siehe bRandomBossOrder). */
	int32 NextBossIndex(int32 Slot);
	TArray<int32> BossOrder;
	int32 LastBossIndex = INDEX_NONE;

	void RaiseToLevel(AUnitBase* UnitActor, int32 TargetLevel) const;
};
