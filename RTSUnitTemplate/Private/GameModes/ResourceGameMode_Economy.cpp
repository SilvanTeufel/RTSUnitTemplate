// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AResourceGameMode: resource economy (modify/afford) (split from ResourceGameMode.cpp, 22.12.2026 - no logic change).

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


// Adjusting the ModifyResource function to use the ResourceType within FResourceArray
void AResourceGameMode::ModifyResource_Implementation(EResourceType ResourceType, int32 TeamId, float Amount)
{
	for (FResourceArray& ResourceArray : TeamResources)
	{
		if (ResourceArray.ResourceType == ResourceType)
		{
			if (TeamId >= 0 && TeamId < ResourceArray.Resources.Num())
			{
				bool bIsSupply = SupplyLikeResources.Contains(ResourceType) ? SupplyLikeResources[ResourceType] : false;
				if (bIsSupply)
				{
					// A supply-like resource counts what is USED, so it can never be less than
					// nothing. Without this floor a refund that no charge matched showed up in the
					// UI as "-55/70". The clamp is the safety net, not the fix - it logs, so an
					// imbalance stays visible instead of being silently absorbed.
					const float Before = ResourceArray.Resources[TeamId];
					const float Wanted = Before - Amount; // Inverted logic for Supply
					ResourceArray.Resources[TeamId] = FMath::Max(0.f, Wanted);

					// MEASUREMENT (25.09.2026): log every supply booking. Negative amount =
					// pay, positive = give back. If Nachher differs from Wanted, the
					// floor at 0 kicked in - exactly that hides the imbalance in the game.
					RTSSupplyMeasurement::Book(GetWorld(), TEXT("ModifyResource"), TeamId,
						(int32)ResourceType, -Amount, Before, ResourceArray.Resources[TeamId],
						GetMaxResource(ResourceType, TeamId),
						Wanted < 0.f ? FString::Printf(TEXT("BODEN_GRIFF Wunsch=%.0f"), Wanted) : FString());
				}
				else
				{
					ResourceArray.Resources[TeamId] += Amount;
				}
				break; // Exit once the correct resource type is modified
			}
		}
	}

	AResourceGameState* RGState = GetGameState<AResourceGameState>();
	if (RGState)
	{
		RGState->SetTeamResources(TeamResources);
	}
	CheckWinLoseCondition();
}

void AResourceGameMode::ModifyMaxResource_Implementation(EResourceType ResourceType, int32 TeamId, float Amount)
{
	for (FResourceArray& ResourceArray : TeamResources)
	{
		if (ResourceArray.ResourceType == ResourceType)
		{
			if (ResourceArray.MaxResources.IsValidIndex(TeamId))
			{
				const float MaxBefore = ResourceArray.MaxResources[TeamId];
				ResourceArray.MaxResources[TeamId] = FMath::Clamp(MaxBefore + Amount, 0.0f, HighestMaxResource);

				// MEASUREMENT (25.09.2026): the CAP, not the consumption. Without this line one cannot
				// split "0/45" into whether the consumption fell or the cap rose.
				if (Amount != 0.f && IsSupplyLikeResource(ResourceType))
				{
					RTSSupplyMeasurement::Book(GetWorld(), TEXT("Deckel"), TeamId, (int32)ResourceType,
						Amount, ResourceArray.Resources.IsValidIndex(TeamId) ? ResourceArray.Resources[TeamId] : -1.f,
						ResourceArray.Resources.IsValidIndex(TeamId) ? ResourceArray.Resources[TeamId] : -1.f,
						ResourceArray.MaxResources[TeamId],
						FString::Printf(TEXT("MaxVorher=%.0f"), MaxBefore));
				}
				break;
			}
		}
	}

	AResourceGameState* RGState = GetGameState<AResourceGameState>();
	if (RGState)
	{
		RGState->SetTeamResources(TeamResources);
	}
}

void AResourceGameMode::IncreaseMaxResources(const FBuildingCost& CapacityIncrease, int32 TeamId)
{
	ModifyMaxResource(EResourceType::Primary, TeamId, (float)CapacityIncrease.PrimaryCost);
	ModifyMaxResource(EResourceType::Secondary, TeamId, (float)CapacityIncrease.SecondaryCost);
	ModifyMaxResource(EResourceType::Tertiary, TeamId, (float)CapacityIncrease.TertiaryCost);
	ModifyMaxResource(EResourceType::Rare, TeamId, (float)CapacityIncrease.RareCost);
	ModifyMaxResource(EResourceType::Epic, TeamId, (float)CapacityIncrease.EpicCost);
	ModifyMaxResource(EResourceType::Legendary, TeamId, (float)CapacityIncrease.LegendaryCost);
}

void AResourceGameMode::DecreaseMaxResources(const FBuildingCost& CapacityDecrease, int32 TeamId)
{
	ModifyMaxResource(EResourceType::Primary, TeamId, -(float)CapacityDecrease.PrimaryCost);
	ModifyMaxResource(EResourceType::Secondary, TeamId, -(float)CapacityDecrease.SecondaryCost);
	ModifyMaxResource(EResourceType::Tertiary, TeamId, -(float)CapacityDecrease.TertiaryCost);
	ModifyMaxResource(EResourceType::Rare, TeamId, -(float)CapacityDecrease.RareCost);
	ModifyMaxResource(EResourceType::Epic, TeamId, -(float)CapacityDecrease.EpicCost);
	ModifyMaxResource(EResourceType::Legendary, TeamId, -(float)CapacityDecrease.LegendaryCost);
}

bool AResourceGameMode::IsSupplyLikeResource(EResourceType ResourceType) const
{
	const bool* Found = SupplyLikeResources.Find(ResourceType);
	return Found ? *Found : false;
}

float AResourceGameMode::GetMaxResource(EResourceType ResourceType, int TeamId)
{
	for (const FResourceArray& ResourceArray : TeamResources)
	{
		if (ResourceArray.ResourceType == ResourceType)
		{
			if (ResourceArray.MaxResources.IsValidIndex(TeamId))
			{
				return ResourceArray.MaxResources[TeamId];
			}
		}
	}
	return 0.0f;
}

bool AResourceGameMode::CanAffordConstruction(const FBuildingCost& ConstructionCost, int32 TeamId) const
{

	if (TeamResources.Num() == 0 || TeamId < 0 || TeamId >= NumberOfTeams)
		return false;

	// Initialize a map to store the total costs for easy comparison
	TMap<EResourceType, int32> Costs;
	Costs.Add(EResourceType::Primary, ConstructionCost.PrimaryCost);
	Costs.Add(EResourceType::Secondary, ConstructionCost.SecondaryCost);
	Costs.Add(EResourceType::Tertiary, ConstructionCost.TertiaryCost);
	Costs.Add(EResourceType::Rare, ConstructionCost.RareCost);
	Costs.Add(EResourceType::Epic, ConstructionCost.EpicCost);
	Costs.Add(EResourceType::Legendary, ConstructionCost.LegendaryCost);

	// Verify resources for each type
	for (const FResourceArray& ResourceArray : TeamResources)
	{
		// Ensure TeamId is within bounds for the resource array
		if (!ResourceArray.Resources.IsValidIndex(TeamId))
		{
			return false; // This ensures we don't proceed with invalid TeamId
		}

		float ResourceAmount = ResourceArray.Resources[TeamId];

		// Check if the team has enough resources of the current type
		if (Costs.Contains(ResourceArray.ResourceType) && Costs[ResourceArray.ResourceType] > 0)
		{
			bool bIsSupply = SupplyLikeResources.FindRef(ResourceArray.ResourceType);
			if (bIsSupply)
			{
				if (ResourceAmount + Costs[ResourceArray.ResourceType] > ResourceArray.MaxResources[TeamId])
				{
					return false;
				}
			}
			else if (ResourceAmount < Costs[ResourceArray.ResourceType])
			{
				return false; // Not enough resources of this type
			}
		}
	}

	// If all costs are affordable
	return true;
}

bool AResourceGameMode::CanAffordResource(EResourceType ResourceType, float Amount, int32 TeamId) const
{
	if (TeamId < 0 || TeamId >= NumberOfTeams)
		return false;

	for (const FResourceArray& ResourceArray : TeamResources)
	{
		if (ResourceArray.ResourceType == ResourceType)
		{
			if (!ResourceArray.Resources.IsValidIndex(TeamId))
				return false;

			float ResourceAmount = ResourceArray.Resources[TeamId];
			bool bIsSupply = SupplyLikeResources.FindRef(ResourceType);

			if (bIsSupply)
			{
				// For supply-like resources, check if adding the amount exceeds max capacity
				return (ResourceAmount + Amount <= ResourceArray.MaxResources[TeamId]);
			}
			else
			{
				// For standard resources, check if the current amount is sufficient
				return (ResourceAmount >= Amount);
			}
		}
	}
	return false;
}

bool AResourceGameMode::CanAffordConstructionExtended(const FBuildingCost& ConstructionCost, int32 TeamId, TArray<EResourceType>& OutMissingResources) const
{
	OutMissingResources.Empty();

	if (TeamResources.Num() == 0 || TeamId < 0 || TeamId >= NumberOfTeams)
		return false;

	// Map the FBuildingCost members to EResourceType for easier iteration
	TMap<EResourceType, int32> Costs;
	Costs.Add(EResourceType::Primary, ConstructionCost.PrimaryCost);
	Costs.Add(EResourceType::Secondary, ConstructionCost.SecondaryCost);
	Costs.Add(EResourceType::Tertiary, ConstructionCost.TertiaryCost);
	Costs.Add(EResourceType::Rare, ConstructionCost.RareCost);
	Costs.Add(EResourceType::Epic, ConstructionCost.EpicCost);
	Costs.Add(EResourceType::Legendary, ConstructionCost.LegendaryCost);

	for (const FResourceArray& ResourceArray : TeamResources)
	{
		if (!ResourceArray.Resources.IsValidIndex(TeamId))
			continue;

		float ResourceAmount = ResourceArray.Resources[TeamId];
		EResourceType RType = ResourceArray.ResourceType;

		if (Costs.Contains(RType) && Costs[RType] > 0)
		{
			bool bIsSupply = SupplyLikeResources.FindRef(RType);
			bool bAffordable = true;

			if (bIsSupply)
			{
				if (ResourceAmount + Costs[RType] > ResourceArray.MaxResources[TeamId])
				{
					bAffordable = false;
				}
			}
			else if (ResourceAmount < Costs[RType])
			{
				bAffordable = false;
			}

			if (!bAffordable)
			{
				OutMissingResources.Add(RType);
			}
		}
	}

	// Returns true if no resources were missing
	return OutMissingResources.Num() == 0;
}


bool AResourceGameMode::ModifyResourceCCost(const FBuildingCost& ConstructionCost, int32 TeamId) // Remove trailing 'const'
{
	// Validate team and resources
	if (TeamResources.Num() == 0 || TeamId < 0 || TeamId >= NumberOfTeams)
		return false;

	// Check affordability first
	if (!CanAffordConstruction(ConstructionCost, TeamId))
		return false;

	// Create cost mapping
	TMap<EResourceType, int32> CostMap;
	CostMap.Add(EResourceType::Primary, ConstructionCost.PrimaryCost);
	CostMap.Add(EResourceType::Secondary, ConstructionCost.SecondaryCost);
	CostMap.Add(EResourceType::Tertiary, ConstructionCost.TertiaryCost);
	CostMap.Add(EResourceType::Rare, ConstructionCost.RareCost);
	CostMap.Add(EResourceType::Epic, ConstructionCost.EpicCost);
	CostMap.Add(EResourceType::Legendary, ConstructionCost.LegendaryCost);

	// Deduct resources using NON-CONST references
	for (FResourceArray& ResourceArray : TeamResources) // Remove 'const'
	{
		if (CostMap.Contains(ResourceArray.ResourceType))
		{
			if (!ResourceArray.Resources.IsValidIndex(TeamId))
			{
				UE_LOG(LogRTSGameMode, Error, TEXT("Invalid TeamID %d for resource deduction!"), TeamId);
				return false;
			}

			// Now allowed to modify
			bool bIsSupply = SupplyLikeResources.Contains(ResourceArray.ResourceType) ? SupplyLikeResources[ResourceArray.ResourceType] : false;
			if (bIsSupply)
			{
				// Same floor as in ModifyResource: a refund (negative cost, e.g. bRefundOnCancel)
				// must not push the used amount below zero.
				const float Before = ResourceArray.Resources[TeamId];
				const float Wanted = Before + CostMap[ResourceArray.ResourceType];
				ResourceArray.Resources[TeamId] = FMath::Max(0.f, Wanted);

				// MEASUREMENT (25.09.2026): this is the path the production Blueprints take -
				// positive amount = pay, negative = refund from EndAbility.
				RTSSupplyMeasurement::Book(GetWorld(), TEXT("ModifyResourceCCost"), TeamId,
					(int32)ResourceArray.ResourceType, (float)CostMap[ResourceArray.ResourceType],
					Before, ResourceArray.Resources[TeamId],
					GetMaxResource(ResourceArray.ResourceType, TeamId),
					Wanted < 0.f ? FString::Printf(TEXT("BODEN_GRIFF Wunsch=%.0f"), Wanted) : FString());
			}
			else
			{
				ResourceArray.Resources[TeamId] -= CostMap[ResourceArray.ResourceType];
			}
		}
	}

	// Update game state
	AResourceGameState* RGState = GetGameState<AResourceGameState>();
	if (RGState)
	{
		RGState->SetTeamResources(TeamResources);
	}

	CheckWinLoseCondition();

	return true;
}

float AResourceGameMode::GetResource(int32 TeamId, EResourceType ResourceType) const
{
	for (const FResourceArray& ResourceArray : TeamResources)
	{
		if (ResourceArray.Resources.IsValidIndex(TeamId) && ResourceArray.ResourceType == ResourceType)
		{
			return ResourceArray.Resources[TeamId];
		}
	}
	return 0;
}
