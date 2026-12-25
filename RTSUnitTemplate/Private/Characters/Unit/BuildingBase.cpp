// Copyright 2023 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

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

	// Buildings no longer block units physically - walking around is handled by the navigation mesh.
	// Clicking runs via ECC_Visibility and stays unaffected.
	if (UCapsuleComponent* CapsuleComp = GetCapsuleComponent())
	{
		CapsuleComp->SetCollisionResponseToChannel(ECC_Pawn, ECR_Ignore);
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

void ABuildingBase::Destroyed()
{
	// Diagnostics: the pod count measurably drops even when there is no enemy in the whole base radius
	// (12000 units) - while the source knows no path
	// that removes a building other than by combat damage. One of the two findings
	// must be wrong, and without timestamp + position it cannot be decided which.
	// Pure log line, no behaviour.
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
