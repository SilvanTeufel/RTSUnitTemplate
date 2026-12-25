// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// ABuildingBase: auto-loading workers, beacon, energy walls, extensions (split from BuildingBase.cpp, 22.12.2026 - no logic change).

#include "Characters/Unit/BuildingBase.h"
#include "Core/RTSLog.h"
#include "Actors/EnergyWall.h"
#include "Net/UnrealNetwork.h"
#include "Elements/Framework/TypedElementQueryBuilder.h"
#include "GameModes/ResourceGameMode.h"
#include "GameModes/RTSGameModeBase.h"
#include "Components/CapsuleComponent.h"
#include "Math/RotationMatrix.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "EngineUtils.h"
#include "System/RTSBeaconSubsystem.h"
#include "Actors/WorkArea.h"
#include "Actors/Waypoint.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "System/LogisticsSubsystem.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "System/UnitVisualManager.h"
#include "Mass/MassActorBindingComponent.h"
#include "MassSignalSubsystem.h"
#include "Mass/Signals/MySignals.h"
#include "GAS/GameplayAbilityBase.h"


bool ABuildingBase::IsOwnedByAiTeam() const
{
	// Twin of AWorkArea::IsOwnedByAiTeam - kept local rather than shared, because the only common base
	// of the two classes is AActor and neither header can reasonably pull in the other.
	//
	// A team can carry MORE than one controller. In the AI test level team 2 has both a human camera
	// controller (bIsAi=false) and an RLAgent that actually plays it (bIsAi=true). Returning the first
	// match therefore answered "player" for an AI team - measured, not guessed. The team counts as AI
	// if ANY of its controllers is one; a genuine human team simply has no AI controller.
	const UWorld* World = GetWorld();
	if (!World) return false;

	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		if (const AControllerBase* PC = Cast<AControllerBase>(It->Get()))
		{
			if (PC->SelectableTeamId == TeamId && PC->bIsAi)
			{
				return true;
			}
		}
	}
	return false;
}

void ABuildingBase::AutoLoadNearbyWorkers()
{
	if (!HasAuthority() || !IsATransporter) return;
	if (CurrentUnitsLoaded >= MaxTransportUnits) return;

	// "No AI controller for this team" means "not yet" as much as it means "human" during the opening
	// seconds - see AutoLoadOwnerResolveSeconds. Keep asking rather than guessing wrong once.
	const UWorld* WorldPtr = GetWorld();
	const float NowSeconds = WorldPtr ? WorldPtr->GetTimeSeconds() : 0.f;
	if (!IsOwnedByAiTeam() && NowSeconds < AutoLoadOwnerResolveSeconds)
	{
		FTimerHandle AgainHandle;
		GetWorldTimerManager().SetTimer(AgainHandle, this, &ABuildingBase::AutoLoadNearbyWorkers, 1.f, false);
		return;
	}

	// The human player gets exactly the worker they sent. Grabbing the four nearest workers off their
	// resource nodes is what the AI needs (it cannot click them in reliably), but for a player it is an
	// unasked-for order that silently stalls their income the moment a reactor finishes.
	if (!IsOwnedByAiTeam())
	{
		// All workers of the build site, not only the one who struck the last blow.
		TArray<AUnitBase*> Builders;
		for (const TWeakObjectPtr<AUnitBase>& WeakValue : BuilderWorkers)
		{
			if (AUnitBase* W = WeakValue.Get())
			{
				Builders.AddUnique(W);
			}
		}
		if (AUnitBase* Last = BuilderWorker.Get())
		{
			Builders.AddUnique(Last);
		}

		int32 LoadedObject = 0;
		for (AUnitBase* Worker : Builders)
		{
			if (CurrentUnitsLoaded >= MaxTransportUnits) break;
			if (!IsValid(Worker) || !Worker->IsWorker || !Worker->CanBeTransported) continue;
			if (Worker->TeamId != TeamId || Worker->GetUnitState() == UnitData::Dead) continue;

			const int32 PreviousValue = CurrentUnitsLoaded;
			LoadUnit(Worker);
			if (CurrentUnitsLoaded > PreviousValue) ++LoadedObject;
		}

		return;
	}

	// Nearest first, so the building takes the crew standing next to it rather than pulling workers
	// across the map away from their resource nodes.
	TArray<AUnitBase*> Candidates;
	const FVector Here = GetActorLocation();
	const float RadiusSq = AutoLoadWorkerRadius * AutoLoadWorkerRadius;

	for (TActorIterator<AUnitBase> It(GetWorld()); It; ++It)
	{
		AUnitBase* Worker = *It;
		if (!IsValid(Worker) || Worker == this) continue;
		if (!Worker->IsWorker || !Worker->CanBeTransported) continue;
		if (Worker->TeamId != TeamId) continue;
		if (Worker->GetUnitState() == UnitData::Dead) continue;
		if (FVector::DistSquared(Here, Worker->GetMassActorLocation()) > RadiusSq) continue;
		Candidates.Add(Worker);
	}

	Candidates.Sort([Here](const AUnitBase& A, const AUnitBase& B)
	{
		return FVector::DistSquared(Here, A.GetActorLocation()) < FVector::DistSquared(Here, B.GetActorLocation());
	});

	int32 Loaded = 0;
	for (AUnitBase* Worker : Candidates)
	{
		if (CurrentUnitsLoaded >= MaxTransportUnits) break;
		const int32 Before = CurrentUnitsLoaded;
		LoadUnit(Worker);
		if (CurrentUnitsLoaded > Before) ++Loaded;
	}

}

void ABuildingBase::SetBeaconRange(float NewRange)
{
	BeaconRange = FMath::Max(0.f, NewRange);
}

void ABuildingBase::SpawnEnergyWall(TSubclassOf<AEnergyWall> InEnergyWallClass, ABuildingBase* InOrigin)
{
	if (!InEnergyWallClass || !InOrigin) return;

	// Requirement 2: Only connect if TeamIds are the same
	if (InOrigin->TeamId != this->TeamId) return;

	if (UWorld* World = GetWorld())
	{
		AEnergyWall* NewWall = World->SpawnActor<AEnergyWall>(InEnergyWallClass, FTransform::Identity);
		if (NewWall)
		{
			// Requirement 3: Get TeamId from Building
			NewWall->TeamId = this->TeamId;
			NewWall->Multicast_InitializeWall(InOrigin, this);
			EnergyWallArray.Add(NewWall);
			InOrigin->EnergyWallArray.Add(NewWall);

			RefreshEnergyWallBuildAbility();
			InOrigin->RefreshEnergyWallBuildAbility();
		}
	}
}

int32 ABuildingBase::GetEnergyWallCount() const
{
	int32 ItemAmount = 0;
	for (const AEnergyWall* Wall : EnergyWallArray)
	{
		if (IsValid(Wall))
		{
			++ItemAmount;
		}
	}
	return ItemAmount;
}

int32 ABuildingBase::GetPendingExtensionBuildCount() const
{
	int32 ItemAmount = 0;
	for (TActorIterator<AConstructionUnit> It(GetWorld()); It; ++It)
	{
		const AConstructionUnit* ConstructionSite = *It;
		// Only RUNNING build sites: a finished drone build site lives on for 4 s (SetLifeSpan),
		// but its WorkArea no longer points at it then. Without this check it counted together
		// with the new wall twice and locked the ability already at ONE wall (reported 02.11.2026).
		if (IsValid(ConstructionSite) && !ConstructionSite->IsActorBeingDestroyed() && ConstructionSite->Worker == this
			&& ConstructionSite->WorkArea && ConstructionSite->WorkArea->IsExtensionArea
			&& ConstructionSite->WorkArea->ConstructionUnit == ConstructionSite
			&& ConstructionSite->GetUnitState() != UnitData::Dead)
		{
			++ItemAmount;
		}
	}
	return ItemAmount;
}

void ABuildingBase::RefreshEnergyWallBuildAbility()
{
	if (!HasAuthority() || !EnergyWallClass || MaxEnergyWalls <= 0) return;

	UWorld* World = GetWorld();
	if (!World) return;

	// One tick later: the extension locks its host in Blueprint BeginPlay, i.e. AFTER the
	// C++ BeginPlay in which the wall is created. Only afterwards does the wall count decide.
	TWeakObjectPtr<ABuildingBase> WeakThis(this);
	World->GetTimerManager().SetTimerForNextTick([WeakThis]()
	{
		ABuildingBase* Tower = WeakThis.Get();
		if (!IsValid(Tower) || Tower->GetUnitState() == UnitData::Dead) return;

		// Running build sites already count: so the second tower can be drawn immediately,
		// but not more than MaxEnergyWalls connections at once.
		const bool bIsFree = Tower->GetEnergyWallCount() + Tower->GetPendingExtensionBuildCount() < Tower->MaxEnergyWalls;
		const FString LookupKey = NormalizeAbilityKey(TEXT("ExtensionAbility"));
		for (FConstPlayerControllerIterator It = Tower->GetWorld()->GetPlayerControllerIterator(); It; ++It)
		{
			ACustomControllerBase* PC = Cast<ACustomControllerBase>(It->Get());
			if (PC && PC->SelectableTeamId == Tower->TeamId)
			{
				PC->Client_ApplyOwnerAbilityKeyToggle(Tower, LookupKey, bIsFree);
			}
		}
	});
}

void ABuildingBase::RefreshExtensionBuildAbility()
{
	if (!HasAuthority()) return;
	if (EnergyWallClass && MaxEnergyWalls > 0)
	{
		RefreshEnergyWallBuildAbility();
		return;
	}

	UWorld* World = GetWorld();
	if (!World) return;

	TWeakObjectPtr<ABuildingBase> WeakThis(this);
	World->GetTimerManager().SetTimerForNextTick([WeakThis]()
	{
		ABuildingBase* Host = WeakThis.Get();
		if (!IsValid(Host) || Host->GetUnitState() == UnitData::Dead) return;

		auto IsLive = [](const ABuildingBase* B)
		{
			return IsValid(B) && !B->IsActorBeingDestroyed() && B->GetUnitState() != UnitData::Dead;
		};
		const ABuildingBase* Ext = Host->Extension;
		bool bLiveExtension = IsLive(Ext);
		if (!bLiveExtension && Host->Extension)
		{
			Host->Extension = nullptr;
		}
		// The Extension pointer is set only on one spawn path - also look for any living building that names this
		// host as its Origin, so a second path can neither keep the ability locked nor free it too early.
		if (!bLiveExtension)
		{
			for (TActorIterator<ABuildingBase> It(Host->GetWorld()); It; ++It)
			{
				if (*It != Host && It->Origin == Host && IsLive(*It))
				{
					bLiveExtension = true;
					Host->Extension = *It;
					break;
				}
			}
		}
		const int32 Pending = Host->GetPendingExtensionBuildCount();
		const bool bFree = !bLiveExtension && Pending == 0;
		// Server registry AND the owning clients (the client RPC alone left the server's registry untouched).
		const FString Key = NormalizeAbilityKey(TEXT("ExtensionAbility"));
		UGameplayAbilityBase::ApplyOwnerAbilityKeyToggle_Local(Host->GetAbilitySystemComponent(), Key, bFree);
		for (FConstPlayerControllerIterator It = Host->GetWorld()->GetPlayerControllerIterator(); It; ++It)
		{
			ACustomControllerBase* PC = Cast<ACustomControllerBase>(It->Get());
			if (PC && PC->SelectableTeamId == Host->TeamId)
			{
				PC->Client_ApplyOwnerAbilityKeyToggle(Host, Key, bFree);
			}
		}
	});
}

void ABuildingBase::NotifyOriginExtensionGone()
{
	// Not tied to Origin->Extension == this: the refresh decides from the actual state, and the pointer can miss.
	if (HasAuthority() && IsValid(Origin))
	{
		Origin->RefreshExtensionBuildAbility();
	}
}

void ABuildingBase::SetEnergyWallsActive(bool bActive)
{
	for (AEnergyWall* Wall : EnergyWallArray)
	{
		if (IsValid(Wall))
		{
			if (bActive)
			{
				Wall->Multicast_ActivateWall();
			}
			else
			{
				Wall->Multicast_DeactivateWall();
			}
		}
	}
}

bool ABuildingBase::GetEnergyWallActive() const
{
	for (AEnergyWall* Wall : EnergyWallArray)
	{
		if (IsValid(Wall))
		{
			return !Wall->IsDeactivated();
		}
	}
	return false;
}
