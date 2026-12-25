// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "NavAreas/NavArea_Default.h"
#include "NavArea_BuildingGap.generated.h"

/**
 * Narrow gap between two buildings (URTSBuildingGapSubsystem, 21.12.2026). Walkable at normal cost; the gap width
 * decides the tier, and the path filter of a unit excludes every tier that is too narrow for its body, so tanks
 * drive around a row of buildings while infantry still slips through.
 * Tier N covers gaps with a width below URTSBuildingGapSubsystem::GapTierWidths[N].
 */
UCLASS(Abstract)
class RTSUNITTEMPLATE_API UNavArea_BuildingGap : public UNavArea_Default
{
	GENERATED_BODY()
public:
	UNavArea_BuildingGap(const FObjectInitializer& ObjectInitializer);
};

/** Building gap narrower than 40 uu. */
UCLASS()
class RTSUNITTEMPLATE_API UNavArea_BuildingGap0 : public UNavArea_BuildingGap
{
	GENERATED_BODY()
public:
	UNavArea_BuildingGap0(const FObjectInitializer& ObjectInitializer) : Super(ObjectInitializer) { DrawColor = FColor(255,255,0); }
};

/** Building gap narrower than 56 uu. */
UCLASS()
class RTSUNITTEMPLATE_API UNavArea_BuildingGap1 : public UNavArea_BuildingGap
{
	GENERATED_BODY()
public:
	UNavArea_BuildingGap1(const FObjectInitializer& ObjectInitializer) : Super(ObjectInitializer) { DrawColor = FColor(255,220,0); }
};

/** Building gap narrower than 80 uu. */
UCLASS()
class RTSUNITTEMPLATE_API UNavArea_BuildingGap2 : public UNavArea_BuildingGap
{
	GENERATED_BODY()
public:
	UNavArea_BuildingGap2(const FObjectInitializer& ObjectInitializer) : Super(ObjectInitializer) { DrawColor = FColor(255,190,0); }
};

/** Building gap narrower than 110 uu. */
UCLASS()
class RTSUNITTEMPLATE_API UNavArea_BuildingGap3 : public UNavArea_BuildingGap
{
	GENERATED_BODY()
public:
	UNavArea_BuildingGap3(const FObjectInitializer& ObjectInitializer) : Super(ObjectInitializer) { DrawColor = FColor(255,160,0); }
};

/** Building gap narrower than 140 uu. */
UCLASS()
class RTSUNITTEMPLATE_API UNavArea_BuildingGap4 : public UNavArea_BuildingGap
{
	GENERATED_BODY()
public:
	UNavArea_BuildingGap4(const FObjectInitializer& ObjectInitializer) : Super(ObjectInitializer) { DrawColor = FColor(255,130,0); }
};

/** Building gap narrower than 180 uu. */
UCLASS()
class RTSUNITTEMPLATE_API UNavArea_BuildingGap5 : public UNavArea_BuildingGap
{
	GENERATED_BODY()
public:
	UNavArea_BuildingGap5(const FObjectInitializer& ObjectInitializer) : Super(ObjectInitializer) { DrawColor = FColor(255,100,0); }
};

/** Building gap narrower than 240 uu. */
UCLASS()
class RTSUNITTEMPLATE_API UNavArea_BuildingGap6 : public UNavArea_BuildingGap
{
	GENERATED_BODY()
public:
	UNavArea_BuildingGap6(const FObjectInitializer& ObjectInitializer) : Super(ObjectInitializer) { DrawColor = FColor(255,70,0); }
};

/** Building gap narrower than 320 uu. */
UCLASS()
class RTSUNITTEMPLATE_API UNavArea_BuildingGap7 : public UNavArea_BuildingGap
{
	GENERATED_BODY()
public:
	UNavArea_BuildingGap7(const FObjectInitializer& ObjectInitializer) : Super(ObjectInitializer) { DrawColor = FColor(255,40,40); }
};

/** Building gap narrower than 400 uu. */
UCLASS()
class RTSUNITTEMPLATE_API UNavArea_BuildingGap8 : public UNavArea_BuildingGap
{
	GENERATED_BODY()
public:
	UNavArea_BuildingGap8(const FObjectInitializer& ObjectInitializer) : Super(ObjectInitializer) { DrawColor = FColor(220,0,80); }
};

/** Building gap narrower than 480 uu. */
UCLASS()
class RTSUNITTEMPLATE_API UNavArea_BuildingGap9 : public UNavArea_BuildingGap
{
	GENERATED_BODY()
public:
	UNavArea_BuildingGap9(const FObjectInitializer& ObjectInitializer) : Super(ObjectInitializer) { DrawColor = FColor(180,0,120); }
};

