// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "System/RTSBuildingGapSubsystem.h"
#include "Core/RTSLog.h"

#include "Components/BoxComponent.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "NavigationSystem.h"
#include "NavigationData.h"
#include "NavModifierComponent.h"
#include "NavAreas/NavArea_BuildingGap.h"

static TAutoConsoleVariable<int32> CVarRTS_BuildingGaps(
	TEXT("RTS.Nav.BuildingGaps"),
	1,
	TEXT("1 = narrow gaps between buildings get a size tier on the navmesh; units too wide for a gap path around it. ")
	TEXT("0 = off (applies to buildings registered afterwards and to new path requests)."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarRTS_GapPassFactor(
	TEXT("RTS.Nav.GapPassFactor"),
	0.85f,
	TEXT("A unit fits through a building gap if gap width >= 2 x half width x this factor (Vector 32 -> 54 uu, a 70 uu ")
	TEXT("reactor slot stays open for it; a tank with 100 needs 170, a RelayIFV with box half width 91 needs 155)."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarRTS_GapPassFactorBox(
	TEXT("RTS.Nav.GapPassFactorBox"),
	1.0f,
	TEXT("Same as RTS.Nav.GapPassFactor for units with a collision box (vehicles): a hull does not squeeze, so a 154 uu wide ")
	TEXT("RelayIFV does not take a 150 uu gap."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarRTS_GapLog(
	TEXT("RTS.Nav.GapLog"),
	0,
	TEXT("1 = log every building gap marker (width, tier, box)."),
	ECVF_Default);

const float URTSBuildingGapSubsystem::GapTierWidths[URTSBuildingGapSubsystem::NumGapTiers] =
	{ 40.f, 56.f, 80.f, 110.f, 140.f, 180.f, 240.f, 320.f, 400.f, 480.f };

namespace
{
	TSubclassOf<UNavArea> GapAreaForTier(int32 Tier)
	{
		switch (Tier)
		{
		case 0: return UNavArea_BuildingGap0::StaticClass();
		case 1: return UNavArea_BuildingGap1::StaticClass();
		case 2: return UNavArea_BuildingGap2::StaticClass();
		case 3: return UNavArea_BuildingGap3::StaticClass();
		case 4: return UNavArea_BuildingGap4::StaticClass();
		case 5: return UNavArea_BuildingGap5::StaticClass();
		case 6: return UNavArea_BuildingGap6::StaticClass();
		case 7: return UNavArea_BuildingGap7::StaticClass();
		case 8: return UNavArea_BuildingGap8::StaticClass();
		default: return UNavArea_BuildingGap9::StaticClass();
		}
	}

	/** True if the two boxes overlap in XY by more than 1 uu (touching edges do not count). */
	bool Overlaps2D(const FBox& A, const FBox& B)
	{
		return A.Min.X < B.Max.X - 1.f && B.Min.X < A.Max.X - 1.f && A.Min.Y < B.Max.Y - 1.f && B.Min.Y < A.Max.Y - 1.f;
	}

	/** Tier of a gap width, INDEX_NONE = wide enough for everybody. */
	int32 TierOfWidth(float Width)
	{
		for (int32 i = 0; i < URTSBuildingGapSubsystem::NumGapTiers; ++i)
		{
			if (Width < URTSBuildingGapSubsystem::GapTierWidths[i])
			{
				return i;
			}
		}
		return INDEX_NONE;
	}
}

int32 URTSBuildingGapSubsystem::GetPassClass(float HalfWidth, bool bRigidHull)
{
	if (HalfWidth <= 0.f || CVarRTS_BuildingGaps.GetValueOnAnyThread() == 0)
	{
		return 0;
	}
	// Needed width, rounded up to the next tier border: a gap in tier i is narrower than GapTierWidths[i], so a unit that
	// needs up to GapTierWidths[m] has to avoid the tiers 0..m (conservative - a tank never squeezes through).
	const float Factor = bRigidHull ? CVarRTS_GapPassFactorBox.GetValueOnAnyThread() : CVarRTS_GapPassFactor.GetValueOnAnyThread();
	const float Needed = 2.f * HalfWidth * FMath::Max(Factor, 0.f);
	int32 PassClass = NumGapTiers;
	for (int32 m = 0; m < NumGapTiers; ++m)
	{
		if (Needed <= GapTierWidths[m])
		{
			PassClass = m + 1;
			break;
		}
	}
	return PassClass;
}

FSharedConstNavQueryFilter URTSBuildingGapSubsystem::GetPathFilter(const ANavigationData* NavData, const FSharedConstNavQueryFilter& BaseFilter, int32 PassClass)
{
	if (PassClass <= 0 || !NavData || !BaseFilter.IsValid())
	{
		return BaseFilter;
	}
	PassClass = FMath::Min(PassClass, NumGapTiers);

	FScopeLock Lock(&FilterLock);
	if (FilterNavData.Get() != NavData || FilterBase != BaseFilter.Get() || FiltersByClass.Num() != NumGapTiers + 1)
	{
		FiltersByClass.Reset();
		FiltersByClass.SetNum(NumGapTiers + 1);
		FilterNavData = NavData;
		FilterBase = BaseFilter.Get();
	}
	FSharedConstNavQueryFilter& Slot = FiltersByClass[PassClass];
	if (!Slot.IsValid())
	{
		FSharedNavQueryFilter Filter = BaseFilter->GetCopy();
		FString Ids;
		for (int32 Tier = 0; Tier < PassClass; ++Tier)
		{
			const int32 AreaId = NavData->GetAreaID(GapAreaForTier(Tier));
			Ids += FString::Printf(TEXT(" %d"), AreaId);
			if (AreaId != INDEX_NONE)
			{
				Filter->SetExcludedArea(static_cast<uint8>(AreaId));
			}
		}
		Slot = Filter;
	}
	return Slot;
}

void URTSBuildingGapSubsystem::AddObstacle(const AActor* Owner, const FBox& Bounds)
{
	if (!Owner || !Bounds.IsValid)
	{
		return;
	}
	RemoveObstacle(Owner);

	// A building placed into an existing gap closes it: drop the markers it overlaps (the new pairs follow below).
	for (int32 i = Markers.Num() - 1; i >= 0; --i)
	{
		if (Overlaps2D(Markers[i].Box, Bounds))
		{
			DestroyMarker(Markers[i]);
			Markers.RemoveAtSwap(i);
		}
	}
	Obstacles.Add(Owner, Bounds);

	if (CVarRTS_BuildingGaps.GetValueOnGameThread() == 0)
	{
		return;
	}

	const float MaxGap = GapTierWidths[NumGapTiers - 1];
	for (auto It = Obstacles.CreateIterator(); It; ++It)
	{
		const AActor* Other = It->Key.Get();
		if (!Other)
		{
			It.RemoveCurrent();
			continue;
		}
		if (Other == Owner)
		{
			continue;
		}
		const FBox& O = It->Value;

		// Different floors (e.g. a building on a plateau above another): no shared gap.
		if (Bounds.Min.Z > O.Max.Z + 50.f || O.Min.Z > Bounds.Max.Z + 50.f)
		{
			continue;
		}

		// Free distance along X and Y (negative = the projections overlap by that much).
		const float GapX = FMath::Max(O.Min.X - Bounds.Max.X, Bounds.Min.X - O.Max.X);
		const float GapY = FMath::Max(O.Min.Y - Bounds.Max.Y, Bounds.Min.Y - O.Max.Y);
		if (GapX > MaxGap || GapY > MaxGap || (GapX <= 0.f && GapY <= 0.f))
		{
			continue; // far apart, or touching/overlapping: the obstacles already close it
		}

		float Width;
		FBox Gap;
		const float ZMin = FMath::Min(Bounds.Min.Z, O.Min.Z);
		const float ZMax = FMath::Max(Bounds.Max.Z, O.Max.Z);
		if (GapX > 0.f && GapY <= 0.f)
		{
			// Side by side along X: the slot between them, as long as the shared Y range.
			Width = GapX;
			const float X0 = Bounds.Max.X < O.Min.X ? Bounds.Max.X : O.Max.X;
			Gap = FBox(FVector(X0, FMath::Max(Bounds.Min.Y, O.Min.Y), ZMin), FVector(X0 + GapX, FMath::Min(Bounds.Max.Y, O.Max.Y), ZMax));
		}
		else if (GapY > 0.f && GapX <= 0.f)
		{
			Width = GapY;
			const float Y0 = Bounds.Max.Y < O.Min.Y ? Bounds.Max.Y : O.Max.Y;
			Gap = FBox(FVector(FMath::Max(Bounds.Min.X, O.Min.X), Y0, ZMin), FVector(FMath::Min(Bounds.Max.X, O.Max.X), Y0 + GapY, ZMax));
		}
		else
		{
			// Diagonal: corner to corner. The rectangle between the two corners.
			Width = FMath::Sqrt(GapX * GapX + GapY * GapY);
			const float X0 = Bounds.Max.X < O.Min.X ? Bounds.Max.X : O.Max.X;
			const float Y0 = Bounds.Max.Y < O.Min.Y ? Bounds.Max.Y : O.Max.Y;
			Gap = FBox(FVector(X0, Y0, ZMin), FVector(X0 + GapX, Y0 + GapY, ZMax));
		}

		const int32 Tier = TierOfWidth(Width);
		if (Tier == INDEX_NONE)
		{
			continue;
		}
		// Another building stands in the gap (A - C - B in a row): not a gap between A and B. Marking it would turn the
		// footprint of C into walkable gap area (measured 21.12.2026: three reactors, the outer pair got a tier-9 box).
		bool bBlockedByThird = false;
		for (const TPair<TWeakObjectPtr<const AActor>, FBox>& Third : Obstacles)
		{
			if (Third.Key.Get() != Owner && Third.Key.Get() != Other && Third.Key.IsValid() && Overlaps2D(Gap, Third.Value))
			{
				bBlockedByThird = true;
				break;
			}
		}
		if (bBlockedByThird)
		{
			continue;
		}
		SpawnGapMarker(Owner, Other, Gap, Tier);
	}
}

void URTSBuildingGapSubsystem::SpawnGapMarker(const AActor* A, const AActor* B, const FBox& GapBox, int32 Tier)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	FActorSpawnParameters Params;
	Params.ObjectFlags |= RF_Transient;
	AActor* Proxy = World->SpawnActor<AActor>(AActor::StaticClass(), FTransform(GapBox.GetCenter()), Params);
	if (!Proxy)
	{
		return;
	}
	const FVector Extent = GapBox.GetExtent();
	UBoxComponent* BoxComp = NewObject<UBoxComponent>(Proxy);
	BoxComp->SetWorldLocation(GapBox.GetCenter());
	BoxComp->SetBoxExtent(Extent, false);
	BoxComp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Proxy->SetRootComponent(BoxComp);
	BoxComp->RegisterComponent();

	UNavModifierComponent* ModComp = NewObject<UNavModifierComponent>(Proxy);
	ModComp->SetAreaClass(GapAreaForTier(Tier));
	ModComp->FailsafeExtent = Extent;
	ModComp->RegisterComponent();

	if (UNavigationSystemV1* NavSys = FNavigationSystem::GetCurrent<UNavigationSystemV1>(World))
	{
		NavSys->AddDirtyArea(GapBox, ENavigationDirtyFlag::All);
	}

	FGapMarker& Marker = Markers.AddDefaulted_GetRef();
	Marker.A = A;
	Marker.B = B;
	Marker.Proxy = Proxy;
	Marker.Box = GapBox;
}

void URTSBuildingGapSubsystem::DestroyMarker(FGapMarker& Marker)
{
	if (AActor* Proxy = Marker.Proxy.Get())
	{
		Proxy->Destroy();
	}
	Marker.Proxy = nullptr;
	if (UWorld* World = GetWorld())
	{
		if (UNavigationSystemV1* NavSys = FNavigationSystem::GetCurrent<UNavigationSystemV1>(World))
		{
			NavSys->AddDirtyArea(Marker.Box, ENavigationDirtyFlag::All);
		}
	}
}

void URTSBuildingGapSubsystem::RemoveObstacle(const AActor* Owner)
{
	if (!Owner)
	{
		return;
	}
	Obstacles.Remove(Owner);
	for (int32 i = Markers.Num() - 1; i >= 0; --i)
	{
		FGapMarker& Marker = Markers[i];
		const bool bStale = !Marker.A.IsValid() || !Marker.B.IsValid();
		if (bStale || Marker.A.Get() == Owner || Marker.B.Get() == Owner)
		{
			DestroyMarker(Marker);
			Markers.RemoveAtSwap(i);
		}
	}
}

void URTSBuildingGapSubsystem::Deinitialize()
{
	Markers.Reset();
	Obstacles.Reset();
	{
		FScopeLock Lock(&FilterLock);
		FiltersByClass.Reset();
	}
	Super::Deinitialize();
}
