// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "NavFilters/NavFilter_LogisticsRoad.h"
#include "NavAreas/NavArea_Obstacle.h"
#include "NavAreas/NavArea_EnergyWall.h"

UNavFilter_LogisticsRoad::UNavFilter_LogisticsRoad(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	// Every area class has its own identifier - the derived EnergyWall area has to be
	// blocked separately, the Obstacle line alone does not cover it.
	FNavigationFilterArea BuildingActor;
	BuildingActor.AreaClass = UNavArea_Obstacle::StaticClass();
	BuildingActor.bIsExcluded = true;
	Areas.Add(BuildingActor);

	FNavigationFilterArea Wall;
	Wall.AreaClass = UNavArea_EnergyWall::StaticClass();
	Wall.bIsExcluded = true;
	Areas.Add(Wall);
}
