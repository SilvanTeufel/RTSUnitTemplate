// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Core/RTSFileMeasurement.h"
#include "Engine/World.h"

// LOG SUPPLY BOOKINGS WITHOUT GAPS (25.09.2026).
//
// Reason: consumption ("Rare") was 0 at match end although units were alive - so
// more is being returned somewhere than taken. Two explanations from pure source reading
// already did not hold; therefore EVERY booking is now logged instead of guessing further.
//
// Written via RTSFileMeasurement, not UE_LOG: in Shipping UE_LOG is
// compiled away, and that is exactly where the user plays.
//
// The line is deliberately CSV: the balance can thus be summed per source, and the
// difference between "source X takes too little" and "source Y gives too much" shows immediately.
namespace RTSSupplyMeasurement
{
	/**
	 * Name of the place that is currently booking.
	 *
	 * ModifyResource does not know its caller, and extending the signature is not possible: it is
	 * a UFUNCTION called from the Blueprints. Therefore every known
	 * C++ place sets the name beforehand via FQuelle; whatever books without a setter comes from Blueprint.
	 */
	inline FString& CurrentSource()
	{
		static FString SupplySource(TEXT("Blueprint"));
		return SupplySource;
	}

	/** Sets the source for the duration of a block and then restores the previous one. */
	struct FSource
	{
		explicit FSource(const TCHAR* New)
		{
			PreviousEntry = CurrentSource();
			CurrentSource() = New;
		}
		~FSource()
		{
			CurrentSource() = PreviousEntry;
		}

	private:
		FString PreviousEntry;
	};

	/**
	 * Extra text that the currently booking place appends to its line.
	 *
	 * Same design as FQuelle and for the same reason: the booking lands only several
	 * call levels deeper in ModifyResourceCCost, and its signature is a UFUNCTION.
	 */
	inline FString& CurrentDetail()
	{
		static FString Detail;
		return Detail;
	}

	struct FDetail
	{
		explicit FDetail(const TCHAR* New)
		{
			PreviousState = CurrentDetail();
			CurrentDetail() = New;
		}
		~FDetail()
		{
			CurrentDetail() = PreviousState;
		}

	private:
		FString PreviousState;
	};

	inline const TCHAR* TypName(int32 ResourceTypeAsCount)
	{
		switch (ResourceTypeAsCount)
		{
		case 0:  return TEXT("Primary");
		case 1:  return TEXT("Secondary");
		case 2:  return TEXT("Tertiary");
		case 3:  return TEXT("Rare");
		case 4:  return TEXT("Epic");
		case 5:  return TEXT("Legendary");
		default: return TEXT("?");
		}
	}

	/**
	 * Record one booking.
	 *
	 * Vorgang is the kind of booking (cost, refund, cap), Betrag is what the source
	 * passed in - before/after show what actually arrived. If the two differ,
	 * the floor at 0 kicked in, and that is the actual measured value.
	 */
	inline void Book(const UWorld* WorldPtr, const TCHAR* Operation, int32 TeamId, int32 TypAsCount,
	                  float Amount, float ConsumptionBefore, float ConsumptionAfter, float Maximum,
	                  const FString& Detail = FString())
	{
		const float Time = WorldPtr ? WorldPtr->GetTimeSeconds() : -1.f;

		// Merge the detail of the booking place and the detail of the caller - both are
		// usually empty, and if not, they belong in the same column.
		FString TotalDetail = Detail;
		if (!CurrentDetail().IsEmpty())
		{
			TotalDetail = TotalDetail.IsEmpty()
				? CurrentDetail()
				: TotalDetail + TEXT(" ") + CurrentDetail();
		}

		RTSFileMeasurement::Write(TEXT("SupplyBilanz.csv"),
			FString::Printf(TEXT("%.2f;%s;%s;%d;%s;%.0f;%.0f;%.0f;%.0f;%s"),
				Time, *CurrentSource(), Operation, TeamId, TypName(TypAsCount),
				Amount, ConsumptionBefore, ConsumptionAfter, Maximum, *TotalDetail));
	}

	/** Header line once per match, so the columns are readable without looking them up. */
	inline void WriteHeader()
	{
		RTSFileMeasurement::Write(TEXT("SupplyBilanz.csv"),
			TEXT("Zeit;Quelle;Vorgang;Team;Typ;Betrag;VerbrauchVorher;VerbrauchNachher;Maximum;Detail"));
	}
}
