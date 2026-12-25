// Copyright 2023 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.


#include "GameModes/ResourceGameMode.h"
#include "Core/RTSLog.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "EngineUtils.h" // For TActorIterator
#include "Actors/WorkArea.h"
#include "Actors/WinLoseConfigActor.h"
#include "Actors/LogisticsRoad.h"
#include "Actors/ResourceClusterMarker.h"
#include "Procedural/FullProceduralMapComponent.h"
#include "Characters/Unit/BuildingBase.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "Controller/PlayerController/WidgetController.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "GameStates/ResourceGameState.h"
#include "Net/UnrealNetwork.h"
#include "Core/RTSSupplyMeasurement.h"
#include "GameFramework/PlayerStart.h"
#include "NavigationSystem.h"
#include "Engine/StaticMesh.h"
#include "NavigationData.h"
#include "Math/RandomStream.h"


#include "System/MapSwitchSubsystem.h"
#include "Engine/GameInstance.h"
#include "HAL/IConsoleManager.h"

/**
 * Turns on all CSV measurements (supply balance, ability diagnostics).
 *
 * Default 0: the game writes no measurement files any more. The call sites in the code
 * stay; the switch is read in RTSFileMeasurement::MeasurementActive().
 */
static TAutoConsoleVariable<int32> CVarRTS_CsvMeasurement(
	TEXT("rts.csv.messung"),
	0,
	TEXT("1 = CSV-Messungen nach Saved/ schreiben (SupplyBilanz, AbilityDiag). Vorgabe 0."),
	ECVF_Default);

AResourceGameMode::AResourceGameMode()
{
	ResourceDistanceMultiplier = 2.0f;
	AResourceGameState* RGState = GetGameState<AResourceGameState>();
	if (RGState)
	{
		RGState->SetTeamResources(TeamResources); 
	}
}

void AResourceGameMode::BeginPlay()
{
	Super::BeginPlay();

	// MEASUREMENT (25.09.2026): header line once per match. The file is appended to; without it
	// one could not tell where a match begins after the second start.
	RTSSupplyMeasurement::WriteHeader();
	// Initialize resources for the game
	InitializeResources(NumberOfTeams);
	GatherWorkAreas();
	// Every placed base, before any placed worker picks one. Bases otherwise register in their own
	// BeginPlay, and placed actors begin play in level order: a worker that came first only saw the
	// bases before it, and a worker standing next to a CollectOnly outpost was sent to the far main
	// base. AddUnique on both paths, so the later AddBaseToGroup does not duplicate an entry.
	GatherBases();
	AResourceGameState* RGState = GetGameState<AResourceGameState>();
	if (RGState)
	{
		RGState->SetTeamResources(TeamResources);
	}
	//AssignWorkAreasToWorkers();

	// Player teams: worker distribution follows the worker count (new ones onto Primary, dead ones out).
	if (bAutoWorkerDistribution && HasAuthority())
	{
		GetWorldTimerManager().SetTimer(WorkerDistributionTimer, this, &AResourceGameMode::ReconcileAllWorkerDistributions, 0.5f, true, 0.5f);
	}
}

void AResourceGameMode::StartPlay()
{
	if (HasAuthority())
	{
		// Full procedural map: terrain, navmesh and the moved main bases first - the resources go round the new bases.
		if (FullProcedural)
		{
			FullProcedural->PrepareMap();
		}
		if (ProceduralSettings.Procedural)
		{
			SpawnProceduralResources(false);
			if (ProceduralSettings.bGrowingResources && GrowingAreas.Num() > 0)
			{
				GetWorldTimerManager().SetTimer(GrowthTimer, this, &AResourceGameMode::GrowResources,
					FMath::Max(0.5f, ProceduralSettings.GrowthInterval), true);
			}
		}
		else if (TActorIterator<AResourceClusterMarker>(GetWorld()))
		{
			// Not procedural: the map's resource places stay, only the markers get their clusters.
			SpawnProceduralResources(true);
		}
	}
	Super::StartPlay();
}

void AResourceGameMode::CheckWinLoseConditionTimer()
{
	CheckWinLoseCondition(nullptr);
}

void AResourceGameMode::CheckWinLoseCondition(AUnitBase* DestroyedUnit)
{
	Super::CheckWinLoseCondition(DestroyedUnit);
}

void AResourceGameMode::GetLifetimeReplicatedProps(TArray< FLifetimeProperty >& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(AResourceGameMode, TeamResources);
	DOREPLIFETIME(AResourceGameMode, NumberOfTeams);
}

void AResourceGameMode::InitializeResources(int32 InNumberOfTeams)
{
	NumberOfTeams = InNumberOfTeams;
	TeamResources.Empty();

	AResourceGameState* RGState = GetGameState<AResourceGameState>();
	if (RGState)
	{
		RGState->IsSupplyLike.SetNumZeroed(static_cast<int32>(EResourceType::MAX));
	}

	for(int32 ResourceTypeIndex = 0; ResourceTypeIndex < static_cast<int32>(EResourceType::MAX); ++ResourceTypeIndex)
	{
		EResourceType ResourceType = static_cast<EResourceType>(ResourceTypeIndex);
		TeamResources.Add(FResourceArray(ResourceType, NumberOfTeams));

		if (RGState)
		{
			bool bIsSupply = SupplyLikeResources.Contains(ResourceType) ? SupplyLikeResources[ResourceType] : false;
			RGState->IsSupplyLike[ResourceTypeIndex] = bIsSupply;
		}
	}
}
void AResourceGameMode::GatherBases()
{
	for (TActorIterator<ABuildingBase> It(GetWorld()); It; ++It)
	{
		ABuildingBase* BuildingBase = *It;
		if (!BuildingBase) continue;

		if(BuildingBase->IsBase)
		{
			WorkAreaGroups.BaseAreas.AddUnique(BuildingBase);
		}
	}

}

void AResourceGameMode::AddBaseToGroup(ABuildingBase* BuildingBase)
{
	if(BuildingBase && BuildingBase->IsBase && BuildingBase->GetUnitState() != UnitData::Dead)
		WorkAreaGroups.BaseAreas.AddUnique(BuildingBase);
}

void AResourceGameMode::RemoveBaseFromGroup(ABuildingBase* BuildingBase)
{
		if(BuildingBase && BuildingBase->IsBase && BuildingBase->GetUnitState() == UnitData::Dead)
			WorkAreaGroups.BaseAreas.Remove(BuildingBase);
}

void AResourceGameMode::GatherWorkAreas()
{
	for (TActorIterator<AWorkArea> It(GetWorld()); It; ++It)
	{
		AWorkArea* WorkArea = *It;
		if (!WorkArea) continue;

		switch (WorkArea->Type)
		{
		case WorkAreaData::Primary:
			WorkAreaGroups.PrimaryAreas.Add(WorkArea);
			break;
		case WorkAreaData::Secondary:
			WorkAreaGroups.SecondaryAreas.Add(WorkArea);
			break;
		case WorkAreaData::Tertiary:
			WorkAreaGroups.TertiaryAreas.Add(WorkArea);
			break;
		case WorkAreaData::Rare:
			WorkAreaGroups.RareAreas.Add(WorkArea);
			break;
		case WorkAreaData::Epic:
			WorkAreaGroups.EpicAreas.Add(WorkArea);
			break;
		case WorkAreaData::Legendary:
			WorkAreaGroups.LegendaryAreas.Add(WorkArea);
			break;
		/*case WorkAreaData::Base:
			WorkAreaGroups.BaseAreas.Add(WorkArea);
			break;*/
		case WorkAreaData::BuildArea:
			WorkAreaGroups.BuildAreas.Add(WorkArea);
			break;
		default:
			// Handle any cases not explicitly covered
			break;
		}
	}
	
}

UClass* AResourceGameMode::GetLogisticsRoadClass(int32 TeamId) const
{
	for (const FTeamLogisticsSettings& Settings : TeamLogisticsSettings)
	{
		if (Settings.TeamId == TeamId && Settings.RoadClass)
		{
			return Settings.RoadClass.Get();
		}
	}
	return LogisticsRoadClass ? LogisticsRoadClass.Get() : ALogisticsRoad::StaticClass();
}

UClass* AResourceGameMode::GetLogisticsRoadClassFor(const ABuildingBase* Source, const ABuildingBase* Sink) const
{
	const int32 TeamId = Source ? Source->TeamId : (Sink ? Sink->TeamId : -1);
	for (const FTeamLogisticsSettings& Settings : TeamLogisticsSettings)
	{
		if (Settings.TeamId == TeamId && Settings.RoadClass)
		{
			return Settings.RoadClass.Get();
		}
	}
	// The faction's own choice. Only BP_GameModeBase_1_AH named the Xeno team, so in every other level the Xeno
	// were given the carrier roads of the default - and those are hidden from the other teams.
	if (Source && Source->LogisticsRoadClass)
	{
		return Source->LogisticsRoadClass.Get();
	}
	if (Sink && Sink->LogisticsRoadClass)
	{
		return Sink->LogisticsRoadClass.Get();
	}
	return LogisticsRoadClass ? LogisticsRoadClass.Get() : ALogisticsRoad::StaticClass();
}
