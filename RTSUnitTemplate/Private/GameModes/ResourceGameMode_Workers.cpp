// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AResourceGameMode: worker distribution (split from ResourceGameMode.cpp, 22.12.2026 - no logic change).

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


void AResourceGameMode::AddMaxWorkersForResourceType(int TeamId, EResourceType ResourceType, float Amount)
{
	TArray<AActor*> TempActors;
	UGameplayStatics::GetAllActorsOfClass(GetWorld(), AWorkingUnitBase::StaticClass(), TempActors);
	
	// Correctly use GetWorld()->GetAllActorsOfClass
	int32 TeamWorkerCount = 0;
	for (AActor* MyActor : TempActors)
	{
		AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(MyActor);
		if (Worker && Worker->IsWorker && Worker->TeamId == TeamId)
		{
			{
				TeamWorkerCount++;
			}
		}
	}

	const int CurrentMaxWorkerCount = GetMaxWorkersForResourceType(TeamId, EResourceType::Primary) +
										GetMaxWorkersForResourceType(TeamId, EResourceType::Secondary) +
											GetMaxWorkersForResourceType(TeamId, EResourceType::Tertiary) +
												GetMaxWorkersForResourceType(TeamId, EResourceType::Rare) +
													GetMaxWorkersForResourceType(TeamId, EResourceType::Epic) +
														GetMaxWorkersForResourceType(TeamId, EResourceType::Legendary);
	
	// Check if the total worker count matches and amount is positive
	if ((CurrentMaxWorkerCount >= TeamWorkerCount && Amount >= 0) || (GetMaxWorkersForResourceType(TeamId, ResourceType) == 0 && Amount <= 0))
	{
		return; // Exit without modifying the worker count
	}
	
	for (FResourceArray& ResourceArray : TeamResources)
	{
		if (ResourceArray.ResourceType == ResourceType)
		{
			if (TeamId >= 0 && TeamId < ResourceArray.MaxWorkers.Num())
			{
				ResourceArray.MaxWorkers[TeamId] += Amount;
				break; // Exit once the correct resource type is modified
			}
		}
	}

	AResourceGameState* RGState = GetGameState<AResourceGameState>();
	if (RGState)
	{
		RGState->SetTeamResources(TeamResources);
	}
}

int32 AResourceGameMode::CountTeamWorkers(int TeamId) const
{
	int32 Count = 0;
	for (TActorIterator<AWorkingUnitBase> It(GetWorld()); It; ++It)
	{
		const AWorkingUnitBase* Worker = *It;
		if (IsValid(Worker) && Worker->IsWorker && Worker->TeamId == TeamId && Worker->GetUnitState() != UnitData::Dead)
		{
			++Count;
		}
	}
	return Count;
}

int32 AResourceGameMode::GetTotalMaxWorkers(int TeamId) const
{
	int32 Sum = 0;
	for (const FResourceArray& ResourceArray : TeamResources)
	{
		if (ResourceArray.MaxWorkers.IsValidIndex(TeamId))
		{
			Sum += FMath::Max(0, ResourceArray.MaxWorkers[TeamId]);
		}
	}
	return Sum;
}

bool AResourceGameMode::SetMaxWorkersRaw(int TeamId, EResourceType ResourceType, int32 Value)
{
	for (FResourceArray& ResourceArray : TeamResources)
	{
		if (ResourceArray.ResourceType == ResourceType && ResourceArray.MaxWorkers.IsValidIndex(TeamId))
		{
			ResourceArray.MaxWorkers[TeamId] = FMath::Max(0, Value);
			return true;
		}
	}
	return false;
}

bool AResourceGameMode::IsHumanPlayerTeam(int TeamId) const
{
	if (TeamId <= 0)
	{
		return false;
	}
	for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
	{
		const AWidgetController* PC = Cast<AWidgetController>(It->Get());
		// bIsAi: the AI's own camera controller (it sets its distribution itself). Player != null: a local
		// player or a client connection - an AI-driven controller has none.
		if (PC && !PC->bIsAi && PC->Player && PC->SelectableTeamId == TeamId && !PC->IsSpectatorController())
		{
			return true;
		}
	}
	return false;
}

void AResourceGameMode::ReconcileWorkerDistribution(int TeamId)
{
	if (!bAutoWorkerDistribution || !HasAuthority() || !IsHumanPlayerTeam(TeamId))
	{
		return;
	}
	const int32 Workers = CountTeamWorkers(TeamId);
	int32 Sum = GetTotalMaxWorkers(TeamId);
	int32& LastCount = DistributionWorkerCount.FindOrAdd(TeamId, 0);
	bool bChanged = false;

	// CurrentWorkers from the real assignments. The +1/-1 bookkeeping drifts (measured: 9 on Primary with
	// 6 workers right after the start) - and the quota check reads it: a phantom-full Primary sent the
	// workers that fill it off to the nearest free place of any type.
	{
		TMap<EResourceType, int32> Real;
		for (TActorIterator<AWorkingUnitBase> It(GetWorld()); It; ++It)
		{
			const AWorkingUnitBase* Worker = *It;
			if (IsValid(Worker) && Worker->TeamId == TeamId && IsValid(Worker->ResourcePlace) && Worker->GetUnitState() != UnitData::Dead)
			{
				Real.FindOrAdd(ConvertToResourceType(Worker->ResourcePlace->Type))++;
			}
		}
		for (FResourceArray& ResourceArray : TeamResources)
		{
			const int32* Found = Real.Find(ResourceArray.ResourceType);
			const int32 Value = Found ? *Found : 0;
			if (ResourceArray.CurrentWorkers.IsValidIndex(TeamId) && ResourceArray.CurrentWorkers[TeamId] != Value)
			{
				ResourceArray.CurrentWorkers[TeamId] = Value;
				bChanged = true;
			}
		}
	}

	// New workers (and at the start: all of them) onto Primary - never beyond the worker count.
	if (Workers > LastCount && Sum < Workers)
	{
		const int32 Add = FMath::Min(Workers - LastCount, Workers - Sum);
		bChanged |= SetMaxWorkersRaw(TeamId, EResourceType::Primary, GetMaxWorkersForResourceType(TeamId, EResourceType::Primary) + Add);
		Sum += Add;
	}

	// Fewer workers than assigned (died, turned into something else): take from the type with the most.
	while (Sum > Workers)
	{
		EResourceType Most = EResourceType::MAX;
		int32 MostCount = 0;
		for (const FResourceArray& ResourceArray : TeamResources)
		{
			if (ResourceArray.MaxWorkers.IsValidIndex(TeamId) && ResourceArray.MaxWorkers[TeamId] > MostCount)
			{
				MostCount = ResourceArray.MaxWorkers[TeamId];
				Most = ResourceArray.ResourceType;
			}
		}
		if (Most == EResourceType::MAX)
		{
			break;
		}
		SetMaxWorkersRaw(TeamId, Most, MostCount - 1);
		--Sum;
		bChanged = true;
	}
	LastCount = Workers;

	if (bChanged)
	{
		if (AResourceGameState* RGState = GetGameState<AResourceGameState>())
		{
			RGState->SetTeamResources(TeamResources);
		}
	}
}

void AResourceGameMode::ReconcileAllWorkerDistributions()
{
	TSet<int32> Teams;
	for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
	{
		if (const AWidgetController* PC = Cast<AWidgetController>(It->Get()))
		{
			if (PC->SelectableTeamId > 0)
			{
				Teams.Add(PC->SelectableTeamId);
			}
		}
	}
	for (const int32 TeamId : Teams)
	{
		ReconcileWorkerDistribution(TeamId);
	}
}

void AResourceGameMode::ShiftWorkerToResourceType(int TeamId, EResourceType ResourceType)
{
	ReconcileWorkerDistribution(TeamId);
	const int32 Workers = CountTeamWorkers(TeamId);
	const int32 Sum = GetTotalMaxWorkers(TeamId);
	const int32 Current = GetMaxWorkersForResourceType(TeamId, ResourceType);
	if (Current >= Workers)
	{
		return;   // every worker is on this type already
	}
	if (Sum >= Workers)
	{
		// All assigned: one from the other type with the most.
		EResourceType Donor = EResourceType::MAX;
		int32 DonorCount = 0;
		for (const FResourceArray& ResourceArray : TeamResources)
		{
			if (ResourceArray.ResourceType != ResourceType && ResourceArray.MaxWorkers.IsValidIndex(TeamId)
				&& ResourceArray.MaxWorkers[TeamId] > DonorCount)
			{
				DonorCount = ResourceArray.MaxWorkers[TeamId];
				Donor = ResourceArray.ResourceType;
			}
		}
		if (Donor == EResourceType::MAX)
		{
			return;
		}
		SetMaxWorkersRaw(TeamId, Donor, DonorCount - 1);
	}
	SetMaxWorkersRaw(TeamId, ResourceType, Current + 1);

	if (AResourceGameState* RGState = GetGameState<AResourceGameState>())
	{
		RGState->SetTeamResources(TeamResources);
	}
}

void AResourceGameMode::SetCurrentWorkersForResourceType(int TeamId, EResourceType ResourceType, float Amount)
{

	if(GetCurrentWorkersForResourceType(TeamId, ResourceType) == 0 && Amount <= 0) return;
	
	for (FResourceArray& ResourceArray : TeamResources)
	{
		if (ResourceArray.ResourceType == ResourceType)
		{
			if (TeamId >= 0 && TeamId < ResourceArray.CurrentWorkers.Num())
			{
				ResourceArray.CurrentWorkers[TeamId] = Amount;
				break; // Exit once the correct resource type is modified
			}
		}
	}

	AResourceGameState* RGState = GetGameState<AResourceGameState>();
	if (RGState)
	{
		RGState->SetTeamResources(TeamResources);
	}
}

void AResourceGameMode::SetAllCurrentWorkers(int TeamId)
{
	TArray<AActor*> TempActors;
	UGameplayStatics::GetAllActorsOfClass(GetWorld(), AWorkingUnitBase::StaticClass(), TempActors);
	
	TMap<EResourceType, int32> WorkerCountPerType;

	// Seed every type with 0. Without this the loop below only writes types that still have workers, so a
	// type whose last worker died or went off to build kept its old number and the HUD showed a phantom
	// "1/3" for the rest of the match.
	for (int32 TypeIndex = 0; TypeIndex < static_cast<int32>(EResourceType::MAX); ++TypeIndex)
	{
		WorkerCountPerType.Add(static_cast<EResourceType>(TypeIndex), 0);
	}

	for (AActor* MyActor : TempActors)
	{
		AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(MyActor);
		if (Worker && Worker->ResourcePlace && Worker->TeamId == TeamId)
		{
			// Cast the Controller property to AWorkingUnitController
				EResourceType ResourceType = ConvertToResourceType(Worker->ResourcePlace->Type);
				// SAVE WORKERCOUNT DEPENDING ON RESOURCETYPE
				WorkerCountPerType.FindOrAdd(ResourceType)++;
		}
	}
	// Setting current workers for each resource type
	for (const auto& Pair : WorkerCountPerType)
	{
		SetCurrentWorkersForResourceType(TeamId, Pair.Key, Pair.Value);
	}
}

void AResourceGameMode::AddCurrentWorkersForResourceType(int TeamId, EResourceType ResourceType, float Amount)
{

	if(GetCurrentWorkersForResourceType(TeamId, ResourceType) == 0 && Amount <= 0) return;
	
	for (FResourceArray& ResourceArray : TeamResources)
	{
		if (ResourceArray.ResourceType == ResourceType)
		{
			if (TeamId >= 0 && TeamId < ResourceArray.CurrentWorkers.Num())
			{
				ResourceArray.CurrentWorkers[TeamId] += Amount;
				break; // Exit once the correct resource type is modified
			}
		}
	}

	AResourceGameState* RGState = GetGameState<AResourceGameState>();
	if (RGState)
	{
		RGState->SetTeamResources(TeamResources);
	}
}


int32 AResourceGameMode::GetCurrentWorkersForResourceType(int TeamId, EResourceType ResourceType) const
{
	for (const FResourceArray& ResourceArray : TeamResources)
	{
		if (ResourceArray.CurrentWorkers.IsValidIndex(TeamId) && ResourceArray.ResourceType == ResourceType)
		{
			return ResourceArray.CurrentWorkers[TeamId];
		}
	}
	return 0;
}


int32 AResourceGameMode::GetMaxWorkersForResourceType(int TeamId, EResourceType ResourceType) const
{
	// Assuming 'AttributeSet' is correctly instantiated and holds the current workers' information.
	// Make sure 'AttributeSet' is accessible in this context. It might be a member of this class or accessed through another object.
	for (const FResourceArray& ResourceArray : TeamResources)
	{
		if (ResourceArray.MaxWorkers.IsValidIndex(TeamId) && ResourceArray.ResourceType == ResourceType)
		{
			return ResourceArray.MaxWorkers[TeamId];
		}
	}
	return 0;
}

bool AResourceGameMode::IsWorkerDistributionSet(int TeamId) const
{
	// Check if any MaxWorkers value is greater than 0 for the given team
	for (const FResourceArray& ResourceArray : TeamResources)
	{
		if (ResourceArray.MaxWorkers.IsValidIndex(TeamId) && ResourceArray.MaxWorkers[TeamId] > 0)
		{
			return true;
		}
	}
	return false;
}
