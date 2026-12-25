// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "DamageNumberSubsystem.generated.h"

/**
 * A floating damage number - pure data, no UObject, no actor, no tick.
 */
USTRUCT()
struct FDamageNumberEntry
{
	GENERATED_BODY()

	/** Start point in the world, already with the offset above the unit. */
	FVector StartLocation = FVector::ZeroVector;

	/** Sideways drift per second - replaces the random jitter of the old actor. */
	FVector2D DriftPerSecond = FVector2D::ZeroVector;

	float Damage = 0.f;
	FLinearColor HighColor = FLinearColor::Red;
	FLinearColor LowColor = FLinearColor::White;
	float ColorOffset = 0.f;

	/** World time of creation. Age and fade-out depend on it. */
	float SpawnTime = 0.f;

	bool bActive = false;
};

/**
 * Holds all visible damage numbers of ONE world.
 *
 * Since 20.09.2026 replaces the old way of spawning an AIndicatorActor with a
 * UWidgetComponent per hit. That cost one actor, one own Slate tree,
 * one tick and one reliable multicast per number - in a battle with hundreds of hits per
 * second the most expensive way imaginable.
 *
 * Instead there is a ring buffer of fixed size. Drawing happens once per frame for
 * all numbers together (AHUDBase::DrawDamageNumbers). Numbers are screen-sized anyway and
 * should not shrink with perspective - the detour via 3D widgets bought nothing.
 *
 * FOG OF WAR: there is NO filtering here. The filter still sits in
 * APerformanceUnit::SpawnDamageIndicator, i.e. per client before queuing - exactly where it
 * sat before.
 */
UCLASS()
class RTSUNITTEMPLATE_API UDamageNumberSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	/**
	 * Queues a number. If the ring buffer is full, the oldest entry is overwritten -
	 * in a battle the oldest number is the one about to disappear anyway.
	 */
	void AddNumber(const FVector& WorldLocation, float Damage,
	               FLinearColor HighColor, FLinearColor LowColor, float ColorOffset);

	/** All entries; the drawer skips the inactive and expired ones itself. */
	const TArray<FDamageNumberEntry>& GetEntries() const { return Entries; }

	/** Lifetime of a number in seconds. Corresponds to AIndicatorActor::MaxLifeTime. */
	static constexpr float MaxLifeSeconds = 2.f;

	/** Rise speed. The old actor rose ZDrift (5 uu) PER TICK - so 300 uu/s at 60 frames. */
	static constexpr float RisePerSecond = 300.f;

	/** Offset above the unit. Corresponds to AIndicatorActor::DamageIndicatorCompLocation. */
	static constexpr float HeightOffset = 50.f;

private:
	/**
	 * Fixed size, deliberately no growing TArray: a battle must not push down the frame rate
	 * by numbers piling up. 256 numbers visible at the same time are more
	 * than a human can read.
	 */
	static constexpr int32 Capacity = 256;

	UPROPERTY()
	TArray<FDamageNumberEntry> Entries;

	int32 NextIndex = 0;
};
