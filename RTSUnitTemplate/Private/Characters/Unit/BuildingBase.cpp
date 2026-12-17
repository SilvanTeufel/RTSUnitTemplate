// Copyright 2023 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Characters/Unit/BuildingBase.h"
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
#include "Subsystems/UnitVisualManager.h"
#include "Mass/MassActorBindingComponent.h"
#include "MassSignalSubsystem.h"
#include "Mass/Signals/MySignals.h"


ABuildingBase::ABuildingBase(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	// Buildings are stationary and may use ISMs for visuals; no dedicated SnapMesh is needed.
	bIsBuilding = true;
	bPreciseHover = true;
	CanMove = false;
	bUseSkeletalMovement = false;
}

void ABuildingBase::Tick(float DeltaTime)
{
	Super::Tick(DeltaTime);
}

void ABuildingBase::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);

	DOREPLIFETIME(ABuildingBase, EnergyWallArray);
	DOREPLIFETIME(ABuildingBase, Extension);
	DOREPLIFETIME(ABuildingBase, Origin);
	DOREPLIFETIME(ABuildingBase, bHasRallyPoint);
	DOREPLIFETIME(ABuildingBase, RallyPointLocation);
	DOREPLIFETIME(ABuildingBase, StoredResources);
	DOREPLIFETIME(ABuildingBase, ExtractionResourcePlace);
	DOREPLIFETIME(ABuildingBase, bIsExtracting);
	DOREPLIFETIME(ABuildingBase, SupplyBoostCount);
	DOREPLIFETIME(ABuildingBase, bHasConversion);
	DOREPLIFETIME(ABuildingBase, ConversionInput);
	DOREPLIFETIME(ABuildingBase, ConversionOutput);
	DOREPLIFETIME(ABuildingBase, ConversionInputStock);
	DOREPLIFETIME(ABuildingBase, ConversionState);
	DOREPLIFETIME(ABuildingBase, bToggleVFXActive);
}

void ABuildingBase::SetToggleVFXActive(bool bActive)
{
	if (!HasAuthority())
	{
		return;
	}
	bToggleVFXActive = bActive;
	ApplyToggleVFX();
	ForceNetUpdate();
}

void ABuildingBase::OnRep_ToggleVFXActive()
{
	ApplyToggleVFX();
}

bool ABuildingBase::HasActiveAttachedEffect() const
{
	return Super::HasActiveAttachedEffect() || (bToggleVFXActive && ToggleVFXComponentNames.Num() > 0);
}

void ABuildingBase::UpdateFlightVFX()
{
	const UWorld* World = GetWorld();
	if (!World || !HasAuthority())
	{
		return;
	}
	const double Now = World->GetTimeSeconds();
	bool bWant = IsFlying && GetUnitState() != UnitData::Dead;
	if (IsFlying)
	{
		FlightVFXLandingSince = -1.0;
	}
	else if (bToggleVFXActive && GetUnitState() != UnitData::Dead)
	{
		// IsFlying goes false when the landing STARTS - the building is still sinking, keep the jets burning.
		if (FlightVFXLandingSince < 0.0)
		{
			FlightVFXLandingSince = Now;
		}
		bWant = (Now - FlightVFXLandingSince) < FlightVFXLandingHoldSeconds;
	}
	if (bWant != bToggleVFXActive)
	{
		SetToggleVFXActive(bWant);
	}
}

void ABuildingBase::WatchBaseRelocation()
{
	if (GetUnitState() == UnitData::Dead)
	{
		GetWorldTimerManager().ClearTimer(RelocationWatchHandle);
		return;
	}
	const bool bLanded = bRelocationWasFlying && !IsFlying;
	bRelocationWasFlying = IsFlying;
	if (IsFlying)
	{
		// Lifted off: the roads to this base are void, nothing is hauled to a flying base.
		if (ULogisticsSubsystem* Logistics = GetWorld()->GetSubsystem<ULogisticsSubsystem>())
		{
			Logistics->MarkRoadsDirty();
		}
	}
	if (bLanded)
	{
		OnBaseRelocated();
	}
}

void ABuildingBase::OnBaseRelocated()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	// IsFlying turns false when the landing starts; X/Y are final then (the landing snaps first).
	if (ULogisticsSubsystem* Logistics = World->GetSubsystem<ULogisticsSubsystem>())
	{
		Logistics->MarkRoadsDirty();
	}
	AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(World->GetAuthGameMode());
	UMassSignalSubsystem* Signals = World->GetSubsystem<UMassSignalSubsystem>();
	if (!ResourceGameMode || !Signals || !AcceptsWorkerDelivery())
	{
		return;
	}
	// Workers keep their base until they pick a new one at the next resource; the ones heading for a base right
	// now still walk to the old site. Pick the closest base again (this one at its new place or another) and
	// restart their walk once SyncUnitBase has written the new BasePosition.
	TArray<TWeakObjectPtr<AWorkingUnitBase>> Redirected;
	for (TActorIterator<AWorkingUnitBase> It(World); It; ++It)
	{
		AWorkingUnitBase* Worker = *It;
		if (!IsValid(Worker) || !Worker->IsWorker || Worker->TeamId != TeamId || Worker->GetUnitState() == UnitData::Dead)
		{
			continue;
		}
		if (Worker->Base != this && Worker->GetUnitState() != UnitData::GoToBase)
		{
			continue;
		}
		if (ABuildingBase* NewBase = ResourceGameMode->GetClosestBaseFromArray(Worker, ResourceGameMode->WorkAreaGroups.BaseAreas))
		{
			Worker->Base = NewBase;
		}
		if (Worker->GetUnitState() == UnitData::GoToBase)
		{
			Redirected.Add(Worker);
		}
	}
	UE_LOG(LogTemp, Log, TEXT("[BaseRelocated] %s landed at %s: roads rebuilt, %d workers on their way redirected."),
		*GetName(), *GetActorLocation().ToCompactString(), Redirected.Num());
	if (Redirected.Num() == 0)
	{
		return;
	}
	FTimerDelegate Redispatch = FTimerDelegate::CreateWeakLambda(this, [this, Redirected]()
	{
		UMassSignalSubsystem* SignalSubsystem = GetWorld() ? GetWorld()->GetSubsystem<UMassSignalSubsystem>() : nullptr;
		if (!SignalSubsystem)
		{
			return;
		}
		for (const TWeakObjectPtr<AWorkingUnitBase>& Weak : Redirected)
		{
			AWorkingUnitBase* Worker = Weak.Get();
			if (!Worker || !Worker->MassActorBindingComponent || Worker->GetUnitState() != UnitData::GoToBase)
			{
				continue;
			}
			const FMassEntityHandle Handle = Worker->MassActorBindingComponent->GetMassEntityHandle();
			if (Handle.IsSet())
			{
				// Re-entering GoToBase points the move target at the refreshed BasePosition.
				SignalSubsystem->SignalEntity(UnitSignals::GoToBase, Handle);
			}
		}
	});
	// SyncUnitBase runs every frame for settled units, so the new BasePosition is in place well before this.
	World->GetTimerManager().SetTimer(RelocationRedispatchHandle, Redispatch, 0.3f, false);
}

void ABuildingBase::ApplyToggleVFX()
{
	if (ToggleVFXComponentNames.Num() == 0)
	{
		return;
	}
	TInlineComponentArray<USceneComponent*> Components(this);
	for (USceneComponent* Component : Components)
	{
		if (!Component || !ToggleVFXComponentNames.Contains(Component->GetFName()))
		{
			continue;
		}
		Component->SetHiddenInGame(!bToggleVFXActive, true);
		if (UNiagaraComponent* Niagara = Cast<UNiagaraComponent>(Component))
		{
			if (bToggleVFXActive)
			{
				Niagara->Activate(true);
			}
			else
			{
				Niagara->Deactivate();
			}
		}
	}
}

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

void ABuildingBase::SyncBaseTypeMirror()
{
	// Legacy data: saved before BaseType existed, so only the bool says "base". Only upgrades the
	// default - a type someone picked on purpose always wins over the old flag.
	if (BaseType == EBaseType::None && IsBase)
	{
		BaseType = EBaseType::CollectAndStore;
	}
	IsBase = AcceptsWorkerDelivery();
}

void ABuildingBase::PostLoad()
{
	Super::PostLoad();
	SyncBaseTypeMirror();
}

#if WITH_EDITOR
void ABuildingBase::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	// Derive straight from the edited type - picking None on a former base must not be turned back
	// into CollectAndStore by the stale bool.
	if (PropertyChangedEvent.GetPropertyName() == GET_MEMBER_NAME_CHECKED(ABuildingBase, BaseType))
	{
		IsBase = AcceptsWorkerDelivery();
	}
	Super::PostEditChangeProperty(PropertyChangedEvent);
}
#endif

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

void ABuildingBase::BeginPlay()
{
	Super::BeginPlay();

	// A finished building takes over the selection of its construction site (AControllerBase::OnBuildingAppeared).
	if (UWorld* World = GetWorld())
	{
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			if (AControllerBase* PC = Cast<AControllerBase>(It->Get()); PC && PC->IsLocalController())
			{
				PC->OnBuildingAppeared(this);
			}
		}
	}

	// Effects that are only shown while switched on start hidden (or as replicated, for a late joiner).
	ApplyToggleVFX();
	if (bToggleVFXWhileFlying && HasAuthority())
	{
		GetWorldTimerManager().SetTimer(FlightVFXTimerHandle, this, &ABuildingBase::UpdateFlightVFX, 0.1f, true, 0.1f);
	}
	if (HasAuthority() && BaseType != EBaseType::None)
	{
		GetWorldTimerManager().SetTimer(RelocationWatchHandle, this, &ABuildingBase::WatchBaseRelocation, 0.25f, true, 0.25f);
	}

	// Gebaeude sperren Einheiten nicht mehr physisch - das Umlaufen regelt das Navigationsnetz.
	// Anklicken laeuft ueber ECC_Visibility und bleibt davon unberuehrt.
	if (UCapsuleComponent* Kapsel = GetCapsuleComponent())
	{
		Kapsel->SetCollisionResponseToChannel(ECC_Pawn, ECR_Ignore);
	}


	if (EnergyWallClass && Origin)
	{
		SpawnEnergyWall(EnergyWallClass, Origin);
	}

	// Before AddBaseToGroup, which reads IsBase.
	SyncBaseTypeMirror();
	if (StoredResources.Num() < static_cast<int32>(EResourceType::MAX))
	{
		StoredResources.SetNumZeroed(static_cast<int32>(EResourceType::MAX));
	}

	AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(GetWorld()->GetAuthGameMode());

	if(ResourceGameMode)
		ResourceGameMode->AddBaseToGroup(this);

	if (HasAuthority() && BaseType != EBaseType::None)
	{
		if (ULogisticsSubsystem* Logistics = GetWorld()->GetSubsystem<ULogisticsSubsystem>())
		{
			Logistics->MarkRoadsDirty();
		}
	}

	if (HasAuthority() && ExtractsByItself())
	{
		LinkResourcePlaceUnderneath();
		GetWorldTimerManager().SetTimer(ExtractionTimerHandle, this, &ABuildingBase::ExtractionTick,
			FMath::Max(0.1f, ExtractionInterval), true);
	}

	if (HasAuthority() && IsConverter())
	{
		ConversionState = bHasConversion ? EConversionState::WaitingForInput : EConversionState::NoRecipe;
		GetWorldTimerManager().SetTimer(ConversionTimerHandle, this, &ABuildingBase::ConversionTick,
			FMath::Max(0.1f, ConversionInterval), true);
	}

	// Grant this building's supply capacity. Deferred a moment because TeamId is assigned after spawn - the
	// Singularian Reactor's Blueprint waits half a second for exactly the same reason.
	const bool bGrantsCapacity =
		SupplyCapacityGain.PrimaryCost || SupplyCapacityGain.SecondaryCost || SupplyCapacityGain.TertiaryCost ||
		SupplyCapacityGain.RareCost || SupplyCapacityGain.EpicCost || SupplyCapacityGain.LegendaryCost;

	if (HasAuthority() && bGrantsCapacity)
	{
		FTimerHandle SupplyHandle;
		GetWorldTimerManager().SetTimer(SupplyHandle, this, &ABuildingBase::ApplySupplyCapacity, 0.5f, false);
	}

	// Same deferral reason as the supply grant above: TeamId is only set after spawn.
	if (HasAuthority() && bAutoLoadNearbyWorkers && IsATransporter)
	{
		FTimerHandle AutoLoadHandle;
		GetWorldTimerManager().SetTimer(AutoLoadHandle, this, &ABuildingBase::AutoLoadNearbyWorkers,
		                                FMath::Max(0.1f, AutoLoadDelaySeconds), false);
	}
}

bool ABuildingBase::IsOwnedByAiTeam() const
{
	// Twin of AWorkArea::IsOwnedByAiTeam - kept local rather than shared, because the only common base
	// of the two classes is AActor and neither header can reasonably pull in the other.
	//
	// A team can carry MORE than one controller. In the AI test level team 2 has both a human camera
	// controller (bIsAi=false) and an RLAgent that actually plays it (bIsAi=true). Returning the first
	// match therefore answered "player" for an AI team - measured, not guessed. The team counts as AI
	// if ANY of its controllers is one; a genuine human team simply has no AI controller.
	const UWorld* World = GetWorld();
	if (!World) return false;

	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		if (const AControllerBase* PC = Cast<AControllerBase>(It->Get()))
		{
			if (PC->SelectableTeamId == TeamId && PC->bIsAi)
			{
				return true;
			}
		}
	}
	return false;
}

void ABuildingBase::AutoLoadNearbyWorkers()
{
	if (!HasAuthority() || !IsATransporter) return;
	if (CurrentUnitsLoaded >= MaxTransportUnits) return;

	// "No AI controller for this team" means "not yet" as much as it means "human" during the opening
	// seconds - see AutoLoadOwnerResolveSeconds. Keep asking rather than guessing wrong once.
	const UWorld* Welt = GetWorld();
	const float Jetzt = Welt ? Welt->GetTimeSeconds() : 0.f;
	if (!IsOwnedByAiTeam() && Jetzt < AutoLoadOwnerResolveSeconds)
	{
		FTimerHandle ErneutHandle;
		GetWorldTimerManager().SetTimer(ErneutHandle, this, &ABuildingBase::AutoLoadNearbyWorkers, 1.f, false);
		return;
	}

	// The human player gets exactly the worker they sent. Grabbing the four nearest workers off their
	// resource nodes is what the AI needs (it cannot click them in reliably), but for a player it is an
	// unasked-for order that silently stalls their income the moment a reactor finishes.
	if (!IsOwnedByAiTeam())
	{
		// Alle Arbeiter der Baustelle, nicht nur den, der den letzten Schlag gesetzt hat.
		TArray<AUnitBase*> Bauleute;
		for (const TWeakObjectPtr<AUnitBase>& Schwach : BuilderWorkers)
		{
			if (AUnitBase* W = Schwach.Get())
			{
				Bauleute.AddUnique(W);
			}
		}
		if (AUnitBase* Letzter = BuilderWorker.Get())
		{
			Bauleute.AddUnique(Letzter);
		}

		int32 Geladen = 0;
		for (AUnitBase* Worker : Bauleute)
		{
			if (CurrentUnitsLoaded >= MaxTransportUnits) break;
			if (!IsValid(Worker) || !Worker->IsWorker || !Worker->CanBeTransported) continue;
			if (Worker->TeamId != TeamId || Worker->GetUnitState() == UnitData::Dead) continue;

			const int32 Vorher = CurrentUnitsLoaded;
			LoadUnit(Worker);
			if (CurrentUnitsLoaded > Vorher) ++Geladen;
		}

		UE_LOG(LogTemp, Warning, TEXT("[AutoLoad] %s (team %d, Spieler): Bauleute=%d geladen=%d now=%d/%d"),
		       *GetName(), TeamId, Bauleute.Num(), Geladen, CurrentUnitsLoaded, MaxTransportUnits);
		return;
	}

	// Nearest first, so the building takes the crew standing next to it rather than pulling workers
	// across the map away from their resource nodes.
	TArray<AUnitBase*> Candidates;
	const FVector Here = GetActorLocation();
	const float RadiusSq = AutoLoadWorkerRadius * AutoLoadWorkerRadius;

	for (TActorIterator<AUnitBase> It(GetWorld()); It; ++It)
	{
		AUnitBase* Worker = *It;
		if (!IsValid(Worker) || Worker == this) continue;
		if (!Worker->IsWorker || !Worker->CanBeTransported) continue;
		if (Worker->TeamId != TeamId) continue;
		if (Worker->GetUnitState() == UnitData::Dead) continue;
		if (FVector::DistSquared(Here, Worker->GetMassActorLocation()) > RadiusSq) continue;
		Candidates.Add(Worker);
	}

	Candidates.Sort([Here](const AUnitBase& A, const AUnitBase& B)
	{
		return FVector::DistSquared(Here, A.GetActorLocation()) < FVector::DistSquared(Here, B.GetActorLocation());
	});

	int32 Loaded = 0;
	for (AUnitBase* Worker : Candidates)
	{
		if (CurrentUnitsLoaded >= MaxTransportUnits) break;
		const int32 Before = CurrentUnitsLoaded;
		LoadUnit(Worker);
		if (CurrentUnitsLoaded > Before) ++Loaded;
	}

	UE_LOG(LogTemp, Warning, TEXT("[AutoLoad] %s (team %d, KI): candidates=%d loaded=%d now=%d/%d"),
	       *GetName(), TeamId, Candidates.Num(), Loaded, CurrentUnitsLoaded, MaxTransportUnits);
}

void ABuildingBase::SetBeaconRange(float NewRange)
{
	BeaconRange = FMath::Max(0.f, NewRange);
}

void ABuildingBase::SpawnEnergyWall(TSubclassOf<AEnergyWall> InEnergyWallClass, ABuildingBase* InOrigin)
{
	if (!InEnergyWallClass || !InOrigin) return;

	// Requirement 2: Only connect if TeamIds are the same
	if (InOrigin->TeamId != this->TeamId) return;

	if (UWorld* World = GetWorld())
	{
		AEnergyWall* NewWall = World->SpawnActor<AEnergyWall>(InEnergyWallClass, FTransform::Identity);
		if (NewWall)
		{
			// Requirement 3: Get TeamId from Building
			NewWall->TeamId = this->TeamId;
			NewWall->Multicast_InitializeWall(InOrigin, this);
			EnergyWallArray.Add(NewWall);
			InOrigin->EnergyWallArray.Add(NewWall);

			RefreshEnergyWallBuildAbility();
			InOrigin->RefreshEnergyWallBuildAbility();
		}
	}
}

int32 ABuildingBase::GetEnergyWallCount() const
{
	int32 Anzahl = 0;
	for (const AEnergyWall* Wall : EnergyWallArray)
	{
		if (IsValid(Wall))
		{
			++Anzahl;
		}
	}
	return Anzahl;
}

int32 ABuildingBase::GetPendingExtensionBuildCount() const
{
	int32 Anzahl = 0;
	for (TActorIterator<AConstructionUnit> It(GetWorld()); It; ++It)
	{
		const AConstructionUnit* Baustelle = *It;
		// Nur LAUFENDE Baustellen: eine fertige Drohnen-Baustelle lebt noch 4 s weiter (SetLifeSpan),
		// ihr WorkArea zeigt dann aber nicht mehr auf sie. Ohne diese Pruefung zaehlte sie zusammen
		// mit der neuen Wand doppelt und sperrte die Ability schon bei EINER Wand (gemeldet 02.11.2026).
		if (IsValid(Baustelle) && !Baustelle->IsActorBeingDestroyed() && Baustelle->Worker == this
			&& Baustelle->WorkArea && Baustelle->WorkArea->IsExtensionArea
			&& Baustelle->WorkArea->ConstructionUnit == Baustelle
			&& Baustelle->GetUnitState() != UnitData::Dead)
		{
			++Anzahl;
		}
	}
	return Anzahl;
}

void ABuildingBase::RefreshEnergyWallBuildAbility()
{
	if (!HasAuthority() || !EnergyWallClass || MaxEnergyWalls <= 0) return;

	UWorld* World = GetWorld();
	if (!World) return;

	// Einen Takt spaeter: die Extension sperrt ihren Wirt im Blueprint-BeginPlay, also NACH dem
	// C++-BeginPlay, in dem die Wand entsteht. Erst danach entscheidet die Wandzahl.
	TWeakObjectPtr<ABuildingBase> WeakThis(this);
	World->GetTimerManager().SetTimerForNextTick([WeakThis]()
	{
		ABuildingBase* Turm = WeakThis.Get();
		if (!IsValid(Turm) || Turm->GetUnitState() == UnitData::Dead) return;

		// Laufende Baustellen zaehlen schon mit: so laesst sich der zweite Turm sofort ziehen,
		// aber nicht mehr als MaxEnergyWalls Verbindungen auf einmal.
		const bool bFrei = Turm->GetEnergyWallCount() + Turm->GetPendingExtensionBuildCount() < Turm->MaxEnergyWalls;
		const FString Schluessel = NormalizeAbilityKey(TEXT("ExtensionAbility"));
		for (FConstPlayerControllerIterator It = Turm->GetWorld()->GetPlayerControllerIterator(); It; ++It)
		{
			ACustomControllerBase* PC = Cast<ACustomControllerBase>(It->Get());
			if (PC && PC->SelectableTeamId == Turm->TeamId)
			{
				PC->Client_ApplyOwnerAbilityKeyToggle(Turm, Schluessel, bFrei);
			}
		}
	});
}

void ABuildingBase::RefreshExtensionBuildAbility()
{
	if (!HasAuthority()) return;
	if (EnergyWallClass && MaxEnergyWalls > 0)
	{
		RefreshEnergyWallBuildAbility();
		return;
	}

	UWorld* World = GetWorld();
	if (!World) return;

	TWeakObjectPtr<ABuildingBase> WeakThis(this);
	World->GetTimerManager().SetTimerForNextTick([WeakThis]()
	{
		ABuildingBase* Host = WeakThis.Get();
		if (!IsValid(Host) || Host->GetUnitState() == UnitData::Dead) return;

		const ABuildingBase* Ext = Host->Extension;
		const bool bLiveExtension = IsValid(Ext) && !Ext->IsActorBeingDestroyed() && Ext->GetUnitState() != UnitData::Dead;
		if (!bLiveExtension && Host->Extension)
		{
			Host->Extension = nullptr;
		}
		const bool bFree = !bLiveExtension && Host->GetPendingExtensionBuildCount() == 0;
		const FString Key = NormalizeAbilityKey(TEXT("ExtensionAbility"));
		for (FConstPlayerControllerIterator It = Host->GetWorld()->GetPlayerControllerIterator(); It; ++It)
		{
			ACustomControllerBase* PC = Cast<ACustomControllerBase>(It->Get());
			if (PC && PC->SelectableTeamId == Host->TeamId)
			{
				PC->Client_ApplyOwnerAbilityKeyToggle(Host, Key, bFree);
			}
		}
	});
}

void ABuildingBase::NotifyOriginExtensionGone()
{
	if (HasAuthority() && IsValid(Origin) && Origin->Extension == this)
	{
		Origin->RefreshExtensionBuildAbility();
	}
}

void ABuildingBase::SetEnergyWallsActive(bool bActive)
{
	for (AEnergyWall* Wall : EnergyWallArray)
	{
		if (IsValid(Wall))
		{
			if (bActive)
			{
				Wall->Multicast_ActivateWall();
			}
			else
			{
				Wall->Multicast_DeactivateWall();
			}
		}
	}
}

bool ABuildingBase::GetEnergyWallActive() const
{
	for (AEnergyWall* Wall : EnergyWallArray)
	{
		if (IsValid(Wall))
		{
			return !Wall->IsDeactivated();
		}
	}
	return false;
}

void ABuildingBase::Destroyed()
{
	// Diagnose: die Podzahl faellt messbar auch dann, wenn im gesamten Basisumkreis
	// (12000 Einheiten) kein Gegner steht - waehrend der Quelltext keinen Pfad kennt,
	// der ein Gebaeude ausser durch Kampfschaden entfernt. Einer der beiden Befunde
	// muss falsch sein, und ohne Zeitstempel + Position ist nicht zu entscheiden welcher.
	// Reine Protokollzeile, kein Verhalten.
	if (HasAuthority())
	{
		const FVector Where = GetActorLocation();
	}

	ReleaseSupplyCapacity();

	if (HasAuthority())
	{
		SetExtractionResourcePlace(nullptr);
		// An extension removed without a death (or whose death skipped the events) frees its host again.
		NotifyOriginExtensionGone();
	}

	Super::Destroyed();

	AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(GetWorld()->GetAuthGameMode());
	
	if(ResourceGameMode)
		ResourceGameMode->RemoveBaseFromGroup(this);

	if (BaseType != EBaseType::None && GetWorld())
	{
		if (ULogisticsSubsystem* Logistics = GetWorld()->GetSubsystem<ULogisticsSubsystem>())
		{
			Logistics->MarkRoadsDirty();
		}
	}
}

void ABuildingBase::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (HasAuthority())
	{
		if (ARTSGameModeBase* GM = Cast<ARTSGameModeBase>(GetWorld()->GetAuthGameMode()))
		{
			GM->CheckWinLoseCondition(this);
		}
	}
	Super::EndPlay(EndPlayReason);
}

void ABuildingBase::SyncAttachedAssetsVisibility()
{
	Super::SyncAttachedAssetsVisibility();

	for (AEnergyWall* Wall : EnergyWallArray)
	{
		if (IsValid(Wall))
		{
			Wall->UpdateVisibility();
		}
	}
}




void ABuildingBase::OnOverlapBegin(UPrimitiveComponent* OverlappedComp, AActor* OtherActor,
                                   UPrimitiveComponent* OtherComp, int32 OtherBodyIndex, bool bFromSweep, const FHitResult& SweepResult)
{
	
	// Since Worker is already AWorkingUnitBase, no need to cast again
	AUnitBase* UnitBase = Cast<AUnitBase>(OtherActor);
	if (!UnitBase || !UnitBase->IsWorker) return;

	AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(GetWorld()->GetAuthGameMode());
	if (!ResourceGameMode) return;

	// Merely brushing past a base must not adopt it as the worker's drop-off when this base
	// rejects the worker's cargo - that would send the load to a building that cannot take it.
	// The worker keeps the base it was routed to and simply walks on.
	if (!UnitBase->CanDeliverToBase(this))
	{
		return;
	}

	UnitBase->Base = this;

	bool CanAffordConstruction = false;

	if(UnitBase->BuildArea)
	{
	
		if(UnitBase->BuildArea->IsPaid)
			CanAffordConstruction = true;
		else	
			CanAffordConstruction = ResourceGameMode->CanAffordConstruction(UnitBase->BuildArea->ConstructionCost, UnitBase->TeamId);
	}
	
	if (UnitBase->IsWorker && IsBase && ResourceGameMode && UnitBase->GetUnitState() != UnitData::GoToBuild)
	{
		HandleBaseArea(UnitBase, ResourceGameMode, CanAffordConstruction);
	}

}

void ABuildingBase::MulticastRotateNiagaraToOrigin_Implementation(UNiagaraComponent* NiagaraToRotate, const FRotator& RotationOffset, float InRotateDuration, float InRotationEaseExponent, ERotationAxis AxisSelection)
{
	if (!NiagaraToRotate || !Origin)
	{
		return;
	}

	const FVector OriginLocation = Origin->GetActorLocation();
	const FVector NiagaraLocation = NiagaraToRotate->GetComponentLocation();
	const FVector Direction = OriginLocation - NiagaraLocation;

	// Calculate rotation to face the origin (aligning Z axis)
	const FRotator FaceOriginRotation = FRotationMatrix::MakeFromZ(Direction).Rotator();

	// Apply offset
	FRotator TargetRotation = FaceOriginRotation + RotationOffset;

	// Handle axis selection
	if (AxisSelection != ERotationAxis::Full)
	{
		const FRotator CurrentRotation = NiagaraToRotate->GetRelativeRotation();
		switch (AxisSelection)
		{
		case ERotationAxis::RollPitch:
			TargetRotation.Yaw = CurrentRotation.Yaw;
			break;
		case ERotationAxis::PitchYaw:
			TargetRotation.Roll = CurrentRotation.Roll;
			break;
		case ERotationAxis::YawRoll:
			TargetRotation.Pitch = CurrentRotation.Pitch;
			break;
		default:
			break;
		}
	}

	// Call the base class function to handle the smooth rotation
	MulticastRotateNiagaraLinear(NiagaraToRotate, TargetRotation, InRotateDuration, InRotationEaseExponent);
}

bool ABuildingBase::AcceptsResourceType(EResourceType ResourceType) const
{
	// MAX means "the worker carries nothing". Such a worker is only coming home to be
	// re-dispatched, so every base must let it in - otherwise an idle worker could never
	// reach a base again.
	if (ResourceType == EResourceType::MAX)
	{
		return true;
	}

	// Unrestricted base: accepts anything. This is the default, so existing content is untouched.
	if (!bRestrictAcceptedResources)
	{
		return true;
	}

	return AcceptedResourceTypes.Contains(ResourceType);
}

void ABuildingBase::HandleBaseArea(AUnitBase* UnitBase, AResourceGameMode* ResourceGameMode, bool CanAffordConstruction)
{
	UnitBase->UnitControlTimer = 0;
	UnitBase->SetUEPathfinding = true;
	UnitBase->Base = this;

	// Remove from current resource place while at base to allow better redistribution
	if (AWorkingUnitBase* WorkingUnit = Cast<AWorkingUnitBase>(UnitBase))
	{
		if (IsValid(WorkingUnit->ResourcePlace))
		{
			WorkingUnit->ResourcePlace->RemoveWorkerFromArray(WorkingUnit);
		}

		if (IsValid(WorkingUnit->BuildArea))
		{
			WorkingUnit->BuildArea->RemoveWorkerFromArray(WorkingUnit);
		}
	}
	
	if (!SwitchBuildArea( UnitBase, ResourceGameMode))
	{
		SwitchResourceArea(UnitBase, ResourceGameMode);
	}
	
}

void ABuildingBase::SwitchResourceArea(AUnitBase* UnitBase, AResourceGameMode* ResourceGameMode, int32 RecursionCount)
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
		UnitBase->ResourcePlace->RemoveWorkerFromArray(UnitBase);
		UnitBase->ResourcePlace = nullptr;
	}

	const bool bWorkerDistributionSet = ResourceGameMode->IsWorkerDistributionSet(UnitBase->TeamId);

	TArray<AWorkArea*> AllWorkPlaces = ResourceGameMode->GetAllResourcePlaces(UnitBase);
	
	if (AllWorkPlaces.Num() == 0)
	{
		UnitBase->SetUEPathfinding = true;
		UnitBase->SetUnitState(UnitData::Idle);
		return;
	}
	
	// Use Base location for distance calculation (worker is at base when this is called)
	const FVector BaseLocation = IsValid(UnitBase->Base) ? UnitBase->Base->GetActorLocation() : UnitBase->GetMassActorLocation();

	// Calculate distance threshold based on the closest resource (multiplier of closest distance)
	const float ClosestDistance = FVector::Dist(BaseLocation, AllWorkPlaces[0]->GetActorLocation());
	const float DistanceThreshold = ClosestDistance * ResourceGameMode->ResourceDistanceMultiplier;
	
	// Filter all work places to only include those within threshold distance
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
	
	// If no work places within threshold, use the closest one as fallback
	if (CloseWorkPlaces.Num() == 0 && AllWorkPlaces.Num() > 0)
	{
		CloseWorkPlaces.Add(AllWorkPlaces[0]);
	}

	TArray<AWorkArea*> WorkPlacesForDistribution = bWorkerDistributionSet ? AllWorkPlaces : CloseWorkPlaces;
	
	// Get suitable work area considering worker distribution
	AWorkArea* NewResourcePlace = ResourceGameMode->GetSuitableWorkAreaToWorker(UnitBase->TeamId, WorkPlacesForDistribution,
		IsValid(UnitBase->ResourcePlace) ? ConvertToResourceType(UnitBase->ResourcePlace->Type) : EResourceType::MAX);

	// Check if worker should switch to a closer resource area with fewer workers
	// This ensures even distribution within the threshold
	if (IsValid(UnitBase->ResourcePlace) && CloseWorkPlaces.Num() > 0)
	{
		const float CurrentDistance = FVector::Dist(BaseLocation, UnitBase->ResourcePlace->GetActorLocation());
		const float SwitchThreshold = CurrentDistance / ResourceGameMode->ResourceDistanceMultiplier;
		
		// Collect all suitable work places that are significantly closer
		TArray<AWorkArea*> SuitableCloserAreas;
		
		for (AWorkArea* WorkPlace : CloseWorkPlaces)
		{
			if (!IsValid(WorkPlace) || WorkPlace == UnitBase->ResourcePlace)
			{
				continue;
			}
			
			const float WorkPlaceDistance = FVector::Dist(BaseLocation, WorkPlace->GetActorLocation());
			
			// Check if this work place is significantly closer (within multiplier threshold of current)
			if (WorkPlaceDistance <= SwitchThreshold)
			{
				const bool bSameType = (WorkPlace->Type == UnitBase->ResourcePlace->Type);
				
				// Same type: always allow the switch
				// Different type: check if distribution allows it
				if (bSameType)
				{
					SuitableCloserAreas.Add(WorkPlace);
				}
				else
				{
					// Different type - check distribution if set
					if (bWorkerDistributionSet)
					{
						const EResourceType WorkPlaceResourceType = ConvertToResourceType(WorkPlace->Type);
						const int32 CurrentWorkers = ResourceGameMode->GetCurrentWorkersForResourceType(UnitBase->TeamId, WorkPlaceResourceType);
						const int32 MaxWorkers = ResourceGameMode->GetMaxWorkersForResourceType(UnitBase->TeamId, WorkPlaceResourceType);
						
						// Skip this closer area if distribution doesn't allow more workers of this type
						if (CurrentWorkers >= MaxWorkers)
						{
							continue;
						}
					}
					SuitableCloserAreas.Add(WorkPlace);
				}
			}
		}
		
		// If we found suitable closer areas, pick the one with the fewest workers for even distribution
		if (SuitableCloserAreas.Num() > 0)
		{
			AWorkArea* BestWorkPlace = nullptr;
			int32 LowestWorkerCount = INT_MAX;
			
			for (AWorkArea* WorkPlace : SuitableCloserAreas)
			{
				const int32 WorkerCount = WorkPlace->Workers.Num();
				
				// Prefer areas with space
				if (WorkerCount < WorkPlace->MaxWorkerCount)
				{
					// If distribution is set, we prioritize distance among those with space
					if (bWorkerDistributionSet && !BestWorkPlace)
					{
						BestWorkPlace = WorkPlace;
						LowestWorkerCount = WorkerCount;
						// If we want absolute closest, we could return here, 
						// but balancing within the same distance class might be okay.
						// However, to be safe and satisfy "prefer proximity", let's just pick the first one (closest)
						break;
					}

					if (WorkerCount < LowestWorkerCount)
					{
						LowestWorkerCount = WorkerCount;
						BestWorkPlace = WorkPlace;
					}
				}
			}

			// Deliberately NO uncapped fallback here. This block only exists to OPTIMIZE an already
			// working assignment ("a closer deposit became free"), so if no closer deposit has room we
			// simply keep the current one. The fallback that used to sit here ignored MaxWorkerCount and
			// returned early, so a worker coming back from the base was rerouted onto a full deposit and
			// then bounced on arrival - this is the live path of the "workers stand around" report.
			
			if (BestWorkPlace)
			{
				const bool bSameType = (BestWorkPlace->Type == UnitBase->ResourcePlace->Type);
				
				if (!bSameType)
				{
					// Different type - update worker counts
					ResourceGameMode->AddCurrentWorkersForResourceType(UnitBase->TeamId, ConvertToResourceType(UnitBase->ResourcePlace->Type), -1.0f);
					ResourceGameMode->AddCurrentWorkersForResourceType(UnitBase->TeamId, ConvertToResourceType(BestWorkPlace->Type), +1.0f);
				}
				
				// SetResourcePlace, not a raw assignment - it releases the slot on the deposit we are
				// switching away from. A raw assignment here left a phantom worker on the old node.
				UnitBase->SetResourcePlace(BestWorkPlace, /*bRegisterOnNewPlace=*/true);

				UnitBase->SetUEPathfinding = true;
				UnitBase->SetUnitState(UnitData::GoToResourceExtraction);
				UnitBase->SwitchEntityTagByState(UnitData::GoToResourceExtraction, UnitBase->UnitStatePlaceholder);
				return;
			}
		}
	}

	// Assign new resource place if suitable one found (already filtered by 1.5x threshold)
	if (IsValid(NewResourcePlace))
	{
		if(IsValid(UnitBase->ResourcePlace) && UnitBase->ResourcePlace->Type != NewResourcePlace->Type)
		{
			ResourceGameMode->AddCurrentWorkersForResourceType(UnitBase->TeamId, ConvertToResourceType(UnitBase->ResourcePlace->Type), -1.0f);
			ResourceGameMode->AddCurrentWorkersForResourceType(UnitBase->TeamId, ConvertToResourceType(NewResourcePlace->Type), +1.0f);
		}
		else if(!IsValid(UnitBase->ResourcePlace))
		{
			ResourceGameMode->AddCurrentWorkersForResourceType(UnitBase->TeamId, ConvertToResourceType(NewResourcePlace->Type), +1.0f);
		}
		// Releases the previous deposit's slot before taking the new one (see above).
		UnitBase->SetResourcePlace(NewResourcePlace, /*bRegisterOnNewPlace=*/true);
	}
	else if (!IsValid(UnitBase->ResourcePlace))
	{
		// Fallback: pick the one with fewest workers from close list (extra workers)
		AWorkArea* BestFallback = nullptr;
		int32 LowestWorkerCount = INT_MAX;
		
		for (AWorkArea* WorkPlace : CloseWorkPlaces)
		{
			if (!IsValid(WorkPlace))
			{
				continue;
			}

			// For extra workers (who fall back here), we ignore the distribution type check
			// as they should just pick any close resource that has space.
			
			const int32 WorkerCount = WorkPlace->Workers.Num();
			if (WorkerCount < LowestWorkerCount && WorkerCount < WorkPlace->MaxWorkerCount)
			{
				LowestWorkerCount = WorkerCount;
				BestFallback = WorkPlace;
			}
		}

		// No uncapped second fallback here: a node at MaxWorkerCount would just bounce the worker back
		// on arrival. Leaving BestFallback null idles it instead; the AutoMining rescan retries later.

		if (BestFallback)
		{
			ResourceGameMode->AddCurrentWorkersForResourceType(UnitBase->TeamId, ConvertToResourceType(BestFallback->Type), +1.0f);
			UnitBase->SetResourcePlace(BestFallback, /*bRegisterOnNewPlace=*/true);
		}
		else
		{
			UnitBase->SetUEPathfinding = true;
			UnitBase->SetUnitState(UnitData::Idle);
			return;
		}
	}
	else
	{
		// Even if keeping the same resource, re-register it since we removed it in HandleBaseArea
		if (AWorkingUnitBase* WorkingUnit = Cast<AWorkingUnitBase>(UnitBase))
		{
			UnitBase->ResourcePlace->AddWorkerToArray(WorkingUnit);
		}
	}

	UnitBase->SetUEPathfinding = true;
	UnitBase->SetUnitState(UnitData::GoToResourceExtraction);
	UnitBase->SwitchEntityTagByState(UnitData::GoToResourceExtraction, UnitBase->UnitStatePlaceholder);
}

bool ABuildingBase::SwitchBuildArea(AUnitBase* UnitBase, AResourceGameMode* ResourceGameMode)
{

	TArray<AWorkArea*> BuildAreas = ResourceGameMode->GetClosestBuildPlaces(UnitBase);

	if (BuildAreas.Num() > 3) BuildAreas.SetNum(3);
	
	UnitBase->BuildArea = ResourceGameMode->GetRandomClosestWorkArea(BuildAreas); // BuildAreas.Num() ? BuildAreas[0] : nullptr;

	bool CanAffordConstruction = false;

	if(UnitBase->BuildArea && UnitBase->BuildArea->IsPaid)
		CanAffordConstruction = true;
	else	
		CanAffordConstruction = UnitBase->BuildArea? ResourceGameMode->CanAffordConstruction(UnitBase->BuildArea->ConstructionCost, UnitBase->TeamId) : false; //Worker->BuildArea->CanAffordConstruction(Worker->TeamId, ResourceGameMode->NumberOfTeams,ResourceGameMode->TeamResources) : false;

	
	bool AreaIsForTeam = false;
	if (UnitBase->BuildArea)
	{
		AreaIsForTeam = 
			(UnitBase->BuildArea->TeamId == 0) || 
			(UnitBase->TeamId == UnitBase->BuildArea->TeamId);
	}

	if(CanAffordConstruction && UnitBase->BuildArea && !UnitBase->BuildArea->PlannedBuilding && AreaIsForTeam) // && AreaIsForTeam
	{
	
		UnitBase->BuildArea->PlannedBuilding = true;
		UnitBase->BuildArea->ControlTimer = 0.f;

		// Register the builder on the site. Without this the site had Workers.Num()==0, so AWorkArea::Tick
		// treated the claim as stale after ResetStartBuildTime and cleared PlannedBuilding/StartedBuilding
		// while the worker was still walking or building - every other worker then claimed the same site and
		// shuttled between base and build area.
		if (AWorkingUnitBase* Builder = Cast<AWorkingUnitBase>(UnitBase))
		{
			Builder->ReleaseResourcePlace();
			UnitBase->BuildArea->AddWorkerToArray(Builder);
		}
		UnitBase->SetUEPathfinding = true;
		UnitBase->SetUnitState(UnitData::GoToBuild);
		UnitBase->SwitchEntityTagByState(UnitData::GoToBuild, UnitBase->UnitStatePlaceholder);
		return true;
	}

	// Not claimed: forget the candidate. The GoToBase / GoToResourceExtraction processors send every worker
	// with a non-null BuildArea to GoToBuild, so a leftover pointer made all workers walk to a site they could
	// not take (too expensive / already planned) and straight back to base - forever.
	UnitBase->BuildArea = nullptr;
	return false;

}

void ABuildingBase::DespawnWorkResource(AWorkResource* ResourceToDespawn)
{
	if (ResourceToDespawn != nullptr)
	{
		ResourceToDespawn->Destroy();
		ResourceToDespawn = nullptr;
	}
}


void ABuildingBase::SetEnemyVisibility(AActor* DetectingActor, bool bVisible)
{
	if (ISMComponent && RunTimeCustomDepthSwitch && !IsMyTeam)
	{
		if (!bUseSkeletalMovement)
		{
			UInstancedStaticMeshComponent* TargetISM = nullptr;
			int32 TargetInstIndex = INDEX_NONE;
			if (GetMassVisualInstance(ISMComponent, TargetISM, TargetInstIndex))
			{
				if (TargetISM)
				{
					TargetISM->SetRenderCustomDepth(bVisible);
				}
			}
		}else
		{
			if (USkeletalMeshComponent* SKM = GetMesh())
			{
				SKM->SetRenderCustomDepth(bVisible);
			}
		}
	}

	if (!CanMove && bVisible == false) return;
	Super::SetEnemyVisibility(DetectingActor, bVisible);
}

bool ABuildingBase::IsInBeaconRange() const
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return false;
	}
	return ABuildingBase::IsLocationInBeaconRange(World, GetActorLocation());
}

bool ABuildingBase::IsLocationInBeaconRange(UWorld* World, const FVector& Location)
{
	if (URTSBeaconSubsystem* BeaconSubsystem = World ? World->GetSubsystem<URTSBeaconSubsystem>() : nullptr)
	{
		return BeaconSubsystem->IsLocationInBeaconRange(Location);
	}
	return false;
}

namespace
{
	/** Extents of an actor's ISM mesh in ACTOR space (component offset, yaw, scale applied): +X, -X, +Y, -Y. */
	bool IsmActorSpaceExtents(const AActor* Actor, float Out[4])
	{
		const AMassUnitBase* MassUnit = Cast<AMassUnitBase>(Actor);
		const UStaticMesh* Mesh = (MassUnit && MassUnit->ISMComponent) ? MassUnit->ISMComponent->GetStaticMesh() : nullptr;
		if (!Mesh)
		{
			return false;
		}
		const FBox Box = Mesh->GetBoundingBox();
		const FTransform Rel = MassUnit->ISMComponent->GetRelativeTransform();
		Out[0] = Out[1] = Out[2] = Out[3] = -BIG_NUMBER;
		for (int32 i = 0; i < 8; ++i)
		{
			const FVector Corner((i & 1) ? Box.Max.X : Box.Min.X, (i & 2) ? Box.Max.Y : Box.Min.Y, (i & 4) ? Box.Max.Z : Box.Min.Z);
			const FVector P = Rel.TransformPosition(Corner);
			Out[0] = FMath::Max(Out[0], P.X);
			Out[1] = FMath::Max(Out[1], -P.X);
			Out[2] = FMath::Max(Out[2], P.Y);
			Out[3] = FMath::Max(Out[3], -P.Y);
		}
		return Out[0] + Out[1] > 1.f && Out[2] + Out[3] > 1.f;
	}
}

bool ABuildingBase::GetExtensionSideDistances(TSubclassOf<AWorkArea> ExtensionArea, float OutDist[4]) const
{
	const AWorkArea* AreaCDO = ExtensionArea ? ExtensionArea->GetDefaultObject<AWorkArea>() : nullptr;
	if (!AreaCDO || !AreaCDO->BuildingClass)
	{
		return false;
	}
	float Host[4], Ext[4];
	if (!IsmActorSpaceExtents(this, Host) || !IsmActorSpaceExtents(AreaCDO->BuildingClass->GetDefaultObject<AActor>(), Ext))
	{
		return false;
	}
	// The snap turns the extension's +X away from the host; ExtensionRotationOffset turns it further.
	const float Offset = FRotator::NormalizeAxis(ExtensionRotationOffset);
	const float Inner = FMath::Abs(Offset) < 45.f ? Ext[1]          // -X faces the host
		: FMath::Abs(Offset) > 135.f ? Ext[0]                        // turned 180: +X
		: Offset > 0.f ? Ext[2]                                      // turned +90: +Y
		: Ext[3];                                                    // turned -90: -Y
	for (int32 i = 0; i < 4; ++i)
	{
		OutDist[i] = Host[i] + Inner + ExtensionGap;
	}
	return true;
}
