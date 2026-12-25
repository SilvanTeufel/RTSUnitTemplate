// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AResourceGameMode: work area and resource place lookups for workers (split from ResourceGameMode.cpp, 22.12.2026 - no logic change).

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


void AResourceGameMode::AssignWorkAreasToWorkers()
{
	TArray<AActor*> TempActors;
	UGameplayStatics::GetAllActorsOfClass(GetWorld(), AWorkingUnitBase::StaticClass(), TempActors);
	
	// Use the improved AssignWorkAreasToWorker function for each worker
	// This ensures proper distribution with DistanceThresholdMultiplier and even worker distribution
	for (AActor* MyActor : TempActors)
	{
		AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(MyActor);
		
		if (!Worker || !Worker->IsWorker) continue;

		// Use the single worker assignment function which handles:
		// - DistanceThresholdMultiplier threshold from base
		// - Worker distribution constraints (TeamResources)
		// - Even distribution based on worker count at each location
		AssignWorkAreasToWorker(Worker);
	}
}

void AResourceGameMode::AssignWorkAreasToWorker(AWorkingUnitBase* Worker)
{
	
	if (!Worker || !Worker->IsWorker) return;

	// The base closest to the WORKER. GetClosestBaseFromArray would measure from the resource place
	// the worker already holds - and this runs twice per worker (BeginPlay, then the UnitSpawned
	// signal). In the first run a base whose BeginPlay has not happened yet is missing from BaseAreas,
	// so a worker standing next to it got a far base plus deposits around that base; the second run
	// then measured from those far deposits and confirmed the far base for good.
	// Right after spawning the Mass transform is not seeded yet and reads as the world origin - the
	// actor location is the real spawn point then.
	FVector WorkerLocation = Worker->GetMassActorLocation();
	if (WorkerLocation.IsNearlyZero())
	{
		WorkerLocation = Worker->GetActorLocation();
	}
	Worker->Base = GetClosestBaseToLocation(Worker, WorkAreaGroups.BaseAreas, WorkerLocation);

	// Get the closest resource places (sorted by distance to base)
	TArray<AWorkArea*> WorkPlaces = GetFiveClosestResourcePlaces(Worker);
	
	if (WorkPlaces.Num() == 0)
	{
		return;
	}
	
	// Player teams: the new worker joins the distribution (Primary) before it picks - otherwise the first
	// workers of a match chose freely and only moved to Primary after their first delivery.
	ReconcileWorkerDistribution(Worker->TeamId);

	// Check if worker distribution is set for this team
	const bool bWorkerDistributionSet = IsWorkerDistributionSet(Worker->TeamId);
	
	// Filter work places based on worker distribution settings and find the one with fewest workers
	AWorkArea* BestWorkPlace = nullptr;
	
	// Get the closest resource's distance as reference for threshold
	const FVector ReferenceLocation = (Worker->Base && IsValid(Worker->Base)) 
		? Worker->Base->GetActorLocation() 
		: Worker->GetMassActorLocation();
	
	const float ClosestDistance = WorkPlaces.Num() > 0 
		? FVector::Dist(ReferenceLocation, WorkPlaces[0]->GetActorLocation()) 
		: 0.f;
	const float DistanceThreshold = ClosestDistance * ResourceDistanceMultiplier;
	
	for (AWorkArea* WorkPlace : WorkPlaces)
	{
		if (!IsValid(WorkPlace))
		{
			continue;
		}
		
		// Only consider work places within multiplier distance of the closest one
		const float WorkPlaceDistance = FVector::Dist(ReferenceLocation, WorkPlace->GetActorLocation());
		if (WorkPlaceDistance > DistanceThreshold)
		{
			continue;
		}
		
		// Check worker distribution constraints if set
		if (bWorkerDistributionSet)
		{
			const EResourceType ResourceType = ConvertToResourceType(WorkPlace->Type);
			// The second run of this function (see below) finds the worker already counted in its type.
			const bool bCountsHere = IsValid(Worker->ResourcePlace) && ConvertToResourceType(Worker->ResourcePlace->Type) == ResourceType;
			const int32 CurrentWorkers = GetCurrentWorkersForResourceType(Worker->TeamId, ResourceType) - (bCountsHere ? 1 : 0);
			const int32 MaxWorkers = GetMaxWorkersForResourceType(Worker->TeamId, ResourceType);
			
			// Skip if this resource type has reached its worker limit
			if (CurrentWorkers >= MaxWorkers)
			{
				continue;
			}
		}
		
		// Never hand out a node that is already at its per-node cap - a worker sent there just bounces
		// off ReserveMiningSlotOrReassign on arrival. (Workers.Contains means WE already hold a slot.)
		if (!AWorkArea::HasFreeMiningSlotFor(WorkPlace, Worker))
		{
			continue;
		}

		// Nearest FREE field wins. WorkPlaces is sorted by distance to the base; the
		// previous choice "fewest workers" ignored this sorting and sent workers
		// to an empty field across the map although a slot was still free right next door.
		// Full fields are already filtered out above, so one only walks further if nothing
		// is really free nearby.
		BestWorkPlace = WorkPlace;
		break;
	}

	// Fallback: if no suitable place found with distribution constraints, try without constraints
	if (!BestWorkPlace && bWorkerDistributionSet)
	{
		for (AWorkArea* WorkPlace : WorkPlaces)
		{
			if (!IsValid(WorkPlace))
			{
				continue;
			}

			const float WorkPlaceDistance = FVector::Dist(ReferenceLocation, WorkPlace->GetActorLocation());
			if (WorkPlaceDistance > DistanceThreshold)
			{
				continue;
			}

			// The per-TYPE quota may be relaxed here, but the per-NODE cap still holds.
			if (!AWorkArea::HasFreeMiningSlotFor(WorkPlace, Worker))
			{
				continue;
			}

			// Here too: the nearest free field, not the least occupied one.
			BestWorkPlace = WorkPlace;
			break;
		}
	}

	// Final fallback: the closest node that still has room. Deliberately NOT "just WorkPlaces[0]" any
	// more: taking a full node here is what made freshly spawned workers walk to a 3/3 deposit and then
	// stall. If every candidate is full the worker stays unassigned and idles - SynchronizeUnitState's
	// AutoMining rescan retries later, when a slot has freed up.
	if (!BestWorkPlace)
	{
		for (AWorkArea* WorkPlace : WorkPlaces)
		{
			if (AWorkArea::HasFreeMiningSlotFor(WorkPlace, Worker))
			{
				BestWorkPlace = WorkPlace;
				break;
			}
		}
	}
	
	// Pay back the previous assignment before overwriting it. This function runs TWICE for every
	// worker - once from AWorkingUnitBase::BeginPlay and once from the UnitSpawned signal
	// (UUnitStateProcessor::HandleUnitSpawnedSignal) - and because the selection prefers the node with
	// the fewest workers, the second run usually picks a DIFFERENT node than the first. Without this
	// release the first node keeps a phantom worker (and a phantom per-type count) forever, which is
	// exactly the "2/3 with nobody mining" the HUD shows on a freshly started map.
	if (IsValid(Worker->ResourcePlace) && Worker->ResourcePlace != BestWorkPlace)
	{
		AddCurrentWorkersForResourceType(Worker->TeamId, ConvertToResourceType(Worker->ResourcePlace->Type), -1.0f);
	}

	const bool bWasAlreadyAssignedHere = (Worker->ResourcePlace == BestWorkPlace);
	Worker->SetResourcePlace(BestWorkPlace);

	if (Worker->ResourcePlace)
	{
		// Update the CurrentWorkers count for the assigned resource type
		// This ensures proper distribution when multiple workers are assigned in sequence
		if (!bWasAlreadyAssignedHere)
		{
			const EResourceType AssignedResourceType = ConvertToResourceType(Worker->ResourcePlace->Type);
			AddCurrentWorkersForResourceType(Worker->TeamId, AssignedResourceType, +1.0f);
		}

		// Add worker to the WorkArea's worker list immediately to inform subsequent assignments
		Worker->ResourcePlace->AddWorkerToArray(Worker);

		// The base above was picked before we knew which resource this worker would gather, so at
		// that point GetClosestBaseFromArray could not filter by cargo. Now that the deposit is
		// known, re-pick the nearest base that actually accepts it. Only replace the current base
		// if we find one - a null result would strand the worker.
		if (ABuildingBase* AcceptingBase = GetClosestBaseFromArray(Worker, WorkAreaGroups.BaseAreas))
		{
			Worker->Base = AcceptingBase;
		}
	}
}

ABuildingBase* AResourceGameMode::GetClosestBaseFromArray(AWorkingUnitBase* Worker, const TArray<ABuildingBase*>& Bases)
{
    if (!IsValid(Worker))
    {
        return nullptr;
    }
    const FVector Location = Worker->ResourcePlace
        ? Worker->ResourcePlace->GetActorLocation()
        : Worker->GetMassActorLocation();
    return GetClosestBaseToLocation(Worker, Bases, Location);
}

ABuildingBase* AResourceGameMode::GetClosestBaseToLocation(AWorkingUnitBase* Worker, const TArray<ABuildingBase*>& Bases, const FVector& Location)
{
    if (!IsValid(Worker))
    {
        return nullptr;
    }

    // Only bases that accept what this worker carries (or is about to fetch) are eligible, so a
    // restricted worker never walks to a drop-off that would reject its load.
    const EResourceType RoutingType = GetWorkerRoutingResourceType(Worker);

    // The nearest base that takes the load - a Collector or the main base, whichever is closer. A full
    // Collector is skipped, so the worker goes on to the next one that still has room.
    // A base that only collects counts CollectOnlyDeliveryPenalty farther: what is dropped there still has
    // to be hauled on by a logistics unit, so the storing base wins when the two are about as far.
    ABuildingBase* ClosestBase = nullptr;
    float MinDistance = FLT_MAX;
    for (ABuildingBase* Base : Bases)
    {
       if (!IsValid(Base) || Worker->TeamId != Base->TeamId || Base->GetUnitState() == UnitData::Dead)
       {
          continue;
       }
       if (!Base->AcceptsResourceType(RoutingType))
       {
          continue;
       }
       if (RoutingType != EResourceType::MAX && Base->IsStorageFull())
       {
          continue;
       }
       const float Distance = (Base->GetActorLocation() - Location).Size()
          + (Base->StoresLocally() ? CollectOnlyDeliveryPenalty : 0.f);
       if (Distance < MinDistance)
       {
          MinDistance = Distance;
          ClosestBase = Base;
       }
    }
    return ClosestBase;
}

AWorkArea* AResourceGameMode::GetClosestWorkArea(AWorkingUnitBase* Worker, const TArray<AWorkArea*>& WorkAreas)
{
	AWorkArea* ClosestArea = nullptr;
	float MinDistanceSquared = FLT_MAX;

	for (AWorkArea* Area : WorkAreas)
	{
		float DistanceSquared = (Area->GetActorLocation() - Worker->GetMassActorLocation()).SizeSquared();
		if (DistanceSquared < MinDistanceSquared)
		{
			MinDistanceSquared = DistanceSquared;
			ClosestArea = Area;
		}
	}

	return ClosestArea;
}

TArray<AWorkArea*> AResourceGameMode::GetFiveClosestResourcePlaces(AWorkingUnitBase* Worker)
{
	
	WorkAreaGroups.PrimaryAreas.RemoveAll([](AWorkArea* Area) { return !IsValid(Area); });
	WorkAreaGroups.SecondaryAreas.RemoveAll([](AWorkArea* Area) { return !IsValid(Area); });
	WorkAreaGroups.TertiaryAreas.RemoveAll([](AWorkArea* Area) { return !IsValid(Area); });
	WorkAreaGroups.RareAreas.RemoveAll([](AWorkArea* Area) { return !IsValid(Area); });
	WorkAreaGroups.EpicAreas.RemoveAll([](AWorkArea* Area) { return !IsValid(Area); });
	WorkAreaGroups.LegendaryAreas.RemoveAll([](AWorkArea* Area) { return !IsValid(Area); });
	
	TArray<AWorkArea*> AllAreas;
	// Combine all resource areas into a single array for simplicity
	AllAreas.Append(WorkAreaGroups.PrimaryAreas);
	AllAreas.Append(WorkAreaGroups.SecondaryAreas);
	AllAreas.Append(WorkAreaGroups.TertiaryAreas);
	AllAreas.Append(WorkAreaGroups.RareAreas);
	AllAreas.Append(WorkAreaGroups.EpicAreas);
	AllAreas.Append(WorkAreaGroups.LegendaryAreas);
	// Exclude BaseAreas and BuildAreas if they are not considered resource places

	// Skip depleted resource areas (AvailableResourceAmount <= 0) and any stale/invalid pointers so
	// workers are never assigned to a place they cannot actually extract from.
	AllAreas.RemoveAll([](AWorkArea* Area) { return !IsValid(Area) || Area->AvailableResourceAmount <= 0.f; });

	// Same permission filter as GetAllResourcePlaces - this list is the one AssignWorkAreasToWorker
	// uses for the initial assignment, and it builds its own copy instead of reusing that helper.
	FilterResourcePlacesForWorker(Worker, AllAreas);

	// Sort all areas by distance to the worker's base (if available), otherwise use worker location
	// This ensures resources are selected based on proximity to the base, not the worker's current position
	const FVector ReferenceLocation = (Worker->Base && IsValid(Worker->Base))
		? Worker->Base->GetActorLocation()
		: Worker->GetMassActorLocation();
	
	AllAreas.Sort([ReferenceLocation](const AWorkArea& AreaA, const AWorkArea& AreaB) {
		return (AreaA.GetActorLocation() - ReferenceLocation).SizeSquared() < 
			   (AreaB.GetActorLocation() - ReferenceLocation).SizeSquared();
	});

	// Take up to the first five areas
	int32 NumAreas = FMath::Min(MaxResourceAreasToSet, AllAreas.Num());
	TArray<AWorkArea*> ClosestAreas;
	for (int i = 0; i < NumAreas; ++i)
	{
		ClosestAreas.Add(AllAreas[i]);
	}

	return ClosestAreas;
}

AWorkArea* AResourceGameMode::GetRandomClosestWorkArea(const TArray<AWorkArea*>& WorkAreas)
{
	if (WorkAreas.Num() > 0)
	{
		int32 Index = FMath::RandRange(0, WorkAreas.Num() - 1);
		return WorkAreas[Index];
	}
	
	return nullptr;
}

TArray<AWorkArea*> AResourceGameMode::GetClosestBuildPlaces(AWorkingUnitBase* Worker)
{
	// Clean up all arrays in WorkAreaGroups to remove invalid pointers
	WorkAreaGroups.BuildAreas.RemoveAll([](const AWorkArea* Area) { return !IsValid(Area); });
    
	TArray<AWorkArea*> AllAreas;
	// Combine all resource areas into a single array for simplicity
	AllAreas.Append(WorkAreaGroups.BuildAreas);
	// Exclude BaseAreas and BuildAreas if they are not considered resource places

	// Remove null pointers from AllAreas
	AllAreas.RemoveAll([](AWorkArea* Area) { return Area == nullptr; });

	// Sort all areas by distance to the worker
	AllAreas.Sort([Worker](const AWorkArea& AreaA, const AWorkArea& AreaB) {
		return (AreaA.GetActorLocation() - Worker->GetMassActorLocation()).SizeSquared() < 
			   (AreaB.GetActorLocation() - Worker->GetMassActorLocation()).SizeSquared();
	});

	// Take up to the first X areas
	int32 NumAreas = FMath::Min(MaxBuildAreasToSet, AllAreas.Num());

	TArray<AWorkArea*> ClosestAreas;
	
	for (int i = 0; i < NumAreas; ++i)
	{
		if(Worker)
		{
			if(!AllAreas[i]->PlannedBuilding && !AllAreas[i]->IsExtensionArea && (AllAreas[i]->TeamId == Worker->TeamId || AllAreas[i]->TeamId == 0))
			{
				ClosestAreas.Add(AllAreas[i]);
			}
		}
	}

	AllAreas.Empty();

	return ClosestAreas;
}

TArray<AWorkArea*> AResourceGameMode::GetClosestResourcePlaces(AWorkingUnitBase* Worker)
{
	TArray<AWorkArea*> AllAreas = GetAllResourcePlaces(Worker);

	// Take up to the first five areas
	int32 NumAreas = FMath::Min(MaxResourceAreasToSet, AllAreas.Num());
	TArray<AWorkArea*> ClosestAreas;
	for (int i = 0; i < NumAreas; ++i)
	{
		ClosestAreas.Add(AllAreas[i]);
	}

	return ClosestAreas;
}

TArray<AWorkArea*> AResourceGameMode::GetAllResourcePlaces(AWorkingUnitBase* Worker)
{
	// Clean up all arrays in WorkAreaGroups to remove invalid pointers
	WorkAreaGroups.PrimaryAreas.RemoveAll([](AWorkArea* Area) { return !IsValid(Area); });
	WorkAreaGroups.SecondaryAreas.RemoveAll([](AWorkArea* Area) { return !IsValid(Area); });
	WorkAreaGroups.TertiaryAreas.RemoveAll([](AWorkArea* Area) { return !IsValid(Area); });
	WorkAreaGroups.RareAreas.RemoveAll([](AWorkArea* Area) { return !IsValid(Area); });
	WorkAreaGroups.EpicAreas.RemoveAll([](AWorkArea* Area) { return !IsValid(Area); });
	WorkAreaGroups.LegendaryAreas.RemoveAll([](AWorkArea* Area) { return !IsValid(Area); });

	TArray<AWorkArea*> AllAreas;
	// Combine all resource areas into a single array for simplicity
	AllAreas.Append(WorkAreaGroups.PrimaryAreas);
	AllAreas.Append(WorkAreaGroups.SecondaryAreas);
	AllAreas.Append(WorkAreaGroups.TertiaryAreas);
	AllAreas.Append(WorkAreaGroups.RareAreas);
	AllAreas.Append(WorkAreaGroups.EpicAreas);
	AllAreas.Append(WorkAreaGroups.LegendaryAreas);

	// Skip depleted resource areas (AvailableResourceAmount <= 0) and any stale/invalid pointers so
	// workers are never assigned to a place they cannot actually extract from.
	AllAreas.RemoveAll([](AWorkArea* Area) { return !IsValid(Area) || Area->AvailableResourceAmount <= 0.f; });

	// Drop everything this worker may not mine / may not hand in anywhere. Doing it here (and in
	// GetFiveClosestResourcePlaces) covers every automatic ResourcePlace assignment: this list
	// feeds AWorkArea::SwitchResourceArea, ABuildingBase::SwitchResourceArea and
	// GetNearestAvailableResourceOfTypeWithin.
	FilterResourcePlacesForWorker(Worker, AllAreas);

	// Sort all areas by distance to the worker's base (if available), otherwise use worker location
	const FVector ReferenceLocation = (Worker->Base && IsValid(Worker->Base))
		? Worker->Base->GetActorLocation()
		: Worker->GetMassActorLocation();

	AllAreas.Sort([ReferenceLocation](const AWorkArea& AreaA, const AWorkArea& AreaB) {
		return (AreaA.GetActorLocation() - ReferenceLocation).SizeSquared() <
			   (AreaB.GetActorLocation() - ReferenceLocation).SizeSquared();
	});

	return AllAreas;
}

EResourceType AResourceGameMode::GetWorkerRoutingResourceType(AWorkingUnitBase* Worker) const
{
	// Blueprint-facing wrapper; the logic lives on the worker so the controllers can use it
	// without reaching for the GameMode.
	return IsValid(Worker) ? Worker->GetRoutingResourceType() : EResourceType::MAX;
}

bool AResourceGameMode::CanTeamDeliverResourceType(int32 TeamId, EResourceType ResourceType) const
{
	if (ResourceType == EResourceType::MAX)
	{
		return true;
	}

	bool bFoundAnyBase = false;
	for (ABuildingBase* Base : WorkAreaGroups.BaseAreas)
	{
		if (!IsValid(Base) || Base->TeamId != TeamId || Base->GetUnitState() == UnitData::Dead)
		{
			continue;
		}

		bFoundAnyBase = true;
		if (Base->AcceptsResourceType(ResourceType))
		{
			return true;
		}
	}

	// No base of this team (yet) -> do not block gathering. Bases can still be built later, and
	// this keeps teams that never register a base behaving exactly as before.
	return !bFoundAnyBase;
}

void AResourceGameMode::FilterResourcePlacesForWorker(AWorkingUnitBase* Worker, TArray<AWorkArea*>& InOutAreas) const
{
	if (!Worker)
	{
		return;
	}

	const int32 TeamId = Worker->TeamId;

	// 3) Range limit of the team (resource widget): only places close to one of the team's delivery bases.
	const float MaxDistance = GetTeamMaxResourceDistance(TeamId);
	TArray<FVector, TInlineAllocator<8>> TeamBaseLocations;
	if (MaxDistance > 0.f)
	{
		for (const ABuildingBase* Base : WorkAreaGroups.BaseAreas)
		{
			if (IsValid(Base) && Base->TeamId == TeamId && Base->GetUnitState() != UnitData::Dead)
			{
				TeamBaseLocations.Add(Base->GetActorLocation());
			}
		}
	}
	const float MaxDistanceSq = MaxDistance * MaxDistance;

	InOutAreas.RemoveAll([this, Worker, TeamId, &TeamBaseLocations, MaxDistanceSq](const AWorkArea* Area)
	{
		if (!IsValid(Area))
		{
			return true;
		}

		// No base of the team (yet): no reference point, so no limit.
		if (TeamBaseLocations.Num() > 0)
		{
			const FVector AreaLocation = Area->GetActorLocation();
			const bool bInRange = TeamBaseLocations.ContainsByPredicate([&AreaLocation, MaxDistanceSq](const FVector& BaseLocation)
			{
				return FVector::DistSquared2D(BaseLocation, AreaLocation) <= MaxDistanceSq;
			});
			if (!bInRange)
			{
				return true;
			}
		}

		// 1) Is this worker allowed to gather that resource at all?
		if (!Worker->CanMineWorkArea(Area))
		{
			return true;
		}

		// 2) Could the load ever be handed in? Gathering something no base of the team accepts
		//    would strand the worker in an endless mine -> walk -> rejected loop.
		return !CanTeamDeliverResourceType(TeamId, ConvertToResourceType(Area->Type));
	});
}

void AResourceGameMode::SetTeamMaxResourceDistance(int32 TeamId, float Distance)
{
	if (Distance > 0.f)
	{
		TeamMaxResourceDistance.Add(TeamId, Distance);
	}
	else
	{
		TeamMaxResourceDistance.Remove(TeamId);
	}
}

float AResourceGameMode::GetTeamMaxResourceDistance(int32 TeamId) const
{
	const float* Found = TeamMaxResourceDistance.Find(TeamId);
	return Found ? *Found : 0.f;
}

AWorkArea* AResourceGameMode::GetNearestAvailableResourceOfTypeWithin(AWorkingUnitBase* Worker, TEnumAsByte<WorkAreaData::WorkAreaType> Type, float Radius)
{
	if (!Worker) return nullptr;

	const FVector WorkerLoc = Worker->GetMassActorLocation();
	AWorkArea* Best = nullptr;
	float BestDistSq = Radius * Radius; // only consider nodes within Radius

	// GetAllResourcePlaces already removes invalid + depleted nodes (sorted, but we re-check distance).
	for (AWorkArea* WA : GetAllResourcePlaces(Worker))
	{
		if (!IsValid(WA) || WA == Worker->ResourcePlace) continue;
		if (WA->Type != Type) continue;
		// Full node? (MaxWorkerCount <= 0 == unlimited)
		if (WA->MaxWorkerCount > 0 && WA->Workers.Num() >= WA->MaxWorkerCount) continue;

		const float DistSq = FVector::DistSquared(WorkerLoc, WA->GetActorLocation());
		if (DistSq <= BestDistSq)
		{
			BestDistSq = DistSq;
			Best = WA;
		}
	}
	return Best;
}

AWorkArea* AResourceGameMode::GetSuitableWorkAreaToWorker(int TeamId, const TArray<AWorkArea*>& WorkAreas, EResourceType OwnType)
{
	AWorkArea* BestWorkArea = nullptr;
	const bool bDistributionSet = IsWorkerDistributionSet(TeamId);

	// Check if there is space for the worker in any WorkArea based on ResourceType
	for (AWorkArea* WorkArea : WorkAreas)
	{
		if (WorkArea)
		{
			// Per-NODE capacity is unconditional. It used to be nested inside the per-TYPE quota check
			// below, which made it dead code in the default setup: with no worker distribution
			// configured GetMaxWorkersForResourceType returns 0, so "CurrentWorkers < MaxWorkers" is
			// "n < 0" and never passes - the whole capacity-respecting branch was unreachable and every
			// caller fell through to the uncapped fallback underneath.
			if (!AWorkArea::HasFreeMiningSlotFor(WorkArea, nullptr))
			{
				continue;
			}

			// Per-TYPE quota only applies when the team actually configured a distribution.
			if (bDistributionSet)
			{
				const EResourceType ResourceType = ConvertToResourceType(WorkArea->Type);
				// The asking worker already counts in its own type (see the header).
				const int32 CurrentWorkers = GetCurrentWorkersForResourceType(TeamId, ResourceType) - (ResourceType == OwnType ? 1 : 0);
				const int32 MaxWorkers = GetMaxWorkersForResourceType(TeamId, ResourceType);

				if (CurrentWorkers >= MaxWorkers)
				{
					continue;
				}

				// Distribution set -> prioritize distance. WorkAreas is already sorted by distance,
				// so the first qualifying one wins.
				return WorkArea;
			}

			// Without a configured distribution the DISTANCE decides, not the occupancy.
			//
			// It used to say "take the field with the fewest workers". WorkAreas is sorted by
			// distance to the base, but this choice completely ignored the sorting:
			// an empty field at the other end of the map beat a half-full one right at the door,
			// and workers kept walking across the map. Full fields already drop out above
			// via HasFreeMiningSlotFor - so the first hit is the nearest FREE
			// field, and one only walks further if nothing is really free nearby.
			return WorkArea;
		}
	}

	// Fallback: if the per-TYPE quota blocked everything, relax that quota - but NOT the per-node cap.
	// Returning a full node here is what sent workers to a 3/3 deposit where they then stalled; with
	// this returning null the caller idles the worker instead and retries once a slot frees up.
	if (!BestWorkArea && bDistributionSet)
	{
		for (AWorkArea* WorkArea : WorkAreas)
		{
			if (WorkArea && AWorkArea::HasFreeMiningSlotFor(WorkArea, nullptr))
			{
				// Nearest free field, the list is sorted by distance.
				BestWorkArea = WorkArea;
				break;
			}
		}
	}
	
	return BestWorkArea;
}
