// Copyright 2022 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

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

static TAutoConsoleVariable<int32> CVarLogisticsDebug(
	TEXT("RTS.Logistics.Debug"),
	0,
	TEXT("1 = draw roads, stored amounts and the job of every logistics unit (server world)."),
	ECVF_Default);
#include "LogisticsSubsystem_Internal.h"

TAutoConsoleVariable<int32> CVarLogisticsLog(
	TEXT("RTS.Logistics.Log"),
	0,
	TEXT("1 = log every job change of the logistics units and a summary every 5 s."),
	ECVF_Default);

// ---------------------------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------------------------

bool ULogisticsSubsystem::ShouldCreateSubsystem(UObject* Outer) const
{
	const UWorld* World = Cast<UWorld>(Outer);
	return World && (World->WorldType == EWorldType::Game || World->WorldType == EWorldType::PIE);
}

void ULogisticsSubsystem::Deinitialize()
{
	Jobs.Reset();
	RoadsBySource.Reset();
	SupplyRoadsByConverter.Reset();
	RouteCache.Reset();
	Super::Deinitialize();
}

TStatId ULogisticsSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(ULogisticsSubsystem, STATGROUP_Tickables);
}

bool ULogisticsSubsystem::IsTickable() const
{
	const UWorld* World = GetWorld();
	return World && World->GetNetMode() != NM_Client && World->HasBegunPlay();
}

void ULogisticsSubsystem::Tick(float DeltaTime)
{
	UWorld* World = GetWorld();
	AResourceGameMode* GameMode = World ? Cast<AResourceGameMode>(World->GetAuthGameMode()) : nullptr;
	if (!GameMode || !GameMode->bEnableLogistics)
	{
		// No roads on this map: placed buildings have nothing to be routed around.
		PendingObstacles.Reset();
		return;
	}

	const double Now = World->GetTimeSeconds();

	if (PendingObstacles.Num() > 0)
	{
		RerouteAroundObstacles(Now);
	}

	if (bRoadsDirty || Now - LastRoadRefresh >= GameMode->LogisticsRoadRefreshInterval)
	{
		bRoadsDirty = false;
		LastRoadRefresh = Now;
		RefreshRoads(GameMode);
	}

	// Units given the role in a Blueprint after BeginPlay, or loaded from a save, are found here.
	if (Now - LastDiscovery >= 3.0)
	{
		LastDiscovery = Now;
		DiscoverLogisticsUnits();
	}

	if (Now - LastDispatch >= GameMode->LogisticsTickInterval)
	{
		LastDispatch = Now;
		TickPipelines(GameMode);
		TickDispatcher(GameMode);
	}

	if (CVarLogisticsDebug.GetValueOnGameThread() > 0)
	{
		DrawDebug(GameMode);
	}

	if (CVarLogisticsLog.GetValueOnGameThread() > 0 && Now - LastSummary >= 5.0)
	{
		LastSummary = Now;
		LogSummary();
	}
}
