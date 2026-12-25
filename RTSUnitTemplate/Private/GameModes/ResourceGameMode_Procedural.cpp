// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AResourceGameMode: procedural resource spawning (split from ResourceGameMode.cpp, 22.12.2026 - no logic change).

#include "GameModes/ResourceGameMode.h"
#include "Core/RTSLog.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "EngineUtils.h" // For TActorIterator
#include "Actors/WorkArea.h"
#include "Actors/WinLoseConfigActor.h"
#include "Actors/LogisticsRoad.h"
#include "Actors/ResourceClusterMarker.h"
#include "Procedural/FullProceduralMapComponent.h"
#include "Characters/Unit/BuildingBase.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "Controller/PlayerController/WidgetController.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "GameStates/ResourceGameState.h"
#include "Net/UnrealNetwork.h"
#include "Core/RTSSupplyMeasurement.h"
#include "GameFramework/PlayerStart.h"
#include "NavigationSystem.h"
#include "Engine/StaticMesh.h"
#include "NavigationData.h"
#include "Math/RandomStream.h"
#include "System/MapSwitchSubsystem.h"
#include "Engine/GameInstance.h"
#include "HAL/IConsoleManager.h"


void AResourceGameMode::GrowResources()
{
	const FProceduralSettings& S = ProceduralSettings;
	GrowingAreas.RemoveAll([](const TWeakObjectPtr<AWorkArea>& Area) { return !Area.IsValid(); });
	int32 Grown = 0, Reappeared = 0;
	for (const TWeakObjectPtr<AWorkArea>& Weak : GrowingAreas)
	{
		AWorkArea* Area = Weak.Get();
		if (Area->AvailableResourceAmount >= Area->MaxAvailableResourceAmount || FMath::FRand() >= S.GrowthChance)
		{
			continue;
		}
		const bool bWasEmpty = Area->bDepleted;
		Area->AddResourceAmount(FMath::FRandRange(FMath::Min(S.GrowthMin, S.GrowthMax), FMath::Max(S.GrowthMin, S.GrowthMax)));
		++Grown;
		Reappeared += bWasEmpty && !Area->bDepleted ? 1 : 0;
	}
}

void AResourceGameMode::SpawnProceduralResources(bool bMarkersOnly)
{
	UWorld* World = GetWorld();
	UNavigationSystemV1* NavSys = World ? FNavigationSystem::GetCurrent<UNavigationSystemV1>(World) : nullptr;
	const ANavigationData* NavData = NavSys ? NavSys->GetDefaultNavDataInstance(FNavigationSystem::DontCreate) : nullptr;
	if (!NavData)
	{
		return;
	}
	const FProceduralSettings& S = ProceduralSettings;

	// Full procedural map: only spots a path leads to from the human main base (no cut-off plateau).
	const UFullProceduralMapComponent* FullMap = FullProcedural && FullProcedural->IsMapActive() ? FullProcedural.Get() : nullptr;
	auto IsReachable = [FullMap](const FVector& P) { return !FullMap || FullMap->IsReachable(P); };

	// 1) Remove the map's resource places (not with bMarkersOnly); remember their classes (and scale) as the
	//    defaults per type.
	TArray<UClass*> MapClasses[3];
	TMap<UClass*, FVector> MapScale;
	TArray<AWorkArea*> ToRemove;
	TArray<FVector> Blocked;   // player starts, buildings, other areas
	for (TActorIterator<AWorkArea> It(World); It; ++It)
	{
		AWorkArea* Area = *It;
		if (!IsValid(Area)) continue;
		if (Area->Type.GetValue() <= WorkAreaData::Legendary)
		{
			if (Area->Type.GetValue() <= WorkAreaData::Tertiary)
			{
				MapClasses[Area->Type.GetValue()].AddUnique(Area->GetClass());
				MapScale.FindOrAdd(Area->GetClass(), Area->GetActorScale3D());
			}
			ToRemove.Add(Area);
		}
		else
		{
			Blocked.Add(Area->GetActorLocation());
		}
	}
	if (bMarkersOnly)
	{
		ToRemove.Reset();
	}
	for (AWorkArea* Area : ToRemove)
	{
		Area->Destroy();
	}
	TArray<AResourceClusterMarker*> Markers;
	for (TActorIterator<AResourceClusterMarker> It(World); It; ++It)
	{
		Markers.Add(*It);
	}
	// Start positions for the start clusters: the main base (CollectAndStore) nearest to each player start,
	// without one in MainBaseReach the player start itself. Positions close together (several slots of one
	// team at its main building) count once.
	TArray<FVector> PlayerStarts;
	for (TActorIterator<APlayerStart> It(World); It; ++It)
	{
		PlayerStarts.Add(It->GetActorLocation());
		Blocked.Add(It->GetActorLocation());
	}
	TArray<FVector> MainBases;
	for (TActorIterator<ABuildingBase> It(World); It; ++It)
	{
		Blocked.Add(It->GetActorLocation());
		if (It->BaseType == EBaseType::CollectAndStore)
		{
			MainBases.Add(It->GetActorLocation());
		}
	}
	TArray<FVector> Starts;
	for (const FVector& PlayerStart : PlayerStarts)
	{
		FVector Location = PlayerStart;
		float BestDistSq = FMath::Square(S.MainBaseReach);
		for (const FVector& Base : MainBases)
		{
			const float DistSq = FVector::DistSquared2D(Base, PlayerStart);
			if (DistSq < BestDistSq)
			{
				BestDistSq = DistSq;
				Location = Base;
			}
		}
		bool bNear = false;
		for (const FVector& Other : Starts)
		{
			bNear |= FVector::DistSquared2D(Other, Location) < FMath::Square(2.f * S.StartClusterMinDistance);
		}
		if (!bNear)
		{
			Starts.Add(Location);
		}
	}

	const TArray<TSubclassOf<AWorkArea>>* Overrides[3] = { &S.PrimaryClasses, &S.SecondaryClasses, &S.TertiaryClasses };
	TArray<UClass*> Classes[3];
	for (int32 T = 0; T < 3; ++T)
	{
		for (const TSubclassOf<AWorkArea>& C : *Overrides[T])
		{
			if (*C) Classes[T].AddUnique(*C);
		}
		if (Classes[T].Num() == 0) Classes[T] = MapClasses[T];
	}
	const float Weights[3] = {
		Classes[0].Num() ? S.PrimaryFrequency : 0.f,
		Classes[1].Num() ? S.SecondaryFrequency : 0.f,
		Classes[2].Num() ? S.TertiaryFrequency : 0.f };
	const float WeightSum = Weights[0] + Weights[1] + Weights[2];
	if (WeightSum <= 0.f)
	{
		return;
	}

	// 2) How many clusters: density per 100 m x 100 m of the navmesh's bounds.
	const FBox Bounds = NavData->GetBounds();
	const FVector Size = Bounds.GetSize();
	const float Area100m = Bounds.IsValid ? float(Size.X * Size.Y) / (10000.f * 10000.f) : 0.f;
	// Full procedural map: only the reachable part of the navmesh counts (else the clusters crowd into it).
	const float ReachShare = FullMap ? FMath::Clamp(FullMap->GetReachableShare(), 0.05f, 1.f) : 1.f;
	const int32 Wanted = bMarkersOnly ? 0 : FMath::Min(S.MaxClusters, FMath::RoundToInt(Area100m * ReachShare * S.ClusterDensity));

	// Seed 0: a new layout every start - clock and CPU cycles, so two starts never share it. Everything
	// random below comes from this stream (also the candidate spots), so a fixed Seed repeats the layout.
	const int32 UsedSeed = S.Seed != 0 ? S.Seed
		: int32(uint32(FPlatformTime::Cycles64()) ^ uint32(FDateTime::Now().GetTicks()) ^ uint32(FDateTime::Now().GetTicks() >> 32));
	FRandomStream Random(UsedSeed);
	const FVector Extent(60.f, 60.f, 300.f);
	const int32 MaxPlaces = FMath::Max(1, S.ClusterSize);
	const int32 MinPlaces = FMath::Clamp(S.MinClusterSize, 1, MaxPlaces);
	// Random offset of every place (ClusterJitter); places keep (1 - Jitter) x their plan's gap from each other.
	const float Jitter = FMath::Clamp(S.ClusterJitter, 0.f, 0.45f);
	// Half the width of the largest resource place on the ground (its mesh x its scale). Places keep twice that
	// (plus a margin) apart - the meshes must not overlap - and that much more from cliffs and walls (14.11.2026:
	// a field was found half on a cliff edge, its crystals inside each other).
	float Footprint = 0.f;
	for (int32 T = 0; T < 3; ++T)
	{
		for (UClass* C : Classes[T])
		{
			const AWorkArea* CDO = C ? C->GetDefaultObject<AWorkArea>() : nullptr;
			const UStaticMesh* Mesh = CDO && CDO->Mesh ? CDO->Mesh->GetStaticMesh() : nullptr;
			if (!Mesh)
			{
				continue;
			}
			const FVector Ext = Mesh->GetBounds().BoxExtent * CDO->Mesh->GetRelativeScale3D().GetAbs()
				* (MapScale.Contains(C) ? MapScale[C].GetAbs() : FVector::OneVector);
			// Size2D, not max(X, Y): every place gets a random yaw, a turned box reaches out to its corner
			// (19.11.2026: crystals of neighbouring places stood inside each other).
			Footprint = FMath::Max(Footprint, static_cast<float>(FVector2D(Ext.X, Ext.Y).Size()));
		}
	}
	Footprint = FMath::Min(Footprint, 700.f);
	// No two places closer than this, whatever the cluster plan says (a ring of many places has a small gap).
	const float MinAbsoluteGap = 2.f * Footprint + 40.f;
	const float Spacing = FMath::Max(S.ClusterSpacing, (2.f * Footprint + 60.f) / (1.f - Jitter));
	const float JitterRadius = Jitter * Spacing;
	const int32 JitterTries = Jitter > 0.f ? 5 : 1;
	TArray<FVector> AllPlaces;

	// Open, flat ground around P: the navmesh reaches OpenRadius + Radius in 8 directions, no wall in between
	// (a passage or a narrow spot fails) and no more than MaxHeightDifference up or down (a ramp fails).
	auto IsOpenGround = [&](const FVector& P, float Radius) -> bool
	{
		const float TestRadius = S.OpenRadius + Radius;
		for (int32 i = 0; i < 8; ++i)
		{
			const FVector Dir = FVector(1.f, 0.f, 0.f).RotateAngleAxis(45.f * i, FVector::UpVector);
			const FVector Q = P + Dir * TestRadius;
			FNavLocation OnNav;
			if (!NavSys->ProjectPointToNavigation(Q, OnNav, Extent)
				|| FVector::Dist2D(OnNav.Location, Q) > 40.f
				|| FMath::Abs(OnNav.Location.Z - P.Z) > S.MaxHeightDifference)
			{
				return false;
			}
			FVector Hit;
			if (UNavigationSystemV1::NavigationRaycast(World, P, OnNav.Location, Hit))
			{
				return false;
			}
		}
		return true;
	};

	auto GroundBelow = [&](const FVector& P) -> FVector
	{
		TArray<FHitResult> Hits;
		FCollisionQueryParams Params(SCENE_QUERY_STAT(ProceduralResourceGround), false);
		FCollisionObjectQueryParams Objects(ECC_WorldStatic);
		World->LineTraceMultiByObjectType(Hits, P + FVector(0.f, 0.f, 200.f), P - FVector(0.f, 0.f, 600.f), Objects, Params);
		for (const FHitResult& Hit : Hits)
		{
			// Hidden actors are not ground (a full procedural map hides the old landscape).
			if (!Hit.GetActor() || !Hit.GetActor()->IsHidden())
			{
				return Hit.Location;
			}
		}
		return P;
	};

	TArray<FVector> Centres;
	TArray<float> CentreRadii;
	int32 Spawned = 0;

	// EdgeDistance (+ the place's own footprint) to the navmesh's edge in 8 directions: the navmesh is there, no
	// wall in between, and neither the navmesh nor the ground drops or rises much (a cliff edge whose slope still
	// carries navmesh passed before).
	auto HasEdgeClearance = [&](const FVector& P, float EdgeDistance) -> bool
	{
		if (EdgeDistance <= 0.f)
		{
			return true;
		}
		const float Reach = EdgeDistance + Footprint;
		const float GroundZ = GroundBelow(P).Z;
		for (int32 i = 0; i < 8; ++i)
		{
			for (const float Part : { 0.5f, 1.f })
			{
				const FVector Q = P + FVector(1.f, 0.f, 0.f).RotateAngleAxis(45.f * i, FVector::UpVector) * Reach * Part;
				FNavLocation OnNav;
				FVector Hit;
				if (!NavSys->ProjectPointToNavigation(Q, OnNav, Extent) || FVector::Dist2D(OnNav.Location, Q) > 40.f
					|| FMath::Abs(OnNav.Location.Z - P.Z) > S.MaxHeightDifference * 1.5f
					|| FMath::Abs(GroundBelow(OnNav.Location).Z - GroundZ) > S.MaxHeightDifference * 1.5f
					|| UNavigationSystemV1::NavigationRaycast(World, P, OnNav.Location, Hit))
				{
					return false;
				}
			}
		}
		return true;
	};

	// Type by the frequencies.
	auto PickType = [&]() -> int32
	{
		float Pick = Random.FRand() * WeightSum;
		int32 Type = 0;
		while (Type < 2 && Pick >= Weights[Type]) { Pick -= Weights[Type]; ++Type; }
		return Weights[Type] > 0.f ? Type : 0;
	};

	// Cluster mixes (see PrimaryOnlyClusterWeight ...): the types of each, without those that have no class.
	// All weights 0: one type per cluster by the frequencies.
	constexpr int32 MixCount = 4;
	const TArray<int32> MixDefs[MixCount] = { { 0 }, { 0, 1 }, { 0, 2 }, { 1, 2 } };
	const float MixWeightsIn[MixCount] = { S.PrimaryOnlyClusterWeight, S.PrimarySecondaryClusterWeight,
		S.PrimaryTertiaryClusterWeight, S.SecondaryTertiaryClusterWeight };
	TArray<int32> Mixes[MixCount];
	float MixWeights[MixCount];
	float MixWeightSum = 0.f;
	for (int32 m = 0; m < MixCount; ++m)
	{
		for (int32 T : MixDefs[m])
		{
			if (Classes[T].Num() > 0) Mixes[m].Add(T);
		}
		MixWeights[m] = Mixes[m].Num() > 0 ? MixWeightsIn[m] : 0.f;
		MixWeightSum += MixWeights[m];
	}
	int32 MixClusters[MixCount + 1] = { 0, 0, 0, 0, 0 }; // the last: by the frequencies

	// A mix by the weights; INDEX_NONE: all weights 0.
	auto PickMix = [&]() -> int32
	{
		if (MixWeightSum <= 0.f)
		{
			return INDEX_NONE;
		}
		float Pick = Random.FRand() * MixWeightSum;
		int32 Found = INDEX_NONE;
		for (int32 m = 0; m < MixCount; ++m)
		{
			if (MixWeights[m] <= 0.f) continue;
			Found = m;
			if (Pick < MixWeights[m]) break;
			Pick -= MixWeights[m];
		}
		return Found;
	};

	// Type of every place of a cluster of mix Mix with Num places: every type of the mix at least once, the
	// rest at random, shuffled. INDEX_NONE: one type by the frequencies. Placed clusters are counted in SpawnCluster.
	auto MakePlaceTypes = [&](int32 Mix, int32 Num) -> TArray<int32>
	{
		const TArray<int32> Chosen = Mix != INDEX_NONE ? Mixes[Mix] : TArray<int32>{ PickType() };
		TArray<int32> Types;
		Types.SetNum(Num);
		for (int32 n = 0; n < Num; ++n)
		{
			Types[n] = n < Chosen.Num() ? Chosen[n] : Chosen[Random.RandHelper(Chosen.Num())];
		}
		for (int32 n = Num - 1; n > 0; --n)
		{
			Types.Swap(n, Random.RandHelper(n + 1));
		}
		return Types;
	};

	// A shape by the ...ShapeWeight (all 0: Ring).
	auto PickShape = [&]() -> EResourceClusterShape
	{
		const float W[3] = { S.RingShapeWeight, S.TriangleShapeWeight, S.LineShapeWeight };
		const float Sum = W[0] + W[1] + W[2];
		if (Sum <= 0.f)
		{
			return EResourceClusterShape::Ring;
		}
		float Pick = Random.FRand() * Sum;
		int32 i = 0;
		while (i < 2 && (W[i] <= 0.f || Pick >= W[i])) { Pick -= W[i]; ++i; }
		return i == 0 ? EResourceClusterShape::Ring : i == 1 ? EResourceClusterShape::Triangle : EResourceClusterShape::Line;
	};

	// Offsets of Num places around the cluster centre, neighbours Spacing apart.
	auto MakeOffsets = [&](EResourceClusterShape Shape, int32 Num) -> TArray<FVector2D>
	{
		TArray<FVector2D> Offsets;
		if (Num <= 1)
		{
			Offsets.Add(FVector2D::ZeroVector);
			return Offsets;
		}
		if (Shape == EResourceClusterShape::Line)
		{
			// A row, the middle bent sideways by up to a quarter of the spacing.
			const float Half = 0.5f * float(Num - 1);
			const float Bend = Random.FRandRange(-0.25f, 0.25f) * Spacing;
			for (int32 n = 0; n < Num; ++n)
			{
				const float U = (float(n) - Half) / Half;
				Offsets.Add(FVector2D((float(n) - Half) * Spacing, Bend * (1.f - U * U)));
			}
			return Offsets;
		}
		const float Sqrt3 = FMath::Sqrt(3.f);
		auto Corner = [](int32 i, float Radius)
		{
			const float A = 0.5f * PI + 2.f * PI * float(i) / 3.f;
			return FVector2D(FMath::Cos(A), FMath::Sin(A)) * Radius;
		};
		if (Shape == EResourceClusterShape::Triangle && Num >= 3)
		{
			if (Num == 3)
			{
				for (int32 i = 0; i < 3; ++i) Offsets.Add(Corner(i, Spacing / Sqrt3));
			}
			else if (Num == 4)
			{
				// The corners Spacing from the one in the centre.
				for (int32 i = 0; i < 3; ++i) Offsets.Add(Corner(i, Spacing));
				Offsets.Add(FVector2D::ZeroVector);
			}
			else if (Num <= 6)
			{
				// Side 2 x Spacing: the corners, then the middles of the edges.
				for (int32 i = 0; i < 3; ++i) Offsets.Add(Corner(i, 2.f * Spacing / Sqrt3));
				for (int32 i = 0; i < 3 && Offsets.Num() < Num; ++i) Offsets.Add(0.5f * (Corner(i, 2.f * Spacing / Sqrt3) + Corner((i + 1) % 3, 2.f * Spacing / Sqrt3)));
			}
			else
			{
				// Rows of a triangular grid (1, 2, 3, ... places), around their centre.
				FVector2D Sum = FVector2D::ZeroVector;
				for (int32 Row = 0; Offsets.Num() < Num; ++Row)
				{
					for (int32 j = 0; j <= Row && Offsets.Num() < Num; ++j)
					{
						Offsets.Add(FVector2D((float(j) - 0.5f * float(Row)) * Spacing, float(Row) * Spacing * 0.5f * Sqrt3));
						Sum += Offsets.Last();
					}
				}
				for (FVector2D& O : Offsets) O -= Sum / float(Num);
			}
			return Offsets;
		}
		// Ring: up to 6 on a ring with Spacing between neighbours (3 = a triangle), more: one in the centre and
		// the rest on a ring of radius Spacing.
		const bool bCentrePlace = Num > 6;
		const int32 RingCount = bCentrePlace ? Num - 1 : Num;
		const float Radius = bCentrePlace ? Spacing : Spacing / (2.f * FMath::Sin(PI / float(RingCount)));
		if (bCentrePlace)
		{
			Offsets.Add(FVector2D::ZeroVector);
		}
		for (int32 i = 0; i < RingCount; ++i)
		{
			const float A = 2.f * PI * float(i) / float(RingCount);
			Offsets.Add(FVector2D(FMath::Cos(A), FMath::Sin(A)) * Radius);
		}
		return Offsets;
	};

	// One cluster: its mix, the type and the offset of every place, and how far its places reach.
	struct FClusterPlan
	{
		int32 Mix = INDEX_NONE;
		TArray<int32> Types;
		TArray<FVector2D> Offsets;
		float Radius = 0.f;
		float Gap = 0.f; // nearest two places
	};
	auto MakePlan = [&](int32 Mix, EResourceClusterShape Shape, int32 Num) -> FClusterPlan
	{
		FClusterPlan Plan;
		Plan.Mix = Mix;
		Plan.Types = MakePlaceTypes(Mix, Num);
		Plan.Offsets = MakeOffsets(Shape == EResourceClusterShape::Random ? PickShape() : Shape, Num);
		for (const FVector2D& O : Plan.Offsets)
		{
			Plan.Radius = FMath::Max(Plan.Radius, float(O.Size()));
		}
		Plan.Gap = Spacing;
		for (int32 a = 0; a < Plan.Offsets.Num(); ++a)
		{
			for (int32 b = a + 1; b < Plan.Offsets.Num(); ++b)
			{
				Plan.Gap = FMath::Min(Plan.Gap, float(FVector2D::Distance(Plan.Offsets[a], Plan.Offsets[b])));
			}
		}
		return Plan;
	};

	// The places of Plan around C, turned until every place is on the navmesh, clear of its edge (EdgeDistance)
	// and - MinToBlocked > 0 - that far from player starts and buildings, and - Anchor set -
	// StartClusterMinDistance from the main base. false: no turn fits. bForce: then the first turn anyway,
	// every place put onto the navmesh as near as it goes (a cluster placed by hand).
	auto SpawnCluster = [&](const FVector& C, const FClusterPlan& Plan, float MinToBlocked, const FVector* Anchor, float EdgeDistance, bool bForce = false) -> bool
	{
		TArray<FVector> Places;
		const float Turn0 = Random.FRand() * 360.f;
		// Far enough from the places of this cluster and of the clusters before - no overlap.
		const float MinPlaceGap = FMath::Max((1.f - Jitter) * Plan.Gap, MinAbsoluteGap);
		auto IsClear = [&](const FVector& P)
		{
			for (const FVector& Q : Places)
			{
				if (FVector::DistSquared2D(Q, P) < FMath::Square(MinPlaceGap)) return false;
			}
			for (const FVector& Q : AllPlaces)
			{
				if (FVector::DistSquared2D(Q, P) < FMath::Square(MinPlaceGap)) return false;
			}
			return true;
		};
		for (int32 Turn = 0; Turn < (bForce ? 9 : 8) && Places.Num() == 0; ++Turn)
		{
			const bool bForced = Turn == 8;
			bool bFits = true;
			for (int32 n = 0; n < Plan.Offsets.Num() && bFits; ++n)
			{
				const FVector2D O = Plan.Offsets[n].GetRotated(Turn0 + (bForced ? 0.f : 45.f * Turn));
				const FVector Spot = C + FVector(O.X, O.Y, 0.f);
				// A few random offsets (ClusterJitter), the last try the spot itself.
				bool bPlaced = false;
				for (int32 Try = 0; Try < JitterTries && !bPlaced; ++Try)
				{
					FVector P = Spot;
					if (Try < JitterTries - 1)
					{
						const FVector2D J = FVector2D(Random.FRandRange(-1.f, 1.f), Random.FRandRange(-1.f, 1.f)).GetClampedToMaxSize(1.f) * JitterRadius;
						P += FVector(J.X, J.Y, 0.f);
					}
					FNavLocation OnNav;
					if (bForced)
					{
						if (NavSys->ProjectPointToNavigation(P, OnNav, FVector(Spacing, Spacing, 500.f)))
						{
							P = OnNav.Location;
						}
						// Even a hand-placed cluster never puts a place onto another one: a spot that is not
						// clear is left out (the cluster gets one place less) instead of overlapping.
						if (IsClear(P))
						{
							Places.Add(P);
							bPlaced = true;
						}
						continue;
					}
					bool bOk = NavSys->ProjectPointToNavigation(P, OnNav, Extent) && FVector::Dist2D(OnNav.Location, P) <= 60.f;
					P = OnNav.Location;
					for (int32 i = 0; bOk && MinToBlocked > 0.f && i < Blocked.Num(); ++i)
					{
						bOk = FVector::DistSquared2D(Blocked[i], P) >= FMath::Square(MinToBlocked);
					}
					bOk = bOk && (!Anchor || FVector::DistSquared2D(*Anchor, P) >= FMath::Square(S.StartClusterMinDistance));
					bOk = bOk && IsClear(P) && HasEdgeClearance(P, EdgeDistance);
					if (bOk)
					{
						Places.Add(P);
						bPlaced = true;
					}
				}
				bFits = bPlaced || bForced;
			}
			if (!bFits)
			{
				Places.Reset();
			}
		}
		AllPlaces.Append(Places);
		for (int32 n = 0; n < Places.Num(); ++n)
		{
			const FVector& P = Places[n];
			const int32 Type = Plan.Types.IsValidIndex(n) ? Plan.Types[n] : Plan.Types[0];
			UClass* Class = Classes[Type][Random.RandHelper(Classes[Type].Num())];
			FActorSpawnParameters Params;
			Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
			const FTransform Transform(FRotator(0.f, Random.FRand() * 360.f, 0.f), GroundBelow(P),
				MapScale.Contains(Class) ? MapScale[Class] : FVector::OneVector);
			if (AWorkArea* Area = World->SpawnActor<AWorkArea>(Class, Transform, Params))
			{
				++Spawned;
				// Every place its own full amount; growing places may start empty (invisible until they grow).
				if (S.MaxAmount > 0.f)
				{
					const float Full = Random.FRandRange(FMath::Min(S.MinAmount, S.MaxAmount), S.MaxAmount);
					Area->MaxAvailableResourceAmount = FMath::Max(1.f, Full);
					Area->AvailableResourceAmount = Area->MaxAvailableResourceAmount;
				}
				if (S.bGrowingResources)
				{
					Area->bRegrows = true;
					GrowingAreas.Add(Area);
					if ((!Anchor || S.bEmptyStartAtBases) && Random.FRand() < S.EmptyStartShare)
					{
						Area->AvailableResourceAmount = 0.f;
						Area->SetDepleted(true);
					}
				}
			}
		}
		if (Places.Num() > 0)
		{
			++MixClusters[Plan.Mix != INDEX_NONE ? Plan.Mix : MixCount];
			Centres.Add(C);
			CentreRadii.Add(Plan.Radius);
		}
		return Places.Num() > 0;
	};

	// 3) The clusters placed by hand (AResourceClusterMarker): always, where the marker stands, always full size
	//    unless the marker says otherwise. Edge distance if it fits, else less, else as near as it goes.
	for (const AResourceClusterMarker* Marker : Markers)
	{
		int32 Mix = Marker->Mix == EResourceClusterMix::Random ? INDEX_NONE : int32(Marker->Mix) - 1;
		if (Mix == INDEX_NONE || !Mixes[Mix].Num())
		{
			Mix = PickMix();
		}
		const FClusterPlan Plan = MakePlan(Mix, Marker->Shape, Marker->Size > 0 ? Marker->Size : MaxPlaces);
		FVector C = Marker->GetActorLocation();
		FNavLocation OnNav;
		if (NavSys->ProjectPointToNavigation(C, OnNav, FVector(500.f, 500.f, 1000.f)))
		{
			C = OnNav.Location;
		}
		FVector Reachable;
		if (!IsReachable(C) && FullMap && FullMap->FindReachableNavPoint(C, Reachable))
		{
			C = Reachable;
		}
		if (!SpawnCluster(C, Plan, 0.f, nullptr, S.MinEdgeDistance)
			&& !SpawnCluster(C, Plan, 0.f, nullptr, 0.5f * S.MinEdgeDistance))
		{
			SpawnCluster(C, Plan, 0.f, nullptr, 0.f, /*bForce=*/true);
		}
	}
	const int32 MarkerCentres = Centres.Num();

	// 4) Start clusters: every main base gets the same ones (mix, shape, full size), just outside the main
	//    building's distance to resources. Open ground first; where there is none, any navmesh at that
	//    distance with half the edge distance.
	TArray<int32> StartTypes;
	for (int32 T = 0; T < 3; ++T)
	{
		if (Weights[T] > 0.f) StartTypes.Add(T);
	}
	// The same plans for every base (fair start): the first one only Primary (bFirstStartClusterPrimaryOnly,
	// if it has a class), the others by the weights.
	TArray<FClusterPlan> StartPlans;
	for (int32 k = 0; !bMarkersOnly && k < S.StartClusters && StartTypes.Num() > 0; ++k)
	{
		const int32 Mix = k == 0 && S.bFirstStartClusterPrimaryOnly && Classes[0].Num() > 0 ? 0 : PickMix();
		StartPlans.Add(MakePlan(Mix, EResourceClusterShape::Random, MaxPlaces));
		if (Mix == INDEX_NONE)
		{
			// No mix weights: as before, the first start cluster Primary, the next the next type.
			StartPlans[k].Types.Init(StartTypes[k % StartTypes.Num()], MaxPlaces);
		}
	}
	int32 StartCentres = 0;
	const FVector StartExtent(250.f, 250.f, 500.f);
	for (int32 s = 0; s < Starts.Num() && StartPlans.Num() > 0; ++s)
	{
		const FVector& Start = Starts[s];
		const float BaseAngle = Random.FRand() * 360.f;
		for (int32 k = 0; k < StartPlans.Num(); ++k)
		{
			const FClusterPlan& Plan = StartPlans[k];
			const float StartReach = S.StartClusterMinDistance + Plan.Radius * 1.15f + 50.f;
			bool bPlaced = false;
			for (int32 Pass = 0; Pass < 2 && !bPlaced; ++Pass)
			{
				for (int32 Try = 0; Try < 48 && !bPlaced; ++Try)
				{
					// Spread evenly around the start, each try a little further round - and from the second
					// round on a little further out.
					const float Angle = BaseAngle + 360.f * float(k) / float(StartPlans.Num()) + float(((Try % 18) + 1) / 2) * 20.f * ((Try & 1) ? 1.f : -1.f);
					const float Dist = StartReach + Random.FRand() * S.StartClusterSpread * (1.f + float(Try / 18));
					FNavLocation OnNav;
					if (!NavSys->ProjectPointToNavigation(Start + FVector(1.f, 0.f, 0.f).RotateAngleAxis(Angle, FVector::UpVector) * Dist, OnNav, StartExtent))
					{
						continue;
					}
					const FVector C = OnNav.Location;
					bool bFree = FMath::Abs(C.Z - Start.Z) < 600.f
						&& FVector::DistSquared2D(Start, C) >= FMath::Square(StartReach - 60.f);
					for (int32 i = 0; bFree && i < Blocked.Num(); ++i)
					{
						bFree = FVector::DistSquared2D(Blocked[i], C) >= FMath::Square(S.StartClusterClearance + Plan.Radius);
					}
					for (int32 i = 0; bFree && i < Centres.Num(); ++i)
					{
						bFree = FVector::DistSquared2D(Centres[i], C) >= FMath::Square(Plan.Radius + CentreRadii[i] + 600.f);
					}
					if (!bFree || (Pass == 0 && !IsOpenGround(C, Plan.Radius)) || !IsReachable(C)
						|| !SpawnCluster(C, Plan, S.StartClusterClearance, &Start,
							Pass == 0 ? S.MinEdgeDistance : 0.5f * S.MinEdgeDistance))
					{
						continue;
					}
					++StartCentres;
					bPlaced = true;
				}
			}
		}
	}

	// 5) The rest, anywhere on open ground away from the bases, the markers' clusters and each other.
	// Candidates: random spots in the navmesh's bounds from the stream, put onto the navmesh (misses are
	// skipped - hence more tries).
	const int32 FixedCentres = MarkerCentres + StartCentres;
	const int32 MaxTries = FMath::Max(1, Wanted) * 150;
	const FVector ProbeExtent(150.f, 150.f, FMath::Max(500.f, float(Size.Z) + 500.f));
	for (int32 Try = 0; Try < MaxTries && Centres.Num() - FixedCentres < Wanted && Bounds.IsValid; ++Try)
	{
		FNavLocation Candidate;
		const FVector Probe(Random.FRandRange(Bounds.Min.X, Bounds.Max.X), Random.FRandRange(Bounds.Min.Y, Bounds.Max.Y), Bounds.GetCenter().Z);
		if (!NavSys->ProjectPointToNavigation(Probe, Candidate, ProbeExtent))
		{
			continue;
		}
		const FVector C = Candidate.Location;
		bool bFree = true;
		for (const FVector& O : Centres)
		{
			if (FVector::DistSquared2D(O, C) < FMath::Square(S.MinClusterDistance)) { bFree = false; break; }
		}
		for (int32 i = 0; bFree && i < Blocked.Num(); ++i)
		{
			if (FVector::DistSquared2D(Blocked[i], C) < FMath::Square(S.MinDistanceToBases)) bFree = false;
		}
		if (!bFree)
		{
			continue;
		}

		const FClusterPlan Plan = MakePlan(PickMix(), EResourceClusterShape::Random, Random.RandRange(MinPlaces, MaxPlaces));
		if (IsOpenGround(C, Plan.Radius) && IsReachable(C))
		{
			SpawnCluster(C, Plan, 0.f, nullptr, S.MinEdgeDistance);
		}
	}
}
