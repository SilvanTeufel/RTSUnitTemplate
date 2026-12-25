// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// ULogisticsSubsystem: supply/sink queries and reservations (split from LogisticsSubsystem.cpp, 22.12.2026 - no logic change).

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


ABuildingBase* ULogisticsSubsystem::FindNearestSink(int32 TeamId, const FVector& From) const
{
	ABuildingBase* Best = nullptr;
	float BestDistSq = TNumericLimits<float>::Max();
	for (TActorIterator<ABuildingBase> It(GetWorld()); It; ++It)
	{
		ABuildingBase* Base = *It;
		if (!IsBaseAlive(Base) || Base->TeamId != TeamId || !Base->CreditsOnReceive())
		{
			continue;
		}
		const float DistSq = FVector::DistSquared2D(Base->GetActorLocation(), From);
		if (DistSq < BestDistSq)
		{
			BestDistSq = DistSq;
			Best = Base;
		}
	}
	return Best;
}

float ULogisticsSubsystem::GetReservedAt(const ABuildingBase* Source) const
{
	float Reserved = 0.f;
	for (const FLogisticsJob& Job : Jobs)
	{
		if (Job.ReservedAmount > 0.f && Job.TargetBase.Get() == Source)
		{
			Reserved += Job.ReservedAmount;
		}
	}
	return Reserved;
}

float ULogisticsSubsystem::GetSupplyAvailable(const ABuildingBase* Source, EResourceType Type, const AResourceGameMode* GameMode) const
{
	if (!IsBaseAlive(Source) || !Source->SuppliesConverters() || Type == EResourceType::MAX)
	{
		return 0.f;
	}

	if (Source->StoresLocally())
	{
		// Every claim on this store counts, hauls included - they may well take this type.
		return FMath::Max(0.f, FMath::Min(Source->GetStoredResourceAmount(Type), Source->GetStoredResourceTotal() - GetReservedAt(Source)));
	}

	// CollectAndStore gives from the team account. That account is shared by every such base of the
	// team, so the claims on all of them count. A supply-like resource counts what is USED, not what
	// is there - it cannot be handed out.
	if (!GameMode || GameMode->IsSupplyLikeResource(Type))
	{
		return 0.f;
	}
	float Claimed = 0.f;
	for (const FLogisticsJob& Job : Jobs)
	{
		const ABuildingBase* Base = Job.TargetBase.Get();
		if (Job.Kind == ELogisticsJobKind::Supply && Job.ReservedAmount > 0.f && Job.CargoType == Type
			&& Base && Base->BaseType == EBaseType::CollectAndStore && Base->TeamId == Source->TeamId)
		{
			Claimed += Job.ReservedAmount;
		}
	}
	return FMath::Max(0.f, GameMode->GetResource(Source->TeamId, Type) - Claimed);
}

float ULogisticsSubsystem::GetInboundSupply(const ABuildingBase* Converter, const FLogisticsJob* Exclude) const
{
	float Inbound = 0.f;
	for (const FLogisticsJob& Job : Jobs)
	{
		if (&Job == Exclude || Job.Kind != ELogisticsJobKind::Supply || Job.Converter.Get() != Converter)
		{
			continue;
		}
		// Claimed while on the way to load, carried once loaded - never both at once.
		Inbound += Job.ReservedAmount + GetCargoOf(Job.Unit.Get(), Job.CargoType);
	}
	if (const ALogisticsPipeline* Pipeline = Cast<ALogisticsPipeline>(SupplyRoadsByConverter.FindRef(Converter).Get()))
	{
		Inbound += Pipeline->GetInFlightAmount();
	}
	return Inbound;
}

bool ULogisticsSubsystem::IsSupplyStillWanted(const FLogisticsJob& Job)
{
	const ABuildingBase* Converter = Job.Converter.Get();
	return IsBaseAlive(Converter) && Converter->IsConverter() && Converter->bHasConversion
		&& Converter->ConversionInput == Job.CargoType;
}

bool ULogisticsSubsystem::CanTakeReturn(const ABuildingBase* Base)
{
	return IsBaseAlive(Base) && Base->SuppliesConverters();
}

ABuildingBase* ULogisticsSubsystem::FindNearestReturnBase(int32 TeamId, const FVector& From) const
{
	ABuildingBase* Best = nullptr;
	float BestDistSq = TNumericLimits<float>::Max();
	for (TActorIterator<ABuildingBase> It(GetWorld()); It; ++It)
	{
		ABuildingBase* Base = *It;
		if (!CanTakeReturn(Base) || Base->TeamId != TeamId)
		{
			continue;
		}
		const float DistSq = FVector::DistSquared2D(Base->GetActorLocation(), From);
		if (DistSq < BestDistSq)
		{
			BestDistSq = DistSq;
			Best = Base;
		}
	}
	return Best;
}

void ULogisticsSubsystem::ResetJobKind(FLogisticsJob& Job)
{
	Job.Kind = ELogisticsJobKind::Haul;
	Job.CargoType = EResourceType::MAX;
	Job.PickupBase = nullptr;
	Job.Converter = nullptr;
}

ELogisticsJobState ULogisticsSubsystem::GetJobState(const AUnitBase* Unit) const
{
	for (const FLogisticsJob& Job : Jobs)
	{
		if (Job.Unit.Get() == Unit)
		{
			return Job.State;
		}
	}
	return ELogisticsJobState::Idle;
}
