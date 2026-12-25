// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "NavFilters/NavigationQueryFilter.h"
#include "RTSBuildingGapSubsystem.generated.h"

class ANavigationData;

/**
 * Narrow gaps between buildings (21.12.2026, user: "tanks should not drive between two adjacent buildings").
 *
 * Every building carves its footprint as a nav obstacle (AUnitBase::Multicast_RegisterBuildingAsObstacle). The navmesh is
 * built for one agent with radius 25, so a 60 uu slot between three fusion reactors was a valid corridor for every unit,
 * tanks included. This subsystem fills each gap narrower than the widest tier with a nav modifier of the class
 * UNavArea_BuildingGap<N> (N = width tier, normal cost). The path filter of a unit (GetPathFilter) excludes all tiers
 * that are too narrow for its body; small units keep the old filter and still walk through.
 *
 * Runs on server and clients (the obstacle registration is a multicast, clients path-find for prediction).
 */
UCLASS()
class RTSUNITTEMPLATE_API URTSBuildingGapSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	/** Upper gap width (uu) of each tier; a gap of at least the last value is not marked. */
	static constexpr int32 NumGapTiers = 10;
	static const float GapTierWidths[NumGapTiers];

	/** A building now blocks Bounds (padded obstacle box). Marks the gaps to all nearby obstacles. */
	void AddObstacle(const AActor* Owner, const FBox& Bounds);

	/** The building no longer blocks (death, take-off). Removes its gap markers. */
	void RemoveObstacle(const AActor* Owner);

	/**
	 * Pass class of a unit with the given half width (box: smaller half extent, else capsule radius): the number of gap
	 * tiers it has to avoid. 0 = fits through every marked gap (filter unchanged). bRigidHull = box unit (vehicle): no
	 * squeeze tolerance. Thread-safe.
	 */
	static int32 GetPassClass(float HalfWidth, bool bRigidHull = false);

	/**
	 * Path filter for a pass class: BaseFilter plus all gap tiers 0..PassClass-1 excluded. Cached per class and nav data.
	 * Call on the game thread or the mass processing thread (not from the async path task).
	 */
	FSharedConstNavQueryFilter GetPathFilter(const ANavigationData* NavData, const FSharedConstNavQueryFilter& BaseFilter, int32 PassClass);

	virtual void Deinitialize() override;

private:
	struct FGapMarker
	{
		TWeakObjectPtr<const AActor> A;
		TWeakObjectPtr<const AActor> B;
		TWeakObjectPtr<AActor> Proxy;
		FBox Box;
	};

	void SpawnGapMarker(const AActor* A, const AActor* B, const FBox& GapBox, int32 Tier);
	void DestroyMarker(FGapMarker& Marker);

	TMap<TWeakObjectPtr<const AActor>, FBox> Obstacles;
	TArray<FGapMarker> Markers;

	FCriticalSection FilterLock;
	TWeakObjectPtr<const ANavigationData> FilterNavData;
	TArray<FSharedConstNavQueryFilter> FiltersByClass;
	const void* FilterBase = nullptr;
};
