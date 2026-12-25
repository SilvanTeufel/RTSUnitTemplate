// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

// File-local helpers and console variables of ULogisticsSubsystem, shared by its split .cpp files (22.12.2026, moved unchanged;
// static functions -> inline, shared variables -> one definition in LogisticsSubsystem.cpp + extern here).
// Private header: include it after the headers the including .cpp already pulls in.

extern TAutoConsoleVariable<int32> CVarLogisticsLog;

namespace LogisticsSubsystemDetail {}
using namespace LogisticsSubsystemDetail;


namespace LogisticsSubsystemDetail
{
	inline const TCHAR* JobStateName(ELogisticsJobState State)
	{
		switch (State)
		{
		case ELogisticsJobState::Idle:      return TEXT("Idle");
		case ELogisticsJobState::ToPickup:  return TEXT("ToPickup");
		case ELogisticsJobState::Loading:   return TEXT("Loading");
		case ELogisticsJobState::ToDropoff: return TEXT("ToDropoff");
		case ELogisticsJobState::Unloading: return TEXT("Unloading");
		case ELogisticsJobState::Paused:    return TEXT("Paused");
		case ELogisticsJobState::Returning: return TEXT("Returning");
		}
		return TEXT("?");
	}

	constexpr int32 NumResourceTypes = static_cast<int32>(EResourceType::MAX);

	/** Units that stopped short re-plan this often before the job is dropped. */
	constexpr int32 MaxMoveRetries = 4;

	/** No progress towards the target for this long counts as stuck - re-issue the move. */
	constexpr double StuckSeconds = 12.0;

	inline float GetEndMargin(const UWorld* World)
	{
		const AResourceGameMode* GameMode = World ? Cast<AResourceGameMode>(World->GetAuthGameMode()) : nullptr;
		return GameMode ? GameMode->LogisticsEndMargin : 250.f;
	}

	/** Shows the cargo like a worker's resource: CarryingResourceType = the type it carries most of (MAX = empty).
	 *  Clients follow through OnRep; on a listen server / standalone the visual is updated here directly. */
	inline void SyncCargoVisual(AUnitBase* Unit, EResourceType Preview = EResourceType::MAX)
	{
		EResourceType Carried = EResourceType::MAX;
		float Most = 0.f;
		for (int32 i = 0; i < Unit->LogisticsCargo.Num(); ++i)
		{
			if (Unit->LogisticsCargo[i] > Most)
			{
				Most = Unit->LogisticsCargo[i];
				Carried = static_cast<EResourceType>(i);
			}
		}
		// Nothing on board yet, but the unit is loading: show the container already, so it does not pop up
		// only when the unit drives / flies off.
		if (Carried == EResourceType::MAX)
		{
			Carried = Preview;
		}
		if (Unit->CarryingResourceType != Carried)
		{
			Unit->CarryingResourceType = Carried;
			Unit->OnRep_CarryingResourceType();
			Unit->ForceNetUpdate();
		}
	}

	/** The type that is about to be loaded, while the unit stands at the pickup. MAX = show nothing.
	 *  Ground units show it on arrival; flyers once they have (nearly) touched down. */
	inline EResourceType GetLoadingPreview(const FLogisticsJob& Job, const AUnitBase* Unit, double Now)
	{
		if (Job.State != ELogisticsJobState::Loading || !Unit)
		{
			return EResourceType::MAX;
		}
		if (Job.bLanded && Now - Job.StateStartTime < Unit->LogisticsLandingTime * 0.7f)
		{
			return EResourceType::MAX;
		}
		if (Job.Kind == ELogisticsJobKind::Supply)
		{
			return Job.CargoType;
		}
		const ABuildingBase* Source = Job.TargetBase.Get();
		if (!Source)
		{
			return EResourceType::MAX;
		}
		EResourceType Best = EResourceType::MAX;
		float Most = 0.f;
		for (int32 i = 0; i < static_cast<int32>(EResourceType::MAX); ++i)
		{
			const float Stored = Source->GetStoredResourceAmount(static_cast<EResourceType>(i));
			if (Stored > Most)
			{
				Most = Stored;
				Best = static_cast<EResourceType>(i);
			}
		}
		return Best;
	}

	inline float GetCargoOf(const AUnitBase* Unit, EResourceType Type)
	{
		const int32 Index = static_cast<int32>(Type);
		return Unit && Unit->LogisticsCargo.IsValidIndex(Index) ? Unit->LogisticsCargo[Index] : 0.f;
	}
}
