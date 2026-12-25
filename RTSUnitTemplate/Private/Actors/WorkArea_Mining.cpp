// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AWorkArea: resource places, mining slots and worker overflow (split from WorkArea.cpp, 22.12.2026 - no logic change).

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


bool AWorkArea::IsResourcePlace() const
{
	return Type == WorkAreaData::Primary || Type == WorkAreaData::Secondary || Type == WorkAreaData::Tertiary
		|| Type == WorkAreaData::Rare || Type == WorkAreaData::Epic || Type == WorkAreaData::Legendary;
}

bool AWorkArea::IsOccupiedByBuilding() const
{
	if (IsValid(OccupyingBuildArea))
	{
		return true;
	}
	return IsValid(OccupyingBuilding) && OccupyingBuilding->GetUnitState() != UnitData::Dead;
}

AWorkArea* AWorkArea::FindFreeResourcePlace(const UWorld* World, const FVector& Location, EResourceType ResourceType,
	float MaxDistance, const AWorkArea* IgnoreBuildArea, const TFunction<bool(const AWorkArea*)>& Accept)
{
	if (!World)
	{
		return nullptr;
	}

	AWorkArea* Best = nullptr;
	float BestDistSq = MaxDistance > 0.f ? FMath::Square(MaxDistance) : TNumericLimits<float>::Max();
	for (TActorIterator<AWorkArea> It(World); It; ++It)
	{
		AWorkArea* Place = *It;
		if (!IsValid(Place) || !Place->IsResourcePlace() || ConvertToResourceType(Place->Type) != ResourceType)
		{
			continue;
		}
		if (Place->AvailableResourceAmount <= 0.f)
		{
			continue;
		}
		const bool bOccupiedByOther = Place->IsOccupiedByBuilding()
			&& !(IgnoreBuildArea && Place->OccupyingBuildArea == IgnoreBuildArea && !IsValid(Place->OccupyingBuilding));
		if (bOccupiedByOther)
		{
			continue;
		}
		const float DistSq = FVector::DistSquared2D(Place->GetActorLocation(), Location);
		if (DistSq < BestDistSq && (!Accept || Accept(Place)))
		{
			BestDistSq = DistSq;
			Best = Place;
		}
	}
	return Best;
}

void AWorkArea::SetTargetResourcePlace(AWorkArea* Place)
{
	if (!HasAuthority() || Place == TargetResourcePlace)
	{
		return;
	}
	if (IsValid(TargetResourcePlace) && TargetResourcePlace->OccupyingBuildArea == this)
	{
		TargetResourcePlace->OccupyingBuildArea = nullptr;
	}
	TargetResourcePlace = Place;
	if (IsValid(Place))
	{
		Place->OccupyingBuildArea = this;
	}
}

// --- Worker array management and return timer ---
void AWorkArea::AddWorkerToArray(AWorkingUnitBase* Worker)
{
	if (!Worker) return;

	// Avoid duplicates only; hard capacity is enforced at the mining slot (ReserveMiningSlotOrReassign).
	if (Workers.Contains(Worker))
	{
		return; // already tracked
	}

	Workers.Add(Worker);
	DiagMaxWorkers = FMath::Max(DiagMaxWorkers, Workers.Num());
	CurrentWorkers = Workers.Num(); // replicated -> drives the HUD N/Max display
	// Timer runs independently (looping). No immediate action needed here.
}

void AWorkArea::RemoveWorkerFromArray(AWorkingUnitBase* Worker)
{
	if (!Worker) return;
	Workers.Remove(Worker);
	CurrentWorkers = Workers.Num();
	// Timer runs independently (looping). No immediate action needed here.
}

void AWorkArea::OnRep_WorkerCount()
{
	// Replicated count changed on a client; the HUD reads CurrentWorkers directly each frame, so
	// nothing to do here. Hook kept for future per-node client-side reactions.
}

bool AWorkArea::HasFreeMiningSlotFor(const AWorkArea* Area, const AWorkingUnitBase* Worker)
{
	if (!IsValid(Area) || Area->AvailableResourceAmount <= 0.f)
	{
		return false;
	}

	// A building extracts this place (or is being built on it) - no worker slots left.
	if (Area->IsOccupiedByBuilding())
	{
		return false;
	}

	// MaxWorkerCount <= 0 means "unlimited".
	if (Area->MaxWorkerCount <= 0)
	{
		return true;
	}

	// Already registered here -> the worker owns one of the slots, it does not need a new one.
	if (Worker && Area->Workers.Contains(Worker))
	{
		return true;
	}

	return Area->Workers.Num() < Area->MaxWorkerCount;
}

bool AWorkArea::ReserveMiningSlotOrReassign(AWorkingUnitBase* Worker, FName* OutFollowUpSignal)
{
	if (OutFollowUpSignal)
	{
		*OutFollowUpSignal = NAME_None;
	}

	if (!Worker) return true;
	if (!HasAuthority()) return true; // server owns the slot decision; clients just render

	// Make sure this worker is tracked here, then decide by its position in the slot order.
	if (!Workers.Contains(Worker))
	{
		AddWorkerToArray(Worker);
	}

	const int32 SlotIndex = Workers.IndexOfByKey(Worker);
	// MaxWorkerCount <= 0 means "unlimited". Otherwise only the first MaxWorkerCount workers may mine.
	if (MaxWorkerCount <= 0 || (SlotIndex >= 0 && SlotIndex < MaxWorkerCount))
	{
		return true; // within capacity -> mine here
	}

	// --- Overflow: this worker exceeds the cap on this node -> give up the slot and reassign. ---
	RemoveWorkerFromArray(Worker);

	AResourceGameMode* RGM = Cast<AResourceGameMode>(GetWorld() ? GetWorld()->GetAuthGameMode() : nullptr);

	// First try a nearby deposit of the SAME type (cheapest, keeps the worker's job unchanged).
	AWorkArea* Alt = RGM ? RGM->GetNearestAvailableResourceOfTypeWithin(Worker, Type, 3000.f) : nullptr;

	// Widen the search when that fails: ANY deposit this worker is allowed to work and that still has a
	// free slot, at any distance. GetAllResourcePlaces is already permission-filtered and distance
	// sorted. Without this the same-type/3000-unit window almost never hit on a normal map, so the
	// overflow worker went Idle and stopped contributing entirely.
	if (!Alt && RGM)
	{
		for (AWorkArea* Candidate : RGM->GetAllResourcePlaces(Worker))
		{
			if (Candidate != this && HasFreeMiningSlotFor(Candidate, Worker))
			{
				Alt = Candidate;
				break;
			}
		}
	}

	// Release the per-type team slot we paid for on this node's type before moving on.
	if (RGM && IsValid(Worker->ResourcePlace))
	{
		RGM->AddCurrentWorkersForResourceType(Worker->TeamId, ConvertToResourceType(Worker->ResourcePlace->Type), -1.0f);
	}

	// Which state the worker should end up in. Applied directly here for the actor-overlap caller, or
	// handed back via OutFollowUpSignal for the Mass caller (see the header comment).
	TEnumAsByte<UnitData::EState> NewState = UnitData::Idle;
	FName FollowUpSignal = UnitSignals::Idle;

	if (Alt && RGM)
	{
		Worker->SetResourcePlace(Alt, /*bRegisterOnNewPlace=*/true);
		RGM->AddCurrentWorkersForResourceType(Worker->TeamId, ConvertToResourceType(Alt->Type), +1.0f);
		NewState = UnitData::GoToResourceExtraction;
		FollowUpSignal = UnitSignals::GoToResourceExtraction;
	}
	else
	{
		// Nothing this worker may work has room -> idle. SynchronizeUnitState's AutoMining rescan
		// retries later, once a slot frees up.
		Worker->SetResourcePlace(nullptr);
	}

	if (AUnitBase* WU = Cast<AUnitBase>(Worker)) WU->SetUEPathfinding = true;
	Worker->SetUnitState(NewState);

	if (OutFollowUpSignal)
	{
		// Caller is inside a command-buffer window that would strip the tag again - let it re-signal.
		*OutFollowUpSignal = FollowUpSignal;
	}
	else
	{
		Worker->SwitchEntityTagByState(NewState, Worker->UnitStatePlaceholder);
	}
	return false; // do NOT mine here
}

void AWorkArea::OnOverflowTimer()
{
	// Purge stale entries first. A worker can leave this deposit through many routes - dying, morphing into
	// a building, being re-tasked - and every one of them has to remember to unregister. They did not, which
	// left nodes advertising "1/3" with nobody actually mining and eventually filled every slot with ghosts
	// so real workers were turned away. Rather than trust each caller, verify: an entry is only valid while
	// the worker exists and still points back at this area.
	{
		// Which pointer proves membership depends on what this area IS: a deposit is referenced through
		// ResourcePlace, a construction site through BuildArea. Checking only ResourcePlace purged every
		// worker from every build site within seconds - construction stopped dead for both factions.
		const bool bIsBuildArea = (Type == WorkAreaData::BuildArea);

		const int32 Before = Workers.Num();
		Workers.RemoveAll([this, bIsBuildArea](AWorkingUnitBase* Worker)
		{
			if (!IsValid(Worker))
			{
				return true;
			}
			return bIsBuildArea ? (Worker->BuildArea != this) : (Worker->ResourcePlace != this);
		});

		if (!bIsBuildArea)
		{
			// A worker sent off to construct still points at this deposit through ResourcePlace, so the
			// check above keeps it - and the node keeps advertising an occupied slot for someone who is
			// nowhere near it. Releasing the slot here is deliberately independent of the assignment path:
			// there are several places that hand a worker a BuildArea, and relying on each of them to
			// release first is what produced the stale "1/3" in the first place. Collect before releasing,
			// because ReleaseResourcePlace mutates Workers.
			// The state has to agree, not just the pointer: BuildArea is cleared by a good dozen call sites
			// and a leftover value on a worker that is mining again would otherwise get its slot revoked
			// every two seconds.
			TArray<AWorkingUnitBase*> Builders;
			for (AWorkingUnitBase* Worker : Workers)
			{
				if (!IsValid(Worker) || Worker->BuildArea == nullptr)
				{
					continue;
				}

				const TEnumAsByte<UnitData::EState> State = Worker->GetUnitState();
				if (State == UnitData::GoToBuild || State == UnitData::Build || State == UnitData::Casting)
				{
					Builders.Add(Worker);
				}
			}
			for (AWorkingUnitBase* Worker : Builders)
			{
				Worker->ReleaseResourcePlace();
			}
		}

		if (Workers.Num() != Before)
		{
			CurrentWorkers = Workers.Num();

			// The per-team totals the HUD reads are maintained separately, so they need the same correction.
			if (AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(GetWorld() ? GetWorld()->GetAuthGameMode() : nullptr))
			{
				ResourceGameMode->SetAllCurrentWorkers(TeamId);
			}
		}
	}

	// Process overflow: send extra workers back until within capacity
	const int32 Allowed = MaxWorkerCount;
	if (Allowed <= 0)
	{
		// Unlimited capacity, nothing to do
		return;
	}

	// While more workers than allowed, remove from the end
	while (Workers.Num() > Allowed)
	{
		AWorkingUnitBase* Worker = Workers.Last();
		if (!Worker)
		{
			Workers.Pop();
			continue;
		}

		if (AUnitBase* Unit = Cast<AUnitBase>(Worker))
		{
			Unit->SwitchEntityTagByState(UnitData::GoToBase, Unit->UnitStatePlaceholder);
			if (AWorkingUnitBase* W = Cast<AWorkingUnitBase>(Unit))
			{
				W->BuildArea = nullptr;
				// If this overflow eviction pulls the worker off a resource deposit it is counted on,
				// give back its per-type worker slot and clear the assignment so CurrentWorkers stays
				// symmetric (it is leaving this->Workers just below) and it re-seeks a new place.
				if (W->ResourcePlace == this)
				{
					if (AResourceGameMode* RGM = Cast<AResourceGameMode>(GetWorld() ? GetWorld()->GetAuthGameMode() : nullptr))
					{
						RGM->AddCurrentWorkersForResourceType(W->TeamId, ConvertToResourceType(Type), -1.0f);
						W->ResourcePlace = nullptr;
					}
				}
			}
		}
		// Remove worker from array via helper (ensures consistent behavior)
		RemoveWorkerFromArray(Worker);
	}
}

float AWorkArea::GetCollisionRadiusInDirection(const FVector& Direction) const
{
	if (TriggerCapsule)
	{
		return TriggerCapsule->GetScaledCapsuleRadius();
	}

	FVector MyOrigin, BoxExtent;
	GetActorBounds(false, MyOrigin, BoxExtent);
	return FMath::Max(BoxExtent.X, BoxExtent.Y);
}
