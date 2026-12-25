// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// ACustomControllerBase: ability cooldowns, ability key toggles, ability points (split from CustomControllerBase.cpp, 22.12.2026 - no logic change).

#include "Controller/PlayerController/CustomControllerBase.h"
#include "Core/RTSLog.h"
#include "GameModes/RTSGameModeBase.h"
#include "System/AbilityTemplateSubsystem.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "EngineUtils.h"
#include "Landscape.h"
#include "Core/RTSGround.h"
#include "Characters/Camera/ExtendedCameraBase.h"
#include "AI/RLAgent.h"
#include "MassEntitySubsystem.h"     // Needed for FMassEntityManager, UMassEntitySubsystem
#include "MassNavigationFragments.h"
#include "ProfilingDebugging/CsvProfiler.h" // Needed for the engine's FMassMoveTargetFragment
#include "MassMovementFragments.h"  // Needed for EMassMovementAction, FMassVelocityFragment
#include "MassEntityManager.h"  // For FMassEntityManager::FlushCommands
#include "MassExecutor.h"          // Provides Defer() method context typically
#include "MassCommandBuffer.h"      // Needed for FMassDeferredSetCommand, AddFragmentInstance, PushCommand
#include "MassCommonFragments.h"
#include "Mass/UnitNavigationFragments.h"  // For FUnitNavigationPathFragment reset on client prediction
#include "Core/RTSUnitUtils.h"      // IsEntityUsable - guards the fragment access in RunUnitsAndSetWaypointsMass
#include "MassReplicationFragments.h" // For FMassNetworkIDFragment
#include "Mass/Replication/RTSWorldCacheSubsystem.h" // For MarkSkipMoveForNetID
#include "NavModifierVolume.h"
#include "Actors/FogActor.h"
#include "Engine/World.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/GameViewportClient.h" // UGameViewportClient, for the drag-release focus check
#include "UnrealClient.h"              // FViewport::HasFocus
#include "Mass/Signals/MySignals.h"
#include "Mass/UnitMassTag.h"
#include "Mass/Formation/UnitFormationSubsystem.h"
#include "Actors/MinimapActor.h"
#include "Actors/EffectArea.h"
#include "Characters/Unit/BuildingBase.h"
#include "NavigationSystem.h"
#include "NavFilters/NavigationQueryFilter.h"
#include "NavAreas/NavArea_Null.h"
#include "NavAreas/NavArea_Obstacle.h"
#include "NavMesh/RecastNavMesh.h"
#include "System/PlayerTeamSubsystem.h"
#include "System/LogisticsSubsystem.h"
#include "TimerManager.h"
#include "Templates/Function.h"
#include "GAS/GameplayAbilityBase.h"
#include "AbilitySystemComponent.h"
#include "Characters/Unit/UnitBase.h"
#include "Characters/Unit/SpeakingUnit.h"
#include "System/UnitVisualManager.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "GameplayTagContainer.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "Characters/Unit/GASUnit.h"
#include "Actors/WorkArea.h"
#include "GAS/AttributeSetBase.h"
#include "Blueprint/UserWidget.h"
#include "Framework/Application/SlateApplication.h" // real modifier state for HealStaleModifierFlags
#include "Misc/App.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "HAL/FileManager.h"
#include "Widgets/UnitStatsTooltipWidget.h"
#include "Blueprint/WidgetLayoutLibrary.h"
#include "Blueprint/SlateBlueprintLibrary.h"
#include "Blueprint/GameViewportSubsystem.h"
#include "Widgets/TaggedUnitSelector.h"



void ACustomControllerBase::Client_ReceiveCooldown_Implementation(int32 AbilityIndex, float RemainingTime)
{

	AExtendedCameraBase* ExtendedCameraBase = Cast<AExtendedCameraBase>(CameraBase);
	
	if (ExtendedCameraBase && ExtendedCameraBase->UnitSelectorWidget)
	{
		ExtendedCameraBase->UnitSelectorWidget->SetWidgetCooldown(AbilityIndex, RemainingTime);
	}
}

void ACustomControllerBase::Client_ApplyOwnerAbilityKeyToggle_Implementation(AUnitBase* Unit, const FString& Key, bool bEnable)
{
	if (!IsLocalController())
	{
		return;
	}
	UAbilitySystemComponent* ASC = Unit ? Unit->GetAbilitySystemComponent() : nullptr;
	if (!ASC)
	{
		return;
	}
	UGameplayAbilityBase::ApplyOwnerAbilityKeyToggle_Local(ASC, Key, bEnable);

	// Refresh the unit selector UI immediately
	if (AExtendedCameraBase* ExtendedCameraBase = Cast<AExtendedCameraBase>(CameraBase))
	{
		if (ExtendedCameraBase->UnitSelectorWidget)
		{
			ExtendedCameraBase->UnitSelectorWidget->UpdateSelectedUnits();
		}
	}
}

void ACustomControllerBase::Client_ApplyTeamAbilityKeyToggle_Implementation(int32 TeamId, const FString& Key, bool bEnable)
{
	if (!IsLocalController())
	{
		return;
	}

	UGameplayAbilityBase::ApplyTeamAbilityKeyToggle_Local(TeamId, Key, bEnable);

	// Refresh the unit selector UI immediately
	if (AExtendedCameraBase* ExtendedCameraBase = Cast<AExtendedCameraBase>(CameraBase))
	{
		if (ExtendedCameraBase->UnitSelectorWidget)
		{
			ExtendedCameraBase->UnitSelectorWidget->UpdateSelectedUnits();
		}
	}
}

void ACustomControllerBase::Server_RequestCooldown_Implementation(AUnitBase* Unit, int32 AbilityIndex, UGameplayAbilityBase* Ability)
{
	// Ensure we only execute on the server
	if (!HasAuthority() || !Unit || !Ability)
	{
		Client_ReceiveCooldown(AbilityIndex, 0.f);
		return;
	}

	UAbilitySystemComponent* ASC = Unit->GetAbilitySystemComponent();
	if (!ASC)
	{
		Client_ReceiveCooldown(AbilityIndex, 0.f);
		return;
	}

	float RTime = 0.f;
	float Duration = 0.f;

	// We look for the spec for this ability
	FGameplayAbilitySpec* Spec = ASC->FindAbilitySpecFromClass(Ability->GetClass());
	if (Spec)
	{
		// We use the instantiated ability since it has access to the current WeaponComponent
		TArray<UGameplayAbility*> Instances = Spec->GetAbilityInstances();
		if (Instances.Num() > 0)
		{
			Instances[0]->GetCooldownTimeRemainingAndDuration(Spec->Handle, ASC->AbilityActorInfo.Get(), RTime, Duration);
		}
		else
		{
			// Fallback to the default object if no instance is active
			Ability->GetCooldownTimeRemainingAndDuration(Spec->Handle, ASC->AbilityActorInfo.Get(), RTime, Duration);
		}
	}

	Client_ReceiveCooldown(AbilityIndex, RTime);
}

void ACustomControllerBase::Server_RequestCooldownForUnits_Implementation(const TArray<AUnitBase*>& Units, int32 AbilityIndex, TSubclassOf<UGameplayAbilityBase> AbilityClass)
{
	if (!HasAuthority() || !AbilityClass)
	{
		Client_ReceiveCooldown(AbilityIndex, 0.f);
		return;
	}

	// Shortest time left among the units that own the ability. Units without it do not count, and a single
	// ready one makes the button ready - pressing it fires on that one.
	bool bAnyOwner = false;
	float Shortest = TNumericLimits<float>::Max();
	for (AUnitBase* Unit : Units)
	{
		if (!IsValid(Unit) || Unit->IsWorker)
		{
			continue;
		}
		UAbilitySystemComponent* ASC = Unit->GetAbilitySystemComponent();
		if (!ASC || !ASC->FindAbilitySpecFromClass(AbilityClass))
		{
			continue;
		}
		bAnyOwner = true;
		Shortest = FMath::Min(Shortest, GetAbilityCooldownRemaining(Unit, AbilityClass));
		if (Shortest <= 0.f)
		{
			break;
		}
	}

	Client_ReceiveCooldown(AbilityIndex, bAnyOwner ? Shortest : 0.f);
}



void ACustomControllerBase::Server_SpendAbilityPointsForTier_Implementation(
	FGameplayTag TierTag, EGASAbilityInputID AbilityID, int32 AbilityIndex)
{
	if (!TierTag.IsValid())
	{
		return;
	}

	// No point requirement anymore (02.09.2026): the chooser is a template per tier class that
	// is applied automatically. Previously units without points were skipped - then
	// the choice applied to part of the class and not to the rest, which looked like a bug
	// from outside.
	int32 Assigned = 0, Unchanged = 0;
	for (TActorIterator<AAbilityUnit> It(GetWorld()); It; ++It)
	{
		AAbilityUnit* Unit = *It;
		if (!IsValid(Unit) || Unit->TeamId != SelectableTeamId) continue;
		if (!Unit->UnitTags.HasTag(TierTag)) continue;

		if (Unit->ApplyAbilityFromTemplate(AbilityID, AbilityIndex))
		{
			++Assigned;
		}
		else
		{
			++Unchanged;
		}
	}

	// Remember the choice so that units built later get it automatically.
	// Without this the player had to click again after every new unit.
	if (UWorld* WorldPtr = GetWorld())
	{
		if (UAbilityTemplateSubsystem* Templates = WorldPtr->GetSubsystem<UAbilityTemplateSubsystem>())
		{
			Templates->Remember(SelectableTeamId, TierTag, AbilityIndex, AbilityID);
		}
	}

}

bool ACustomControllerBase::TierHasUnitsWithAbilityPoints(FGameplayTag TierTag) const
{
	if (!TierTag.IsValid() || !GetWorld())
	{
		return false;
	}
	for (TActorIterator<AAbilityUnit> It(GetWorld()); It; ++It)
	{
		AAbilityUnit* Unit = *It;
		if (!IsValid(Unit) || Unit->TeamId != SelectableTeamId) continue;
		if (!Unit->UnitTags.HasTag(TierTag)) continue;
		if (Unit->LevelData.AbilityPoints > 0)
		{
			return true;
		}
	}
	return false;
}
