// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// ULogisticsSubsystem: roads and routes (split from LogisticsSubsystem.cpp, 22.12.2026 - no logic change).

#include "System/LogisticsSubsystem.h"
#include "Core/RTSLog.h"
#include "Actors/LogisticsRoad.h"
#include "Actors/LogisticsPipeline.h"
#include "Characters/Unit/BuildingBase.h"
#include "Characters/Unit/UnitBase.h"
#include "Components/CapsuleComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "DrawDebugHelpers.h"
#include "EngineUtils.h"
#include "Kismet/GameplayStatics.h"
#include "GameModes/ResourceGameMode.h"
#include "GAS/AttributeSetBase.h"
#include "Mass/UnitMassTag.h"
#include "MassEntitySubsystem.h"
#include "NavigationPath.h"
#include "NavigationSystem.h"
#include "NavFilters/NavFilter_LogisticsRoad.h"
#include "LogisticsSubsystem_Internal.h"


TArray<ALogisticsRoad*> ULogisticsSubsystem::GetRoadsOfTeam(int32 TeamId) const
{
	TArray<ALogisticsRoad*> Result;
	for (const auto& Pair : RoadsBySource)
	{
		if (ALogisticsRoad* Road = Pair.Value.Get())
		{
			if (Road->TeamId == TeamId)
			{
				Result.Add(Road);
			}
		}
	}
	return Result;
}

TArray<ALogisticsRoad*> ULogisticsSubsystem::GetSupplyRoadsOfTeam(int32 TeamId) const
{
	TArray<ALogisticsRoad*> Result;
	for (const auto& Pair : SupplyRoadsByConverter)
	{
		if (ALogisticsRoad* Road = Pair.Value.Get())
		{
			if (Road->TeamId == TeamId)
			{
				Result.Add(Road);
			}
		}
	}
	return Result;
}

// ---------------------------------------------------------------------------------------------
// Roads
// ---------------------------------------------------------------------------------------------

namespace
{
	/**
	 * Pushes the bend points of a navmesh path outwards. The path skirts the obstacle corners
	 * as tightly as units may - but a road is much wider and lay there with
	 * one half inside the tower. It is only moved if the new point and both segments to it
	 * lie freely on the allowed navmesh; otherwise half the distance, otherwise the point stays.
	 */
	void PushCornersOutward(TArray<FVector>& PointList, UNavigationSystemV1* NavSys, const ANavigationData* NavData,
		FSharedConstNavQueryFilter Filter, float SpacingDistance)
	{
		if (!NavSys || !NavData || PointList.Num() < 3 || SpacingDistance <= 0.f) return;

		const TArray<FVector> Original = PointList;
		for (int32 i = 1; i < Original.Num() - 1; ++i)
		{
			const FVector A = PointList[i - 1];
			const FVector B = Original[i];
			const FVector C = Original[i + 1];
			const FVector In = (FVector(B.X - A.X, B.Y - A.Y, 0.f)).GetSafeNormal();
			const FVector Out = (FVector(C.X - B.X, C.Y - B.Y, 0.f)).GetSafeNormal();
			if (In.IsNearlyZero() || Out.IsNearlyZero()) continue;
			// Barely bent: no obstacle to go around.
			if (FMath::Abs(In.X * Out.Y - In.Y * Out.X) < 0.05f && (In | Out) > 0.f) continue;

			// (Out - In) points to the inner side of the curve - that is where the circled obstacle lies.
			const FVector Outside = -(Out - In).GetSafeNormal();
			if (Outside.IsNearlyZero()) continue;

			for (const float Share : { 1.f, 0.5f })
			{
				const FVector CandidateEntry = B + Outside * (SpacingDistance * Share);
				FNavLocation On;
				if (!NavSys->ProjectPointToNavigation(CandidateEntry, On, FVector(20.f, 20.f, 500.f), NavData, Filter)
					|| FVector::DistSquared2D(On.Location, CandidateEntry) > FMath::Square(10.f))
				{
					continue;
				}
				FVector TraceHit;
				if (NavData->Raycast(A, On.Location, TraceHit, Filter) || NavData->Raycast(On.Location, C, TraceHit, Filter))
				{
					continue;
				}
				PointList[i] = On.Location;
				break;
			}
		}
	}
}

const FLogisticsRouteCache& ULogisticsSubsystem::GetOrComputeRoute(ABuildingBase* Source, ABuildingBase* Sink, AResourceGameMode* GameMode)
{
	const TPair<TWeakObjectPtr<ABuildingBase>, TWeakObjectPtr<ABuildingBase>> Key(Source, Sink);
	const double Now = GetWorld()->GetTimeSeconds();

	if (const FLogisticsRouteCache* Cached = RouteCache.Find(Key))
	{
		const bool bMoved =
			FVector::DistSquared2D(Cached->SourceLocation, Source->GetActorLocation()) > FMath::Square(200.f) ||
			FVector::DistSquared2D(Cached->SinkLocation, Sink->GetActorLocation()) > FMath::Square(200.f);
		// A failed ground search is retried now and then: the navmesh may simply not have been
		// built yet when the road was first made.
		const bool bRetryFailed = !Cached->bHasGroundLane && Now - Cached->ComputedAt > 10.0;
		if (!bMoved && !bRetryFailed)
		{
			return *Cached;
		}
	}

	FLogisticsRouteCache Route;
	Route.SourceLocation = Source->GetActorLocation();
	Route.SinkLocation = Sink->GetActorLocation();
	Route.ComputedAt = Now;

	const float Margin = GameMode->LogisticsEndMargin;
	FVector Start = GetBaseEdgePoint(Source, Sink->GetActorLocation(), Margin);
	FVector End = GetBaseEdgePoint(Sink, Source->GetActorLocation(), Margin);

	UWorld* World = GetWorld();
	if (UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(World))
	{
		// Only the free navmesh: buildings and closed walls are off limits for the road,
		// not merely expensive. Start and target are projected onto allowed area too - the
		// edge point at the building often still lies inside its blocked area.
		const ANavigationData* NavData = NavSys->GetDefaultNavDataInstance(FNavigationSystem::DontCreate);
		FSharedConstNavQueryFilter Filter = NavData
			? UNavigationQueryFilter::GetQueryFilter(*NavData, this, UNavFilter_LogisticsRoad::StaticClass())
			: nullptr;

		const FVector Extent(600.f, 600.f, 1500.f);
		FNavLocation StartNav;
		FNavLocation EndNav;
		const bool bStartOnNav = NavSys->ProjectPointToNavigation(Start, StartNav, Extent, NavData, Filter);
		const bool bEndOnNav = NavSys->ProjectPointToNavigation(End, EndNav, Extent, NavData, Filter);
		if (bStartOnNav) Start = StartNav.Location;
		if (bEndOnNav) End = EndNav.Location;

		if (bStartOnNav && bEndOnNav)
		{
			UNavigationPath* Path = UNavigationSystemV1::FindPathToLocationSynchronously(World, Start, End, nullptr, UNavFilter_LogisticsRoad::StaticClass());
			if (Path && Path->IsValid() && !Path->IsPartial() && Path->PathPoints.Num() >= 2)
			{
				Route.Points = Path->PathPoints;
				// Half a road width of air at the corners (cf. Margin in RerouteAroundObstacles).
				PushCornersOutward(Route.Points, NavSys, NavData, Filter, 100.f);
				Route.bHasGroundLane = true;
			}
			else
			{
				// No path over free area (e.g. walled in all around): better the old path with
				// costs than a straight line right through everything.
				UNavigationPath* EmergencyPath = UNavigationSystemV1::FindPathToLocationSynchronously(World, Start, End);
				if (EmergencyPath && EmergencyPath->IsValid() && !EmergencyPath->IsPartial() && EmergencyPath->PathPoints.Num() >= 2)
				{
					Route.Points = EmergencyPath->PathPoints;
					Route.bHasGroundLane = true;
				}
			}
		}
	}

	if (!Route.bHasGroundLane)
	{
		Route.Points = { Start, End };
	}

	for (int32 i = 1; i < Route.Points.Num(); ++i)
	{
		Route.Length += FVector::Dist(Route.Points[i - 1], Route.Points[i]);
	}

	return RouteCache.Add(Key, MoveTemp(Route));
}

void ULogisticsSubsystem::NotifyObstaclePlaced(const AActor* Building, const FBox& Bounds)
{
	if (Bounds.IsValid)
	{
		PendingObstacles.Add({ Building, Bounds, GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0 });
	}
}

void ULogisticsSubsystem::NotifyPassageChanged(const FBox& Bounds)
{
	if (Bounds.IsValid)
	{
		PendingObstacles.Add({ nullptr, Bounds, GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0, true });
	}
}

bool ULogisticsSubsystem::RouteCrossesBox(const TArray<FVector>& Points, const FBox& Box, float Margin)
{
	// 2D: the lane may float a little above or below the building's box.
	const FBox Flat(FVector(Box.Min.X - Margin, Box.Min.Y - Margin, -1.0e6), FVector(Box.Max.X + Margin, Box.Max.Y + Margin, 1.0e6));
	for (int32 i = 1; i < Points.Num(); ++i)
	{
		const FVector A = Points[i - 1];
		const FVector B = Points[i];
		if (Flat.IsInside(A) || Flat.IsInside(B) || FMath::LineBoxIntersection(Flat, A, B, B - A))
		{
			return true;
		}
	}
	return false;
}

void ULogisticsSubsystem::RerouteAroundObstacles(double Now)
{
	// The obstacle goes into the navmesh asynchronously: a path searched before that would run straight
	// through the building again. Wait until the dirty area is rebuilt (and a moment at least).
	UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(GetWorld());
	if (NavSys && (NavSys->HasDirtyAreasQueued() || NavSys->IsNavigationBuildInProgress()))
	{
		return;
	}
	for (const FPendingObstacle& Pending : PendingObstacles)
	{
		if (Now - Pending.Time < 0.3)
		{
			return;
		}
	}

	// Half a road wide around the building: a lane that only grazes it is rerouted as well.
	constexpr float Margin = 100.f;
	constexpr float PassageMargin = 600.f;
	int32 Dropped = 0;
	for (auto It = RouteCache.CreateIterator(); It; ++It)
	{
		const ABuildingBase* Source = It.Key().Key.Get();
		const ABuildingBase* Sink = It.Key().Value.Get();
		for (const FPendingObstacle& Pending : PendingObstacles)
		{
			// A building at the road's end is what the road connects to - nothing to go around.
			const AActor* Building = Pending.Building.Get();
			if (Building && (Building == Source || Building == Sink))
			{
				continue;
			}
			// A passage: a road that went around the closed wall does not cross it, but its detour runs
			// close by - every route whose extent comes near the wall is searched again.
			bool bAffected = false;
			if (Pending.bPassage)
			{
				FBox RouteBox(It.Value().Points);
				bAffected = RouteBox.IsValid && RouteBox.ExpandBy(FVector(PassageMargin, PassageMargin, 1.0e6)).Intersect(Pending.Bounds);
			}
			else
			{
				bAffected = RouteCrossesBox(It.Value().Points, Pending.Bounds, Margin);
			}
			if (bAffected)
			{
				It.RemoveCurrent();
				++Dropped;
				break;
			}
		}
	}
	PendingObstacles.Reset();

	if (Dropped > 0)
	{
		// The next refresh searches these routes again and replaces the roads whose lane changed.
		bRoadsDirty = true;
	}
}

ABuildingBase* ULogisticsSubsystem::PickBestRouteEnd(ABuildingBase* From, TArray<ABuildingBase*> Candidates, bool bFromIsSource,
	AResourceGameMode* GameMode, FLogisticsRouteCache& OutRoute)
{
	if (Candidates.Num() == 0)
	{
		return nullptr;
	}

	// The three nearest by straight line; of those the shortest real route wins, with a ground lane
	// preferred - a road ground units cannot drive is the last resort.
	const FVector FromLocation = From->GetActorLocation();
	Candidates.Sort([&FromLocation](const ABuildingBase& A, const ABuildingBase& B)
	{
		return FVector::DistSquared2D(A.GetActorLocation(), FromLocation) < FVector::DistSquared2D(B.GetActorLocation(), FromLocation);
	});
	Candidates.SetNum(FMath::Min(Candidates.Num(), 3));

	// By value: GetOrComputeRoute adds to RouteCache, which may move the entries a pointer from an
	// earlier iteration would point into.
	ABuildingBase* Best = nullptr;
	for (ABuildingBase* Other : Candidates)
	{
		const FLogisticsRouteCache& Route = bFromIsSource ? GetOrComputeRoute(From, Other, GameMode) : GetOrComputeRoute(Other, From, GameMode);
		const bool bBetter = !Best
			|| (Route.bHasGroundLane && !OutRoute.bHasGroundLane)
			|| (Route.bHasGroundLane == OutRoute.bHasGroundLane && Route.Length < OutRoute.Length);
		if (bBetter)
		{
			Best = Other;
			OutRoute = Route;
		}
	}
	return (Best && OutRoute.Points.Num() >= 2) ? Best : nullptr;
}

ALogisticsRoad* ULogisticsSubsystem::UpdateRoad(TMap<TWeakObjectPtr<ABuildingBase>, TWeakObjectPtr<ALogisticsRoad>>& Map, ABuildingBase* Key,
	ABuildingBase* Source, ABuildingBase* Sink, const FLogisticsRouteCache& Route, bool bSupplyRoad, AResourceGameMode* GameMode)
{
	ALogisticsRoad* Existing = Map.FindRef(Key).Get();
	UClass* RoadClass = GameMode->GetLogisticsRoadClassFor(Source, Sink);
	const bool bUnchanged = IsValid(Existing)
		&& Existing->GetClass() == RoadClass
		&& Existing->SourceBase == Source
		&& Existing->SinkBase == Sink
		&& Existing->TeamId == Source->TeamId
		&& Existing->bHasGroundLane == Route.bHasGroundLane
		&& Existing->GroundPoints == Route.Points;
	if (bUnchanged)
	{
		return Existing;
	}

	if (IsValid(Existing))
	{
		Existing->Retire();
	}
	Map.Remove(Key);

	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	ALogisticsRoad* Road = GetWorld()->SpawnActor<ALogisticsRoad>(RoadClass, FTransform(Route.Points[0]), Params);
	if (!Road)
	{
		return nullptr;
	}
	// Before InitializeRoad, which builds the visuals.
	Road->bIsSupplyRoad = bSupplyRoad;
	Road->InitializeRoad(Source, Sink, Source->TeamId, Route.Points, Route.bHasGroundLane, GameMode->LogisticsAirLaneHeight);
	Map.Add(Key, Road);

	return Road;
}

void ULogisticsSubsystem::RefreshRoads(AResourceGameMode* GameMode)
{
	UWorld* World = GetWorld();

	TArray<ABuildingBase*> Sources;
	TArray<ABuildingBase*> Sinks;
	for (TActorIterator<ABuildingBase> It(World); It; ++It)
	{
		ABuildingBase* Base = *It;
		if (!CanHaveRoad(Base))
		{
			continue;
		}
		if (Base->StoresLocally())
		{
			Sources.Add(Base);
		}
		else if (Base->CreditsOnReceive())
		{
			Sinks.Add(Base);
		}
	}

	TSet<ABuildingBase*> SourcesWithRoad;
	const float MaxLengthSq = GameMode->LogisticsMaxRoadLength > 0.f ? FMath::Square(GameMode->LogisticsMaxRoadLength) : TNumericLimits<float>::Max();

	for (ABuildingBase* Source : Sources)
	{
		TArray<ABuildingBase*> Candidates;
		for (ABuildingBase* Sink : Sinks)
		{
			if (Sink->TeamId == Source->TeamId &&
				FVector::DistSquared2D(Sink->GetActorLocation(), Source->GetActorLocation()) <= MaxLengthSq)
			{
				Candidates.Add(Sink);
			}
		}

		FLogisticsRouteCache Route;
		ABuildingBase* Sink = PickBestRouteEnd(Source, MoveTemp(Candidates), /*bFromIsSource=*/true, GameMode, Route);
		if (Sink && UpdateRoad(RoadsBySource, Source, Source, Sink, Route, /*bSupplyRoad=*/false, GameMode))
		{
			SourcesWithRoad.Add(Source);
		}
	}

	// Roads whose source is gone, dead, no longer CollectOnly, or has no sink any more.
	for (auto It = RoadsBySource.CreateIterator(); It; ++It)
	{
		ABuildingBase* Source = It.Key().Get();
		if (!Source || !SourcesWithRoad.Contains(Source))
		{
			if (ALogisticsRoad* Road = It.Value().Get())
			{
				Road->Retire();
			}
			It.RemoveCurrent();
		}
	}

	RefreshSupplyRoads(GameMode);

	// Cached routes of bases that no longer exist.
	for (auto It = RouteCache.CreateIterator(); It; ++It)
	{
		if (!It.Key().Key.IsValid() || !It.Key().Value.IsValid())
		{
			It.RemoveCurrent();
		}
	}
}

void ULogisticsSubsystem::RefreshSupplyRoads(AResourceGameMode* GameMode)
{
	UWorld* World = GetWorld();

	TArray<ABuildingBase*> Converters;
	TArray<ABuildingBase*> Suppliers;
	for (TActorIterator<ABuildingBase> It(World); It; ++It)
	{
		ABuildingBase* Base = *It;
		if (!CanHaveRoad(Base))
		{
			continue;
		}
		if (Base->IsConverter())
		{
			if (Base->bHasConversion)
			{
				Converters.Add(Base);
			}
		}
		else if (Base->SuppliesConverters())
		{
			Suppliers.Add(Base);
		}
	}

	TSet<ABuildingBase*> ConvertersWithRoad;
	const float MaxLengthSq = GameMode->LogisticsMaxRoadLength > 0.f ? FMath::Square(GameMode->LogisticsMaxRoadLength) : TNumericLimits<float>::Max();

	const float MinSupply = FMath::Max(GameMode->LogisticsMinPickupAmount, 1.f);
	for (ABuildingBase* Converter : Converters)
	{
		const EResourceType Input = Converter->ConversionInput;
		TArray<ABuildingBase*> Candidates;
		TArray<ABuildingBase*> Stocked;
		for (ABuildingBase* Supplier : Suppliers)
		{
			if (Supplier->TeamId == Converter->TeamId && Supplier->CanProvideResource(Input) &&
				FVector::DistSquared2D(Supplier->GetActorLocation(), Converter->GetActorLocation()) <= MaxLengthSq)
			{
				Candidates.Add(Supplier);
				if (GetSupplyAvailable(Supplier, Input, GameMode) >= MinSupply)
				{
					Stocked.Add(Supplier);
				}
			}
		}

		// The nearest supplier that actually has the input type - a CollectOnly next door whose workers
		// mine something else would otherwise starve the Converter while the team account is full.
		ALogisticsRoad* CurrentRoad = SupplyRoadsByConverter.FindRef(Converter).Get();
		ABuildingBase* Current = CurrentRoad ? CurrentRoad->SourceBase.Get() : nullptr;

		// What is on the shelf, ignoring claims - those come and go every few seconds.
		auto OnShelf = [&](const ABuildingBase* Supplier)
		{
			return Supplier->StoresLocally() ? Supplier->GetStoredResourceAmount(Input) : GetSupplyAvailable(Supplier, Input, GameMode);
		};

		// Suppliers with a good stock (two pick-ups) take the shortest route. The current supplier stays while it
		// has some of the input (and LogisticsSupplierSwitchDelay seconds after it ran dry), unless a well stocked
		// one has a clearly shorter route - two suppliers taking turns (a Converter between a Collector and the
		// main base) otherwise tore the road / pipeline down and built it again with every turn.
		TArray<ABuildingBase*> Pick;
		for (ABuildingBase* Supplier : Stocked)
		{
			if (OnShelf(Supplier) >= 2.f * MinSupply)
			{
				Pick.Add(Supplier);
			}
		}
		const bool bCurrentValid = Current && Candidates.Contains(Current);
		bool bKeepCurrent = false;
		if (bCurrentValid)
		{
			const double Now = World->GetTimeSeconds();
			if (OnShelf(Current) >= 1.f)
			{
				SupplierEmptySince.Remove(Converter);
				bKeepCurrent = true;
			}
			else
			{
				bKeepCurrent = Now - SupplierEmptySince.FindOrAdd(Converter, Now) < GameMode->LogisticsSupplierSwitchDelay;
			}
		}
		else
		{
			SupplierEmptySince.Remove(Converter);
		}
		if (bKeepCurrent)
		{
			// Only a clearly shorter route (LogisticsSupplierSwitchGain) beats the current one.
			const float CurrentLength = GetOrComputeRoute(Current, Converter, GameMode).Length;
			const float Gain = FMath::Clamp(GameMode->LogisticsSupplierSwitchGain, 0.f, 0.95f);
			Pick.RemoveAll([&](ABuildingBase* Supplier)
			{
				return Supplier != Current && GetOrComputeRoute(Supplier, Converter, GameMode).Length > CurrentLength * (1.f - Gain);
			});
			Pick.AddUnique(Current);
		}

		// Nobody with a good stock: any stocked one, then the current one, then the nearest that could deliver.
		if (Pick.Num() == 0)
		{
			if (Stocked.Num() > 0)
			{
				Pick = MoveTemp(Stocked);
			}
			else if (Current && Candidates.Contains(Current))
			{
				Pick = { Current };
			}
			else
			{
				Pick = MoveTemp(Candidates);
			}
		}

		FLogisticsRouteCache Route;
		ABuildingBase* Supplier = PickBestRouteEnd(Converter, MoveTemp(Pick), /*bFromIsSource=*/false, GameMode, Route);
		if (Supplier != Current)
		{
			SupplierEmptySince.Remove(Converter);   // a new supplier starts with a clean slate
		}
		if (Supplier && UpdateRoad(SupplyRoadsByConverter, Converter, Supplier, Converter, Route, /*bSupplyRoad=*/true, GameMode))
		{
			ConvertersWithRoad.Add(Converter);
		}
	}

	// Supply roads of Converters that are gone, dead, without a conversion or without a supplier.
	for (auto It = SupplyRoadsByConverter.CreateIterator(); It; ++It)
	{
		ABuildingBase* Converter = It.Key().Get();
		if (!Converter || !ConvertersWithRoad.Contains(Converter))
		{
			SupplierEmptySince.Remove(It.Key());
			if (ALogisticsRoad* Road = It.Value().Get())
			{
				Road->Retire();
			}
			It.RemoveCurrent();
		}
	}
}
