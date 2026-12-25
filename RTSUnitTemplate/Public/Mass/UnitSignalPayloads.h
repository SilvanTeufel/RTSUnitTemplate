// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

// Part 3/10 of UnitMassTag.h (split 22.12.2026, content unchanged): signal payload structs.
// Include "Mass/UnitMassTag.h" to get everything; the parts include each other in their original order.

#include "Mass/UnitStateFragments.h"

struct FMassSightSignalPayload
{
	FMassEntityHandle TargetEntity;
	FMassEntityHandle DetectorEntity;
	FName            SignalName;

	// Constructor when you have both
	FMassSightSignalPayload(FMassEntityHandle InTarget, FMassEntityHandle InSource, FName InSignal)
		: TargetEntity(InTarget)
		, DetectorEntity(InSource)
		, SignalName(InSignal)
	{}
};

struct FMassSignalPayload
{
	FMassEntityHandle TargetEntity;
	FName SignalName; // Use FName for the signal identifier

	// Constructor using FName
	FMassSignalPayload(FMassEntityHandle InEntity, FName InSignalName)
		: TargetEntity(InEntity), SignalName(InSignalName)
	{}
};

struct FActorTransformUpdatePayload
{
	TWeakObjectPtr<AActor> ActorPtr;
	FTransform NewTransform;
	int32 InstanceIndex = INDEX_NONE;
	bool bUseSkeletal = true;

	FActorTransformUpdatePayload(AActor* InActor, const FTransform& InTransform, bool bInUseSkeletal, int32 InInstanceIndex = INDEX_NONE)
		: ActorPtr(InActor), NewTransform(InTransform), InstanceIndex(InInstanceIndex), bUseSkeletal(bInUseSkeletal)
	{}
};
