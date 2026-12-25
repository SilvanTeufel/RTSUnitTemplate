// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "NavAreas/NavArea_BuildingGap.h"

UNavArea_BuildingGap::UNavArea_BuildingGap(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	DefaultCost = 1.f;
	DrawColor = FColor::Yellow;
}

