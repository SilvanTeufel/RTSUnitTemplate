// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AControllerBase: unit selection and pending build selections (split from ControllerBase.cpp, 22.12.2026 - no logic change).

#include "Controller/PlayerController/ControllerBase.h"
#include "Core/RTSLog.h"
#include "Controller/Input/RTSKeyBindings.h"
#include "UnrealClient.h"
#include "NavigationSystem.h" // Include this for navigation functions
#include "Controller/PlayerController/CameraControllerBase.h"
#include "Core/UnitData.h"
#include "AIController.h"
#include "EngineUtils.h"
#include "Landscape.h"
#include "NavModifierVolume.h"
#include "Actors/EffectArea.h"
#include "Actors/MissileRain.h"
#include "Actors/UnitSpawnPlatform.h"
#include "Characters/Camera/ExtendedCameraBase.h"
#include "Characters/Unit/BuildingBase.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "Actors/WorkArea.h"
#include "Actors/Waypoint.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "Kismet/GameplayStatics.h"
#include "Navigation/PathFollowingComponent.h"
#include "Net/UnrealNetwork.h"
#include "NavMesh/NavMeshPath.h"
#include "Components/SkeletalMeshComponent.h"
#include "GameModes/ResourceGameMode.h"
#include "System/StoryTriggerQueueSubsystem.h"
#include "Engine/GameInstance.h"
#include "NavAreas/NavArea_Obstacle.h"
#include "NavMesh/RecastNavMesh.h"
#include "NavFilters/NavigationQueryFilter.h"
#include "AI/Navigation/NavQueryFilter.h"
#include "System/PlayerTeamSubsystem.h"
#include "MassEntitySubsystem.h"
#include "Mass/UnitMassTag.h"
#include "Mass/Abilities/CastingFallBackProcessor.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Controller/PlayerController/ExtendedControllerBase.h"
#include "GAS/GameplayAbilityBase.h"
#include "Characters/Unit/GASUnit.h"
#include "Widgets/RTSMouseCursorWidget.h"
#include "Blueprint/UserWidget.h"
#include "Engine/GameViewportClient.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"


void AControllerBase::SelectUnit(int Index)
{
	
	if (SelectedUnits[Index] == nullptr) return;
	
	CurrentUnitWidgetIndex = Index;
	HUDBase->DeselectAllUnits();
	HUDBase->SetUnitSelected( SelectedUnits[Index], bIsAi);
	SelectedUnits = HUDBase->SelectedUnits; 

	AExtendedCameraBase* ExtendedCameraBase = Cast<AExtendedCameraBase>(CameraBase);

	if(ExtendedCameraBase && SelectedUnits[0])
	{
		ExtendedCameraBase->UpdateSelectorWidget();
	}
}

void AControllerBase::ReplaceSelectedUnit(AUnitBase* OldUnit, AUnitBase* NewUnit)
{
	if (!IsValid(NewUnit) || !HUDBase) return;

	// OldUnit may be null. On construction completion the building site has already been removed when the
	// building is created - the caller remembered beforehand that it was selected, and
	// thus vouches for the replacement. With a valid OldUnit it is checked here itself,
	// so that not every finished building somewhere on the map grabs the selection.
	if (OldUnit)
	{
		if (!HUDBase->SelectedUnits.Contains(OldUnit)) return;
		RemoveUnitFromSelection(OldUnit);
	}

	if (!HUDBase->SelectedUnits.Contains(NewUnit))
	{
		HUDBase->SetUnitSelected(NewUnit);
	}
	SelectedUnits = HUDBase->SelectedUnits;

	if (AExtendedCameraBase* ExtendedCameraBase = Cast<AExtendedCameraBase>(CameraBase))
	{
		ExtendedCameraBase->UpdateSelectorWidget();
	}
}

namespace
{
	/** Does Building stand where the site's build area is, and is it the building that area builds? */
	bool IsBuildingOfSite(const ABuildingBase* Building, const FVector& SiteLocation, const UClass* BuildingClass)
	{
		return Building && BuildingClass && Building->GetClass()->IsChildOf(BuildingClass)
			&& FVector::Dist2D(Building->GetActorLocation(), SiteLocation) < 300.f;
	}
}

void AControllerBase::RememberFinishedConstruction(const AConstructionUnit* Site)
{
	if (!Site || !HUDBase || !IsLocalController() || !HUDBase->SelectedUnits.Contains(Site))
	{
		return;
	}
	// The site's own replicated key, not its WorkArea: that may be gone already (DestroyAfterBuild, a drone site
	// outlives it) or never have reached this client.
	UClass* BuildingClass = Site->GetSiteBuildingClass();
	const FVector Location = Site->GetSiteLocation();
	const double Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
	RemoveUnitFromSelection(const_cast<AConstructionUnit*>(Site));
	if (!BuildingClass)
	{
		return;
	}
	PendingBuildSelections.Add({ Location, BuildingClass, Now });
	// The building may already stand (the server spawned it before the site went, or it replicated first).
	TryResolvePendingBuildSelections();
}

void AControllerBase::OnBuildingAppeared(ABuildingBase* Building)
{
	if (!IsValid(Building) || !HUDBase || !IsLocalController())
	{
		return;
	}
	// The site is still there (a drone site lingers, or the building replicated first): swap it out.
	for (AUnitBase* Selected : TArray<AUnitBase*>(HUDBase->SelectedUnits))
	{
		const AConstructionUnit* Site = Cast<AConstructionUnit>(Selected);
		if (IsValid(Site) && IsBuildingOfSite(Building, Site->GetSiteLocation(), Site->GetSiteBuildingClass()))
		{
			const FVector SiteLocation = Site->GetSiteLocation();
			PendingBuildSelections.RemoveAll([&](const FPendingBuildSelection& P) { return FVector::Dist2D(P.Location, SiteLocation) < 1.f; });
			ReplaceSelectedUnit(const_cast<AConstructionUnit*>(Site), Building);
			return;
		}
	}
	// The site already left the selection when it was removed.
	TryResolvePendingBuildSelections();
}

void AControllerBase::TryResolvePendingBuildSelections()
{
	UWorld* World = GetWorld();
	if (!World || !HUDBase)
	{
		PendingBuildSelections.Reset();
		return;
	}
	const double Now = World->GetTimeSeconds();
	for (int32 i = PendingBuildSelections.Num() - 1; i >= 0; --i)
	{
		const FPendingBuildSelection Pending = PendingBuildSelections[i];
		ABuildingBase* Found = nullptr;
		for (TActorIterator<ABuildingBase> It(World); It && !Found; ++It)
		{
			if (IsValid(*It) && It->GetUnitState() != UnitData::Dead && IsBuildingOfSite(*It, Pending.Location, Pending.BuildingClass.Get()))
			{
				Found = *It;
			}
		}
		if (!Found && Now - Pending.Time <= 15.0)
		{
			continue;
		}
		PendingBuildSelections.RemoveAt(i);
		// Only into an empty selection: what the player selected in the meantime stays.
		const bool bSelect = Found && HUDBase->SelectedUnits.Num() == 0;
		if (bSelect)
		{
			ReplaceSelectedUnit(nullptr, Found);
		}
	}
	if (PendingBuildSelections.Num() == 0)
	{
		GetWorldTimerManager().ClearTimer(PendingSelectionTimer);
	}
	else if (!GetWorldTimerManager().IsTimerActive(PendingSelectionTimer))
	{
		GetWorldTimerManager().SetTimer(PendingSelectionTimer, this, &AControllerBase::TryResolvePendingBuildSelections, 0.2f, true);
	}
}

void AControllerBase::RemoveUnitFromSelection(AUnitBase* Unit)
{
	if (!Unit || !HUDBase) return;

	// If a BUILDING SITE dies while selected and its building already stands, then
	// the selection belongs on the building. The pointer is on the WorkArea (AWorkArea::Building).
	// Read it here BEFORE removing - afterwards the actor may already be cleared.
	AUnitBase* Successor = nullptr;
	if (const AConstructionUnit* ConstructionSite = Cast<AConstructionUnit>(Unit))
	{
		if (IsValid(ConstructionSite->WorkArea) && IsValid(ConstructionSite->WorkArea->Building))
		{
			Successor = ConstructionSite->WorkArea->Building;
		}
	}

	const int32 UnitIndex = HUDBase->SelectedUnits.Find(Unit);
	HUDBase->SelectedUnits.Remove(Unit);
	HUDBase->SelectedUnitsSet.Remove(Unit);
	SelectedUnits = HUDBase->SelectedUnits;

	if (Successor && UnitIndex != INDEX_NONE && !HUDBase->SelectedUnits.Contains(Successor))
	{
		HUDBase->SetUnitSelected(Successor);
		SelectedUnits = HUDBase->SelectedUnits;
	}

	if (UnitIndex != INDEX_NONE)
	{
		if (UnitIndex < CurrentUnitWidgetIndex)
		{
			CurrentUnitWidgetIndex--;
		}
		else if (UnitIndex == CurrentUnitWidgetIndex)
		{
			CurrentUnitWidgetIndex = HUDBase->SelectedUnits.Num() > 0
				? FMath::Clamp(CurrentUnitWidgetIndex, 0, HUDBase->SelectedUnits.Num() - 1)
				: 0;
		}
	}
}

namespace
{
	// At least one ability on the unit's first page can be used (same key gate the ability buttons and
	// the keyboard use - bDisabled, disable/enable keys, extension unlocks).
	bool HasEnabledDefaultAbility(const AUnitBase* Unit)
	{
		if (!Unit)
		{
			return false;
		}
		for (const TSubclassOf<UGameplayAbilityBase>& AbilityClass : Unit->DefaultAbilities)
		{
			const UGameplayAbilityBase* CDO = AbilityClass ? AbilityClass->GetDefaultObject<UGameplayAbilityBase>() : nullptr;
			if (CDO && UGameplayAbilityBase::IsAbilityKeyGateOpenForUnit(CDO, Unit))
			{
				return true;
			}
		}
		return false;
	}
}

int AControllerBase::GetHighestPriorityWidgetIndex()
{
	// Which unit's ability page is shown after a NEW selection. Units whose abilities are all disabled
	// (e.g. VoltRunner while its Mine is locked) only come second: the page goes to a unit the player can
	// actually use (e.g. Vector / Multishot). Scrolling there by hand still works - this only runs on a
	// selection change, never after a manual switch. If no unit has a usable ability, the old rule applies.
	int32 BestIndex = 0;
	int32 MaxAbilities = -1;
	int32 BestEnabledIndex = INDEX_NONE;
	int32 MaxEnabledAbilities = -1;

	for (int32 i = 0; i < SelectedUnits.Num(); i++)
	{
		if (!SelectedUnits[i] || SelectedUnits[i]->IsWorker) continue;
		// If this is the special CameraUnitWithTag, return immediately
		if (SelectedUnits[i] == CameraUnitWithTag)
		{
			return i;
		}

		// Calculate total number of abilities
		int32 TotalAbilities = 0;
		TotalAbilities += SelectedUnits[i]->DefaultAbilities.Num();
		TotalAbilities += SelectedUnits[i]->SecondAbilities.Num();
		TotalAbilities += SelectedUnits[i]->ThirdAbilities.Num();
		TotalAbilities += SelectedUnits[i]->FourthAbilities.Num();

		// Update BestIndex if this unit has more abilities
		// (or if equal, pick the last one among them)
		if (TotalAbilities >= MaxAbilities)
		{
			BestIndex = i;
			MaxAbilities = TotalAbilities;
		}
		if (TotalAbilities >= MaxEnabledAbilities && HasEnabledDefaultAbility(SelectedUnits[i]))
		{
			BestEnabledIndex = i;
			MaxEnabledAbilities = TotalAbilities;
		}
	}

	return BestEnabledIndex != INDEX_NONE ? BestEnabledIndex : BestIndex;
}


void AControllerBase::SetWidgets(int Index)
{
	if (!HUDBase->SelectedUnits.Num()) return;
	
	SelectedUnits = HUDBase->SelectedUnits;

	AExtendedCameraBase* ExtendedCameraBase = Cast<AExtendedCameraBase>(CameraBase);
	
	if (SelectedUnits.IsValidIndex(Index) && SelectedUnits.Num() && SelectedUnits[Index] && ExtendedCameraBase) {
	
		AUnitBase* UnitBase = Cast<AUnitBase>(SelectedUnits[Index]);
		
		if(UnitBase)
		{
			CurrentUnitWidgetIndex = Index;
			ExtendedCameraBase->SetUserWidget(UnitBase);
			ExtendedCameraBase->SetSelectorWidget(Index, UnitBase);
			return;
		}
	}
	
	ExtendedCameraBase->SetUserWidget(nullptr);
	
}
