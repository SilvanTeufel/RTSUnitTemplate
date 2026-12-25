// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.


#include "Characters/Unit/TransportUnit.h"
#include "Core/RTSLog.h"

#include "Controller/PlayerController/ExtendedControllerBase.h"
#include "Controller/PlayerController/ControllerBase.h"
#include "Hud/HUDBase.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "Widgets/UnitTimerWidget.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Mass/UnitMassTag.h"
#include "MassEntitySubsystem.h"
#include "MassEntityManager.h"
#include "Mass/MassUnitVisualFragments.h"
#include "Mass/MassActorBindingComponent.h"
#include "System/UnitVisualManager.h"
#include "Actors/Waypoint.h"
#include "Characters/Unit/UnitBase.h"
#include "Engine/DataTable.h"
#include "Components/CapsuleComponent.h"
#include "Components/DecalComponent.h"
#include "Kismet/GameplayStatics.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "NiagaraComponent.h"
#include "MassSignalSubsystem.h"
#include "Mass/Signals/MySignals.h"

void ATransportUnit::BindTransportOverlap()
{
	if (IsATransporter)
	{
		UCapsuleComponent* CapsuleComp = GetCapsuleComponent();
		if (CapsuleComp)
		{
			CapsuleComp->OnComponentBeginOverlap.AddDynamic(this, &ATransportUnit::OnCapsuleOverlapBegin);
		}
	}
}

void ATransportUnit::KillLoadedUnits()
{
	// KillLoadedUnitsIfDestroyed
	if (IsATransporter && KillLoadedUnitsIfDestroyed)
	{
		// Iterate over a COPY: SetHealth(0) can trigger the death sequence, which
		// in turn removes the unit from LoadedUnits. Same trap as below.
		const TArray<ATransportUnit*> Loaded = LoadedUnits;
		for (ATransportUnit* LoadedUnit : Loaded)
		{
			if (LoadedUnit)
			{
				LoadedUnit->SetHealth(0);

			}
		}
	}else if (IsATransporter)
	{
		// UnloadNextUnit() calls LoadedUnits.RemoveAt(0) - the ranged-for loop that used to be here
		// thus iterated over an array it shortened itself:
		//   Ensure condition failed: Array has changed during ranged-for iteration!
		//   (Array.h:375, triggered from TransportUnit.cpp:46, measured 15.08.2026)
		// The intent was "unload everything immediately" - the transporter is dying, and
		// UnloadNextUnit does set itself a follow-up timer, but it dies with the
		// actor and would leave the remaining units trapped.
		// So keep unloading here as long as something is loaded. The count limit
		// guards against an endless loop if an entry is not removed.
		int32 Backup = LoadedUnits.Num();
		while (LoadedUnits.Num() > 0 && Backup-- > 0)
		{
			UnloadNextUnit();
		}
	}
}


void ATransportUnit::SetRdyForTransport(bool Rdy)
{
	RdyForTransport = Rdy;
}

void ATransportUnit::SetCollisionAndVisibility(bool IsVisible)
{
	StopVisibilityTick = !IsVisible;
	IsInitialized = IsVisible;
	//SetActorEnableCollision(IsVisible);
	
	
	//if (!IsVisible)
	{
		RdyForTransport = IsVisible;
		SetCharacterVisibility(IsVisible);
	}
}

void ATransportUnit::LoadUnit(AUnitBase* UnitToLoad)
{
	if (!IsATransporter || UnitToLoad == this || !UnitToLoad) return;
	if (UnitToLoad->TeamId != TeamId) return;
	// No transporter inside a transporter (reported 10.12.2026: a RelayIFV loaded another RelayIFV). TransportId only
	// pairs a unit with its kind of transporter; it does not say "this one carries others itself".
	if (UnitToLoad->IsATransporter) return;
	// CanBeTransported was only checked by the callers (LoadUnits, auto-load) - a direct LoadUnit took anything.
	if (!UnitToLoad->CanBeTransported) return;

	if (LoadedUnits.Contains(UnitToLoad)) return;

	if (UnitToLoad->UnitSpaceNeeded > MaxSpacePerUnitAllowed) return;
	
	if (UnitToLoad && TransportId != 0 && UnitToLoad->TransportId != 0 && TransportId != UnitToLoad->TransportId)
	{
		return;
	}
	
	if (UnitToLoad && (CurrentUnitsLoaded + UnitToLoad->UnitSpaceNeeded) <= MaxTransportUnits)
	{
		// Apply replicated load effects so all clients update the unit consistently
		MulticastApplyLoadEffects(UnitToLoad, GetMassActorLocation());
		
		CurrentUnitsLoaded = CurrentUnitsLoaded + UnitToLoad->UnitSpaceNeeded;
		LoadedUnits.Add(UnitToLoad);

		// Remove the active transport tag from the unit's Mass entity
		if (UnitToLoad->MassActorBindingComponent)
		{
			const FMassEntityHandle UnitHandle = UnitToLoad->MassActorBindingComponent->GetMassEntityHandle();
			if (UWorld* World = GetWorld())
			{
				if (UMassEntitySubsystem* MassSubsystem = World->GetSubsystem<UMassEntitySubsystem>())
				{
					FMassEntityManager& EM = MassSubsystem->GetMutableEntityManager();
					if (EM.IsEntityValid(UnitHandle))
					{
						EM.Defer().RemoveTag<FMassTransportProcessorActiveTag>(UnitHandle);
					}
				}
			}
		}

		GetWorld()->GetTimerManager().ClearTimer(UnloadTimerHandle);
		LoadedUnit(LoadedUnits.Num());
		OnLoadedUnitsChanged();
		
		if (UUnitTimerWidget* TimerWidget = Cast<UUnitTimerWidget>(TimerWidgetComp->GetUserWidgetObject())) // Assuming you have a UUnitBaseTimer class for the timer widget
		{
			TimerWidget->MyWidgetIsVisible = true;
			TimerWidget->TimerTick();
		}
	}
}

void ATransportUnit::UnloadAllUnits()
{
	if (!IsATransporter) return;

	// A flying dropship lands first and unloads on the ground (TickLandForLoad), then waits for a move order.
	if (LandsToLoad() && HasAuthority() && LoadedUnits.Num() > 0 && !bLandedForLoad)
	{
		bUnloadWhenLanded = true;
		bUnloadOnlyOneWhenLanded = false;
		StartLandingForLoad();
		return;
	}
    
	// Start the gradual unload process.
	UnloadNextUnit();

	if (UUnitTimerWidget* TimerWidget = Cast<UUnitTimerWidget>(TimerWidgetComp->GetUserWidgetObject())) // Assuming you have a UUnitBaseTimer class for the timer widget
	{
		TimerWidget->MyWidgetIsVisible = false;
	}
}

void ATransportUnit::UnloadNextUnit()
{
	if (UnloadFrontUnit())
	{
		GetWorld()->GetTimerManager().SetTimer(UnloadTimerHandle, this, &ATransportUnit::UnloadNextUnit, UnloadInterval, false);
	}
	else
	{
		GetWorld()->GetTimerManager().ClearTimer(UnloadTimerHandle);
	}
}

bool ATransportUnit::UnloadFrontUnit()
{
	if (LoadedUnits.Num() == 0)
	{
		return false;
	}
	AUnitBase* LoadedUnit = Cast<AUnitBase>(LoadedUnits[0]);
	
	if (LoadedUnit)
	{
		CurrentUnitsLoaded = CurrentUnitsLoaded - LoadedUnit->UnitSpaceNeeded;
		FVector BaseLocation  = GetMassActorLocation();
		
		float XOffset = FMath::RandRange(UnloadVariationMin, UnloadVariatioMax) * (FMath::RandBool() ? 1 : -1);
		float YOffset = FMath::RandRange(UnloadVariationMin, UnloadVariatioMax) * (FMath::RandBool() ? 1 : -1);
            
		FVector UnloadLocation = BaseLocation  + FVector(XOffset, YOffset, 0.f);

		// With a waypoint (rally point) the units come out on that side: same distance as the random
		// offset above, along the direction to the waypoint, spread sideways. Without one, as before.
		const AUnitBase* AsUnit = Cast<AUnitBase>(this);
		const AWaypoint* Rally = AsUnit ? AsUnit->NextWaypoint : nullptr;
		if (IsValid(Rally))
		{
			const FVector ToWaypoint = (Rally->GetActorLocation() - BaseLocation).GetSafeNormal2D();
			if (!ToWaypoint.IsNearlyZero())
			{
				const FVector Side(-ToWaypoint.Y, ToWaypoint.X, 0.f);
				const float Distance = FVector2D(XOffset, YOffset).Size();
				const float Spread = FMath::RandRange(-UnloadVariationMin, UnloadVariationMin);
				UnloadLocation = BaseLocation + ToWaypoint * Distance + Side * Spread;
			}
		}
		
		FVector TraceStart = UnloadLocation + FVector(0.f, 0.f, 1000.f);
		FVector TraceEnd = UnloadLocation - FVector(0.f, 0.f, 2000.f);
		FHitResult HitResult;
		FCollisionQueryParams QueryParams;
		QueryParams.AddIgnoredActor(this);
		QueryParams.AddIgnoredActor(LoadedUnit);

		if (GetWorld()->LineTraceSingleByChannel(HitResult, TraceStart, TraceEnd, ECC_Visibility, QueryParams))
		{
			float CapsuleHalfHeight = 0.f;
			if (UCapsuleComponent* CapsuleComp = LoadedUnit->FindComponentByClass<UCapsuleComponent>())
			{
				CapsuleHalfHeight = CapsuleComp->GetScaledCapsuleHalfHeight();
			}
			UnloadLocation.Z = HitResult.Location.Z + CapsuleHalfHeight + 10.f;
		}
		else
		{
			UnloadLocation.Z += 100.f;
		}
		const FVector FinalUnloadLocation = UnloadLocation + UnloadOffset;
		
		
		// Apply replicated unload effects so all clients update the unit consistently
		MulticastApplyUnloadEffects(LoadedUnit, FinalUnloadLocation);
		LoadedUnit->UpdateEntityStateOnUnload(FinalUnloadLocation);
	}
	
	LoadedUnits.RemoveAt(0);
	UnloadedUnit(LoadedUnits.Num());
	OnLoadedUnitsChanged();
	return true;
}

void ATransportUnit::UnloadSingleUnit()
{
	if (!IsATransporter || !HasAuthority() || LoadedUnits.Num() == 0) return;

	// Already unloading everything one after another: nothing to add.
	if (GetWorld()->GetTimerManager().IsTimerActive(UnloadTimerHandle)) return;

	// A flying dropship lands first, then lets one unit out (TickLandForLoad).
	if (LandsToLoad() && !bLandedForLoad)
	{
		if (!bUnloadWhenLanded)
		{
			bUnloadWhenLanded = true;
			bUnloadOnlyOneWhenLanded = true;
		}
		StartLandingForLoad();
		return;
	}

	UnloadFrontUnit();

	if (LoadedUnits.Num() == 0 && TimerWidgetComp)
	{
		if (UUnitTimerWidget* TimerWidget = Cast<UUnitTimerWidget>(TimerWidgetComp->GetUserWidgetObject()))
		{
			TimerWidget->MyWidgetIsVisible = false;
		}
	}
}

void ATransportUnit::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);

	DOREPLIFETIME(ATransportUnit, CanBeTransported);
	DOREPLIFETIME(ATransportUnit, MaxTransportUnits);
	DOREPLIFETIME(ATransportUnit, LoadedUnits);
	DOREPLIFETIME(ATransportUnit, CanBeSelected);
	DOREPLIFETIME(ATransportUnit, InstantLoadRange);
	DOREPLIFETIME(ATransportUnit, RdyForTransport);
	DOREPLIFETIME(ATransportUnit, IsATransporter);
	//DOREPLIFETIME(ATransportUnit, VoidLocation);
	DOREPLIFETIME(ATransportUnit, UnloadOffset);
	DOREPLIFETIME(ATransportUnit, UnloadVariationMin);
	DOREPLIFETIME(ATransportUnit, UnloadVariatioMax);
	DOREPLIFETIME(ATransportUnit, CurrentUnitsLoaded);

	DOREPLIFETIME(ATransportUnit, UnitSpaceNeeded);
	DOREPLIFETIME(ATransportUnit, MaxSpacePerUnitAllowed);

	DOREPLIFETIME(ATransportUnit, UnloadInterval);
	DOREPLIFETIME(ATransportUnit, TransportId);
	DOREPLIFETIME(ATransportUnit, bLockedOnGround);
}

void ATransportUnit::OnCapsuleOverlapBegin(
	UPrimitiveComponent* OverlappedComponent,
	AActor* OtherActor,
	UPrimitiveComponent* OtherComp,
	int32 OtherBodyIndex,
	bool bFromSweep,
	const FHitResult& SweepResult
)
{

	// Ensure this unit is a transporter.
	if (!IsATransporter)
	{
		return;
	}
	
	// Make sure the other actor is valid and not self.
	if (OtherActor && OtherActor != this)
	{
		// Attempt to cast the overlapping actor to ATransportUnit.
		if (AUnitBase* OverlappingUnit = Cast<AUnitBase>(OtherActor))
		{
			// Check if the overlapping unit is ready for transport and matches this transporter's ID.
			if (OverlappingUnit->RdyForTransport && (TransportId == 0 || OverlappingUnit->TransportId == 0 || OverlappingUnit->TransportId == TransportId))
			{
				// Load the overlapping unit - a landing dropship only once it is on the ground.
				if (!WantsToLandForLoad())
				{
					LoadUnit(OverlappingUnit);
				}
			}
		}
	}
}

void ATransportUnit::MulticastApplyUnloadEffects_Implementation(AUnitBase* LoadedUnit, const FVector& FinalUnloadLocation)
{
	if (!LoadedUnit) return;

	LoadedUnit->SetActorLocation(FinalUnloadLocation);
	LoadedUnit->SetTranslationLocation(FinalUnloadLocation); // also re-anchors StoredLocation (FMassAIStateFragment), server + clients
	LoadedUnit->UpdatePredictionFragment(FinalUnloadLocation, LoadedUnit->Attributes->GetRunSpeed());
	LoadedUnit->StopMassMovement();
	LoadedUnit->EnableDynamicObstacle(true);
	LoadedUnit->EditUnitDetectable(true);
	LoadedUnit->SetCollisionAndVisibility(true);

	// Make visuals visible again
	if (UUnitVisualManager* VisualManager = GetWorld()->GetSubsystem<UUnitVisualManager>())
	{
		if (LoadedUnit->MassActorBindingComponent)
		{
			const FMassEntityHandle UnitHandle = LoadedUnit->MassActorBindingComponent->GetMassEntityHandle();
			if (UnitHandle.IsValid())
			{
				VisualManager->SetUnitVisualVisible(UnitHandle, true);
				LoadedUnit->EditUnitDetection(true);
			}
		}
	}
	LoadedUnit->IsInsideTransport = false;
	LoadedUnit->CanAttack = true;
	LoadedUnit->IsInitialized = true;
	LoadedUnit->CanActivateAbilities = true;
	LoadedUnit->CanBeSelected = true;
	// Reset the follow target after unloading (clears FollowUnit and the Mass AI target fragment)
	LoadedUnit->ApplyFollowTarget(nullptr);
	LoadedUnit->SwitchEntityTagByState(UnitData::Idle, LoadedUnit->UnitStatePlaceholder);
}

void ATransportUnit::MulticastApplyLoadEffects_Implementation(AUnitBase* UnitToLoad, const FVector& TransporterLocation)
{
	if (!UnitToLoad) return;

	UnitToLoad->CanAttack = false;
	UnitToLoad->IsInitialized = false;
	UnitToLoad->CanActivateAbilities = false;
	UnitToLoad->CanBeSelected = false;

	// Deselect the unit (hides the selection icon/decal), analogous to the death handling
	UnitToLoad->SetDeselected();
	
	// Remove the unit from the local HUD/controller selection (like in DeathStateProcessor).
	// Runs on every machine via the multicast; GetFirstPlayerController() is the local PC, so each
	// player's own selection is cleared (needed for remote clients) without a separate RPC.
	if (AControllerBase* PC = Cast<AControllerBase>(GetWorld()->GetFirstPlayerController()))
	{
		PC->RemoveUnitFromSelection(UnitToLoad);
	}

	UnitToLoad->AddStopMovementTagToEntity();
	UnitToLoad->SetCollisionAndVisibility(false);

	// Hide visuals in Mass
	if (UUnitVisualManager* VisualManager = GetWorld()->GetSubsystem<UUnitVisualManager>())
	{
		if (UnitToLoad->MassActorBindingComponent)
		{
			const FMassEntityHandle UnitHandle = UnitToLoad->MassActorBindingComponent->GetMassEntityHandle();
			if (UnitHandle.IsValid())
			{
				VisualManager->SetUnitVisualVisible(UnitHandle, false);
			}
		}
	}

	UnitToLoad->SetActorLocation(TransporterLocation);
	UnitToLoad->SetTranslationLocation(TransporterLocation);
	UnitToLoad->UpdatePredictionFragment(TransporterLocation, 0.f);
	UnitToLoad->StopMassMovement();

	// Set the placeholder to Idle too - do NOT pass on the old one. The placeholder is the
	// answer to "what does the unit do when it is done here", and a loaded worker
	// still carried its resource order in it. That is exactly from where the Idle branch
	// pulled it back out: invisible, but back at work.
	UnitToLoad->SwitchEntityTagByState(UnitData::Idle, UnitData::Idle);
	UnitToLoad->UnitStatePlaceholder = UnitData::Idle;

	UnitToLoad->EnableDynamicObstacle(false);
	UnitToLoad->EditUnitDetectable(false);

	// At the VERY end: from here on the unit is cargo and accepts no more orders - not even the
	// lines above if they were the other way round (IsOrderLocked blocks SetUnitState and
	// SwitchEntityTagByState). That is why the flag is only set once everything has taken effect.
	UnitToLoad->IsInsideTransport = true;
}

// ---- Land to load (dropship) -------------------------------------------------------------------------------

bool ATransportUnit::WantsToLandForLoad() const
{
	return LandsToLoad() && (IsFlying || (bLandingForLoad && !bLandedForLoad));
}

void ATransportUnit::PostLoad()
{
	Super::PostLoad();
	// Assets saved with the old bool: it meant "land and stay down" - now LandAndHold.
	if (bLandToLoad && LandingMode == ETransportLandingMode::None)
	{
		LandingMode = ETransportLandingMode::LandAndHold;
	}
	bLandToLoad = false;
}

bool ATransportUnit::ReleaseLandedForMoveOrder(AUnitBase* Unit)
{
	ATransportUnit* Transport = Cast<ATransportUnit>(Unit);
	if (!Transport || !Transport->HasAuthority() || !Transport->bLockedOnGround)
	{
		return false;
	}
	Transport->TakeOffAfterLoad();
	return true;
}

bool ATransportUnit::IsHeldOnGround(const AUnitBase* Unit)
{
	const ATransportUnit* Transport = Cast<ATransportUnit>(Unit);
	return Transport && Transport->bLockedOnGround;
}

void ATransportUnit::SetGroundLock(bool bLock)
{
	if (bLockedOnGround == bLock)
	{
		return;
	}
	// CanMove sits on AUnitBase, below this class.
	AUnitBase* Self = Cast<AUnitBase>(this);
	if (!Self)
	{
		return;
	}
	bLockedOnGround = bLock;
	Self->CanMove = !bLock;
	if (bLock)
	{
		Self->AddStopMovementTagToEntity();
	}
	ForceNetUpdate();
	// SyncUnitBase: the state processor adds / removes the stop tag from CanMove right away (as StartBuildingFlight).
	FMassEntityManager* EntityManager = nullptr;
	FMassEntityHandle EntityHandle;
	if (Self->GetMassEntityData(EntityManager, EntityHandle))
	{
		if (UMassSignalSubsystem* SignalSubsystem = GetWorld() ? GetWorld()->GetSubsystem<UMassSignalSubsystem>() : nullptr)
		{
			SignalSubsystem->SignalEntity(UnitSignals::SyncUnitBase, EntityHandle);
		}
	}
}

void ATransportUnit::MulticastSetEnginesActive_Implementation(bool bActive)
{
	if (EngineComponentTag.IsNone() || GetNetMode() == NM_DedicatedServer)
	{
		return;
	}
	TInlineComponentArray<UNiagaraComponent*> Engines(this);
	int32 Switched = 0;
	for (UNiagaraComponent* Engine : Engines)
	{
		if (Engine && Engine->ComponentHasTag(EngineComponentTag))
		{
			// HiddenInGame as well: the fog of war owns Visibility; a deactivated trail could still be drawing out.
			Engine->SetHiddenInGame(!bActive);
			if (bActive)
			{
				Engine->Activate(true);
			}
			else
			{
				Engine->Deactivate();
			}
			++Switched;
		}
	}
}

float ATransportUnit::GetHeightAboveGround() const
{
	const FVector Location = GetMassActorLocation();
	FCollisionQueryParams Params(SCENE_QUERY_STAT(TransportLandGround));
	Params.AddIgnoredActor(this);
	FHitResult Hit;
	if (!GetWorld() || !GetWorld()->LineTraceSingleByObjectType(Hit, Location, Location - FVector(0.f, 0.f, 20000.f),
		FCollisionObjectQueryParams(ECC_WorldStatic), Params))
	{
		return 0.f;
	}
	const float HalfHeight = GetCapsuleComponent() ? GetCapsuleComponent()->GetScaledCapsuleHalfHeight() : 0.f;
	return FMath::Max(0.f, Location.Z - HalfHeight - Hit.ImpactPoint.Z);
}

void ATransportUnit::BeginLandForLoad(const TArray<AUnitBase*>& Units)
{
	if (!HasAuthority() || !LandsToLoad() || !IsATransporter)
	{
		return;
	}
	for (AUnitBase* Unit : Units)
	{
		if (Unit && Unit != this && Unit->CanBeTransported && Unit->UnitState != UnitData::Dead)
		{
			PendingLoaders.AddUnique(Unit);
		}
	}
	if (PendingLoaders.Num() == 0)
	{
		return;
	}
	StartLandingForLoad();
}

void ATransportUnit::StartLandingForLoad()
{
	if (!bLandingForLoad)
	{
		// Same as the logistics drone: IsFlying = false lets the Mass height update interp it down to the ground.
		bLandingForLoad = true;
		bLandedForLoad = false;
		LandStartZ = GetMassActorLocation().Z;
		LastLandZ = LandStartZ;
		LandStartTime = LandZStableSince = GetWorld()->GetTimeSeconds();
		bHeldStillForLoad = false;
		IsFlying = false;
		ForceNetUpdate();
		// Stop where it is: the state alone (SetUnitState_Replication) keeps the old Mass move target, the dropship
		// would roll on on the ground. A later move order removes the stop tag again - and lifts it off.
		if (AMassUnitBase* Self = Cast<AMassUnitBase>(this))
		{
			Self->AddStopMovementTagToEntity();
			// Gear out and dust right away with IsFlying = false (not only once it touched down).
			if (LandedAnimationTable)
			{
				Self->MulticastSetISMAnimationTable(LandedAnimationTable);
			}
		}
		// The dust is on the ground below it (SpawnLandingDustLocal traces down) - the hull is still at fly height.
		MulticastLandingDust(GetMassActorLocation(), 1.f);
	}
	if (!GetWorld()->GetTimerManager().IsTimerActive(LandForLoadTimer))
	{
		GetWorld()->GetTimerManager().SetTimer(LandForLoadTimer, this, &ATransportUnit::TickLandForLoad, 0.1f, true);
	}
}

void ATransportUnit::TickLandForLoad()
{
	UWorld* World = GetWorld();
	if (!World || UnitState == UnitData::Dead)
	{
		if (World) World->GetTimerManager().ClearTimer(LandForLoadTimer);
		return;
	}
	if (!bLandedForLoad)
	{
		// Landed = sunk by at least half the fly height and the height has stopped changing. Measured on the
		// descent itself - a ground trace hits the transporter's own pooled visual mesh (WorldStatic).
		const float Z = GetMassActorLocation().Z;
		const float Now = World->GetTimeSeconds();
		if (FMath::Abs(Z - LastLandZ) > 2.f)
		{
			LastLandZ = Z;
			LandZStableSince = Now;
		}
		const bool bSunk = LandStartZ - Z >= FMath::Max(50.f, FlyHeight * 0.5f) - LandedHeightTolerance;
		// Or it is down on the ground the Mass side knows (ground + capsule half height): a landing that starts low
		// (terrain, just took off) does not sink by half the fly height and would otherwise wait for bGaveUp.
		bool bOnGround = false;
		if (AUnitBase* Self = Cast<AUnitBase>(this))
		{
			FMassEntityManager* EntityManager = nullptr;
			FMassEntityHandle EntityHandle;
			if (Self->GetMassEntityData(EntityManager, EntityHandle) && EntityManager)
			{
				if (const FMassAgentCharacteristicsFragment* Char = EntityManager->GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(EntityHandle))
				{
					bOnGround = !Char->bIsFlying && FMath::Abs(Z - (Char->LastGroundLocation + Char->CapsuleHeight)) <= LandedHeightTolerance;
				}
			}
		}
		const bool bAtRest = Now - LandZStableSince >= 0.3f;
		const bool bGaveUp = Now - LandStartTime > 15.f; // could not descend (blocked) - load where it is
		if (!(((bSunk || bOnGround) && bAtRest) || bGaveUp))
		{
			return;
		}
		bLandedForLoad = true;
		LandedSince = World->GetTimeSeconds();
		// Down: engines off, and LandAndHold locks it in place until it is sent off (nothing pushes it while units
		// get in or out).
		MulticastSetEnginesActive(false);
		if (LandingMode == ETransportLandingMode::LandAndHold)
		{
			SetGroundLock(true);
		}
	}

	if (bUnloadWhenLanded)
	{
		bUnloadWhenLanded = false;
		if (bUnloadOnlyOneWhenLanded)
		{
			bUnloadOnlyOneWhenLanded = false;
			UnloadSingleUnit();
		}
		else
		{
			UnloadAllUnits();
		}
	}

	// Who is still on the way? Units that got another order, died or boarded drop out.
	const FVector Here = GetMassActorLocation();
	for (int32 i = PendingLoaders.Num() - 1; i >= 0; --i)
	{
		AUnitBase* Unit = PendingLoaders[i].Get();
		// Still on its way = ordered in via RdyForTransport (LoadUnits) or following this transporter (Mass follow).
		const bool bStillComing = Unit && (Unit->RdyForTransport || Unit->FollowUnit == this);
		if (!Unit || Unit->UnitState == UnitData::Dead || Unit->IsInsideTransport || !bStillComing)
		{
			PendingLoaders.RemoveAt(i);
			continue;
		}
		// Arrived next to the landed transporter (no overlap needed). Followers stop at the edge of the transporter's
		// capsule, so a big dropship needs its own and the unit's radius on top of the load range.
		const float OwnRadius = GetCapsuleComponent() ? GetCapsuleComponent()->GetScaledCapsuleRadius() : 0.f;
		const float UnitRadius = Unit->GetCapsuleComponent() ? Unit->GetCapsuleComponent()->GetScaledCapsuleRadius() : 0.f;
		if (FVector::Dist2D(Unit->GetMassActorLocation(), Here) <= InstantLoadRange + OwnRadius + UnitRadius)
		{
			LoadUnit(Unit);
			if (Unit->IsInsideTransport || LoadedUnits.Contains(Cast<ATransportUnit>(Unit)))
			{
				PendingLoaders.RemoveAt(i);
			}
		}
	}

	// It stays on the ground until it is sent off: a move order (Run & co.) lifts it again (IsFlying = true).
	// With bTakeOffWhenLoaded it also lifts off by itself once everybody is on board (or it is full / timed out).
	// Only a move order that comes AFTER it stood still counts - not the movement it still had when the units were
	// sent into it.
	const bool bMoving = UnitState == UnitData::Run || UnitState == UnitData::Chase || UnitState == UnitData::Patrol
		|| UnitState == UnitData::PatrolRandom || UnitState == UnitData::GoToBase || UnitState == UnitData::Evasion
		|| UnitState == UnitData::EvasionChase;
	if (!bMoving)
	{
		bHeldStillForLoad = true;
	}
	const bool bSentOff = bMoving && bHeldStillForLoad;
	const bool bFull = CurrentUnitsLoaded >= MaxTransportUnits;
	const bool bTimedOut = LandedMaxWaitSeconds > 0.f && World->GetTimeSeconds() - LandedSince > LandedMaxWaitSeconds;
	const bool bGearDown = World->GetTimeSeconds() - LandedSince >= LandedMinSeconds;
	const bool bAutoTakeOff = bTakeOffWhenLoaded && bGearDown && (PendingLoaders.Num() == 0 || bFull || bTimedOut);
	if (bSentOff || bAutoTakeOff)
	{
		TakeOffAfterLoad();
	}
}

void ATransportUnit::MulticastLandingDust_Implementation(FVector Location, float Scale)
{
	SpawnLandingDustLocal(Location, Scale);
}

void ATransportUnit::SpawnLandingDustLocal(FVector Location, float Scale)
{
	UWorld* World = GetWorld();
	if (!World || !LandingDustMaterial || GetNetMode() == NM_DedicatedServer || Scale <= 0.f)
	{
		return;
	}
	{
		FHitResult Hit;
		FCollisionQueryParams Params(SCENE_QUERY_STAT(LandingDustGround), false, this);
		if (World->LineTraceSingleByObjectType(Hit, Location + FVector(0.f, 0.f, 1000.f), Location - FVector(0.f, 0.f, 20000.f),
			FCollisionObjectQueryParams(ECC_WorldStatic), Params))
		{
			Location = Hit.ImpactPoint;
		}
	}
	const float Radius = LandingDustRadius * Scale;
	// Decal X is the projection axis (pointing down), Y/Z span the ground; deep enough to reach the ground below the
	// hull, a little margin for the ring's soft edge (same as the death shock wave).
	const float Depth = 300.f + (GetCapsuleComponent() ? GetCapsuleComponent()->GetScaledCapsuleHalfHeight() * 2.f : 0.f);
	UDecalComponent* Decal = UGameplayStatics::SpawnDecalAtLocation(World, LandingDustMaterial, FVector(Depth, Radius * 1.1f, Radius * 1.1f),
		Location, FRotator(-90.f, 0.f, 0.f), LandingDustDuration + 0.2f);
	if (!Decal)
	{
		return;
	}
	Decal->SetFadeScreenSize(0.f);
	if (UMaterialInstanceDynamic* MID = Decal->CreateDynamicMaterialInstance())
	{
		MID->SetVectorParameterValue(TEXT("Center"), FLinearColor(Location.X, Location.Y, Location.Z, 0.f));
		MID->SetScalarParameterValue(TEXT("StartTime"), World->GetTimeSeconds());
		MID->SetScalarParameterValue(TEXT("Duration"), LandingDustDuration);
		MID->SetScalarParameterValue(TEXT("MaxRadius"), Radius);
		MID->SetScalarParameterValue(TEXT("Strength"), LandingDustStrength * Scale);
		MID->SetScalarParameterValue(TEXT("RingWidth"), LandingDustRingWidth * Scale);
	}
}

void ATransportUnit::TakeOffAfterLoad()
{
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(LandForLoadTimer);
	}
	for (const TWeakObjectPtr<AUnitBase>& Weak : PendingLoaders)
	{
		AUnitBase* Unit = Weak.Get();
		if (Unit && !Unit->IsInsideTransport)
		{
			Unit->SetRdyForTransport(false);
		}
	}
	PendingLoaders.Reset();
	if (bLandedForLoad && TakeOffDustScale > 0.f)
	{
		MulticastLandingDust(GetMassActorLocation(), TakeOffDustScale);
	}
	const bool bWasDown = bLandedForLoad;
	bLandingForLoad = false;
	bLandedForLoad = false;
	SetGroundLock(false);
	IsFlying = true;
	ForceNetUpdate();
	if (bWasDown)
	{
		MulticastSetEnginesActive(true);
	}
	if (AMassUnitBase* Self = Cast<AMassUnitBase>(this))
	{
		if (TakeOffAnimationTable)
		{
			Self->MulticastSetISMAnimationTable(TakeOffAnimationTable);
		}
	}
}
