// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AWorkArea: worker overlap handling (resource/base/build areas) (split from WorkArea.cpp, 22.12.2026 - no logic change).

#include "Actors/WorkArea.h"
#include "Core/RTSLog.h"
#include "Characters/Unit/BuildingBase.h"
#include "Mass/MassUnitVisualFragments.h"
#include "EngineUtils.h"   // TActorIterator (AbandonIfUnclaimed: find a worker still walking here)
#include "Controller/PlayerController/ControllerBase.h"   // bIsAi / SelectableTeamId (AI-only orphan cleanup)
#include "Core/WorkerData.h"
#include "Characters/Unit/UnitBase.h"
#include "Components/CapsuleComponent.h"
#include "GameModes/ResourceGameMode.h"
#include "Net/UnrealNetwork.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "Mass/Signals/MySignals.h"   // UnitSignals::Idle / GoToResourceExtraction (ReserveMiningSlotOrReassign follow-up)
#include "Engine/Texture.h"
#include "Actors/FogActor.h"   // IsWorldPositionRevealed (fog gate for planned build sites)
#include "Controller/PlayerController/CustomControllerBase.h"   // AlliedTeamsMask


void AWorkArea::OnOverlapBegin(UPrimitiveComponent* OverlappedComp, AActor* OtherActor, UPrimitiveComponent* OtherComp, int32 OtherBodyIndex, bool bFromSweep, const FHitResult& SweepResult)
{
    // Early return if OtherActor is not a AWorkingUnitBase
    AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(OtherActor);
    if (!Worker) return;

    // Since Worker is already AWorkingUnitBase, no need to cast again
    AUnitBase* UnitBase = Cast<AUnitBase>(Worker);
    if (!UnitBase) return;

    // Check for work area types that involve resource extraction
    bool isResourceExtractionArea = Type == WorkAreaData::Primary || Type == WorkAreaData::Secondary || 
                                     Type == WorkAreaData::Tertiary || Type == WorkAreaData::Rare ||
                                     Type == WorkAreaData::Epic || Type == WorkAreaData::Legendary;
    bool isValidStateForExtraction = UnitBase->GetUnitState() == UnitData::GoToResourceExtraction || 
                                     UnitBase->GetUnitState() == UnitData::Evasion;
	
	AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(GetWorld()->GetAuthGameMode());

	if(!ResourceGameMode) return;

	bool CanAffordConstruction;
	
	if(IsPaid)
		CanAffordConstruction = true;
	else	
		CanAffordConstruction = Worker->BuildArea? ResourceGameMode->CanAffordConstruction(Worker->BuildArea->ConstructionCost, Worker->TeamId) : false;//Worker->BuildArea->CanAffordConstruction(Worker->TeamId, ResourceGameMode->NumberOfTeams,ResourceGameMode->TeamResources) : false;
	
    if (isResourceExtractionArea && isValidStateForExtraction && Worker->GetUnitState() != UnitData::GoToBuild)
    {
        HandleResourceExtractionArea(UnitBase);
    }
    else if (Type == WorkAreaData::Base && ResourceGameMode && Worker->GetUnitState() != UnitData::GoToBuild)
    {
        HandleBaseArea(Worker, UnitBase, ResourceGameMode, CanAffordConstruction);
    }
    else if (Type == WorkAreaData::BuildArea && ResourceGameMode)
    {
        HandleBuildArea(Worker, UnitBase, ResourceGameMode, CanAffordConstruction);
    }
}

void AWorkArea::HandleResourceExtractionArea(AUnitBase* UnitBase)
{

		if (this != UnitBase->ResourcePlace) return;

		// Final gate: whatever route set ResourcePlace, extraction never starts on a resource this
		// worker is not permitted to gather.
		if (!UnitBase->CanMineWorkArea(this)) return;

		// Enforce the per-resource worker cap: an overflow worker is reassigned/idled here (returns
		// false) instead of starting extraction.
		if (AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(UnitBase))
		{
			if (!ReserveMiningSlotOrReassign(Worker)) return;
		}

		UnitBase->UnitControlTimer = 0;
		UnitBase->ExtractingWorkResourceType = ConvertWorkAreaTypeToResourceType(Type);
		UnitBase->SetUnitState(UnitData::ResourceExtraction);
		StartedResourceExtraction();
}

void AWorkArea::HandleBaseArea(AWorkingUnitBase* Worker, AUnitBase* UnitBase, AResourceGameMode* ResourceGameMode, bool CanAffordConstruction)
{
	
			UnitBase->UnitControlTimer = 0;
			UnitBase->SetUEPathfinding = true;

			// Remove from current resource place while at base to allow better redistribution
			if (IsValid(Worker->ResourcePlace))
			{
				Worker->ResourcePlace->RemoveWorkerFromArray(Worker);
			}

			if (IsValid(Worker->BuildArea))
			{
				Worker->BuildArea->RemoveWorkerFromArray(Worker);
			}
	
			if(Worker->WorkResource)
			{
				//ResourceGameMode->ModifyTeamResourceAttributes(Worker->TeamId, Worker->WorkResource->ResourceType, Worker->WorkResource->Amount);
				ResourceGameMode->ModifyResource(Worker->WorkResource->ResourceType, Worker->TeamId, Worker->WorkResource->Amount);
				DespawnWorkResource(UnitBase->WorkResource);
			}
	
	
			if (!SwitchBuildArea(Worker, UnitBase, ResourceGameMode))
			{
				SwitchResourceArea(Worker, UnitBase, ResourceGameMode);
			}
	
	
}

void AWorkArea::SwitchResourceArea(AWorkingUnitBase* Worker, AUnitBase* UnitBase, AResourceGameMode* ResourceGameMode)
{
	if (!ResourceGameMode) return;

	// A held-but-depleted deposit (emptied without being destroyed, e.g. loaded from a save) is not
	// extractable. Release it up front - decrement our per-type worker slot (symmetric with the +1
	// paid on assignment) and forget it - so the logic below treats this worker as unassigned and
	// never re-registers it onto a dead deposit. GetAllResourcePlaces already filters such places.
	// Also release a deposit this worker is no longer permitted to mine (its MineableResourceTypes
	// changed, or no base of its team accepts that resource any more). Without this the "keep the
	// current resource" branch further down would pin the worker to a now-forbidden deposit forever.
	const bool bHoldsForbiddenPlace =
		IsValid(UnitBase->ResourcePlace) &&
		(!UnitBase->CanMineWorkArea(UnitBase->ResourcePlace) ||
		 !ResourceGameMode->CanTeamDeliverResourceType(UnitBase->TeamId, ConvertToResourceType(UnitBase->ResourcePlace->Type)));

	if (IsValid(UnitBase->ResourcePlace) && (UnitBase->ResourcePlace->AvailableResourceAmount <= 0.f || bHoldsForbiddenPlace))
	{
		ResourceGameMode->AddCurrentWorkersForResourceType(UnitBase->TeamId, ConvertToResourceType(UnitBase->ResourcePlace->Type), -1.0f);
		UnitBase->ResourcePlace->RemoveWorkerFromArray(Worker);
		UnitBase->ResourcePlace = nullptr;
	}

	const bool bWorkerDistributionSet = ResourceGameMode->IsWorkerDistributionSet(Worker->TeamId);

	TArray<AWorkArea*> AllWorkPlaces = ResourceGameMode->GetAllResourcePlaces(Worker);

	if (AllWorkPlaces.Num() == 0)
	{
		UnitBase->SetUEPathfinding = true;
		Worker->SetUnitState(UnitData::Idle);
		return;
	}

	const FVector BaseLocation = IsValid(UnitBase->Base) ? UnitBase->Base->GetActorLocation() : UnitBase->GetMassActorLocation();
	const float ClosestDistance = FVector::Dist(BaseLocation, AllWorkPlaces[0]->GetActorLocation());
	const float DistanceThreshold = ClosestDistance * ResourceGameMode->ResourceDistanceMultiplier;

	TArray<AWorkArea*> CloseWorkPlaces;
	for (AWorkArea* WorkPlace : AllWorkPlaces)
	{
		if (!IsValid(WorkPlace)) continue;
		const float WorkPlaceDistance = FVector::Dist(BaseLocation, WorkPlace->GetActorLocation());
		if (WorkPlaceDistance <= DistanceThreshold)
		{
			CloseWorkPlaces.Add(WorkPlace);
		}
	}

	if (CloseWorkPlaces.Num() == 0 && AllWorkPlaces.Num() > 0)
	{
		CloseWorkPlaces.Add(AllWorkPlaces[0]);
	}

	TArray<AWorkArea*> WorkPlacesForDistribution = bWorkerDistributionSet ? AllWorkPlaces : CloseWorkPlaces;

	AWorkArea* NewResourcePlace = ResourceGameMode->GetSuitableWorkAreaToWorker(Worker->TeamId, WorkPlacesForDistribution,
		IsValid(UnitBase->ResourcePlace) ? ConvertToResourceType(UnitBase->ResourcePlace->Type) : EResourceType::MAX);

	if (NewResourcePlace)
	{
		if(UnitBase->ResourcePlace && UnitBase->ResourcePlace->Type != NewResourcePlace->Type)
		{
			ResourceGameMode->AddCurrentWorkersForResourceType(UnitBase->TeamId, ConvertToResourceType(UnitBase->ResourcePlace->Type), -1.0f);
			ResourceGameMode->AddCurrentWorkersForResourceType(UnitBase->TeamId, ConvertToResourceType(NewResourcePlace->Type), +1.0f);
		}
		else if(!UnitBase->ResourcePlace)
		{
			ResourceGameMode->AddCurrentWorkersForResourceType(UnitBase->TeamId, ConvertToResourceType(NewResourcePlace->Type), +1.0f);
		}
		// SetResourcePlace, not a raw assignment: HandleBaseArea releases the old slot on the normal
		// route, but SwitchResourceArea is also reached from paths that did not (the AutoMining rescan,
		// a re-pick after the old deposit was destroyed). A raw assignment there left the worker in the
		// old node's Workers array and produced a phantom "N/Max".
		UnitBase->SetResourcePlace(NewResourcePlace, /*bRegisterOnNewPlace=*/true);
	}
	else if (!UnitBase->ResourcePlace)
	{
		// Fallback: pick the one with fewest workers from close list (extra workers)
		AWorkArea* BestFallback = nullptr;
		int32 LowestWorkerCount = INT_MAX;
		
		for (AWorkArea* WorkPlace : CloseWorkPlaces)
		{
			if (!IsValid(WorkPlace)) continue;

			// For extra workers (who fall back here), we ignore the distribution type check
			// as they should just pick any close resource that has space.
			
			const int32 WorkerCount = WorkPlace->Workers.Num();
			if (WorkerCount < LowestWorkerCount && WorkerCount < WorkPlace->MaxWorkerCount)
			{
				LowestWorkerCount = WorkerCount;
				BestFallback = WorkPlace;
			}
		}

		// No uncapped second fallback here: taking a node that is already at MaxWorkerCount only sends
		// the worker on a walk that ends in ReserveMiningSlotOrReassign bouncing it straight back.
		// Leaving BestFallback null idles the worker instead; the AutoMining rescan retries later.

		if (BestFallback)
		{
			ResourceGameMode->AddCurrentWorkersForResourceType(UnitBase->TeamId, ConvertToResourceType(BestFallback->Type), +1.0f);
			UnitBase->SetResourcePlace(BestFallback, /*bRegisterOnNewPlace=*/true);
		}
		else
		{
			UnitBase->SetUEPathfinding = true;
			Worker->SetUnitState(UnitData::Idle);
			return;
		}
	}
	else
	{
		// Even if keeping the same resource, re-register it since we removed it in HandleBaseArea
		if (IsValid(UnitBase->ResourcePlace))
		{
			UnitBase->ResourcePlace->AddWorkerToArray(Worker);
		}
	}

	UnitBase->SetUEPathfinding = true;
	Worker->SetUnitState(UnitData::GoToResourceExtraction);
	Worker->SwitchEntityTagByState(UnitData::GoToResourceExtraction, Worker->UnitStatePlaceholder);
}

bool AWorkArea::SwitchBuildArea(AWorkingUnitBase* Worker, AUnitBase* UnitBase, AResourceGameMode* ResourceGameMode)
{
	if (!HasAuthority()) return false;
	// A worker that still carries an unfinished build area RESUMES it instead of re-rolling.
	// ABuildingBase::HandleBaseArea unregisters the worker from its area right before calling in here, and
	// GetClosestBuildPlaces hides every area with PlannedBuilding=true - including this worker's own. So
	// whenever nothing else happened to be free, the worker silently dropped the job it already had, and
	// the area was left behind with PlannedBuilding=true forever: invisible to every future worker, no
	// builder, never built. Measured: 15 of 21 areas removed by the orphan cleanup carried exactly this
	// signature (wasClaimed=1, started=0 - a worker had been assigned and nothing was ever built).
	if (IsValid(Worker->BuildArea)
		&& !Worker->BuildArea->IsExtensionArea
		&& !Worker->BuildArea->bFinalBuildingSpawned
		&& !IsValid(Worker->BuildArea->Building)
		&& (Worker->BuildArea->TeamId == 0 || Worker->BuildArea->TeamId == Worker->TeamId))
	{
		AWorkArea* Existing = Worker->BuildArea;
		Worker->ReleaseResourcePlace();
		Existing->PlannedBuilding = true;
		Existing->AddWorkerToArray(Worker);
		UnitBase->SetUEPathfinding = true;
		Worker->SetUnitState(UnitData::GoToBuild);
		Worker->SwitchEntityTagByState(UnitData::GoToBuild, Worker->UnitStatePlaceholder);
		return true;
	}

	TArray<AWorkArea*> BuildAreas = ResourceGameMode->GetClosestBuildPlaces(Worker);

	// Keep only the three closest candidates - but SHRINK ONLY. SetNum(3) also PADS with nullptr when
	// fewer than three are available, and GetRandomClosestWorkArea returns whatever slot it draws. With
	// a single free build area the worker was therefore turned away two times out of three although the
	// area was right in front of it: BuildArea=nullptr, walk back to base, try again. That is the
	// "workers get sent back and forth instead of gathering" report, and it also produced build areas
	// that never got a builder at all.
	if (BuildAreas.Num() > 3)
	{
		BuildAreas.SetNum(3);
	}

	AWorkArea* SelectedArea = ResourceGameMode->GetRandomClosestWorkArea(BuildAreas);

	// [Bauwahl] The worker only sees the three nearest areas and rolls among them.
	// Exactly here it is decided whether a building class ever gets built - an area that never
	// makes it into the first three never gets a worker, no matter how often it is placed.
	{
		FString Candidates;
		for (const AWorkArea* K : BuildAreas)
		{
			Candidates += FString::Printf(TEXT("%s "), K ? *K->GetClass()->GetName() : TEXT("<leer>"));
		}
		UE_LOG(LogRTSActor, Warning, TEXT("[Bauwahl] Team=%d Kandidaten=[%s] gewaehlt=%s"),
			Worker->TeamId, *Candidates,
			SelectedArea ? *SelectedArea->GetClass()->GetName() : TEXT("<keine>"));
	}

	if (!SelectedArea || SelectedArea->IsExtensionArea)
	{
		Worker->BuildArea = nullptr;
		return false;
	}

	bool CanAffordConstruction;
	if(IsPaid)
		CanAffordConstruction = true;
	else	
		CanAffordConstruction = ResourceGameMode->CanAffordConstruction(SelectedArea->ConstructionCost, Worker->TeamId);

	bool AreaIsForTeam = (SelectedArea->TeamId == 0) || (Worker->TeamId == SelectedArea->TeamId);

	if(CanAffordConstruction && AreaIsForTeam)
	{
		// Only if no one is working there yet, or we can add more workers
		bool bCanWork = false;
		if (SelectedArea->Workers.Num() == 0 && !SelectedArea->PlannedBuilding)
		{
			SelectedArea->PlannedBuilding = true;
			SelectedArea->ControlTimer = 0.f;
			bCanWork = true;
		}
		else if (SelectedArea->AllowAddingWorkers && SelectedArea->Workers.Num() < SelectedArea->MaxWorkerCount)
		{
			bCanWork = true;
		}

		if (bCanWork)
		{
			// Leaving to build means it stops mining, so give the deposit's slot back. SendWorkerToWorkArea
			// (the explicit player order) already did this; this auto-assignment path - the one the AI takes
			// via ReachedBase - never did. The worker stayed registered on its deposit forever, which is why
			// nodes kept showing "1/3" for workers that had long since walked off, and why the slots filled
			// up with phantoms until nobody could mine there any more.
			Worker->ReleaseResourcePlace();

			Worker->BuildArea = SelectedArea;
			SelectedArea->AddWorkerToArray(Worker); // Reserve early
			UnitBase->SetUEPathfinding = true;
			Worker->SetUnitState(UnitData::GoToBuild);
			Worker->SwitchEntityTagByState(UnitData::GoToBuild, Worker->UnitStatePlaceholder);
			return true;
		}
		else
		{
		}
	}
	
	Worker->BuildArea = nullptr;
	return false;
}

void AWorkArea::HandleBuildArea(AWorkingUnitBase* Worker, AUnitBase* UnitBase, AResourceGameMode* ResourceGameMode, bool CanAffordConstruction)
{
		
		if(!ResourceGameMode || !Worker) return; // Exit if the cast fails or game mode is not set

		bool AreaIsForTeam = false;
		if (Worker->BuildArea)
		{
			AreaIsForTeam = 
				(Worker->BuildArea->TeamId == 0) || 
				(Worker->TeamId == Worker->BuildArea->TeamId);
		}

		if(this == Worker->BuildArea && !IsExtensionArea && CanAffordConstruction && Building == nullptr && !StartedBuilding && AreaIsForTeam)
		{
			if (Workers.Num() >= MaxWorkerCount && !Workers.Contains(Worker))
			{
				SwitchBuildArea(Worker, UnitBase, ResourceGameMode);
				return;
			}

			SetStartedBuilding(true);
			StartedBuild();


			if(!IsPaid)
			{
				ResourceGameMode->ModifyResource(EResourceType::Primary, Worker->TeamId, -Worker->BuildArea->ConstructionCost.PrimaryCost);
				ResourceGameMode->ModifyResource(EResourceType::Secondary, Worker->TeamId, -Worker->BuildArea->ConstructionCost.SecondaryCost);
				ResourceGameMode->ModifyResource(EResourceType::Tertiary, Worker->TeamId, -Worker->BuildArea->ConstructionCost.TertiaryCost);
				ResourceGameMode->ModifyResource(EResourceType::Rare, Worker->TeamId, -Worker->BuildArea->ConstructionCost.RareCost);
				ResourceGameMode->ModifyResource(EResourceType::Epic, Worker->TeamId, -Worker->BuildArea->ConstructionCost.EpicCost);
				ResourceGameMode->ModifyResource(EResourceType::Legendary, Worker->TeamId, -Worker->BuildArea->ConstructionCost.LegendaryCost);
			}
			
			UnitBase->UnitControlTimer = 0;
			UnitBase->SetUEPathfinding = true;
			if (UnitBase->BuildArea)
			{
				UnitBase->CastTime = UnitBase->BuildArea->BuildTime;
			}

			// Handover to the ConstructionUnit. From here the construction no longer depends on the worker -
			// see bConstructionUnitBuildsAlone. The detour via IsExtensionArea is intentional: that
			// is exactly the switch the progress path queries anyway, and the
			// extension way is proven. No second mechanism for the same thing.
			if (bConstructionUnitBuildsAlone)
			{

				if (ConstructionUnitClass && HandOverToConstructionUnit(Worker))
				{
					return;
				}

			}

			UnitBase->SetUnitState(UnitData::Build);
		}else if (this == Worker->BuildArea && (Building != nullptr || !StartedBuilding) && CanAffordConstruction)
		{
			SwitchBuildArea(Worker, UnitBase, ResourceGameMode);
		}else if (this == Worker->BuildArea && StartedBuilding && Building == nullptr && !bFinalBuildingSpawned
			&& !IsExtensionArea && !bConstructionUnitBuildsAlone && AllowAddingWorkers
			&& (Workers.Contains(Worker) || MaxWorkerCount <= 0 || Workers.Num() < MaxWorkerCount))
		{
			// A helper for a site that is already being built: it joins. Its own arrival (GoToBuild -> Build signal)
			// starts the build cast and the build processor speeds the site up per extra worker. This overlap comes
			// earlier - at the edge of the area - and the branch below used to throw every helper out again
			// ("someone else already builds"), so several workers sent to one site ended with one builder
			// (reported 10.12.2026). Paid already at the start, nothing to charge here.
			AddWorkerToArray(Worker);
		}else if(this == Worker->BuildArea &&  Worker->GetUnitState() != UnitData::Build)
		{
			UnitBase->SetUEPathfinding = true;
			// This worker cannot build here (unaffordable / someone else already builds). Drop the area, otherwise
			// the worker processors send it straight back to GoToBuild and it shuttles between here and the base.
			RemoveWorkerFromArray(Worker);
			Worker->BuildArea = nullptr;
			if(Worker->WorkResource)
			{
				Worker->SetUnitState(UnitData::GoToBase);
				Worker->SwitchEntityTagByState(UnitData::GoToBase, Worker->UnitStatePlaceholder);
			}
			else
			{
				Worker->SetUnitState(UnitData::GoToResourceExtraction);
				Worker->SwitchEntityTagByState(UnitData::GoToResourceExtraction, Worker->UnitStatePlaceholder);
			}
		}

}
