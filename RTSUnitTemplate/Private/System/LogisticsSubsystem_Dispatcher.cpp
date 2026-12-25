// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// ULogisticsSubsystem: pipelines, dispatcher, debug (split from LogisticsSubsystem.cpp, 22.12.2026 - no logic change).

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


void ULogisticsSubsystem::TickPipelines(AResourceGameMode* GameMode)
{
	TArray<FPipelinePacket> Arrived;

	// Hauls: the store's stock on to the team.
	for (const auto& Pair : RoadsBySource)
	{
		ALogisticsPipeline* Pipeline = Cast<ALogisticsPipeline>(Pair.Value.Get());
		ABuildingBase* Source = Pair.Key.Get();
		if (!Pipeline)
		{
			continue;
		}

		Arrived.Reset();
		Pipeline->TakeArrivedPackets(Arrived);
		ABuildingBase* Sink = Pipeline->SinkBase.Get();
		for (const FPipelinePacket& Packet : Arrived)
		{
			float Left = Packet.Amount;
			if (IsBaseAlive(Sink) && Sink->CreditsOnReceive())
			{
				Left -= Sink->ReceiveResource(Packet.Type, Left, Pipeline->TeamId);
			}
			if (Left > 0.f && IsBaseAlive(Source))
			{
				Source->ReceiveResource(Packet.Type, Left, Pipeline->TeamId, /*bForce=*/true);
			}
		}

		if (!IsBaseAlive(Source) || !IsBaseAlive(Sink) || !Pipeline->CanLaunchPacket())
		{
			continue;
		}
		// Same rule as for a unit: wait for MinPickupAmount, unless the store is full.
		const float Available = Source->GetStoredResourceTotal() - GetReservedAt(Source);
		const float Needed = Source->IsStorageFull() ? 1.f : FMath::Min(GameMode->LogisticsMinPickupAmount, Pipeline->PacketAmount);
		if (Available < FMath::Max(Needed, 1.f))
		{
			continue;
		}
		// One type per packet: the largest stack.
		EResourceType Type = EResourceType::MAX;
		float Largest = 0.f;
		for (int32 i = 0; i < NumResourceTypes; ++i)
		{
			const float Stored = Source->GetStoredResourceAmount(static_cast<EResourceType>(i));
			if (Stored > Largest)
			{
				Largest = Stored;
				Type = static_cast<EResourceType>(i);
			}
		}
		if (Type != EResourceType::MAX)
		{
			Pipeline->LaunchPacket(Type, Source->TakeStoredResource(Type, FMath::Min(Pipeline->PacketAmount, Available)));
		}
	}

	// Supply: a Converter's input.
	for (const auto& Pair : SupplyRoadsByConverter)
	{
		ALogisticsPipeline* Pipeline = Cast<ALogisticsPipeline>(Pair.Value.Get());
		ABuildingBase* Converter = Pair.Key.Get();
		if (!Pipeline)
		{
			continue;
		}
		ABuildingBase* Source = Pipeline->SourceBase.Get();

		Arrived.Reset();
		Pipeline->TakeArrivedPackets(Arrived);
		for (const FPipelinePacket& Packet : Arrived)
		{
			float Left = Packet.Amount;
			if (IsBaseAlive(Converter) && Converter->IsConverter() && Converter->bHasConversion && Converter->ConversionInput == Packet.Type)
			{
				Left -= Converter->ReceiveConversionInput(Packet.Type, Left);
			}
			// Switched or full in the meantime: back to the source (a CollectAndStore source credits its team).
			if (Left > 0.f && IsBaseAlive(Source))
			{
				Source->ReceiveResource(Packet.Type, Left, Pipeline->TeamId, /*bForce=*/true);
			}
		}

		if (!IsBaseAlive(Source) || !IsBaseAlive(Converter) || !Converter->bHasConversion || !Pipeline->CanLaunchPacket())
		{
			continue;
		}
		const EResourceType Type = Converter->ConversionInput;
		const float MinSupply = FMath::Max(FMath::Min(GameMode->LogisticsMinPickupAmount, Pipeline->PacketAmount), 1.f);
		const float Amount = FMath::Min3(Converter->GetConversionInputSpace() - GetInboundSupply(Converter),
			GetSupplyAvailable(Source, Type, GameMode), Pipeline->PacketAmount);
		if (Amount < MinSupply)
		{
			continue;
		}

		float Taken = 0.f;
		if (Source->StoresLocally())
		{
			Taken = Source->TakeStoredResource(Type, Amount);
		}
		else
		{
			// CollectAndStore: straight from the team account.
			Taken = FMath::Min(Amount, GameMode->GetResource(Pipeline->TeamId, Type));
			if (Taken > 0.f)
			{
				GameMode->ModifyResource(Type, Pipeline->TeamId, -Taken);
				Source->PulseResourceArrival();
			}
		}
		Pipeline->LaunchPacket(Type, Taken);
	}
}

void ULogisticsSubsystem::TickDispatcher(AResourceGameMode* GameMode)
{
	UWorld* World = GetWorld();
	const double Now = World->GetTimeSeconds();
	const float Margin = GameMode->LogisticsEndMargin;

	// Forget the dead and the converted. Their claims go with them; cargo of a dead unit is lost.
	for (FLogisticsJob& Job : Jobs)
	{
		AUnitBase* Unit = Job.Unit.Get();
		if (Job.bLanded && IsUnitAlive(Unit) && !Unit->IsLogisticsUnit())
		{
			TakeOffUnit(Job, Unit);
		}
	}
	Jobs.RemoveAllSwap([](const FLogisticsJob& Job)
	{
		const AUnitBase* Unit = Job.Unit.Get();
		return !IsUnitAlive(Unit) || !Unit->IsLogisticsUnit();
	});

	for (FLogisticsJob& Job : Jobs)
	{
		AUnitBase* Unit = Job.Unit.Get();
		SyncCargoVisual(Unit, GetLoadingPreview(Job, Unit, Now));
		if (Unit->IsInsideTransport)
		{
			continue;
		}

		const FVector Location = Unit->GetMassActorLocation();
		const bool bUnitIdle = Unit->GetUnitState() == UnitData::Idle || Unit->GetUnitState() == UnitData::PatrolIdle;

		switch (Job.State)
		{
		case ELogisticsJobState::Paused:
		{
			if (Unit->LogisticsResumeDelay < 0.f)
			{
				break;
			}
			if (!bUnitIdle)
			{
				Job.IdleSince = -1.0;
				break;
			}
			if (Job.IdleSince < 0.0)
			{
				Job.IdleSince = Now;
			}
			if (Now - Job.IdleSince >= Unit->LogisticsResumeDelay)
			{
				SetJobState(Job, ELogisticsJobState::Idle, Now);
			}
			break;
		}

		case ELogisticsJobState::ToPickup:
		case ELogisticsJobState::ToDropoff:
		case ELogisticsJobState::Returning:
		{
			const bool bPickup = Job.State == ELogisticsJobState::ToPickup;
			ABuildingBase* Target = Job.TargetBase.Get();
			bool bTargetValid = false;
			if (Job.State == ELogisticsJobState::Returning)
			{
				bTargetValid = CanTakeReturn(Target);
			}
			else if (Job.Kind == ELogisticsJobKind::Supply)
			{
				bTargetValid = IsSupplyStillWanted(Job) && IsBaseAlive(Target)
					&& (bPickup ? Target->SuppliesConverters() : Target == Job.Converter.Get());
			}
			else
			{
				bTargetValid = IsBaseAlive(Target) && (bPickup ? Target->StoresLocally() : Target->CreditsOnReceive());
			}
			if (!bTargetValid)
			{
				ReleaseReservation(Job);
				if (Job.Kind != ELogisticsJobKind::Haul && Unit->GetLogisticsCargoTotal() > 0.f)
				{
					// Supply nobody wants any more, or the base to return to died: take it back (elsewhere).
					if (Job.State == ELogisticsJobState::Returning)
					{
						Job.PickupBase = nullptr;
					}
					if (!StartReturn(Job, Now, Margin))
					{
						SetJobState(Job, ELogisticsJobState::Idle, Now);
					}
					break;
				}
				if (Unit->GetLogisticsCargoTotal() <= 0.f)
				{
					ResetJobKind(Job);
				}
				SetJobState(Job, ELogisticsJobState::Idle, Now);
				break;
			}

			if (WasOverridden(Job))
			{
				ReleaseReservation(Job);
				SetJobState(Job, ELogisticsJobState::Paused, Now);
				break;
			}

			if (HasArrived(Job, Location))
			{
				SetJobState(Job, bPickup ? ELogisticsJobState::Loading : ELogisticsJobState::Unloading, Now);
				// Stand still while loading - an arrival a little short of the point would otherwise
				// keep the unit creeping on.
				break;
			}

			const float Distance = FVector::Dist2D(Location, Job.IssuedTarget);
			if (Distance < Job.BestDistance - 50.f)
			{
				Job.BestDistance = Distance;
				Job.LastProgressTime = Now;
			}

			// Stopped short, or no progress for a while: send it again, give up after a few tries.
			const bool bStoppedShort = bUnitIdle && Now - Job.StateStartTime > 1.0;
			const bool bStuck = Now - Job.LastProgressTime > StuckSeconds;
			// Stuck counts too: a shuttle pushed around in a queue never stands still long enough for bStoppedShort.
			if ((bStoppedShort || bStuck) && Target && !LandsOnRoof(Unit, Target)
				&& FVector::Dist2D(Location, Target->GetActorLocation()) <= GetDockDistance(Target, Unit) + 250.f)
			{
				// Blocked right next to the base (by the building itself or another shuttle): close enough.
				SetJobState(Job, bPickup ? ELogisticsJobState::Loading : ELogisticsJobState::Unloading, Now);
				break;
			}
			if (bStoppedShort || bStuck)
			{
				if (++Job.Retries > MaxMoveRetries)
				{
					ReleaseReservation(Job);
					Job.NextAssignTime = Now + 5.0;
					SetJobState(Job, ELogisticsJobState::Idle, Now);
					break;
				}
				const int32 Retries = Job.Retries;
				IssueMove(Job, Job.IssuedTarget);
				Job.Retries = Retries;
				Job.StateStartTime = Now;
			}
			break;
		}

		case ELogisticsJobState::Loading:
		case ELogisticsJobState::Unloading:
		{
			// Ordered away mid-load: the player wants the unit for something else.
			if (WasOverridden(Job))
			{
				ReleaseReservation(Job);
				SetJobState(Job, ELogisticsJobState::Paused, Now);
				break;
			}
			const float StandTime = Job.bLanded ? FMath::Max(Unit->LogisticsLoadTime, Unit->LogisticsLandingTime) : Unit->LogisticsLoadTime;
			if (Now - Job.StateStartTime < StandTime)
			{
				break;
			}
			if (Job.State == ELogisticsJobState::Loading)
			{
				if (Job.Kind == ELogisticsJobKind::Supply)
				{
					DoLoadSupply(Job, Now);
				}
				else
				{
					DoLoad(Job, Now);
				}
			}
			else if (Job.Kind == ELogisticsJobKind::Supply)
			{
				DoUnloadSupply(Job, Now);
			}
			else if (Job.Kind == ELogisticsJobKind::Return)
			{
				DoUnloadReturn(Job, Now);
			}
			else
			{
				DoUnload(Job, Now);
			}
			break;
		}

		case ELogisticsJobState::Idle:
		default:
		{
			// Moving without an order of ours (or away from it): the player sent it somewhere. Assigning
			// a route now would silently overwrite that order - step back until it stands idle again.
			if (!bUnitIdle && !Job.bResumeRequested && (!Job.bHasIssuedTarget || WasOverridden(Job)))
			{
				SetJobState(Job, ELogisticsJobState::Paused, Now);
				break;
			}

			if (Now < Job.NextAssignTime)
			{
				break;
			}

			// Still carrying something (interrupted trip, sink died, conversion switched): finish that first.
			if (Unit->GetLogisticsCargoTotal() > 0.f)
			{
				Job.bResumeRequested = false;
				bool bStarted = false;
				if (Job.Kind == ELogisticsJobKind::Supply && IsSupplyStillWanted(Job))
				{
					bStarted = StartSupplyDelivery(Job, Now, Margin);
				}
				else if (Job.Kind != ELogisticsJobKind::Haul)
				{
					bStarted = StartReturn(Job, Now, Margin);
				}
				else
				{
					bStarted = StartDelivery(Job, Now, Margin);
				}
				if (!bStarted)
				{
					Job.NextAssignTime = Now + 2.0;
				}
				break;
			}

			const bool bCanFly = Job.bIsFlyer;
			ALogisticsRoad* BestRoad = nullptr;
			float BestScore = 0.f;
			float BestAvailable = 0.f;
			TArray<float> NeedWeights;
			GetResourceNeedWeights(GameMode, Unit->TeamId, NeedWeights);
			ABuildingBase* Preferred = Job.PreferredSource.Get();
			if (Preferred && (!IsBaseAlive(Preferred) || !RoadsBySource.Contains(Preferred)))
			{
				Job.PreferredSource = nullptr;
				Preferred = nullptr;
			}
			for (const auto& Pair : RoadsBySource)
			{
				ALogisticsRoad* Road = Pair.Value.Get();
				ABuildingBase* Source = Pair.Key.Get();
				if (!Road || !Road->UsesCarriers() || !IsBaseAlive(Source) || Road->TeamId != Unit->TeamId)
				{
					continue;
				}
				if (!Road->bHasGroundLane && !bCanFly)
				{
					continue;
				}

				const float Available = Source->GetStoredResourceTotal() - GetReservedAt(Source);
				// A full store is collected whatever the minimum says - otherwise a store that filled up
				// below the minimum would stay full for good and keep turning the workers away.
				const float Needed = Source->IsStorageFull() ? 1.f : FMath::Min(GameMode->LogisticsMinPickupAmount, Unit->LogisticsCapacity);
				if (Available < FMath::Max(Needed, 1.f))
				{
					continue;
				}

				// Most waiting, discounted by how far away it is - a nearly full store across the map
				// still beats an almost empty one next door, but not by an unlimited margin. Weighted by what
				// the team is short of, so the stocks stay even (LogisticsBalanceStrength).
				float Score = FMath::Min(Available, Unit->LogisticsCapacity) / (1.f + FVector::Dist2D(Location, Road->GetSourceEnd()) / 5000.f)
					* GetSourceNeedFactor(Source, NeedWeights);
				// The source the player sent this unit to wins whenever it has a load waiting.
				if (Source == Preferred)
				{
					Score += 1.0e6f;
				}
				if (Score > BestScore)
				{
					BestScore = Score;
					BestRoad = Road;
					BestAvailable = Available;
				}
			}

			// Converter supply: the same score, weighted, for what the Converter still has room for.
			ALogisticsRoad* BestSupplyRoad = nullptr;
			float BestSupplyScore = 0.f;
			float BestSupplyAmount = 0.f;
			const float SupplyWeight = FMath::Max(0.f, GameMode->LogisticsConverterSupplyPriority);
			const float MinSupply = FMath::Max(FMath::Min(GameMode->LogisticsMinPickupAmount, Unit->LogisticsCapacity), 1.f);
			for (const auto& Pair : SupplyRoadsByConverter)
			{
				ABuildingBase* Converter = Pair.Key.Get();
				ALogisticsRoad* Road = Pair.Value.Get();
				ABuildingBase* Source = Road ? Road->SourceBase.Get() : nullptr;
				if (!Road || !Road->UsesCarriers() || !IsBaseAlive(Converter) || !Converter->bHasConversion || !IsBaseAlive(Source) || Road->TeamId != Unit->TeamId)
				{
					continue;
				}
				if (!Road->bHasGroundLane && !bCanFly)
				{
					continue;
				}

				const float Needed = Converter->GetConversionInputSpace() - GetInboundSupply(Converter);
				const float Available = GetSupplyAvailable(Source, Converter->ConversionInput, GameMode);
				const float Amount = FMath::Min3(Needed, Available, Unit->LogisticsCapacity);
				if (Amount < MinSupply)
				{
					continue;
				}

				const float Score = SupplyWeight * Amount / (1.f + FVector::Dist2D(Location, Road->GetSourceEnd()) / 5000.f);
				if (Score > BestSupplyScore)
				{
					BestSupplyScore = Score;
					BestSupplyRoad = Road;
					BestSupplyAmount = Amount;
				}
			}

			if (BestSupplyRoad && BestSupplyScore > BestScore)
			{
				ABuildingBase* Converter = BestSupplyRoad->SinkBase.Get();
				ResetJobKind(Job);
				Job.bResumeRequested = false;
				Job.Kind = ELogisticsJobKind::Supply;
				Job.CargoType = Converter->ConversionInput;
				Job.Converter = Converter;
				Job.PickupBase = BestSupplyRoad->SourceBase.Get();
				Job.Road = BestSupplyRoad;
				Job.TargetBase = BestSupplyRoad->SourceBase.Get();
				Job.ReservedAmount = BestSupplyAmount;
				SetJobState(Job, ELogisticsJobState::ToPickup, Now);
				if (!IssueMove(Job, GetDockPoint(BestSupplyRoad->SourceBase.Get(), Unit, BestSupplyRoad->GetSourceEnd())))
				{
					ReleaseReservation(Job);
					ResetJobKind(Job);
					Job.NextAssignTime = Now + 2.0;
					SetJobState(Job, ELogisticsJobState::Idle, Now);
				}
				break;
			}

			if (!BestRoad)
			{
				Job.NextAssignTime = Now + 1.0;
				break;
			}

			ResetJobKind(Job);
			Job.bResumeRequested = false;
			Job.Road = BestRoad;
			Job.TargetBase = BestRoad->SourceBase;
			Job.ReservedAmount = FMath::Min(BestAvailable, Unit->LogisticsCapacity);
			SetJobState(Job, ELogisticsJobState::ToPickup, Now);
			if (!IssueMove(Job, GetDockPoint(BestRoad->SourceBase.Get(), Unit, BestRoad->GetSourceEnd())))
			{
				ReleaseReservation(Job);
				Job.NextAssignTime = Now + 2.0;
				SetJobState(Job, ELogisticsJobState::Idle, Now);
			}
			break;
		}
		}
	}
}

// ---------------------------------------------------------------------------------------------
// Debug
// ---------------------------------------------------------------------------------------------

void ULogisticsSubsystem::DrawDebug(AResourceGameMode* GameMode) const
{
	UWorld* World = GetWorld();
	for (const auto& Pair : RoadsBySource)
	{
		const ALogisticsRoad* Road = Pair.Value.Get();
		const ABuildingBase* Source = Pair.Key.Get();
		if (!Road || !Source)
		{
			continue;
		}
		for (int32 i = 1; i < Road->GroundPoints.Num(); ++i)
		{
			DrawDebugLine(World, Road->GroundPoints[i - 1] + FVector(0, 0, 40), Road->GroundPoints[i] + FVector(0, 0, 40),
				Road->bHasGroundLane ? FColor::Yellow : FColor::Cyan, false, -1.f, 0, 6.f);
		}
		DrawDebugString(World, Source->GetActorLocation() + FVector(0, 0, 500),
			FString::Printf(TEXT("Store %.0f%s (claimed %.0f)"), Source->GetStoredResourceTotal(),
				Source->StorageCapacity > 0.f ? *FString::Printf(TEXT("/%.0f"), Source->StorageCapacity) : TEXT(""),
				GetReservedAt(Source)),
			nullptr, FColor::Yellow, 0.f, true, 1.4f);
	}

	for (const auto& Pair : SupplyRoadsByConverter)
	{
		const ALogisticsRoad* Road = Pair.Value.Get();
		const ABuildingBase* Converter = Pair.Key.Get();
		if (!Road || !Converter)
		{
			continue;
		}
		for (int32 i = 1; i < Road->GroundPoints.Num(); ++i)
		{
			DrawDebugLine(World, Road->GroundPoints[i - 1] + FVector(0, 0, 60), Road->GroundPoints[i] + FVector(0, 0, 60),
				FColor::Magenta, false, -1.f, 0, 6.f);
		}
		DrawDebugString(World, Converter->GetActorLocation() + FVector(0, 0, 650),
			FString::Printf(TEXT("Input %.0f/%.0f (inbound %.0f) state %d"), Converter->ConversionInputStock,
				Converter->ConversionInputCapacity, GetInboundSupply(Converter), static_cast<int32>(Converter->ConversionState)),
			nullptr, FColor::Magenta, 0.f, true, 1.4f);
	}

	for (const FLogisticsJob& Job : Jobs)
	{
		const AUnitBase* Unit = Job.Unit.Get();
		if (!Unit)
		{
			continue;
		}
		DrawDebugString(World, Unit->GetMassActorLocation() + FVector(0, 0, 250),
			FString::Printf(TEXT("%s %.0f/%.0f"), JobStateName(Job.State), Unit->GetLogisticsCargoTotal(), Unit->LogisticsCapacity),
			nullptr, FColor::Green, 0.f, true, 1.2f);
		if (Job.bHasIssuedTarget)
		{
			DrawDebugLine(World, Unit->GetMassActorLocation(), Job.IssuedTarget, FColor::Green, false, -1.f, 0, 2.f);
		}
	}
}

void ULogisticsSubsystem::LogSummary() const
{
	int32 Counts[7] = {};
	int32 SupplyJobs = 0;
	float Cargo = 0.f;
	for (const FLogisticsJob& Job : Jobs)
	{
		Counts[FMath::Clamp(static_cast<int32>(Job.State), 0, 6)]++;
		SupplyJobs += Job.Kind == ELogisticsJobKind::Supply ? 1 : 0;
		if (Job.Unit.IsValid())
		{
			Cargo += Job.Unit->GetLogisticsCargoTotal();
		}
	}

	float Stored = 0.f;
	for (const auto& Pair : RoadsBySource)
	{
		if (const ABuildingBase* Source = Pair.Key.Get())
		{
			Stored += Source->GetStoredResourceTotal();
		}
	}

}
