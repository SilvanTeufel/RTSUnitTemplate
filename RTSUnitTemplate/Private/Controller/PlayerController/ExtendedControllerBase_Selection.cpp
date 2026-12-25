// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AExtendedControllerBase: selection RPCs and tag selection (split from ExtendedControllerBase.cpp, 22.12.2026 - no logic change).

#include "Controller/PlayerController/ExtendedControllerBase.h"
#include "Core/RTSLog.h"
#include "HAL/IConsoleManager.h"
#include "LandscapeProxy.h"
#include "System/RTSBeaconSubsystem.h"
#include "Controller/PlayerController/CameraControllerBase.h" // LUX-ANPASSUNG (16.08.2026): for the direct control exception on FMassStopWhileAimingTag
#include "EngineUtils.h"
#include "GameplayTagsManager.h"
#include "Landscape.h"
#include "Core/RTSGround.h"
#include "MassSignalSubsystem.h"
#include "Characters/Camera/ExtendedCameraBase.h"
#include "AI/RLAgent.h"
#include "Characters/Unit/BuildingBase.h"
#include "Actors/EnergyWall.h"
#include "Actors/WorkArea.h"
#include "Actors/AbilityIndicator.h"
#include "Kismet/KismetSystemLibrary.h"
#include "GameModes/ResourceGameMode.h"
#include "Mass/Signals/MySignals.h"
#include "Mass/MassActorBindingComponent.h"
#include "Hud/HUDBase.h"
#include "GameModes/RTSGameModeBase.h"
#include "Characters/Unit/UnitBase.h"
#include "Characters/Unit/GASUnit.h"
#include "AbilitySystemComponent.h"
#include "GameplayAbilitySpec.h"
#include "GAS/GameplayAbilityBase.h"
#include "Components/PrimitiveComponent.h"
#include "Components/ChildActorComponent.h"
#include "Components/CapsuleComponent.h"
#include "Components/BoxComponent.h"
#include "NavigationSystem.h"
#include "NavigationData.h"   // FPathFindingQuery / IsPartial - only for the build site diagnostic
#include "NavMesh/RecastNavMesh.h"
#include "NavAreas/NavArea_Default.h"
#include "Engine/EngineTypes.h"
#include "Kismet/GameplayStatics.h"
#include "Net/UnrealNetwork.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "GameFramework/PlayerState.h"
#include "Mass/UnitMassTag.h"
#include "MassEntitySubsystem.h"
#include "Mass/Abilities/CastingFallBackProcessor.h"
#include "MassCommandBuffer.h"
#include "MassCommonFragments.h"
#include "MassNavigationFragments.h"
#include "MassReplicationFragments.h"
#include "MassMovementFragments.h"
#include "MassActorSubsystem.h"
#include "Mass/MassUnitVisualFragments.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Actors/AIExpansionSite.h"
#include "System/UnitVisualManager.h"
#include "Core/UnitData.h"
#include "Components/BuildPlacementPreviewComponent.h"
#include "Core/RTSUnitUtils.h"
#include "Core/RTSUnitGeometry.h"
#include "ExtendedControllerPlacementHelpers.h"
using namespace RTSUnitUtils;
using namespace ExtendedControllerPlacement;



void AExtendedControllerBase::SelectUnitsWithTag_Implementation(FGameplayTag Tag, int TeamId)
{
	if(!RTSGameMode || !RTSGameMode->AllUnits.Num()) return;

	AbilityArrayIndex = 0;
	
	TArray<AUnitBase*> NewSelection;
	for (int32 i = 0; i < RTSGameMode->AllUnits.Num(); i++)
	{
		AUnitBase* Unit = Cast<AUnitBase>(RTSGameMode->AllUnits[i]);
		// !IsForeignCameraUnit: a control group must not pick up another player's CameraUnit
		// (see AControllerBase::IsForeignCameraUnit).
		if (Unit && Unit->CanBeSelected && Unit->GetUnitState() != UnitData::Dead && !IsForeignCameraUnit(Unit) && Unit->UnitTags.HasAnyExact(FGameplayTagContainer(Tag)) && Unit->TeamId == TeamId)
		{
			NewSelection.Add(Unit);
		}
	}

	// Check if there are units to sort
	if (NewSelection.Num() > 1)
	{
		// Every unit here carries the tag (filtered above), so the order is SelectionOrder, then the name.
		// The name alone put OrbitalUplink (T4) in front of BioIntegrator (T1) - the ability pages are
		// scrolled in this order, so T1 -> T4 needs the explicit tier.
		NewSelection.Sort([](const AUnitBase& A, const AUnitBase& B) -> bool
		{
			return ASpawnerUnit::IsBeforeInSelection(A, B);
		});
	}

	// Update the controller's selected units on the server immediately
	// so that subsequent actions in the same frame/sequence (like Ability execution) can see it.
	SelectedUnits = NewSelection;
	// First page: a unit with a usable ability (see GetHighestPriorityWidgetIndex), not blindly the first one.
	CurrentUnitWidgetIndex = GetHighestPriorityWidgetIndex();

	// Update the HUD with the sorted selection
	// Call this on Server to sync to Client
	Client_UpdateHUDSelection(NewSelection, TeamId);
}

void AExtendedControllerBase::SelectAllCombatUnits_Implementation(int TeamId)
{
	if (!RTSGameMode || !RTSGameMode->AllUnits.Num()) return;

	AbilityArrayIndex = 0;

	static const FGameplayTag CameraUnitRoot =
		FGameplayTag::RequestGameplayTag(FName("Character.CameraUnit"), /*ErrorIfNotFound=*/false);

	TArray<AUnitBase*> NewSelection;
	for (int32 i = 0; i < RTSGameMode->AllUnits.Num(); i++)
	{
		AUnitBase* Unit = Cast<AUnitBase>(RTSGameMode->AllUnits[i]);
		if (!Unit || Unit->TeamId != TeamId || !Unit->CanBeSelected || Unit->GetUnitState() == UnitData::Dead)
		{
			continue;
		}
		if (Unit->IsWorker || Unit->bIsBuilding || Unit->IsA(AConstructionUnit::StaticClass()))
		{
			continue;
		}
		// Logistics units haul cargo and must not be sent into a fight with the army.
		if (Unit->IsLogisticsUnit())
		{
			continue;
		}
		if (CameraUnitRoot.IsValid() && Unit->UnitTags.HasTag(CameraUnitRoot))
		{
			continue;
		}
		NewSelection.Add(Unit);
	}

	if (NewSelection.Num() > 1)
	{
		// Same order as the control groups: tier first, then the name (see SelectUnitsWithTag).
		NewSelection.Sort([](const AUnitBase& A, const AUnitBase& B) -> bool
		{
			return ASpawnerUnit::IsBeforeInSelection(A, B);
		});
	}


	SelectedUnits = NewSelection;
	CurrentUnitWidgetIndex = GetHighestPriorityWidgetIndex();
	Client_UpdateHUDSelection(NewSelection, TeamId);
}

void AExtendedControllerBase::Server_AssignTagToSelectedUnits_Implementation(FGameplayTag Tag, const TArray<AUnitBase*>& Units, int TeamId)
{
	if(!RTSGameMode || !RTSGameMode->AllUnits.Num()) return;

	for (int32 i = 0; i < RTSGameMode->AllUnits.Num(); i++)
	{
		AUnitBase* Unit = Cast<AUnitBase>(RTSGameMode->AllUnits[i]);
		if (Unit && Unit->TeamId == TeamId)
		{
			if (Units.Contains(Unit))
			{
				Unit->UnitTags.AddTag(Tag);
			}
			else
			{
				Unit->UnitTags.RemoveTag(Tag);
			}
		}
	}
}

void AExtendedControllerBase::Client_UpdateHUDSelection_Implementation(const TArray<AUnitBase*>& NewSelection, int TeamId)
{

	if (SelectableTeamId != TeamId)
	{
		return;
	}
	
	if (!HUDBase)
	{
		return;
	}
	
	HUDBase->DeselectAllUnits();

	for (AUnitBase* NewUnit : NewSelection)
	{
		if (!bIsAi) NewUnit->SetSelected();
		HUDBase->SelectedUnits.Emplace(NewUnit);
		HUDBase->SelectedUnitsSet.Add(NewUnit);
	}
	SelectedUnits = HUDBase->SelectedUnits;
	CurrentUnitWidgetIndex = GetHighestPriorityWidgetIndex();
}

void AExtendedControllerBase::Client_DeselectSingleUnit_Implementation(AUnitBase* UnitToDeselect)
{
	if (bIsAi) return;

	if (!HUDBase || !UnitToDeselect)
	{
		return;
	}

	// Notify server to remove rotation tag
	TArray<AUnitBase*> Units = { UnitToDeselect };
	Server_BatchSetRotateToMouseTag(Units, false);

	// Deselect the unit visually
	UnitToDeselect->SetDeselected();

	// Remove the unit from the HUD's selected units array
	HUDBase->SelectedUnits.Remove(UnitToDeselect);
	HUDBase->SelectedUnitsSet.Remove(UnitToDeselect);

	// Update the controller's selected units
	SelectedUnits = HUDBase->SelectedUnits;
}

// --- Squad selection: forward to server in PC and apply on client ---
void AExtendedControllerBase::Server_SelectUnitsFromSameSquad_Implementation(AUnitBase* SelectedUnit)
{

	if (!SelectedUnit)
	{
		return;
	}

	ARTSGameModeBase* GameMode = Cast<ARTSGameModeBase>(GetWorld()->GetAuthGameMode());
	if (!GameMode)
	{
		return;
	}

	const int32 SquadId = SelectedUnit->SquadId;
	TArray<AUnitBase*> UnitsToSelect;

	if (SquadId == 0)
	{
	}
	else
	{
		for (int32 i = 0; i < GameMode->AllUnits.Num(); ++i)
		{
			AUnitBase* Unit = Cast<AUnitBase>(GameMode->AllUnits[i]);
			if (Unit && Unit->SquadId == SquadId)
			{
				// Optional team gate: only same team as this controller, unless controller TeamId == 0 (spectator/admin)
				if (Unit->TeamId == SelectableTeamId || SelectableTeamId == 0)
				{
					UnitsToSelect.Emplace(Unit);
				}
			}
		}
	}

	Client_SelectUnitsFromSameSquad(UnitsToSelect);
}

void AExtendedControllerBase::Client_SelectUnitsFromSameSquad_Implementation(const TArray<AUnitBase*>& Units)
{
	if (bIsAi) return;

	AHUDBase* HUD = Cast<AHUDBase>(GetHUD());
	if (!HUD)
	{
		return;
	}
	for (AUnitBase* Unit : Units)
	{
		if (!Unit) continue;
		Unit->SetSelected();
		HUD->SelectedUnits.AddUnique(Unit);
		HUD->SelectedUnitsSet.Add(Unit);
	}
}

void AExtendedControllerBase::LogSelectedUnitsMassTags()
{
	if (!LogSelectedTags)
	{
		return;
	}

	// Only log for the local human player. This runs in Tick() before the
	// IsLocalController() guard, so without this check it would also fire for
	// server-spawned AI controllers (which own their own HUDBase + SelectedUnits)
	// and for remote player-controller proxies. Note: AI PCs have no remote
	// NetConnection, so IsLocalController() returns true for them too - bIsAi is
	// what actually filters them out. Result otherwise: tags get logged even when
	// the local player has nothing selected.
	if (!IsLocalController() || bIsAi)
	{
		return;
	}

	if (UWorld* World = GetWorld())
	{
		const float CurrentTime = World->GetTimeSeconds();
		if (CurrentTime - LastDebugLogTime >= 1.f)
		{
			if (UMassEntitySubsystem* MassSubsystem = World->GetSubsystem<UMassEntitySubsystem>())
			{
				const FMassEntityManager& EntityManager = MassSubsystem->GetEntityManager();
				const UEnum* UnitStateEnum = StaticEnum<UnitData::EState>();

				// The "true" selection is stored in HUDBase
				const TArray<AUnitBase*>& UnitsToLog = (HUDBase) ? HUDBase->SelectedUnits : SelectedUnits;

				for (AUnitBase* Unit : UnitsToLog)
				{
					if (Unit && Unit->MassActorBindingComponent)
					{
						FString UnitStateStr = UnitStateEnum ? UnitStateEnum->GetNameStringByValue(Unit->GetUnitState().GetValue()) : TEXT("Unknown");

						FMassEntityHandle Entity = Unit->MassActorBindingComponent->GetEntityHandle();
						if (Entity.IsValid() && EntityManager.IsEntityValid(Entity))
						{
							UE::Mass::Debug::LogEntityTags(Entity, EntityManager, this);

							const FMassArchetypeHandle ArchetypeHandle = EntityManager.GetArchetypeForEntityUnsafe(Entity);
							const FMassArchetypeCompositionDescriptor& Composition = EntityManager.GetArchetypeComposition(ArchetypeHandle);
							const FMassArchetypeCompositionDescriptor& Fragments = Composition;

							FString FragLog = TEXT("Fragments:");
							bool bFound = false;
							if (Fragments.Contains<FMassAIStateFragment>()) { FragLog += TEXT(" AIState"); bFound = true; }
							if (Fragments.Contains<FMassAITargetFragment>()) { FragLog += TEXT(" AITarget"); bFound = true; }
							if (Fragments.Contains<FTransformFragment>()) { FragLog += TEXT(" Transform"); bFound = true; }
							if (Fragments.Contains<FMassCombatStatsFragment>()) { FragLog += TEXT(" CombatStats"); bFound = true; }
							if (Fragments.Contains<FMassAgentCharacteristicsFragment>()) { FragLog += TEXT(" AgentCharacteristics"); bFound = true; }
							if (Fragments.Contains<FMassMoveTargetFragment>()) { FragLog += TEXT(" MoveTarget"); bFound = true; }
							if (Fragments.Contains<FMassVelocityFragment>()) { FragLog += TEXT(" Velocity"); bFound = true; }
							if (Fragments.Contains<FMassActorFragment>()) { FragLog += TEXT(" Actor"); bFound = true; }
							if (Fragments.Contains<FMassNetworkIDFragment>()) { FragLog += TEXT(" NetworkID"); bFound = true; }

							if (!bFound) { FragLog += TEXT(" [None Found]"); }

						}
						else
						{
						}
					}
				}
				LastDebugLogTime = CurrentTime;
			}
		}
	}
}
