// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AExtendedControllerBase: ability activation, hotkeys, held inputs, cooldowns, auto-ability scroll (split from ExtendedControllerBase.cpp, 22.12.2026 - no logic change).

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


void AExtendedControllerBase::ActivateAbilitiesByIndex_Implementation(AGASUnit* UnitBase, EGASAbilityInputID InputID, int32 InAbilityArrayIndex, const FHitResult& HitResult)
{
	if (IsSpectatorController()) return; // Spectators may select, not command (IsSpectatorController).
	if (!UnitBase)
	{
		return;
	}

	// The StartAbility first - but only towards the AI.
	//
	// The BroodHive carries GA_UpgradeBuildingExtension_Slime_Free as StartAbility. The AI presses
	// its own abilities on the same building as soon as it has resources, and because
	// ActivateAbilityByInputID rejects any further one while one is running, the StartAbility did not
	// get its turn. It should run through ONCE.
	//
	// Only for bIsAi: locking out a human player unannounced for a few seconds
	// would be worse than the problem. AreStartAbilitiesPending() carries a
	// time window so that a never-activating StartAbility does not lock the AI out
	// permanently.
	if (bIsAi)
	{
		if (const AAbilityUnit* AbilityUnit = Cast<AAbilityUnit>(UnitBase))
		{
			if (AbilityUnit->AreStartAbilitiesPending())
			{
				return;
			}
		}
	}

	// bIsAi is exempt: this throttle exists to stop a remote client from spamming the server RPCs, but an AI
	// controller is not remote and reaches these functions through a local call chain that stamps
	// LastAbilityRequestTime on the way in. The next link then measures a delta of 0 against its own stamp and
	// bailed out, so no AI-issued ability ever reached ActivateAbilityByInputID.
	if (!bIsAi && !IsLocalController() && GetWorld()->GetTimeSeconds() - UnitBase->LastAbilityRequestTime < UnitBase->AbilityReactivationThrottle)
	{
		return;
	}
	UnitBase->LastAbilityRequestTime = GetWorld()->GetTimeSeconds();
	UnitBase->LastAbilitySafetyWindowTime = GetWorld()->GetTimeSeconds();

	// Ability Indicator Spawning
	int32 AbilityIndex = static_cast<int32>(InputID) - static_cast<int32>(EGASAbilityInputID::AbilityOne);
	TArray<TSubclassOf<UGameplayAbilityBase>> AbilityArray = GetAbilityArrayForUnit(UnitBase, InAbilityArrayIndex);
	if (AbilityArray.IsValidIndex(AbilityIndex))
	{
		TSubclassOf<UGameplayAbilityBase> AbilityClass = AbilityArray[AbilityIndex];
		// [Queue-on-cooldown] A click-targeted ability can only be queued if the player can still aim it,
		// so the indicator must spawn during cooldown too when UseAbilityQue is set.
		const bool bCooldownBlocksIndicator = AbilityClass
			&& UnitBase->IsAbilityOnCooldownByClass(AbilityClass)
			&& !AbilityClass->GetDefaultObject<UGameplayAbilityBase>()->UseAbilityQue;
		if (AbilityClass && !bCooldownBlocksIndicator)
		{
			const UGameplayAbilityBase* AbilityCDO = AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
			// Don't spawn the mouse-follow indicator for abilities that can't be activated.
			// Ask the same key gate CanActivateAbility uses -- NOT bDisabled directly: an ability that is
			// force-enabled for the team/owner (i.e. unlocked by research) still has bDisabled=true on its
			// asset, and reading the raw flag here hid the indicator for every such ability.
			// Safe on clients: the force/disable registries are replicated via
			// Client_ApplyTeamAbilityKeyToggle / Client_ApplyOwnerAbilityKeyToggle.
			// Draw ONLY for the own player. AAbilityIndicator has bReplicates=false
			// (AbilityIndicator.cpp), so the actor exists only on the machine that
			// spawns it. This function is a server RPC: on a listen server it also runs for the
			// controllers of OTHER players, and the host would have seen their target markers in his own world
			// - including those of the enemy team. For remote clients the guard changes nothing:
			// an actor spawned here was invisible to them anyway, their own marker is set by the
			// client path in ActivateAbilities.
			if (AbilityCDO && AbilityCDO->AbilityIndicatorClass && IsLocalController() && UGameplayAbilityBase::IsAbilityKeyGateOpenForUnit(AbilityCDO, UnitBase))
			{
				HandleAbilityIndicatorStart(AbilityCDO->AbilityIndicatorClass, UnitBase);
			}
		}
	}

	switch (InAbilityArrayIndex)
	{
	case 0:
		ActivateDefaultAbilities(UnitBase, InputID, HitResult);
		break;
	case 1:
		ActivateSecondAbilities(UnitBase, InputID, HitResult);
		break;
	case 2:
		ActivateThirdAbilities(UnitBase, InputID, HitResult);
		break;
	case 3:
		ActivateFourthAbilities(UnitBase, InputID, HitResult);
		break;
	default:
		break;
	}
}

void AExtendedControllerBase::ActivateAbilityArrayThrottled(AGASUnit* UnitBase, EGASAbilityInputID InputID,
	const TArray<TSubclassOf<UGameplayAbilityBase>>* Abilities, const FHitResult& HitResult)
{
	// Shared body of ActivateDefault/Second/Third/FourthAbilities (22.12.2026: the four were identical except for the array).
	if (IsSpectatorController()) return; // Spectators may select, not command (IsSpectatorController).
	if (!UnitBase || !Abilities) return;

	// Server-side throttle to prevent spamming from clients
	// bIsAi is exempt: this throttle exists to stop a remote client from spamming the server RPCs, but an AI
	// controller is not remote and reaches these functions through a local call chain that stamps
	// LastAbilityRequestTime on the way in. The next link then measures a delta of 0 against its own stamp and
	// bailed out, so no AI-issued ability ever reached ActivateAbilityByInputID.
	if (!bIsAi && !IsLocalController() && GetWorld()->GetTimeSeconds() - UnitBase->LastAbilityRequestTime < UnitBase->AbilityReactivationThrottle)
	{
		return;
	}
	UnitBase->LastAbilityRequestTime = GetWorld()->GetTimeSeconds();
	UnitBase->LastAbilitySafetyWindowTime = GetWorld()->GetTimeSeconds();

	if (Abilities->Num() > 0)
	{
		UnitBase->ActivateAbilityByInputID(InputID, *Abilities, HitResult, this);
	}
}

void AExtendedControllerBase::ActivateDefaultAbilities_Implementation(AGASUnit* UnitBase, EGASAbilityInputID InputID, const FHitResult& HitResult)
{
	ActivateAbilityArrayThrottled(UnitBase, InputID, UnitBase ? &UnitBase->DefaultAbilities : nullptr, HitResult);
}

void AExtendedControllerBase::ActivateSecondAbilities_Implementation(AGASUnit* UnitBase, EGASAbilityInputID InputID, const FHitResult& HitResult)
{
	ActivateAbilityArrayThrottled(UnitBase, InputID, UnitBase ? &UnitBase->SecondAbilities : nullptr, HitResult);
}

void AExtendedControllerBase::ActivateThirdAbilities_Implementation(AGASUnit* UnitBase, EGASAbilityInputID InputID, const FHitResult& HitResult)
{
	ActivateAbilityArrayThrottled(UnitBase, InputID, UnitBase ? &UnitBase->ThirdAbilities : nullptr, HitResult);
}

void AExtendedControllerBase::ActivateFourthAbilities_Implementation(AGASUnit* UnitBase, EGASAbilityInputID InputID, const FHitResult& HitResult)
{
	ActivateAbilityArrayThrottled(UnitBase, InputID, UnitBase ? &UnitBase->FourthAbilities : nullptr, HitResult);
}

void AExtendedControllerBase::ActivateAbilities_Implementation(AGASUnit* UnitBase, EGASAbilityInputID InputID, const TArray<TSubclassOf<UGameplayAbilityBase>>& Abilities)
{
	if (IsSpectatorController()) return; // Spectators may select, not command (IsSpectatorController).
	if (!UnitBase)
	{
		return;
	}

	// bIsAi is exempt: this throttle exists to stop a remote client from spamming the server RPCs, but an AI
	// controller is not remote and reaches these functions through a local call chain that stamps
	// LastAbilityRequestTime on the way in. The next link then measures a delta of 0 against its own stamp and
	// bailed out, so no AI-issued ability ever reached ActivateAbilityByInputID.
	if (!bIsAi && !IsLocalController() && GetWorld()->GetTimeSeconds() - UnitBase->LastAbilityRequestTime < UnitBase->AbilityReactivationThrottle)
	{
		return;
	}
	UnitBase->LastAbilityRequestTime = GetWorld()->GetTimeSeconds();
	UnitBase->LastAbilitySafetyWindowTime = GetWorld()->GetTimeSeconds();

	if (UnitBase && Abilities.Num() > 0)
	{
		// Indicator management
		TSubclassOf<UGameplayAbility> AbilityToActivate = UnitBase->GetAbilityForInputID(InputID, Abilities);
		if (AbilityToActivate)
		{
			if (UGameplayAbilityBase* AbilityCDO = Cast<UGameplayAbilityBase>(AbilityToActivate->GetDefaultObject()))
			{
				// Skip the mouse-follow indicator for unusable abilities (see ActivateAbilitiesByIndex).
				// IsLocalController(): see the reasoning there - the marker belongs only to the own player.
				if (AbilityCDO->AbilityIndicatorClass && IsLocalController() && UGameplayAbilityBase::IsAbilityKeyGateOpenForUnit(AbilityCDO, UnitBase))
				{
					HandleAbilityIndicatorStart(AbilityCDO->AbilityIndicatorClass, UnitBase);
					
					// On client, manually set the snapshot to prevent safety cleanup from destroying the indicator
					// before the server replication arrives.
					if (!HasAuthority())
					{
						UnitBase->LastAbilityRequestTime = GetWorld()->GetTimeSeconds();
						UnitBase->LastAbilitySafetyWindowTime = GetWorld()->GetTimeSeconds();
					}
				}
			}
		}

		UnitBase->ActivateAbilityByInputID(InputID, Abilities, FHitResult(), this);
	}
}

void AExtendedControllerBase::ActivateDefaultAbilitiesByTag(EGASAbilityInputID InputID, FGameplayTag Tag)
{
	for (int32 i = 0; i < RTSGameMode->AllUnits.Num(); i++)
	{
		AUnitBase* Unit = Cast<AUnitBase>(RTSGameMode->AllUnits[i]);
		if (Unit && Unit->UnitTags.HasAnyExact(FGameplayTagContainer(Tag)) && (Unit->TeamId == SelectableTeamId))
		{
			ActivateDefaultAbilities_Implementation(Unit, InputID, FHitResult());
		}
	}
}


TArray<TSubclassOf<UGameplayAbilityBase>> AExtendedControllerBase::GetAbilityArrayForUnit(AGASUnit* Unit, int32 InAbilityArrayIndex)
{
	if (!Unit) return TArray<TSubclassOf<UGameplayAbilityBase>>();
	
	int32 IndexToUse = (InAbilityArrayIndex != -1) ? InAbilityArrayIndex : AbilityArrayIndex;

	switch (IndexToUse)
	{
	case 0:
		return Unit->DefaultAbilities;
	case 1:
		return Unit->SecondAbilities;
	case 2:
		return Unit->ThirdAbilities;
	case 3:
		return Unit->FourthAbilities;
	default:
		return Unit->DefaultAbilities;
	}
}

TArray<TSubclassOf<UGameplayAbilityBase>> AExtendedControllerBase::GetAbilityArrayByIndex()
{

	if (!SelectedUnits.Num()) return TArray<TSubclassOf<UGameplayAbilityBase>>();
	if (CurrentUnitWidgetIndex < 0 || CurrentUnitWidgetIndex >= SelectedUnits.Num()) return TArray<TSubclassOf<UGameplayAbilityBase>>();
	
	return GetAbilityArrayForUnit(SelectedUnits[CurrentUnitWidgetIndex]);
}

TArray<UGameplayAbilityBase*> AExtendedControllerBase::GetAbilityObjectArrayByIndex()
{
	if (!SelectedUnits.Num()) return TArray<UGameplayAbilityBase*>();
	if (CurrentUnitWidgetIndex < 0 || CurrentUnitWidgetIndex >= SelectedUnits.Num()) return TArray<UGameplayAbilityBase*>();
	if (!SelectedUnits[CurrentUnitWidgetIndex]) return TArray<UGameplayAbilityBase*>();

	AGASUnit* Unit = Cast<AGASUnit>(SelectedUnits[CurrentUnitWidgetIndex]);
	if (!Unit) return TArray<UGameplayAbilityBase*>();

	TArray<UGameplayAbilityBase*> AbilityObjects;
	TArray<TSubclassOf<UGameplayAbilityBase>> AbilityClasses = GetAbilityArrayByIndex();

	for (const TSubclassOf<UGameplayAbilityBase>& AbilityClass : AbilityClasses)
	{
		if (UGameplayAbilityBase* Obj = Unit->GetAbilityDisplayObject(AbilityClass))
		{
			AbilityObjects.Add(Obj);
		}
	}

	return AbilityObjects;
}

void AExtendedControllerBase::AddAbilityIndex(int Add)
{
	if (!SelectedUnits.Num()) return;
	if (CurrentUnitWidgetIndex < 0 || CurrentUnitWidgetIndex >= SelectedUnits.Num()) return;
	if (!SelectedUnits[CurrentUnitWidgetIndex]) return;

	// The player scrolls by hand: an armed auto scroll must not jump somewhere else afterwards.
	DisarmAutoAbilityScroll();

	int NewIndex = AbilityArrayIndex+=Add;


	if (NewIndex < 0)
	{
		NewIndex = MaxAbilityArrayIndex;
		AddToCurrentUnitWidgetIndex(Add);
	}

	if (NewIndex == 0 && !SelectedUnits[CurrentUnitWidgetIndex]->DefaultAbilities.Num())
		NewIndex+=Add;
	
	if (NewIndex == 1 && !SelectedUnits[CurrentUnitWidgetIndex]->SecondAbilities.Num())
		NewIndex+=Add;
	 
	if (NewIndex == 2 && !SelectedUnits[CurrentUnitWidgetIndex]->ThirdAbilities.Num())
		NewIndex+=Add;
	
	if (NewIndex == 3 && !SelectedUnits[CurrentUnitWidgetIndex]->FourthAbilities.Num())
		NewIndex+=Add;

	if (NewIndex == 2 && !SelectedUnits[CurrentUnitWidgetIndex]->ThirdAbilities.Num())
		NewIndex+=Add;

	if (NewIndex == 1 && !SelectedUnits[CurrentUnitWidgetIndex]->SecondAbilities.Num())
		NewIndex+=Add;

	if (NewIndex == 0 && !SelectedUnits[CurrentUnitWidgetIndex]->DefaultAbilities.Num())
		NewIndex+=Add;

	if (NewIndex > MaxAbilityArrayIndex)
	{
		NewIndex = 0;
		AddToCurrentUnitWidgetIndex(Add);
	}
	
	AbilityArrayIndex=NewIndex;
}


// Hotkey without a selection picks a worker near the camera. Busy workers only come second: a worker that is
// repairing (or on its way to) would be pulled off the repair by the build key. Preferred are workers that
// gather (or walk to a resource / back to base with cargo) and idle ones; within a tier the closest wins.
static AUnitBase* PickWorkerForHotkey(UWorld* World, const TArray<AActor*>& AllUnits, const FVector& Position, int32 PlayerTeamId)
{
	const FMassEntityManager* EM = nullptr;
	if (UMassEntitySubsystem* MassSubsystem = World ? World->GetSubsystem<UMassEntitySubsystem>() : nullptr)
	{
		EM = &MassSubsystem->GetEntityManager();
	}
	auto HasTag = [EM](const AUnitBase* Unit, const UScriptStruct* Tag)
	{
		if (!EM || !Unit->MassActorBindingComponent)
		{
			return false;
		}
		const FMassEntityHandle H = Unit->MassActorBindingComponent->GetMassEntityHandle();
		return EM->IsEntityValid(H) && DoesEntityHaveTag(*EM, H, Tag);
	};

	AUnitBase* Best = nullptr;
	int32 BestTier = MAX_int32;
	float BestDistSq = FLT_MAX;
	for (AActor* UnitActor : AllUnits)
	{
		AUnitBase* Unit = Cast<AUnitBase>(UnitActor);
		// cargo in a transporter is not selectable
		if (!Unit || !Unit->IsWorker || Unit->TeamId != PlayerTeamId || Unit->BuildArea || !Unit->CanBeSelected
			|| Unit->IsInsideTransport || Unit->GetUnitState() == UnitData::Dead)
		{
			continue;
		}
		const UnitData::EState S = Unit->GetUnitState();
		int32 Tier = 1; // idle or anything else
		if (S == UnitData::Build || S == UnitData::GoToBuild || Unit->CurrentDraggedWorkArea
			|| HasTag(Unit, FMassStateBuildTag::StaticStruct()) || HasTag(Unit, FMassStateGoToBuildTag::StaticStruct()))
		{
			Tier = 3;
		}
		else if (S == UnitData::Repair || S == UnitData::GoToRepair
			|| HasTag(Unit, FMassStateRepairTag::StaticStruct()) || HasTag(Unit, FMassStateGoToRepairTag::StaticStruct()))
		{
			Tier = 2;
		}
		else if (S == UnitData::ResourceExtraction || S == UnitData::GoToResourceExtraction || S == UnitData::GoToBase
			|| HasTag(Unit, FMassStateResourceExtractionTag::StaticStruct())
			|| HasTag(Unit, FMassStateGoToResourceExtractionTag::StaticStruct())
			|| HasTag(Unit, FMassStateGoToBaseTag::StaticStruct()))
		{
			Tier = 0;
		}
		const float DistSq = FVector::DistSquared(Position, Unit->GetMassActorLocation());
		if (Tier < BestTier || (Tier == BestTier && DistSq < BestDistSq))
		{
			Best = Unit;
			BestTier = Tier;
			BestDistSq = DistSq;
		}
	}
	return Best;
}

void AExtendedControllerBase::GetClosestUnitTo(FVector Position, int PlayerTeamId, EGASAbilityInputID InputID)
{
		if(!RTSGameMode || !RTSGameMode->AllUnits.Num()) return;

		AUnitBase* ClosestUnit = PickWorkerForHotkey(GetWorld(), RTSGameMode->AllUnits, Position, PlayerTeamId);

		if (ClosestUnit)
		{
	
			if (!bIsAi) ClosestUnit->SetSelected();
			SelectedUnits.Emplace(ClosestUnit);
			HUDBase->SetUnitSelected(ClosestUnit, bIsAi);
			AbilityArrayIndex = 0;
		}
}

void AExtendedControllerBase::ServerGetClosestUnitTo_Implementation(FVector Position, int PlayerTeamId, EGASAbilityInputID InputID)
{
	if (IsSpectatorController()) return; // Spectators may select, not command (IsSpectatorController).
	if(!RTSGameMode || !RTSGameMode->AllUnits.Num()) return;

	AUnitBase* ClosestUnit = PickWorkerForHotkey(GetWorld(), RTSGameMode->AllUnits, Position, PlayerTeamId);

	// After finding the closest unit, notify the client
	ClientReceiveClosestUnit(ClosestUnit, InputID);
	//ActivateDefaultAbilities_Implementation(ClosestUnit, InputID, FHitResult());
}

void AExtendedControllerBase::ClientReceiveClosestUnit_Implementation(AUnitBase* ClosestUnit, EGASAbilityInputID InputID)
{
	if (bIsAi) return;

	if (ClosestUnit)
	{
		if (AGASUnit* GASUnit = Cast<AGASUnit>(ClosestUnit))
		{
			if (GASUnit->IsAnyAbilityActive())
			{
				return;
			}
		}

		ClosestUnit->SetSelected();
		SelectedUnits.Emplace(ClosestUnit);
		HUDBase->SetUnitSelected(ClosestUnit, bIsAi);

		// Check if the ability being activated requires rotation
		int32 AbilityIndex = static_cast<int32>(InputID) - static_cast<int32>(EGASAbilityInputID::AbilityOne);
		TArray<TSubclassOf<UGameplayAbilityBase>> AbilityArray = GetAbilityArrayForUnit(ClosestUnit);

		bool bIsOnCooldown = false;
		if (AbilityArray.IsValidIndex(AbilityIndex))
		{
			if (AGASUnit* GASUnit = Cast<AGASUnit>(ClosestUnit))
			{
				bIsOnCooldown = GASUnit->IsAbilityOnCooldownByClass(AbilityArray[AbilityIndex]);
			}
		}

		if (AbilityArray.IsValidIndex(AbilityIndex) && AbilityArray[AbilityIndex] && AbilityArray[AbilityIndex].GetDefaultObject()->bRotateUnitsToMouse && !bIsOnCooldown)
		{
			TArray<AUnitBase*> TargetUnits = { ClosestUnit };
			BatchSetRotateToMouseTagLocally(TargetUnits, true);
			Server_BatchSetRotateToMouseTag(TargetUnits, true);
		}
	}
	// Update your local CloseUnit reference with ClosestUnit here.
	// Example:
	// CloseUnit = ClosestUnit;
}

void AExtendedControllerBase::ActivateKeyboardAbilitiesOnCloseUnits(EGASAbilityInputID InputID, FVector CameraLocation, int PlayerTeamId, AHUDBase* HUD)
{
	// Spectators may select but not command (see IsSpectatorController).
	if (IsSpectatorController()) return;


	if (HasAuthority())
	{
		GetClosestUnitTo(CameraLocation, PlayerTeamId, InputID);
	}
	else
	{
		// If we are on the client, request it from the server.
		ServerGetClosestUnitTo(CameraLocation, PlayerTeamId, InputID);
	}
}

void AExtendedControllerBase::ClearMassStateTagsLocally(FMassEntityHandle Entity, FMassEntityManager& EntityManager)
{
	if (!Entity.IsValid()) return;

	// Update StoredLocation to prevent the unit from running back to an old location on the client
	if (const FTransformFragment* TransformFrag = EntityManager.GetFragmentDataPtr<FTransformFragment>(Entity))
	{
		if (FMassAIStateFragment* StateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity))
		{
			StateFrag->StoredLocation = TransformFrag->GetTransform().GetLocation();
		}
	}

	EntityManager.Defer().RemoveTag<FMassStateRunTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStateChaseTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStateAttackTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStatePatrolTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStatePatrolRandomTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStatePatrolIdleTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStateGoToBaseTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStateGoToBuildTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStateGoToResourceExtractionTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStateBuildTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStateResourceExtractionTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStateGoToRepairTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStateRepairTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStateEvasionTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStateChargingTag>(Entity);
	EntityManager.Defer().RemoveTag<FMassStateCastingTag>(Entity);
	// Pause MUST be stripped before parking the unit in Idle. Idle+Pause matches NEITHER
	// UIdleStateProcessor (excludes Pause, IdleStateProcessor.cpp:59) NOR UPauseStateProcessor
	// (excludes Idle, PauseStateProcessor.cpp:64), and UZeroStateTagRecoveryProcessor excludes both
	// (:43-44) -> the entity matches no query at all, StateTimer never advances and the unit is frozen
	// permanently, with UnitClientTagSyncProcessor pinning the actor state (and therefore the animation)
	// to Pause every frame. See the same analysis at UnitMassTag.h:1917. That comment assumed every
	// Idle+Pause producer was a Pause producer; this function is the mirror case - an Idle producer that
	// did not strip Pause - and it runs on EVERY ability activation with bStopMovementOnActivation.
	EntityManager.Defer().RemoveTag<FMassStatePauseTag>(Entity);

	EntityManager.Defer().AddTag<FMassStateIdleTag>(Entity);
}

TArray<AUnitBase*> AExtendedControllerBase::GetAndPrepareAbilityTargets(TSubclassOf<UGameplayAbilityBase> AbilityClass, int32 AbilityIndex)
{
	TArray<AUnitBase*> PotentialUnits;
	if (!AbilityClass || SelectedUnits.Num() == 0) return PotentialUnits;

	const UGameplayAbilityBase* AbilityCDO = AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
    
	// 1. Filtering & Client-Side Prediction Reset
	for (AUnitBase* Unit : SelectedUnits)
	{
		if (Unit && Unit->CanActivateAbilities && !Unit->IsWorker)
		{
			bool bUnitOnCooldown = false;
			AGASUnit* GASUnit = Cast<AGASUnit>(Unit);
			if (GASUnit)
			{
				TArray<TSubclassOf<UGameplayAbilityBase>> UnitAbilityArray = GetAbilityArrayForUnit(Unit);
				if (UnitAbilityArray.IsValidIndex(AbilityIndex))
				{
					bUnitOnCooldown = GASUnit->IsAbilityOnCooldownByClass(UnitAbilityArray[AbilityIndex]);
				}
			}

			// [Queue-on-cooldown] With UseAbilityQue the press must still reach the unit while the
			// ability is on cooldown: AGASUnit::ActivateAbilityByInputID enqueues it when
			// TryActivateAbilityByClass fails and retries after AbilityReactivationThrottle. Filtering
			// the unit out here left TargetUnits empty, so the press never arrived anywhere at all.
			if (!bUnitOnCooldown || AbilityCDO->UseAbilityQue)
			{
				PotentialUnits.Add(Unit);

				// A press that only gets QUEUED must not run the client-side prediction reset below -
				// the unit keeps doing what it is doing until the queued ability actually starts.
				// Cooldown counts as "queued for later" too.
				const bool bWillQueue = GASUnit && AbilityCDO->UseAbilityQue
					&& (GASUnit->IsAnyAbilityActive() || bUnitOnCooldown);

				// [Cast-reset fix] Neither may a press that will be DROPPED. With UseAbilityQue == false
				// and an ability already running, ActivateAbilityByInputID returns early and the caller
				// drops the press - but ClearMassStateTagsLocally has by then already stripped
				// FMassStateCastingTag and parked the entity in Idle, so the RUNNING cast loses its
				// state and its StateTimer restarts once the tag returns. Measured on GA_Siege_Tank_AH
				// (CastTime 3.5 s): 3.70 s for a single press, 5.49 s with 4 extra presses, 6.27 s with 10.
				const bool bWillBeDropped = GASUnit && !AbilityCDO->UseAbilityQue
					&& !AbilityCDO->bRunsBesideAbilitySlot && GASUnit->IsAnyAbilityActive();

				// Beside the slot nothing stops: clearing the state tags here wiped the running production cast.
				if (!bWillQueue && !bWillBeDropped && AbilityCDO->bStopMovementOnActivation && !AbilityCDO->bRunsBesideAbilitySlot && Unit->MassActorBindingComponent)
				{
					FMassEntityHandle Entity = Unit->MassActorBindingComponent->GetMassEntityHandle();
					if (UMassEntitySubsystem* MassSubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>())
					{
						ClearMassStateTagsLocally(Entity, MassSubsystem->GetMutableEntityManager());
					}
				}
			}
		}
	}

	// 2. Filter by AbilitySelectionTag
	TArray<AUnitBase*> FinalUnits;
	if (PotentialUnits.Num() > 0)
	{
		AUnitBase* CurrentUnit = SelectedUnits.IsValidIndex(CurrentUnitWidgetIndex) ? SelectedUnits[CurrentUnitWidgetIndex] : SelectedUnits[0];
		
		for (AUnitBase* Unit : PotentialUnits)
		{
			if (Unit->AbilitySelectionTag == CurrentUnit->AbilitySelectionTag)
			{
				FinalUnits.Add(Unit);
			}
		}

		// Fallback: if no unit matches the tag (or all do), take the filtered potential units
		if (FinalUnits.Num() == 0) FinalUnits = PotentialUnits;
	}

	// 3. Apply Batch Rotation Tag if defined in CDO
	if (AbilityCDO->bRotateUnitsToMouse && FinalUnits.Num() > 0)
	{
		BatchSetRotateToMouseTagLocally(FinalUnits, true);
		Server_BatchSetRotateToMouseTag(FinalUnits, true);
	}

	return FinalUnits;
}

bool AExtendedControllerBase::GetAbilityHitResultForAI(FHitResult& OutHit) const
{
	const APawn* AgentPawn = GetPawn();
	UWorld* World = GetWorld();
	if (!AgentPawn || !World)
	{
		return false;
	}

	const FVector Origin = AgentPawn->GetActorLocation();
	const FVector Start = Origin + FVector(0.f, 0.f, 1000.f);
	const FVector End = Origin - FVector(0.f, 0.f, 100000.f);

	FCollisionQueryParams Params;
	Params.AddIgnoredActor(AgentPawn);

	if (World->LineTraceSingleByChannel(OutHit, Start, End, ECC_Visibility, Params) && OutHit.bBlockingHit)
	{
		return true;
	}

	// No ground below the agent (it can drift past the landscape edge). Hand back its own position as a
	// blocking hit anyway: the placement checks in DropWorkAreaForUnit then reject it properly, instead of
	// the ability silently doing nothing because the hit was invalid.
	OutHit = FHitResult();
	OutHit.bBlockingHit = true;
	OutHit.Location = Origin;
	OutHit.ImpactPoint = Origin;
	OutHit.TraceStart = Start;
	OutHit.TraceEnd = End;
	return true;
}

void AExtendedControllerBase::ActivateKeyboardAbilitiesOnMultipleUnits(EGASAbilityInputID InputID)
{
	// Spectators may select but not command (see IsSpectatorController).
	if (IsSpectatorController()) return;

	if (AltIsPressed || IsCtrlPressed)
	{
		// DIAGNOSTIC hotkey stuck (28.11.2026, stays until called off): a number key that does nothing because of a
		// modifier flag. See LogHotkeyNoEffect.
		return;
	}

	// 1. Identify the ability class from the current selection and InputID
	int32 AbilityIndex = static_cast<int32>(InputID) - static_cast<int32>(EGASAbilityInputID::AbilityOne);
	TArray<TSubclassOf<UGameplayAbilityBase>> AbilityArray = GetAbilityArrayByIndex();
	TSubclassOf<UGameplayAbilityBase> AbilityClass = AbilityArray.IsValidIndex(AbilityIndex) ? AbilityArray[AbilityIndex] : nullptr;

	FHitResult Hit;
	if (bIsAi)
	{
		// The agent has no cursor, so the ground under its pawn stands in for the click position.
		// That is the same spot ARLAgent drops the work area at, so decision and placement agree.
		GetAbilityHitResultForAI(Hit);
	}
	else if (IsLocalController())
	{
		GetHitResultUnderCursor(ECollisionChannel::ECC_Visibility, false, Hit);
	}
	else
	{
		Hit.ImpactPoint = ReplicatedMouseLocation;
		Hit.Location = ReplicatedMouseLocation;
	}

	if (IsLocalController() && AbilitySound)
	{
		UGameplayStatics::PlaySound2D(this, AbilitySound, GetSoundMultiplier());
	}
	
	bool bActivatedAny = false;

	if (SelectedUnits.Num() > 0)
	{
		// Validate CurrentUnitWidgetIndex is within bounds
		if (CurrentUnitWidgetIndex < 0 || CurrentUnitWidgetIndex >= SelectedUnits.Num())
		{
			CurrentUnitWidgetIndex = 0;
		}

		AUnitBase* CurrentUnit = SelectedUnits[CurrentUnitWidgetIndex];

		// A human picks WHICH worker builds by focusing it, so the single-unit path below is right for a
		// player and stays untouched. The agent has no focus: it selects every worker it owns and the
		// press always landed on SelectedUnits[0] - the same worker every single time. Whenever that one
		// worker was walking, mining or already carrying a build order, EVERY build attempt failed
		// silently while dozens of idle workers stood next to it. That is why whole factions produced
		// nothing: no pod, so CtrlQ stays 0, so the worker AND combat rules are all blocked at once.
		if (bIsAi && CurrentUnit && CurrentUnit->IsWorker)
		{
			for (AUnitBase* Candidate : SelectedUnits)
			{
				if (!IsValid(Candidate) || !Candidate->IsWorker || !Candidate->CanActivateAbilities)
				{
					continue;
				}
				// Skip anyone already committed to a build. A worker that is dragging a ghost OR already
				// assigned to a site must not be handed a second order: taking it re-points its BuildArea,
				// which purges it from the previous site, and that site then stands at zero workers and is
				// abandoned. That is how sites piled up unmanned while the agent kept ordering more.
				if (Candidate->CurrentDraggedWorkArea || Candidate->BuildArea ||
					Candidate->GetUnitState() == UnitData::Dead)
				{
					continue;
				}

				CurrentUnit = Candidate;
				break;
			}
		}
		else if (CurrentUnit && CurrentUnit->IsWorker && SelectedUnits.Num() > 1)
		{
			// A player with several workers selected: the build key goes to the focused worker - unless that
			// one is busy building (it would leave its site) or repairing. Then take a free worker of the
			// selection, a repairing one only when no free one is there.
			// The Mass state tag is the truth: a worker sent to repair while a placeholder state ran gets the
			// GoToRepair TAG at once, but its actor UnitState keeps the old value for a while - it then looked
			// free, was picked first and the build key pulled it off the repair. Check both.
			UMassEntitySubsystem* StateMassSubsystem = GetWorld() ? GetWorld()->GetSubsystem<UMassEntitySubsystem>() : nullptr;
			auto HasStateTag = [StateMassSubsystem](const AUnitBase* W, const UScriptStruct* Tag)
			{
				if (!StateMassSubsystem || !W->MassActorBindingComponent)
				{
					return false;
				}
				const FMassEntityManager& EM = StateMassSubsystem->GetEntityManager();
				const FMassEntityHandle H = W->MassActorBindingComponent->GetMassEntityHandle();
				return EM.IsEntityValid(H) && DoesEntityHaveTag(EM, H, Tag);
			};
			auto IsBuilding = [&HasStateTag](const AUnitBase* W)
			{
				const UnitData::EState S = W->GetUnitState();
				return W->CurrentDraggedWorkArea || W->BuildArea || S == UnitData::Build || S == UnitData::GoToBuild
					|| HasStateTag(W, FMassStateBuildTag::StaticStruct()) || HasStateTag(W, FMassStateGoToBuildTag::StaticStruct());
			};
			auto IsRepairing = [&HasStateTag](const AUnitBase* W)
			{
				const UnitData::EState S = W->GetUnitState();
				return S == UnitData::Repair || S == UnitData::GoToRepair
					|| HasStateTag(W, FMassStateRepairTag::StaticStruct()) || HasStateTag(W, FMassStateGoToRepairTag::StaticStruct());
			};
			if (IsBuilding(CurrentUnit) || IsRepairing(CurrentUnit))
			{
				AUnitBase* Repairing = nullptr;
				AUnitBase* Free = nullptr;
				for (AUnitBase* Candidate : SelectedUnits)
				{
					if (!IsValid(Candidate) || !Candidate->IsWorker || !Candidate->CanActivateAbilities
						|| Candidate->GetUnitState() == UnitData::Dead || IsBuilding(Candidate))
					{
						continue;
					}
					if (!IsRepairing(Candidate))
					{
						Free = Candidate;
						break;
					}
					if (!Repairing)
					{
						Repairing = Candidate;
					}
				}
				if (Free)
				{
					CurrentUnit = Free;
				}
				else if (Repairing && IsBuilding(CurrentUnit))
				{
					CurrentUnit = Repairing;
				}
			}
		}

		// Special case: if the currently focused unit is a worker, we only activate for it
		if (CurrentUnit && CurrentUnit->IsWorker && CurrentUnit->CanActivateAbilities)
		{
			if (AGASUnit* GASUnit = Cast<AGASUnit>(CurrentUnit))
			{
				GASUnit->LastAbilityRequestTime = GetWorld()->GetTimeSeconds();
				GASUnit->LastAbilitySafetyWindowTime = GetWorld()->GetTimeSeconds();
				ActivateAbilitiesByIndex_Implementation(GASUnit, InputID, AbilityArrayIndex, Hit);
			}
			bActivatedAny = true;
			if (IsLocalController() && HUDBase)
			{
				HUDBase->SetUnitSelected(CurrentUnit, bIsAi);
				CurrentUnitWidgetIndex = 0;
				SelectedUnits = HUDBase->SelectedUnits;
			}
		}
		else if (bIsAi)
		{
			// The batch path below resolves ONE ability class from the focused unit and then only
			// activates units that own exactly that class. A player focuses deliberately, so that is
			// correct for him - but the agent selects a whole tag group at once. With a CarapacePod first
			// in the selection the class became "build NeedleWing", and the LarvalPods - the only thing
			// that makes workers - were never pressed at all. Measured: BroodMite_Priority fired 114
			// times, every LarvalPod sat Idle with timer 0, and the Xeno ran down to ZERO workers.
			// Resolve the ability per unit instead, so every producer runs its own slot.
			for (AUnitBase* Unit : SelectedUnits)
			{
				if (!IsValid(Unit) || Unit->IsWorker || !Unit->CanActivateAbilities ||
					Unit->GetUnitState() == UnitData::Dead)
				{
					continue;
				}

				const TArray<TSubclassOf<UGameplayAbilityBase>> UnitAbilities = GetAbilityArrayForUnit(Unit);
				if (!UnitAbilities.IsValidIndex(AbilityIndex) || !UnitAbilities[AbilityIndex])
				{
					continue;
				}

				AGASUnit* GASUnit = Cast<AGASUnit>(Unit);
				if (!GASUnit)
				{
					continue;
				}

				const UGameplayAbilityBase* UnitAbilityCDO = UnitAbilities[AbilityIndex]->GetDefaultObject<UGameplayAbilityBase>();
				if (GetWorld()->GetTimeSeconds() - GASUnit->LastAbilityRequestTime < GASUnit->AbilityReactivationThrottle)
				{
					continue;
				}
				if (UnitAbilityCDO && !UnitAbilityCDO->UseAbilityQue && !UnitAbilityCDO->bRunsBesideAbilitySlot && GASUnit->IsAnyAbilityActive())
				{
					continue;
				}

				GASUnit->LastAbilityRequestTime = GetWorld()->GetTimeSeconds();
				GASUnit->LastAbilitySafetyWindowTime = GetWorld()->GetTimeSeconds();
				ActivateAbilitiesByIndex_Implementation(GASUnit, InputID, AbilityArrayIndex, Hit);
				bActivatedAny = true;
			}
		}
		else
		{
			// Batch activation logic for non-workers
			TArray<AUnitBase*> TargetUnits = GetAndPrepareAbilityTargets(AbilityClass, AbilityIndex);

			if (TargetUnits.Num() > 0)
			{
				const UGameplayAbilityBase* AbilityCDO = AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
				
				for (AUnitBase* Unit : TargetUnits)
				{
					if (AGASUnit* GASUnit = Cast<AGASUnit>(Unit))
					{
						// Strict throttle for re-activation to ensure consistency between host and client
						if (GetWorld()->GetTimeSeconds() - GASUnit->LastAbilityRequestTime < GASUnit->AbilityReactivationThrottle)
						{
							continue;
						}

						if (!AbilityCDO->UseAbilityQue && !AbilityCDO->bRunsBesideAbilitySlot && GASUnit->IsAnyAbilityActive())
						{
							continue;
						}

						GASUnit->LastAbilityRequestTime = GetWorld()->GetTimeSeconds();
						GASUnit->LastAbilitySafetyWindowTime = GetWorld()->GetTimeSeconds();
						ActivateAbilitiesByIndex_Implementation(GASUnit, InputID, AbilityArrayIndex, Hit);
						bActivatedAny = true;
					}
				}
			}

			// A player fired a combat unit's ability: from now on the page may move on to the next group
			// as soon as this one has nothing left to fire (TickAutoAbilityScroll, every widget update).
			if (bActivatedAny && bAutoAbilityScroll && IsLocalController() && CurrentUnit && !CurrentUnit->IsWorker && !CurrentUnit->bIsBuilding)
			{
				AutoAbilityScrollArmedUntil = GetWorld()->GetTimeSeconds() + AutoAbilityScrollWindow;
				AutoAbilityScrollFrom = CurrentUnit;
			}
		}
	}
	else if (CameraUnitWithTag && CameraUnitWithTag->CanActivateAbilities)
	{
		if (IsLocalController())
		{
			if (!bIsAi) CameraUnitWithTag->SetSelected();
			SelectedUnits.Emplace(CameraUnitWithTag);
			if (HUDBase) HUDBase->SetUnitSelected(CameraUnitWithTag, bIsAi);
		}

		TArray<TSubclassOf<UGameplayAbilityBase>> CameraAbilityArray = GetAbilityArrayForUnit(CameraUnitWithTag);

		if (CameraAbilityArray.IsValidIndex(AbilityIndex) && CameraAbilityArray[AbilityIndex])
		{
			TSubclassOf<UGameplayAbilityBase> CameraAbilityClass = CameraAbilityArray[AbilityIndex];
			const UGameplayAbilityBase* AbilityCDO = CameraAbilityClass->GetDefaultObject<UGameplayAbilityBase>();

			if (AGASUnit* GASUnit = Cast<AGASUnit>(CameraUnitWithTag))
			{
				// Strict throttle for re-activation to ensure consistency between host and client
				if (GetWorld()->GetTimeSeconds() - GASUnit->LastAbilityRequestTime < GASUnit->AbilityReactivationThrottle) return;

				if (!AbilityCDO->UseAbilityQue && GASUnit->IsAnyAbilityActive()) return;
				// [Queue-on-cooldown] With UseAbilityQue the press must reach AGASUnit::ActivateAbilityByInputID
				// even while the ability is on cooldown: TryActivateAbilityByClass fails there and the ability
				// is enqueued + retried (GASUnit.cpp). Returning here skipped the queue entirely.
				if (!AbilityCDO->UseAbilityQue && GASUnit->IsAbilityOnCooldownByClass(CameraAbilityClass)) return;
				
				GASUnit->LastAbilityRequestTime = GetWorld()->GetTimeSeconds();
				GASUnit->LastAbilitySafetyWindowTime = GetWorld()->GetTimeSeconds();
				ActivateAbilitiesByIndex_Implementation(GASUnit, InputID, AbilityArrayIndex, Hit);
				bActivatedAny = true;
			}
		}
	}
	else if (IsLocalController() && HUDBase)
	{
		FVector CameraLocation = GetPawn()->GetActorLocation();
		ActivateKeyboardAbilitiesOnCloseUnits(InputID, CameraLocation, SelectableTeamId, HUDBase);
	}

	if (bActivatedAny)
	{
		bUsedKeyboardAbilityBeforeClick = true;
	}
	else if (IsLocalController() && !bIsAi)
	{
		LogHotkeyNoEffect(InputID, AbilityClass);
	}
}

void AExtendedControllerBase::LogHotkeyNoEffect(EGASAbilityInputID InputID, TSubclassOf<UGameplayAbilityBase> AbilityClass) const
{
	// DIAGNOSTIC hotkey stuck (28.11.2026, user: "1,2,3,4 sometimes hangs, Tab repairs it"). Stays
	// until called off. Only writes when a number key triggered NOTHING - together with the Tab line
	// ([HotkeyDiag] Tab ...) this shows which state is stuck: selection controller vs. HUD, page, focus.
	const AUnitBase* Focused = SelectedUnits.IsValidIndex(CurrentUnitWidgetIndex) ? SelectedUnits[CurrentUnitWidgetIndex] : nullptr;
}

void AExtendedControllerBase::SetAbilityInputHeld(EGASAbilityInputID InputID, bool bIsHeld)
{
	if (bIsHeld)
	{
		HeldAbilityInputs.Add(InputID);
	}
	else
	{
		HeldAbilityInputs.Remove(InputID);
		Server_StopContinuousAbility(InputID, SelectedUnits);
	}
}

void AExtendedControllerBase::ClearHeldAbilityInputs()
{
	if (HeldAbilityInputs.IsEmpty()) return;

	// Copy first: SetAbilityInputHeld mutates the set while we iterate.
	TArray<EGASAbilityInputID> StillHeld = HeldAbilityInputs.Array();
	for (EGASAbilityInputID InputID : StillHeld)
	{
		SetAbilityInputHeld(InputID, false);
	}
	HeldAbilityInputs.Empty();
}

void AExtendedControllerBase::Server_StopContinuousAbility_Implementation(EGASAbilityInputID InputID, const TArray<AUnitBase*>& Units)
{
	for (AUnitBase* Unit : Units)
	{
		if (AGASUnit* GASUnit = Cast<AGASUnit>(Unit))
		{
			if (GASUnit->ActivatedAbilityInstance && 
				GASUnit->ActivatedAbilityInstance->AbilityInputID == InputID &&
				GASUnit->ActivatedAbilityInstance->bIsContinuousAbility) 
			{
				GASUnit->NotifyInputReleased(InputID);
			}
		}
	}
}



void AExtendedControllerBase::SetAbilityEnabledByKey(AUnitBase* UnitBase, const FString& Key, bool bEnable)
{
	const FString NormalizedKey = NormalizeAbilityKey(Key);
	
	if (UnitBase && UnitBase->HasAuthority())
	{
		if (UWorld* World = GetWorld())
		{
			int32 SentCount = 0;
			for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
			{
				ACustomControllerBase* CustomPC = Cast<ACustomControllerBase>(It->Get());
				if (!CustomPC) continue;
				if (CustomPC->SelectableTeamId == UnitBase->TeamId)
				{
					CustomPC->Client_ApplyOwnerAbilityKeyToggle(UnitBase, NormalizedKey, bEnable);
					++SentCount;
				}
			}
		}
	}
}

void AExtendedControllerBase::AddToCurrentUnitWidgetIndex(int Add)
{
	const int NumUnits = SelectedUnits.Num();
	if (NumUnits == 0 || !SelectedUnits.IsValidIndex(CurrentUnitWidgetIndex))
	{
		return;
	}

	const int StartIndex = CurrentUnitWidgetIndex;
	if (!SelectedUnits[StartIndex]) return;
	const FGameplayTag CurrentTag = SelectedUnits[StartIndex]->AbilitySelectionTag;

	int visited = 0;       // how many units (including empty‑ability ones) we've stepped past
	int defaultHits = 0;   // how many times we've landed on a unit with DefaultAbilities.Num() > 0

	// Single loop over at most 'NumUnits' steps:
	while (visited < NumUnits)
	{
		// advance & wrap
 	CurrentUnitWidgetIndex = (CurrentUnitWidgetIndex + Add + NumUnits) % NumUnits;

		// if this unit has no default abilities, skip it
		if (!SelectedUnits[CurrentUnitWidgetIndex] || SelectedUnits[CurrentUnitWidgetIndex]->DefaultAbilities.Num() == 0)
		{
			visited++;
			continue;
		}

		// we found one with at least DefaultAbilities
		defaultHits++;

		// if the tag changed, or we looped all the way back to where we started, stop here
		if (SelectedUnits[CurrentUnitWidgetIndex] && (SelectedUnits[CurrentUnitWidgetIndex]->AbilitySelectionTag != CurrentTag ||
			CurrentUnitWidgetIndex == StartIndex))
		{
			break;
		}

		// otherwise it was the same-tag unit, count it and keep going
		visited++;
	}

	// if we never encountered *any* unit with DefaultAbilities, undo the move
	if (defaultHits == 0)
	{
		CurrentUnitWidgetIndex = StartIndex;
	}
}

float AExtendedControllerBase::GetAbilityCooldownRemaining(AUnitBase* Unit, TSubclassOf<UGameplayAbilityBase> AbilityClass)
{
	if (!Unit || !AbilityClass)
	{
		return 0.f;
	}
	UAbilitySystemComponent* ASC = Unit->GetAbilitySystemComponent();
	if (!ASC || !ASC->AbilityActorInfo.IsValid())
	{
		return 0.f;
	}
	FGameplayAbilitySpec* Spec = ASC->FindAbilitySpecFromClass(AbilityClass);
	if (!Spec)
	{
		return 0.f;
	}
	float Remaining = 0.f;
	float Duration = 0.f;
	// The instance knows its own WeaponComponent (custom cooldowns); the CDO is the fallback.
	TArray<UGameplayAbility*> Instances = Spec->GetAbilityInstances();
	const UGameplayAbility* Source = Instances.Num() > 0 ? Instances[0] : AbilityClass->GetDefaultObject<UGameplayAbility>();
	if (Source)
	{
		Source->GetCooldownTimeRemainingAndDuration(Spec->Handle, ASC->AbilityActorInfo.Get(), Remaining, Duration);
	}
	return FMath::Max(0.f, Remaining);
}

bool AExtendedControllerBase::IsDefaultAbilityReady(AUnitBase* Unit, TSubclassOf<UGameplayAbilityBase> AbilityClass)
{
	if (!Unit || !AbilityClass)
	{
		return false;
	}
	UAbilitySystemComponent* ASC = Unit->GetAbilitySystemComponent();
	if (!ASC || !ASC->FindAbilitySpecFromClass(AbilityClass))
	{
		return false;
	}
	// A locked ability (research not done yet) has no cooldown, but it cannot be fired either. Counting it
	// as ready would keep the page on a unit whose only free buttons are greyed out.
	if (!UGameplayAbilityBase::IsAbilityKeyGateOpen(AbilityClass->GetDefaultObject<UGameplayAbilityBase>(), Unit->TeamId, ASC))
	{
		return false;
	}
	return GetAbilityCooldownRemaining(Unit, AbilityClass) <= KINDA_SMALL_NUMBER;
}

int32 AExtendedControllerBase::FindAutoAbilityScrollTarget(const TArray<AUnitBase*>& Units, int32 CurrentIndex) const
{
	// Workers and buildings never take part: neither as the page we leave nor as a target.
	if (!Units.IsValidIndex(CurrentIndex) || !IsValid(Units[CurrentIndex]) || Units[CurrentIndex]->IsWorker || Units[CurrentIndex]->bIsBuilding)
	{
		return INDEX_NONE;
	}
	auto IsCandidate = [](const AUnitBase* U)
	{
		return IsValid(U) && !U->IsWorker && !U->bIsBuilding && U->CanActivateAbilities
			&& U->GetUnitState() != UnitData::Dead && U->DefaultAbilities.Num() > 0;
	};
	// A group is what one page shows: all units with the same AbilitySelectionTag (AddToCurrentUnitWidgetIndex
	// steps over them as one). It has something to fire when ANY of its units has ANY DefaultAbility ready.
	auto GroupHasReady = [&Units, &IsCandidate](const FGameplayTag& GroupTag)
	{
		for (AUnitBase* U : Units)
		{
			if (!IsCandidate(U) || U->AbilitySelectionTag != GroupTag)
			{
				continue;
			}
			for (const TSubclassOf<UGameplayAbilityBase>& AbilityClass : U->DefaultAbilities)
			{
				if (AbilityClass && IsDefaultAbilityReady(U, AbilityClass))
				{
					return true;
				}
			}
		}
		return false;
	};

	const FGameplayTag CurrentTag = Units[CurrentIndex]->AbilitySelectionTag;
	if (GroupHasReady(CurrentTag))
	{
		return INDEX_NONE;
	}

	// Same walking order as the mouse wheel (+1): the first unit of the next group that can fire.
	const int32 Num = Units.Num();
	TSet<FGameplayTag> Checked;
	Checked.Add(CurrentTag);
	for (int32 Step = 1; Step < Num; ++Step)
	{
		const int32 Index = (CurrentIndex + Step) % Num;
		AUnitBase* U = Units[Index];
		if (!IsCandidate(U) || Checked.Contains(U->AbilitySelectionTag))
		{
			continue;
		}
		Checked.Add(U->AbilitySelectionTag);
		if (GroupHasReady(U->AbilitySelectionTag))
		{
			return Index;
		}
	}
	return INDEX_NONE;
}

void AExtendedControllerBase::DisarmAutoAbilityScroll()
{
	AutoAbilityScrollArmedUntil = -1.f;
	AutoAbilityScrollFrom.Reset();
}

void AExtendedControllerBase::TickAutoAbilityScroll()
{
	if (AutoAbilityScrollArmedUntil < 0.f || !IsLocalController() || bIsAi)
	{
		return;
	}
	const UWorld* World = GetWorld();
	if (!World || World->GetTimeSeconds() > AutoAbilityScrollArmedUntil)
	{
		DisarmAutoAbilityScroll();
		return;
	}
	// The player moved on (other unit shown, new selection): nothing to do any more.
	if (!SelectedUnits.IsValidIndex(CurrentUnitWidgetIndex)
		|| SelectedUnits[CurrentUnitWidgetIndex] != AutoAbilityScrollFrom.Get())
	{
		DisarmAutoAbilityScroll();
		return;
	}
	Server_RequestAutoAbilityScroll(SelectedUnits, CurrentUnitWidgetIndex);
}

void AExtendedControllerBase::Server_RequestAutoAbilityScroll_Implementation(const TArray<AUnitBase*>& Units, int32 CurrentIndex)
{
	const int32 Target = FindAutoAbilityScrollTarget(Units, CurrentIndex);
	if (Target != INDEX_NONE)
	{
		Client_ApplyAutoAbilityScroll(Target, Units[CurrentIndex], Units[Target]);
	}
}

void AExtendedControllerBase::Client_ApplyAutoAbilityScroll_Implementation(int32 TargetIndex, AUnitBase* FromUnit, AUnitBase* TargetUnit)
{
	// Only if nothing changed while the answer was on its way: same unit shown, same selection order.
	if (AutoAbilityScrollArmedUntil < 0.f
		|| !SelectedUnits.IsValidIndex(CurrentUnitWidgetIndex) || SelectedUnits[CurrentUnitWidgetIndex] != FromUnit
		|| !SelectedUnits.IsValidIndex(TargetIndex) || SelectedUnits[TargetIndex] != TargetUnit)
	{
		return;
	}
	CurrentUnitWidgetIndex = TargetIndex;
	AbilityArrayIndex = 0;
	DisarmAutoAbilityScroll();
}

void AExtendedControllerBase::CastEndsEvent(AUnitBase* UnitBase)
{
	if (!UnitBase) return;

	// Ensure this logic runs only on the server
	if (!UnitBase->HasAuthority()) return;
	
		FHitResult Hit;
		GetHitResultUnderCursor(ECollisionChannel::ECC_Visibility, false, Hit);
		if (UnitBase->ActivatedAbilityInstance)
		{
			UnitBase->ActivatedAbilityInstance->HandleCastComplete(Hit);
		}
}

void AExtendedControllerBase::ProcessHeldAbilities()
{
	if (!IsLocalController() || HeldAbilityInputs.IsEmpty()) return;

	TArray<TSubclassOf<UGameplayAbilityBase>> AbilityClasses = GetAbilityArrayByIndex();

	for (EGASAbilityInputID InputID : HeldAbilityInputs)
	{
		int32 AbilityIndex = static_cast<int32>(InputID) - static_cast<int32>(EGASAbilityInputID::AbilityOne);

		if (AbilityClasses.IsValidIndex(AbilityIndex))
		{
			TSubclassOf<UGameplayAbilityBase> AbilityClass = AbilityClasses[AbilityIndex];
			if (AbilityClass && AbilityClass->GetDefaultObject<UGameplayAbilityBase>()->bExecuteOnPressed)
			{
				const UGameplayAbilityBase* AbilityCDO = AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
				bool bAnyUnitCanExecute = false;

				for (AUnitBase* Unit : SelectedUnits)
				{
					if (AGASUnit* GASUnit = Cast<AGASUnit>(Unit))
					{
						// Check Cooldown and Queue status
						// [Queue-on-cooldown] UseAbilityQue means "let it be queued": neither an active cooldown
						// nor an already non-empty queue may block the press here, otherwise it never reaches
						// ActivateKeyboardAbilitiesOnMultipleUnits and the queue stays empty.
						const bool bQueueAllowed = AbilityCDO && AbilityCDO->UseAbilityQue
							&& GASUnit->GetQueuedAbilities().Num() < GASUnit->MaxAbilityQueueSize;
						if (bQueueAllowed || (!GASUnit->IsAbilityOnCooldownByClass(AbilityClass) && GASUnit->GetQueuedAbilities().Num() == 0))
						{
							// Check if unit is ready for a NEW activation request
							bool bThrottled = (GetWorld()->GetTimeSeconds() - GASUnit->LastAbilityRequestTime < GASUnit->AbilityReactivationThrottle);

							if (AbilityCDO->bIsContinuousAbility && GASUnit->IsAnyAbilityActive())
							{
								// If it's the SAME ability already running, don't restart it
								if (GASUnit->ActivatedAbilityInstance && GASUnit->ActivatedAbilityInstance->GetClass() == AbilityClass)
								{
									continue;
								}
							}
							
							if (AbilityCDO->UseAbilityQue || (!GASUnit->IsAnyAbilityActive() && !bThrottled))
							{
								bAnyUnitCanExecute = true;
								break;
							}
						}
					}
				}

				if (bAnyUnitCanExecute)
				{
					// ONLY trigger if the client-side validation passes
					ActivateKeyboardAbilitiesOnMultipleUnits(InputID);
				}
			}
		}
	}
}
