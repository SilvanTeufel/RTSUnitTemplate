// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AWorkArea: resource amount and depletion (split from WorkArea.cpp, 22.12.2026 - no logic change).

#include "Actors/WorkArea.h"
#include "Core/RTSLog.h"
#include "Characters/Unit/BuildingBase.h"
#include "Mass/MassUnitVisualFragments.h"
#include "EngineUtils.h"   // TActorIterator (AbandonIfUnclaimed: find a worker still walking here)
#include "Controller/PlayerController/ControllerBase.h"   // bIsAi / SelectableTeamId (AI-only orphan cleanup)
#include "Core/WorkerData.h"
#include "Characters/Unit/UnitBase.h"
#include "Components/CapsuleComponent.h"
#include "GameModes/ResourceGameMode.h"
#include "Net/UnrealNetwork.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "Mass/Signals/MySignals.h"   // UnitSignals::Idle / GoToResourceExtraction (ReserveMiningSlotOrReassign follow-up)
#include "Engine/Texture.h"
#include "Actors/FogActor.h"   // IsWorldPositionRevealed (fog gate for planned build sites)
#include "Controller/PlayerController/CustomControllerBase.h"   // AlliedTeamsMask


EResourceType AWorkArea::ConvertWorkAreaTypeToResourceType(WorkAreaData::WorkAreaType WorkAreaType)
{
    switch (WorkAreaType)
    {
    case WorkAreaData::Primary: return EResourceType::Primary;
    case WorkAreaData::Secondary: return EResourceType::Secondary;
    case WorkAreaData::Tertiary: return EResourceType::Tertiary;
    case WorkAreaData::Rare: return EResourceType::Rare;
    case WorkAreaData::Epic: return EResourceType::Epic;
    case WorkAreaData::Legendary: return EResourceType::Legendary;
    default: return EResourceType::Primary; // Assuming EResourceType::None exists for error handling
    }
}


void AWorkArea::DespawnWorkResource(AWorkResource* WorkResource)
{
	if (WorkResource != nullptr)
	{
		WorkResource->Destroy();
		WorkResource = nullptr;
		//WorkResource->DetachFromActor(FDetachmentTransformRules::KeepWorldTransform);
	}
}

void AWorkArea::Multicast_SetScale_Implementation(FVector NewScale)
{
	SetActorScale3D(OriginalActorScale * NewScale);
}

void AWorkArea::OnRep_Depleted()
{
	SetActorHiddenInGame(bDepleted);
	SetActorEnableCollision(!bDepleted);
}

void AWorkArea::SetDepleted(bool bInDepleted)
{
	bDepleted = bInDepleted;
	OnRep_Depleted();
	ForceNetUpdate();
}

void AWorkArea::HandleDepleted()
{
	if (!HasAuthority())
	{
		return;
	}
	if (!bRegrows)
	{
		Destroy();
		return;
	}
	// The workers on it look for another place; the place itself waits, invisible, until it has grown.
	for (int32 i = Workers.Num() - 1; i >= 0; --i)
	{
		if (AWorkingUnitBase* Worker = Workers[i])
		{
			RemoveWorkerFromArray(Worker);
		}
	}
	AvailableResourceAmount = 0.f;
	SetDepleted(true);
}

void AWorkArea::AddResourceAmount(float Amount)
{
	if (!HasAuthority() || Amount <= 0.f)
	{
		return;
	}
	AvailableResourceAmount = FMath::Min(MaxAvailableResourceAmount, AvailableResourceAmount + Amount);
	if (bDepleted && AvailableResourceAmount > 0.f)
	{
		SetDepleted(false);
	}
	if (ShrinkResource)
	{
		const float Ratio = MaxAvailableResourceAmount > KINDA_SMALL_NUMBER ? AvailableResourceAmount / MaxAvailableResourceAmount : 0.f;
		Multicast_SetScale(FVector(FMath::Lerp(0.4f, 1.0f, FMath::Clamp(Ratio, 0.f, 1.f))));
	}
}
