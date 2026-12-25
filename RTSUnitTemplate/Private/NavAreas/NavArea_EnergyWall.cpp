// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "NavAreas/NavArea_EnergyWall.h"

UNavArea_EnergyWall::UNavArea_EnergyWall(const FObjectInitializer& ObjectInitializer)
    : Super(ObjectInitializer)
{
    DefaultCost = 10000000.f; // Very high base cost, but excluded by our filter anyway
    DrawColor = FColor::Orange; // To distinguish it in the NavMesh debug
}
