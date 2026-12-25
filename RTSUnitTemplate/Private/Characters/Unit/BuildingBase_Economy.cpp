// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// ABuildingBase: conversion, extraction, storage, rally point, supply (split from BuildingBase.cpp, 22.12.2026 - no logic change).

#include "Characters/Unit/BuildingBase.h"
#include "Core/RTSLog.h"
#include "Actors/EnergyWall.h"
#include "Net/UnrealNetwork.h"
#include "Elements/Framework/TypedElementQueryBuilder.h"
#include "GameModes/ResourceGameMode.h"
#include "GameModes/RTSGameModeBase.h"
#include "Components/CapsuleComponent.h"
#include "Math/RotationMatrix.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "EngineUtils.h"
#include "System/RTSBeaconSubsystem.h"
#include "Actors/WorkArea.h"
#include "Actors/Waypoint.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "System/LogisticsSubsystem.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "System/UnitVisualManager.h"
#include "Mass/MassActorBindingComponent.h"
#include "MassSignalSubsystem.h"
#include "Mass/Signals/MySignals.h"
#include "GAS/GameplayAbilityBase.h"


bool ABuildingBase::CanProvideResource(EResourceType ResourceType) const
{
	if (ResourceType == EResourceType::MAX)
	{
		return false;
	}
	switch (BaseType)
	{
	case EBaseType::CollectAndStore:
		return true;
	case EBaseType::CollectOnly:
		return AcceptsResourceType(ResourceType) || GetStoredResourceAmount(ResourceType) > 0.f;
	case EBaseType::CollectOnlyWithoutWorker:
		return IsValid(ExtractionResourcePlace)
			? ConvertToResourceType(ExtractionResourcePlace->Type) == ResourceType
			: GetStoredResourceAmount(ResourceType) > 0.f;
	default:
		return false;
	}
}

void ABuildingBase::SetConversion(EResourceType Input, EResourceType Output)
{
	if (!HasAuthority() || !IsConverter() || Input == EResourceType::MAX || Output == EResourceType::MAX
		|| IsConversionActive(Input, Output))
	{
		return;
	}

	// Only the output changes: the input waiting here and the supply on its way stay wanted.
	const bool bInputChanged = !bHasConversion || ConversionInput != Input;

	// Input of the old conversion goes into the output store as what it is - the logistics units take
	// it to a storing base. Past the capacity on purpose: it must not simply vanish.
	if (bInputChanged && bHasConversion && ConversionInputStock > 0.f)
	{
		if (StoredResources.Num() < static_cast<int32>(EResourceType::MAX))
		{
			StoredResources.SetNumZeroed(static_cast<int32>(EResourceType::MAX));
		}
		StoredResources[static_cast<int32>(ConversionInput)] += ConversionInputStock;
		ConversionInputStock = 0.f;
	}

	bHasConversion = true;
	ConversionInput = Input;
	ConversionOutput = Output;
	ConversionState = EConversionState::WaitingForInput;

	if (ULogisticsSubsystem* Logistics = GetWorld() ? GetWorld()->GetSubsystem<ULogisticsSubsystem>() : nullptr)
	{
		Logistics->OnConversionChanged(this);
	}
}

void ABuildingBase::ClearConversion()
{
	if (!HasAuthority() || !IsConverter() || !bHasConversion)
	{
		return;
	}
	if (ConversionInputStock > 0.f)
	{
		if (StoredResources.Num() < static_cast<int32>(EResourceType::MAX))
		{
			StoredResources.SetNumZeroed(static_cast<int32>(EResourceType::MAX));
		}
		StoredResources[static_cast<int32>(ConversionInput)] += ConversionInputStock;
		ConversionInputStock = 0.f;
	}
	bHasConversion = false;
	ConversionState = EConversionState::NoRecipe;

	if (ULogisticsSubsystem* Logistics = GetWorld() ? GetWorld()->GetSubsystem<ULogisticsSubsystem>() : nullptr)
	{
		Logistics->OnConversionChanged(this);
	}
}

float ABuildingBase::ReceiveConversionInput(EResourceType ResourceType, float Amount)
{
	if (!HasAuthority() || !IsConverter() || !bHasConversion || ResourceType != ConversionInput || Amount <= 0.f
		|| GetUnitState() == UnitData::Dead)
	{
		return 0.f;
	}
	const float Accepted = FMath::Min(Amount, GetConversionInputSpace());
	ConversionInputStock += Accepted;
	if (Accepted > 0.f)
	{
		PulseResourceArrival();
	}
	return Accepted;
}

void ABuildingBase::ConversionTick()
{
	if (GetUnitState() == UnitData::Dead)
	{
		GetWorldTimerManager().ClearTimer(ConversionTimerHandle);
		return;
	}

	if (!bHasConversion)
	{
		ConversionState = EConversionState::NoRecipe;
		return;
	}
	if (ConversionInputStock + KINDA_SMALL_NUMBER < ConversionInputAmount)
	{
		ConversionState = EConversionState::WaitingForInput;
		return;
	}
	if (StorageCapacity > 0.f && GetStoredResourceTotal() + ConversionOutputAmount > StorageCapacity + KINDA_SMALL_NUMBER)
	{
		ConversionState = EConversionState::OutputFull;
		return;
	}

	if (StoredResources.Num() < static_cast<int32>(EResourceType::MAX))
	{
		StoredResources.SetNumZeroed(static_cast<int32>(EResourceType::MAX));
	}
	ConversionInputStock = FMath::Max(0.f, ConversionInputStock - ConversionInputAmount);
	StoredResources[static_cast<int32>(ConversionOutput)] += ConversionOutputAmount;
	ConversionState = EConversionState::Converting;
}

void ABuildingBase::SetExtractionResourcePlace(AWorkArea* Place)
{
	if (!HasAuthority() || Place == ExtractionResourcePlace)
	{
		return;
	}
	if (IsValid(ExtractionResourcePlace) && ExtractionResourcePlace->OccupyingBuilding == this)
	{
		ExtractionResourcePlace->OccupyingBuilding = nullptr;
	}
	ExtractionResourcePlace = Place;
	if (IsValid(Place))
	{
		Place->OccupyingBuilding = this;
	}
}

void ABuildingBase::LinkResourcePlaceUnderneath()
{
	if (!HasAuthority() || !ExtractsByItself() || IsValid(ExtractionResourcePlace) || !GetWorld())
	{
		return;
	}

	// The building stands where its BuildArea stood, i.e. on the place. Its own BuildArea may still
	// hold the place - that is fine, only another living building makes it taken.
	constexpr float MaxOffset = 300.f;
	AWorkArea* Best = nullptr;
	float BestDistSq = FMath::Square(MaxOffset);
	for (TActorIterator<AWorkArea> It(GetWorld()); It; ++It)
	{
		AWorkArea* Place = *It;
		if (!IsValid(Place) || !Place->IsResourcePlace() || Place->AvailableResourceAmount <= 0.f)
		{
			continue;
		}
		if (IsValid(Place->OccupyingBuilding) && Place->OccupyingBuilding != this
			&& Place->OccupyingBuilding->GetUnitState() != UnitData::Dead)
		{
			continue;
		}
		const float DistSq = FVector::DistSquared2D(Place->GetActorLocation(), GetActorLocation());
		if (DistSq < BestDistSq)
		{
			BestDistSq = DistSq;
			Best = Place;
		}
	}
	SetExtractionResourcePlace(Best);
}

void ABuildingBase::ExtractionTick()
{
	// Stays false unless this cycle really moves resources (drives the "working" visuals).
	bIsExtracting = false;

	if (GetUnitState() == UnitData::Dead)
	{
		// A ruin extracts nothing and frees its place for a new building.
		SetExtractionResourcePlace(nullptr);
		GetWorldTimerManager().ClearTimer(ExtractionTimerHandle);
		return;
	}

	LinkResourcePlaceUnderneath();
	AWorkArea* Place = ExtractionResourcePlace;
	if (!IsValid(Place))
	{
		// Emptied by someone else (workers, a second extractor) - for us it is just as used up.
		if (bDieWhenResourceDepleted && bHadExtractionResourcePlace)
		{
			DieFromDepletedResource();
		}
		return;
	}
	bHadExtractionResourcePlace = true;
	if (ExtractionAmount <= 0.f)
	{
		return;
	}

	const float DepletionFactor = FMath::Max(0.f, ExtractionDepletionFactor);
	float Amount = ExtractionAmount;
	if (DepletionFactor > 0.f)
	{
		Amount = FMath::Min(Amount, Place->AvailableResourceAmount / DepletionFactor);
	}
	if (StorageCapacity > 0.f)
	{
		Amount = FMath::Min(Amount, StorageCapacity - GetStoredResourceTotal());
	}
	if (Amount <= 0.f)
	{
		return;   // store full - the logistics units have to empty it first
	}

	const EResourceType ResourceType = ConvertToResourceType(Place->Type);
	if (StoredResources.Num() < static_cast<int32>(EResourceType::MAX))
	{
		StoredResources.SetNumZeroed(static_cast<int32>(EResourceType::MAX));
	}
	StoredResources[static_cast<int32>(ResourceType)] += Amount;
	bIsExtracting = true;

	if (DepletionFactor <= 0.f)
	{
		return;   // endless place
	}
	Place->AvailableResourceAmount = FMath::Max(0.f, Place->AvailableResourceAmount - Amount * DepletionFactor);
	if (Place->AvailableResourceAmount <= KINDA_SMALL_NUMBER)
	{
		// Depleted, as when workers empty it: the place goes away (its EndPlay clears our pointer) - or, if it
		// grows back, it hides until it has grown and the extractor goes on then.
		Place->HandleDepleted();
		if (bDieWhenResourceDepleted)
		{
			DieFromDepletedResource();
		}
	}
}

void ABuildingBase::DieFromDepletedResource()
{
	// Nothing left to extract: the building dies the normal way, so its death effects and sounds play.
	SetExtractionResourcePlace(nullptr);
	GetWorldTimerManager().ClearTimer(ExtractionTimerHandle);
	SetHealth(0.f);
}

float ABuildingBase::GetStoredResourceAmount(EResourceType ResourceType) const
{
	const int32 Index = static_cast<int32>(ResourceType);
	return StoredResources.IsValidIndex(Index) ? StoredResources[Index] : 0.f;
}

float ABuildingBase::GetStoredResourceTotal() const
{
	float Total = 0.f;
	for (const float Amount : StoredResources)
	{
		Total += Amount;
	}
	return Total;
}

bool ABuildingBase::IsStorageFull() const
{
	return StoresLocally() && StorageCapacity > 0.f && GetStoredResourceTotal() >= StorageCapacity;
}

float ABuildingBase::ReceiveResource(EResourceType ResourceType, float Amount, int32 FromTeamId, bool bForce)
{
	if (!HasAuthority() || Amount <= 0.f || ResourceType == EResourceType::MAX)
	{
		return 0.f;
	}

	if (StoresLocally())
	{
		float Accepted = Amount;
		if (!bForce && StorageCapacity > 0.f)
		{
			Accepted = FMath::Clamp(StorageCapacity - GetStoredResourceTotal(), 0.f, Amount);
		}
		if (Accepted <= 0.f)
		{
			return 0.f;
		}

		const int32 Index = static_cast<int32>(ResourceType);
		if (StoredResources.Num() < static_cast<int32>(EResourceType::MAX))
		{
			StoredResources.SetNumZeroed(static_cast<int32>(EResourceType::MAX));
		}
		StoredResources[Index] += Accepted;
		PulseResourceArrival();
		return Accepted;
	}

	// CollectAndStore, StoreOnly - and None, so a stray delivery is never lost: the team gets it, as
	// it did before BaseType existed.
	if (AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(GetWorld() ? GetWorld()->GetAuthGameMode() : nullptr))
	{
		ResourceGameMode->ModifyResource(ResourceType, FromTeamId, Amount);
		PulseResourceArrival();
		return Amount;
	}
	return 0.f;
}

void ABuildingBase::PulseResourceArrival()
{
	const UWorld* World = GetWorld();
	if (!bPulseOnResourceArrival || !HasAuthority() || !World || GetUnitState() == UnitData::Dead)
	{
		return;
	}
	const double Now = World->GetTimeSeconds();
	if (Now - LastResourcePulseTime < ResourcePulseMinInterval)
	{
		return;
	}
	LastResourcePulseTime = Now;
	++ResourcePulseCount;
	MulticastResourcePulse();
}

void ABuildingBase::MulticastResourcePulse_Implementation()
{
	const UWorld* World = GetWorld();
	if (!World || GetNetMode() == NM_DedicatedServer)
	{
		return;
	}
	// Local world time - the material's Time. Pooled visual first; a building drawn by its own ISM otherwise.
	const float Now = World->GetTimeSeconds();
	bool bWritten = false;
	for (const FCachedPooledVisual& Visual : CachedPooledVisuals)
	{
		UInstancedStaticMeshComponent* ISM = Visual.TargetISM.Get();
		if (ISM && Visual.InstanceIndex != INDEX_NONE && ISM->NumCustomDataFloats > 20 && ISM->IsValidInstance(Visual.InstanceIndex))
		{
			ISM->SetCustomDataValue(Visual.InstanceIndex, 20, Now, true);
			bWritten = true;
		}
	}
	if (!bWritten && ISMComponent && ISMComponent->NumCustomDataFloats > 20 && ISMComponent->IsValidInstance(0))
	{
		ISMComponent->SetCustomDataValue(0, 20, Now, true);
		bWritten = true;
	}
	if (bWritten && GetNetMode() == NM_Client)
	{
		++ResourcePulseCount;
	}
}

float ABuildingBase::TakeStoredResource(EResourceType ResourceType, float MaxAmount)
{
	const int32 Index = static_cast<int32>(ResourceType);
	if (!HasAuthority() || MaxAmount <= 0.f || !StoredResources.IsValidIndex(Index))
	{
		return 0.f;
	}

	const float Taken = FMath::Min(StoredResources[Index], MaxAmount);
	StoredResources[Index] -= Taken;
	if (Taken > 0.f)
	{
		PulseResourceArrival();
	}
	return Taken;
}

void ABuildingBase::SetRallyPoint(FVector NewLocation, AWorkArea* ResourceArea)
{
	if (!HasAuthority())
	{
		return;
	}

	RallyPointLocation = NewLocation;
	bHasRallyPoint = true;
	RallyResourceArea = ResourceArea;
}

FVector ABuildingBase::GetRallyPointLocation() const
{
	// The waypoint the player drags with a right-click is the existing, visible rally (the HUD even
	// draws the line to it), so it wins over anything computed here.
	if (HasWaypoint && IsValid(NextWaypoint))
	{
		return NextWaypoint->GetActorLocation();
	}

	if (bHasRallyPoint)
	{
		return RallyPointLocation;
	}

	// No point set: put one on the edge of the base, pointing away from the rest of our buildings.
	// Units otherwise pile up on the spot they spawned at - which is inside the base - and block both
	// the next unit out of this building and the workers walking through.
	const FVector Here = GetActorLocation();
	FVector Centroid = FVector::ZeroVector;
	int32 Count = 0;

	if (const UWorld* World = GetWorld())
	{
		for (TActorIterator<ABuildingBase> It(World); It; ++It)
		{
			const ABuildingBase* Other = *It;
			if (!IsValid(Other) || Other == this || Other->TeamId != TeamId)
			{
				continue;
			}
			Centroid += Other->GetActorLocation();
			++Count;
		}
	}

	FVector Outward = GetActorForwardVector();
	if (Count > 0)
	{
		Centroid /= Count;
		const FVector Away = Here - Centroid;
		if (!Away.IsNearlyZero())
		{
			Outward = Away;
		}
	}

	Outward.Z = 0.f;
	Outward = Outward.GetSafeNormal();
	if (Outward.IsNearlyZero())
	{
		Outward = FVector::ForwardVector;
	}

	FVector Target = Here + Outward * DefaultRallyDistance;

	// Drop it onto the ground, or the unit walks at a point floating over a slope.
	if (UWorld* World = GetWorld())
	{
		FHitResult Hit;
		FCollisionQueryParams Params;
		Params.AddIgnoredActor(this);
		if (World->LineTraceSingleByChannel(Hit, Target + FVector(0.f, 0.f, 2000.f), Target - FVector(0.f, 0.f, 5000.f), ECC_Visibility, Params))
		{
			Target.Z = Hit.Location.Z;
		}
	}

	return Target;
}

void ABuildingBase::ApplyRallyPointToUnit(AUnitBase* NewUnit)
{
	if (!HasAuthority() || !IsValid(NewUnit) || NewUnit->GetUnitState() == UnitData::Dead)
	{
		return;
	}

	// A worker rallied onto a deposit goes straight to work. Mirrors SendWorkerToResource, including
	// its permission and capacity checks - skipping those would have the worker walk over and bounce.
	if (NewUnit->IsWorker && IsValid(RallyResourceArea))
	{
		if (AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(NewUnit))
		{
			if (Worker->CanMineWorkArea(RallyResourceArea) && AWorkArea::HasFreeMiningSlotFor(RallyResourceArea, Worker))
			{
				Worker->SetResourcePlace(RallyResourceArea, /*bRegisterOnNewPlace=*/true);
				Worker->AutoMining = true;
				NewUnit->SetUEPathfinding = true;   // declared on AUnitBase, not on AWorkingUnitBase
				NewUnit->SetUnitState(UnitData::GoToResourceExtraction);
				NewUnit->SwitchEntityTagByState(UnitData::GoToResourceExtraction, NewUnit->UnitStatePlaceholder);
				return;
			}
		}
	}

	// Everything else walks to the point. Workers without a rallied deposit are left alone: their own
	// GoToBase/SwitchResourceArea cycle already assigns them, and a move order would only cancel it.
	// Logistics units likewise - the dispatcher sends them onto a road; a rally order would only be
	// read as "the player took over" and park them.
	if (NewUnit->IsWorker || NewUnit->IsLogisticsUnit())
	{
		return;
	}

	NewUnit->RunLocation = GetRallyPointLocation();
	NewUnit->SetUEPathfinding = true;
	NewUnit->SetUnitState(UnitData::Run);
	NewUnit->SwitchEntityTagByState(UnitData::Run, NewUnit->UnitStatePlaceholder);

}

void ABuildingBase::ApplySupplyCapacity()
{
	if (bSupplyCapacityApplied || !HasAuthority())
	{
		return;
	}

	AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(GetWorld() ? GetWorld()->GetAuthGameMode() : nullptr);
	if (!ResourceGameMode)
	{
		return;
	}

	// Respect the same ceiling the Reactor uses, so a stack of supply buildings cannot run away with it.
	if (ResourceGameMode->GetMaxResource(EResourceType::Rare, TeamId) >= SupplyCapacityLimit)
	{
		return;
	}

	ResourceGameMode->IncreaseMaxResources(SupplyCapacityGain, TeamId);
	bSupplyCapacityApplied = true;
}

void ABuildingBase::ReleaseSupplyCapacity()
{
	// Hand the capacity back, otherwise losing supply buildings would still leave the team able to train.
	if (!bSupplyCapacityApplied || !HasAuthority())
	{
		return;
	}

	if (AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(GetWorld() ? GetWorld()->GetAuthGameMode() : nullptr))
	{
		ResourceGameMode->DecreaseMaxResources(SupplyCapacityGain, TeamId);
	}
	bSupplyCapacityApplied = false;
}

bool ABuildingBase::AddSupplyCapacityBonus(const FBuildingCost& Bonus)
{
	// Only on top of a capacity that is really granted: ReleaseSupplyCapacity gives back SupplyCapacityGain
	// as a whole, so the bonus must be in it exactly when it was added to the team's maximum.
	if (!HasAuthority() || !bSupplyCapacityApplied)
	{
		return false;
	}
	AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(GetWorld() ? GetWorld()->GetAuthGameMode() : nullptr);
	if (!ResourceGameMode || ResourceGameMode->GetMaxResource(EResourceType::Rare, TeamId) >= SupplyCapacityLimit)
	{
		return false;
	}

	ResourceGameMode->IncreaseMaxResources(Bonus, TeamId);
	SupplyCapacityGain.PrimaryCost += Bonus.PrimaryCost;
	SupplyCapacityGain.SecondaryCost += Bonus.SecondaryCost;
	SupplyCapacityGain.TertiaryCost += Bonus.TertiaryCost;
	SupplyCapacityGain.RareCost += Bonus.RareCost;
	SupplyCapacityGain.EpicCost += Bonus.EpicCost;
	SupplyCapacityGain.LegendaryCost += Bonus.LegendaryCost;

	++SupplyBoostCount;
	OnSupplyBoostChanged();
	return true;
}

void ABuildingBase::OnRep_SupplyBoostCount()
{
	OnSupplyBoostChanged();
}

void ABuildingBase::OnSupplyBoostChanged_Implementation()
{
	if (SupplyBoostCount <= 0 || !SupplyBoostMaterial || SupplyBoostMeshName.IsNone())
	{
		return;
	}
	TInlineComponentArray<UStaticMeshComponent*> BoostMeshes(this);
	for (UStaticMeshComponent* BoostMesh : BoostMeshes)
	{
		if (BoostMesh && BoostMesh->GetFName() == SupplyBoostMeshName)
		{
			for (int32 Slot = 0; Slot < FMath::Max(1, BoostMesh->GetNumMaterials()); ++Slot)
			{
				BoostMesh->SetMaterial(Slot, SupplyBoostMaterial);
			}
			// An ISM part (the reactor's "Sphere") is drawn by the UnitVisualManager pool, not by itself - the
			// pooled instance has to move to the pool of the new material, otherwise nothing changes on screen.
			UInstancedStaticMeshComponent* BoostISM = Cast<UInstancedStaticMeshComponent>(BoostMesh);
			UUnitVisualManager* VisualManager = GetWorld() ? GetWorld()->GetSubsystem<UUnitVisualManager>() : nullptr;
			if (BoostISM && VisualManager && MassActorBindingComponent)
			{
				VisualManager->RefreshUnitVisualMaterial(MassActorBindingComponent->GetMassEntityHandle(), BoostISM, this);
			}
		}
	}
}
