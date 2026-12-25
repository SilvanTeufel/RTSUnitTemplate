// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// ULogisticsSubsystem: logistics job state machine (load/unload) (split from LogisticsSubsystem.cpp, 22.12.2026 - no logic change).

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


void ULogisticsSubsystem::OnConversionChanged(ABuildingBase* Converter)
{
	UWorld* World = GetWorld();
	if (!World || !Converter)
	{
		return;
	}
	const double Now = World->GetTimeSeconds();
	const float Margin = GetEndMargin(World);

	for (FLogisticsJob& Job : Jobs)
	{
		// Supply of the type the Converter still takes (only its output changed) carries on.
		if (Job.Kind != ELogisticsJobKind::Supply || Job.Converter.Get() != Converter || !IsUnitAlive(Job.Unit.Get())
			|| IsSupplyStillWanted(Job))
		{
			continue;
		}
		switch (Job.State)
		{
		case ELogisticsJobState::ToPickup:
		case ELogisticsJobState::Loading:
			// Nothing loaded yet: just drop the run, the unit picks its next job at once.
			ReleaseReservation(Job);
			ResetJobKind(Job);
			Job.NextAssignTime = Now;
			SetJobState(Job, ELogisticsJobState::Idle, Now);
			break;

		case ELogisticsJobState::ToDropoff:
		case ELogisticsJobState::Unloading:
			if (!StartReturn(Job, Now, Margin))
			{
				ResetJobKind(Job);
				SetJobState(Job, ELogisticsJobState::Idle, Now);
			}
			break;

		default:
			// Idle or Paused: the Idle branch sees the unwanted cargo and returns it.
			break;
		}
	}

	MarkRoadsDirty();
}

// ---------------------------------------------------------------------------------------------
// Logistics units
// ---------------------------------------------------------------------------------------------

void ULogisticsSubsystem::RefreshLogisticsUnit(AAbilityUnit* InUnit)
{
	AUnitBase* Unit = Cast<AUnitBase>(InUnit);
	if (!Unit)
	{
		return;
	}

	const int32 Index = Jobs.IndexOfByPredicate([Unit](const FLogisticsJob& Job) { return Job.Unit.Get() == Unit; });

	if (Unit->IsLogisticsUnit())
	{
		if (Index == INDEX_NONE)
		{
			FLogisticsJob& Job = Jobs.AddDefaulted_GetRef();
			Job.Unit = Unit;
			Job.bIsFlyer = Unit->IsFlying;
			if (Unit->LogisticsCargo.Num() < NumResourceTypes)
			{
				Unit->LogisticsCargo.SetNumZeroed(NumResourceTypes);
			}
		}
	}
	else if (Index != INDEX_NONE)
	{
		if (Jobs[Index].bLanded)
		{
			TakeOffUnit(Jobs[Index], Unit);   // no longer a hauler - do not leave it parked on the ground / roof
		}
		Jobs.RemoveAtSwap(Index);
	}
}

void ULogisticsSubsystem::ResumeLogistics(AUnitBase* Unit, ABuildingBase* PreferredSource)
{
	if (!IsValid(Unit) || !Unit->IsLogisticsUnit())
	{
		return;
	}

	RefreshLogisticsUnit(Unit);
	FLogisticsJob* Job = Jobs.FindByPredicate([Unit](const FLogisticsJob& J) { return J.Unit.Get() == Unit; });
	if (!Job)
	{
		return;
	}

	const double Now = GetWorld()->GetTimeSeconds();

	// Sent to a collecting base: haul from there from now on. Without this the dispatcher picked the source
	// with the most waiting - often another extractor on the way - and the unit loaded Primary instead of
	// the Rare it was sent to.
	const bool bPreferSource = PreferredSource && RoadsBySource.Contains(PreferredSource);
	Job->PreferredSource = bPreferSource ? PreferredSource : nullptr;
	if (bPreferSource && Job->State == ELogisticsJobState::ToPickup && Job->TargetBase.Get() != PreferredSource)
	{
		// On the way to another source with nothing loaded yet: turn round now.
		ReleaseReservation(*Job);
		ResetJobKind(*Job);
		SetJobState(*Job, ELogisticsJobState::Idle, Now);
		Job->NextAssignTime = 0.0;
		Job->bResumeRequested = true;
		return;
	}

	switch (Job->State)
	{
	case ELogisticsJobState::ToPickup:
	case ELogisticsJobState::ToDropoff:
	case ELogisticsJobState::Returning:
		// Mid-trip: just carry on to where it was going.
		if (Job->bHasIssuedTarget)
		{
			IssueMove(*Job, Job->IssuedTarget);
			break;
		}
		// fall through - no target to return to
	default:
		ReleaseReservation(*Job);
		SetJobState(*Job, ELogisticsJobState::Idle, Now);
		Job->NextAssignTime = 0.0;
		Job->bResumeRequested = true;
		break;
	}
}

void ULogisticsSubsystem::DiscoverLogisticsUnits()
{
	for (TActorIterator<AUnitBase> It(GetWorld()); It; ++It)
	{
		AUnitBase* Unit = *It;
		if (IsValid(Unit) && Unit->IsLogisticsUnit() && Unit->HasActorBegunPlay())
		{
			RefreshLogisticsUnit(Unit);
		}
	}
}

ACustomControllerBase* ULogisticsSubsystem::GetCommandController(int32 TeamId)
{
	// Any server-side controller can execute a move - ExecuteBatchMove works on the units it is given,
	// not on its own team. Prefer one of the unit's team, so logs and AI bookkeeping stay plausible.
	ACustomControllerBase* Fallback = nullptr;
	for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
	{
		if (ACustomControllerBase* PC = Cast<ACustomControllerBase>(It->Get()))
		{
			if (PC->SelectableTeamId == TeamId)
			{
				return PC;
			}
			if (!Fallback)
			{
				Fallback = PC;
			}
		}
	}
	return Fallback;
}

void ULogisticsSubsystem::SetJobState(FLogisticsJob& Job, ELogisticsJobState NewState, double Now)
{

	const bool bWasStanding = Job.State == ELogisticsJobState::Loading || Job.State == ELogisticsJobState::Unloading;
	const bool bWillStand = NewState == ELogisticsJobState::Loading || NewState == ELogisticsJobState::Unloading;
	if (AUnitBase* Unit = Job.Unit.Get())
	{
		// Flying haulers land to load and unload. IsFlying is replicated and synced into Mass,
		// which lowers / raises the unit by itself.
		if (bWillStand && !bWasStanding && Job.bIsFlyer && Unit->LogisticsLandingTime > 0.f && Unit->IsFlying)
		{
			LandUnit(Job, Unit);
		}
		else if (!bWillStand && Job.bLanded)
		{
			TakeOffUnit(Job, Unit);
		}
	}

	Job.State = NewState;
	Job.StateStartTime = Now;
	Job.IdleSince = -1.0;
	Job.Retries = 0;
	Job.BestDistance = TNumericLimits<float>::Max();
	Job.LastProgressTime = Now;
	// Every state but Paused keeps the last own target: it is what WasOverridden compares against.
	// Idle needs it too - a unit that just unloaded may still be rolling out from our order, and
	// that must not be mistaken for an order of the player.
	if (NewState == ELogisticsJobState::Paused)
	{
		Job.bHasIssuedTarget = false;
		Job.bResumeRequested = false;
		// Another order of the player: the source it was sent to no longer counts.
		Job.PreferredSource = nullptr;
	}

	if (AUnitBase* Unit = Job.Unit.Get())
	{
		Unit->LogisticsJobState = NewState;
	}
}

void ULogisticsSubsystem::ReleaseReservation(FLogisticsJob& Job)
{
	Job.ReservedAmount = 0.f;
}

bool ULogisticsSubsystem::IssueMove(FLogisticsJob& Job, const FVector& Target)
{
	AUnitBase* Unit = Job.Unit.Get();
	if (!Unit)
	{
		return false;
	}

	ACustomControllerBase* Controller = CachedController.Get();
	if (!Controller || Controller->SelectableTeamId != Unit->TeamId)
	{
		Controller = GetCommandController(Unit->TeamId);
		CachedController = Controller;
	}
	if (!Controller)
	{
		return false;
	}

	const TArray<AUnitBase*> Units = { Unit };
	// Flyers steer straight at their target and never use the navmesh. The dock point lies in the
	// navmesh hole a building cuts, so snapping it onto the navmesh only pushed flyers away from the base.
	const TArray<FVector> Validated = Unit->IsFlying ? TArray<FVector>{ Target } : Controller->AdjustBatchTargetsForNav(Units, { Target });
	const float Speed = Unit->Attributes ? Unit->Attributes->GetRunSpeed() : 300.f;

	// A held Shift on that controller would append our order as a waypoint instead of replacing the
	// current one. The dispatcher's orders are never queued.
	const bool bShiftWasPressed = Controller->IsShiftPressed;
	Controller->IsShiftPressed = false;
	Controller->ExecuteBatchMove(Unit, Units, Validated, { Speed }, { Unit->MovementAcceptanceRadius },
		/*AttackT=*/false, /*bResetHoldPosition=*/true, /*bResetFollowTarget=*/true, /*bTargetsAlreadyValidated=*/true);
	Controller->NotifyClientsOfBatchMove(Units, Validated, { Speed }, { Unit->MovementAcceptanceRadius },
		/*AttackT=*/false, /*bResetHoldPosition=*/true, /*bResetFollowTarget=*/true, /*bOriginatorPredictsLocally=*/false);
	Controller->IsShiftPressed = bShiftWasPressed;

	Job.IssuedTarget = Validated.Num() > 0 ? Validated[0] : Target;
	Job.bHasIssuedTarget = true;
	Job.LastIssueTime = GetWorld()->GetTimeSeconds();

	// ExecuteBatchMove may still snap the point (last-resort search off a dirty nav area). What it
	// finally wrote into StoredLocation is the reference for WasOverridden - not our request.
	const FMassEntityManager* EntityManager = nullptr;
	FMassEntityHandle Entity;
	if (Unit->GetMassEntityData(EntityManager, Entity) && EntityManager && EntityManager->IsEntityValid(Entity))
	{
		if (const FMassAIStateFragment* State = EntityManager->GetFragmentDataPtr<FMassAIStateFragment>(Entity))
		{
			Job.IssuedTarget = State->StoredLocation;
		}
	}
	Job.LastProgressTime = GetWorld()->GetTimeSeconds();
	Job.BestDistance = TNumericLimits<float>::Max();
	return true;
}

bool ULogisticsSubsystem::HasArrived(const FLogisticsJob& Job, const FVector& UnitLocation) const
{
	// Units drive up to the base and touch it (GetDockPoint); only a small tolerance on top.
	constexpr float Tolerance = 60.f;
	const ABuildingBase* Base = Job.TargetBase.Get();
	if (Job.bHasIssuedTarget &&
		FVector::Dist2D(UnitLocation, Job.IssuedTarget) <= FMath::Max(Tolerance, Job.Unit.IsValid() ? Job.Unit->MovementAcceptanceRadius : 0.f))
	{
		return true;
	}
	// Roof landers fly over the edge on their way in - touching it is not arriving.
	return Base && !LandsOnRoof(Job.Unit.Get(), Base)
		&& FVector::Dist2D(UnitLocation, Base->GetActorLocation()) <= GetDockDistance(Base, Job.Unit.Get()) + Tolerance;
}

bool ULogisticsSubsystem::WasOverridden(const FLogisticsJob& Job) const
{
	// Every move order, ours or the player's, ends up as the AI state's StoredLocation. If that no
	// longer is the point we sent the unit to, someone else gave it an order (or it went chasing).
	AUnitBase* Unit = Job.Unit.Get();
	if (!Unit || !Job.bHasIssuedTarget)
	{
		return false;
	}

	// Grace period: right after our own order the movement code may still settle the target
	// (measured: a flyer taking off read as "overridden" 0.7 s after its order). A real player order
	// is still seen a moment later - StoredLocation keeps pointing elsewhere.
	if (GetWorld()->GetTimeSeconds() - Job.LastIssueTime < 1.0)
	{
		return false;
	}

	const FMassEntityManager* EntityManager = nullptr;
	FMassEntityHandle Entity;
	if (!Unit->GetMassEntityData(EntityManager, Entity) || !EntityManager || !EntityManager->IsEntityValid(Entity))
	{
		return false;
	}
	const FMassAIStateFragment* State = EntityManager->GetFragmentDataPtr<FMassAIStateFragment>(Entity);
	if (!State)
	{
		return false;
	}
	return FVector::Dist2D(State->StoredLocation, Job.IssuedTarget) > 300.f;
}

void ULogisticsSubsystem::GetResourceNeedWeights(const AResourceGameMode* GameMode, int32 TeamId, TArray<float>& OutWeights) const
{
	OutWeights.Init(1.f, NumResourceTypes);
	const float Strength = GameMode ? GameMode->LogisticsBalanceStrength : 0.f;
	if (Strength <= 0.f)
	{
		return;
	}

	// Types in play: stocked by the team or waiting at one of its sources. A type nobody collects must not
	// drag the average down (and make every real type look plentiful).
	TArray<bool> InPlay;
	InPlay.Init(false, NumResourceTypes);
	TArray<float> Stock;
	Stock.Init(0.f, NumResourceTypes);
	for (int32 i = 0; i < NumResourceTypes; ++i)
	{
		Stock[i] = FMath::Max(0.f, GameMode->GetResource(TeamId, static_cast<EResourceType>(i)));
		InPlay[i] = Stock[i] > 0.f;
	}
	for (const auto& Pair : RoadsBySource)
	{
		const ABuildingBase* Source = Pair.Key.Get();
		if (!IsBaseAlive(Source) || Source->TeamId != TeamId)
		{
			continue;
		}
		for (int32 i = 0; i < NumResourceTypes; ++i)
		{
			InPlay[i] |= Source->GetStoredResourceAmount(static_cast<EResourceType>(i)) > 0.f;
		}
	}

	float Sum = 0.f;
	int32 Count = 0;
	for (int32 i = 0; i < NumResourceTypes; ++i)
	{
		if (InPlay[i])
		{
			Sum += Stock[i];
			++Count;
		}
	}
	if (Count < 2)
	{
		return;
	}
	// The offset keeps tiny stocks (start of a match) from producing huge ratios.
	constexpr float Offset = 50.f;
	const float Average = Sum / Count;
	for (int32 i = 0; i < NumResourceTypes; ++i)
	{
		if (InPlay[i])
		{
			OutWeights[i] = FMath::Clamp(FMath::Pow((Average + Offset) / (Stock[i] + Offset), Strength), 0.25f, 4.f);
		}
	}
}

float ULogisticsSubsystem::GetSourceNeedFactor(const ABuildingBase* Source, const TArray<float>& Weights)
{
	float Plain = 0.f;
	float Weighted = 0.f;
	for (int32 i = 0; i < NumResourceTypes && i < Weights.Num(); ++i)
	{
		const float Amount = Source->GetStoredResourceAmount(static_cast<EResourceType>(i));
		Plain += Amount;
		Weighted += Amount * Weights[i];
	}
	return Plain > 0.f ? Weighted / Plain : 1.f;
}

void ULogisticsSubsystem::DoLoad(FLogisticsJob& Job, double Now)
{
	AUnitBase* Unit = Job.Unit.Get();
	ABuildingBase* Source = Job.TargetBase.Get();
	ReleaseReservation(Job);
	if (!Unit || !IsBaseAlive(Source))
	{
		SetJobState(Job, ELogisticsJobState::Idle, Now);
		return;
	}

	if (Unit->LogisticsCargo.Num() < NumResourceTypes)
	{
		Unit->LogisticsCargo.SetNumZeroed(NumResourceTypes);
	}

	// What the team is shortest of first (LogisticsBalanceStrength), then the largest stack, so a mixed store
	// empties evenly.
	TArray<float> Weights;
	GetResourceNeedWeights(Cast<AResourceGameMode>(UGameplayStatics::GetGameMode(this)), Unit->TeamId, Weights);
	TArray<int32> Order;
	for (int32 i = 0; i < NumResourceTypes; ++i)
	{
		Order.Add(i);
	}
	Order.Sort([Source, &Weights](int32 A, int32 B)
	{
		const float StockA = Source->GetStoredResourceAmount(static_cast<EResourceType>(A));
		const float StockB = Source->GetStoredResourceAmount(static_cast<EResourceType>(B));
		if ((StockA > 0.f) != (StockB > 0.f))
		{
			return StockA > 0.f;
		}
		if (!FMath::IsNearlyEqual(Weights[A], Weights[B], 0.01f))
		{
			return Weights[A] > Weights[B];
		}
		return StockA > StockB;
	});

	// Leave what other haulers on their way here have claimed (ours was released above), or the
	// first to arrive takes everything and the next one drives back empty.
	float Free = FMath::Max(0.f, Unit->LogisticsCapacity - Unit->GetLogisticsCargoTotal());
	Free = FMath::Min(Free, FMath::Max(0.f, Source->GetStoredResourceTotal() - GetReservedAt(Source)));
	for (int32 Index : Order)
	{
		if (Free <= 0.f)
		{
			break;
		}
		const float Taken = Source->TakeStoredResource(static_cast<EResourceType>(Index), Free);
		Unit->LogisticsCargo[Index] += Taken;
		Free -= Taken;
	}

	if (Unit->GetLogisticsCargoTotal() <= 0.f)
	{
		// Someone else emptied it first. Try again shortly.
		Job.NextAssignTime = Now + 1.0;
		SetJobState(Job, ELogisticsJobState::Idle, Now);
		return;
	}

	ALogisticsRoad* Road = Job.Road.Get();
	ABuildingBase* Sink = (Road && IsBaseAlive(Road->SinkBase)) ? Road->SinkBase.Get() : FindNearestSink(Unit->TeamId, Unit->GetMassActorLocation());
	if (!Sink)
	{
		// Loaded, but nowhere to go - wait at the source; Idle with cargo retries the delivery.
		SetJobState(Job, ELogisticsJobState::Idle, Now);
		return;
	}

	Job.TargetBase = Sink;
	SetJobState(Job, ELogisticsJobState::ToDropoff, Now);
	const FVector DropOff = GetDockPoint(Sink, Unit, (Road && Road->SinkBase == Sink) ? Road->GetSinkEnd() : Unit->GetMassActorLocation());
	IssueMove(Job, DropOff);
}

void ULogisticsSubsystem::DoUnload(FLogisticsJob& Job, double Now)
{
	AUnitBase* Unit = Job.Unit.Get();
	ABuildingBase* Sink = Job.TargetBase.Get();
	if (!Unit || !IsBaseAlive(Sink) || !Sink->CreditsOnReceive())
	{
		// The sink died or changed type while we were unloading - deliver elsewhere.
		SetJobState(Job, ELogisticsJobState::Idle, Now);
		return;
	}

	float Delivered = 0.f;
	for (int32 i = 0; i < Unit->LogisticsCargo.Num(); ++i)
	{
		if (Unit->LogisticsCargo[i] > 0.f)
		{
			Delivered += Sink->ReceiveResource(static_cast<EResourceType>(i), Unit->LogisticsCargo[i], Unit->TeamId);
			Unit->LogisticsCargo[i] = 0.f;
		}
	}


	Job.NextAssignTime = Now;
	SetJobState(Job, ELogisticsJobState::Idle, Now);
}

bool ULogisticsSubsystem::StartDelivery(FLogisticsJob& Job, double Now, float Margin)
{
	AUnitBase* Unit = Job.Unit.Get();
	ABuildingBase* Sink = Unit ? FindNearestSink(Unit->TeamId, Unit->GetMassActorLocation()) : nullptr;
	if (!Sink)
	{
		return false;
	}
	ResetJobKind(Job);
	Job.TargetBase = Sink;
	Job.Road = nullptr;
	SetJobState(Job, ELogisticsJobState::ToDropoff, Now);
	return IssueMove(Job, GetDockPoint(Sink, Unit, Unit->GetMassActorLocation()));
}

bool ULogisticsSubsystem::StartReturn(FLogisticsJob& Job, double Now, float Margin)
{
	AUnitBase* Unit = Job.Unit.Get();
	if (!Unit)
	{
		return false;
	}
	ReleaseReservation(Job);

	ABuildingBase* Back = Job.PickupBase.Get();
	if (!CanTakeReturn(Back))
	{
		Back = FindNearestReturnBase(Unit->TeamId, Unit->GetMassActorLocation());
	}
	if (!Back)
	{
		// No collecting base left at all: deliver it like an ordinary load.
		return StartDelivery(Job, Now, Margin);
	}

	Job.Kind = ELogisticsJobKind::Return;
	Job.PickupBase = Back;
	Job.TargetBase = Back;
	ALogisticsRoad* Road = Job.Road.Get();
	const bool bOnRoad = Road && Road->SourceBase == Back;
	SetJobState(Job, ELogisticsJobState::Returning, Now);

	return IssueMove(Job, GetDockPoint(Back, Unit, bOnRoad ? Road->GetSourceEnd() : Unit->GetMassActorLocation()));
}

bool ULogisticsSubsystem::StartSupplyDelivery(FLogisticsJob& Job, double Now, float Margin)
{
	AUnitBase* Unit = Job.Unit.Get();
	ABuildingBase* Converter = Job.Converter.Get();
	if (!Unit || !IsSupplyStillWanted(Job))
	{
		return false;
	}
	Job.TargetBase = Converter;
	ALogisticsRoad* Road = Job.Road.Get();
	const bool bOnRoad = Road && Road->SinkBase == Converter;
	SetJobState(Job, ELogisticsJobState::ToDropoff, Now);
	return IssueMove(Job, GetDockPoint(Converter, Unit, bOnRoad ? Road->GetSinkEnd() : Unit->GetMassActorLocation()));
}

void ULogisticsSubsystem::DoLoadSupply(FLogisticsJob& Job, double Now)
{
	AUnitBase* Unit = Job.Unit.Get();
	ABuildingBase* Source = Job.TargetBase.Get();
	ABuildingBase* Converter = Job.Converter.Get();
	ReleaseReservation(Job);
	if (!Unit || !IsBaseAlive(Source) || !IsSupplyStillWanted(Job))
	{
		ResetJobKind(Job);
		SetJobState(Job, ELogisticsJobState::Idle, Now);
		return;
	}

	if (Unit->LogisticsCargo.Num() < NumResourceTypes)
	{
		Unit->LogisticsCargo.SetNumZeroed(NumResourceTypes);
	}

	AResourceGameMode* GameMode = Cast<AResourceGameMode>(GetWorld()->GetAuthGameMode());
	const EResourceType Type = Job.CargoType;

	// Only what the Converter still has room for - other units may already be bringing some.
	float Amount = FMath::Max(0.f, Unit->LogisticsCapacity - Unit->GetLogisticsCargoTotal());
	Amount = FMath::Min(Amount, GetSupplyAvailable(Source, Type, GameMode));
	Amount = FMath::Min(Amount, Converter->GetConversionInputSpace() - GetInboundSupply(Converter, &Job));

	float Taken = 0.f;
	if (Amount > 0.f)
	{
		if (Source->StoresLocally())
		{
			Taken = Source->TakeStoredResource(Type, Amount);
		}
		else if (GameMode)
		{
			// CollectAndStore: straight from the team account.
			Taken = FMath::Min(Amount, GameMode->GetResource(Unit->TeamId, Type));
			if (Taken > 0.f)
			{
				GameMode->ModifyResource(Type, Unit->TeamId, -Taken);
				Source->PulseResourceArrival();
			}
		}
	}
	Unit->LogisticsCargo[static_cast<int32>(Type)] += FMath::Max(0.f, Taken);

	if (Unit->GetLogisticsCargoTotal() <= 0.f)
	{
		// Someone else was faster, or the Converter filled up. Try again shortly.
		ResetJobKind(Job);
		Job.NextAssignTime = Now + 1.0;
		SetJobState(Job, ELogisticsJobState::Idle, Now);
		return;
	}


	if (!StartSupplyDelivery(Job, Now, GetEndMargin(GetWorld())))
	{
		// Idle with cargo sorts it out (deliver, or return).
		SetJobState(Job, ELogisticsJobState::Idle, Now);
	}
}

void ULogisticsSubsystem::DoUnloadSupply(FLogisticsJob& Job, double Now)
{
	AUnitBase* Unit = Job.Unit.Get();
	ABuildingBase* Converter = Job.Converter.Get();
	if (!Unit)
	{
		SetJobState(Job, ELogisticsJobState::Idle, Now);
		return;
	}

	if (IsSupplyStillWanted(Job) && Job.TargetBase.Get() == Converter)
	{
		const int32 Index = static_cast<int32>(Job.CargoType);
		if (Unit->LogisticsCargo.IsValidIndex(Index))
		{
			const float Accepted = Converter->ReceiveConversionInput(Job.CargoType, Unit->LogisticsCargo[Index]);
			Unit->LogisticsCargo[Index] -= Accepted;
		}
	}

	// Switched, died or full in the meantime: what is left goes back.
	if (Unit->GetLogisticsCargoTotal() > 0.f)
	{
		if (!StartReturn(Job, Now, GetEndMargin(GetWorld())))
		{
			SetJobState(Job, ELogisticsJobState::Idle, Now);
		}
		return;
	}

	ResetJobKind(Job);
	Job.NextAssignTime = Now;
	SetJobState(Job, ELogisticsJobState::Idle, Now);
}

void ULogisticsSubsystem::DoUnloadReturn(FLogisticsJob& Job, double Now)
{
	AUnitBase* Unit = Job.Unit.Get();
	ABuildingBase* Base = Job.TargetBase.Get();
	if (!Unit)
	{
		SetJobState(Job, ELogisticsJobState::Idle, Now);
		return;
	}
	if (!CanTakeReturn(Base))
	{
		// Died while we were unloading - try the next one.
		Job.PickupBase = nullptr;
		if (!StartReturn(Job, Now, GetEndMargin(GetWorld())))
		{
			SetJobState(Job, ELogisticsJobState::Idle, Now);
		}
		return;
	}

	// Back where it came from, past a full store on purpose: it was taken from here.
	float Returned = 0.f;
	for (int32 i = 0; i < Unit->LogisticsCargo.Num(); ++i)
	{
		if (Unit->LogisticsCargo[i] > 0.f)
		{
			Returned += Base->ReceiveResource(static_cast<EResourceType>(i), Unit->LogisticsCargo[i], Unit->TeamId, /*bForce=*/true);
			Unit->LogisticsCargo[i] = 0.f;
		}
	}


	ResetJobKind(Job);
	Job.NextAssignTime = Now;
	SetJobState(Job, ELogisticsJobState::Idle, Now);
}
