// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "NavFilters/NavigationQueryFilter.h"
#include "NavFilter_LogisticsRoad.generated.h"

/**
  * Pathfinding for roads: only the free navmesh. Building footprints (UNavArea_Obstacle) and
  * closed EnergyWalls (UNavArea_EnergyWall) are blocked - for the default filter both are
  * only expensive, and a road ran through them as soon as the detour was too long.
  */
UCLASS()
class RTSUNITTEMPLATE_API UNavFilter_LogisticsRoad : public UNavigationQueryFilter
{
	GENERATED_BODY()

public:
	UNavFilter_LogisticsRoad(const FObjectInitializer& ObjectInitializer);
};
