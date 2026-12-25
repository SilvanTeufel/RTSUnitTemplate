// Copyright 2022 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.


#include "Controller/PlayerController/WidgetController.h"
#include "Core/RTSLog.h"
#include "System/AbilityTemplateSubsystem.h"
#include "Actors/WinLoseConfigActor.h"
#include "GameModes/RTSGameModeBase.h"
#include "NavigationSystem.h" // Include this for navigation functions
#include "Controller/PlayerController/CameraControllerBase.h"
#include "Core/UnitData.h"
#include "AIController.h"
#include "Landscape.h"
#include "Actors/EffectArea.h"
#include "Actors/MissileRain.h"
#include "Actors/UnitSpawnPlatform.h"
#include "Characters/Camera/ExtendedCameraBase.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "Kismet/GameplayStatics.h"
#include "Navigation/PathFollowingComponent.h"
#include "Net/UnrealNetwork.h"
#include "NavMesh/NavMeshPath.h"
#include "Components/SkeletalMeshComponent.h"
#include "GameModes/ResourceGameMode.h"
#include "Engine/Engine.h"
#include "Widgets/CheatWidget.h"

namespace
{
	/** InvestmentState as used by the talent widgets: 0 Stamina, 1 AttackPower, 2 WillPower, 3 Haste, 4 Armor,
	 *  5 MagicResistance, anything else nothing. */
	void InvestTalentPoint(AUnitBase* Unit, int32 InvestmentState)
	{
		switch (InvestmentState)
		{
		case 0: Unit->InvestPointIntoStamina(); break;
		case 1: Unit->InvestPointIntoAttackPower(); break;
		case 2: Unit->InvestPointIntoWillPower(); break;
		case 3: Unit->InvestPointIntoHaste(); break;
		case 4: Unit->InvestPointIntoArmor(); break;
		case 5: Unit->InvestPointIntoMagicResistance(); break;
		default: break;
		}
	}
}

bool AWidgetController::CanCommandUnit(const AUnitBase* Unit) const
{
	return Unit && (IsLocalController() || bIsAi || Unit->TeamId == SelectableTeamId);
}



float AWidgetController::GetResource(int TeamId, EResourceType RType)
{
	AResourceGameMode* GameMode = Cast<AResourceGameMode>(UGameplayStatics::GetGameMode(GetWorld()));
	if (!GameMode) return 0;
	
	return GameMode->GetResource(TeamId, RType);
}

void AWidgetController::ModifyResource_Implementation(EResourceType ResourceType, int32 TeamId, float Amount){

	// Server RPC: a remote client may only change its OWN team's resources (22.12.2026). Before, any client could pass any
	// TeamId and change another player's stock. The cheat widget always passes SelectableTeamId; the host (local controller)
	// and AI controllers are unaffected.
	if (!IsLocalController() && !bIsAi && TeamId != SelectableTeamId)
	{
		UE_LOG(LogRTSController, Error, TEXT("[ModifyResource] rejected: %s asked to change team %d (own team %d)."), *GetName(), TeamId, SelectableTeamId);
		return;
	}

	AResourceGameMode* GameMode = Cast<AResourceGameMode>(UGameplayStatics::GetGameMode(GetWorld()));
	if (!GameMode) return;
	
	GameMode->ModifyResource(ResourceType, TeamId, Amount);
}

void AWidgetController::LoadLevel_Implementation(const FString& SlotName)
{
	for (int32 i = 0; i < SelectedUnits.Num(); i++)
	{
		if (SelectedUnits[i] && IsLocalController())
		{
			SelectedUnits[i]->LoadAbilityAndLevelData(SlotName);
		}
	}
}

void AWidgetController::SaveLevel_Implementation(const FString& SlotName)
{
	for (int32 i = 0; i < SelectedUnits.Num(); i++)
	{
		if (SelectedUnits[i] && IsLocalController())
		{
			SelectedUnits[i]->SaveAbilityAndLevelData(SlotName);
		}
	}
}

void AWidgetController::LevelUp()
{
	Server_LevelUpUnits(SelectedUnits);
}

void AWidgetController::Server_LevelUpUnits_Implementation(const TArray<AUnitBase*>& Units)
{
	for (AUnitBase* Unit : Units)
	{
		if (CanCommandUnit(Unit))
		{
			Unit->LevelUp();
		}
	}
}



void AWidgetController::ResetTalents()
{
	Server_ResetTalentsUnits(SelectedUnits);
}

void AWidgetController::Server_ResetTalentsUnits_Implementation(const TArray<AUnitBase*>& Units)
{
	for (AUnitBase* Unit : Units)
	{
		if (CanCommandUnit(Unit))
		{
			Unit->ResetTalents();
		}
	}
}

void AWidgetController::HandleInvestment(int32 InvestmentState)
{
	Server_HandleInvestmentUnits(SelectedUnits, InvestmentState);
}

void AWidgetController::Server_HandleInvestmentUnits_Implementation(const TArray<AUnitBase*>& Units, int32 InvestmentState)
{
	for (AUnitBase* Unit : Units)
	{
		if (CanCommandUnit(Unit))
		{
			InvestTalentPoint(Unit, InvestmentState);
		}
	}
}

void AWidgetController::SaveLevelUnit_Implementation(const int32 UnitIndex, const FString& SlotName)
{
	if (!RTSGameMode) return;
	
	for (int32 i = 0; i < RTSGameMode->AllUnits.Num(); i++)
	{
		AUnitBase* Unit = Cast<AUnitBase>(RTSGameMode->AllUnits[i]);
		if (Unit && Unit->UnitIndex == UnitIndex && IsLocalController())
		{
			//Unit->SaveLevelDataAndAttributes(SlotName);
			Unit->SaveAbilityAndLevelData(SlotName);
		}
	}
}


void AWidgetController::LoadLevelUnit_Implementation(const int32 UnitIndex, const FString& SlotName)
{
	if (!RTSGameMode) return;
	
	for (int32 i = 0; i < RTSGameMode->AllUnits.Num(); i++)
	{
		AUnitBase* Unit = Cast<AUnitBase>(RTSGameMode->AllUnits[i]);
		if(Unit && Unit->UnitIndex == UnitIndex && IsLocalController())
			Unit->LoadAbilityAndLevelData(SlotName);
	}
}

void AWidgetController::ForEachUnitSharingTalentTag(const int32 UnitIndex, TFunctionRef<void(AUnitBase*)> Action)
{
	// Shared body of the *ByTag functions (22.12.2026): find the unit with UnitIndex, then run Action on every unit of the
	// same team that has the same TalentTag - in AllUnits order, exactly as the copies did before.
	FGameplayTag TargetTag;
	int TeamId = 0;
	for (int32 i = 0; i < RTSGameMode->AllUnits.Num(); i++)
	{
		AUnitBase* Unit = Cast<AUnitBase>(RTSGameMode->AllUnits[i]);
		if (Unit && Unit->UnitIndex == UnitIndex)
		{
			TargetTag = Unit->TalentTag;
			TeamId = Unit->TeamId;
			if (!CanCommandUnit(Unit))
			{
				return;
			}
			break;
		}
	}

	for (int32 i = 0; i < RTSGameMode->AllUnits.Num(); i++)
	{
		AUnitBase* Unit = Cast<AUnitBase>(RTSGameMode->AllUnits[i]);
		if (Unit && Unit->TalentTag == TargetTag && (Unit->TeamId == TeamId))
		{
			Action(Unit);
		}
	}
}

void AWidgetController::LoadLevelUnitByTag_Implementation(const int32 UnitIndex, const FString& SlotName)
{
	if (!RTSGameMode) return;

	ForEachUnitSharingTalentTag(UnitIndex, [&](AUnitBase* Unit)
	{
		Unit->LoadAbilityAndLevelData(SlotName);
	});
}

void AWidgetController::LevelUpUnit_Implementation(const int32 UnitIndex)
{
	if (!RTSGameMode) return;
	
	for (int32 i = 0; i < RTSGameMode->AllUnits.Num(); i++)
	{
		AUnitBase* Unit = Cast<AUnitBase>(RTSGameMode->AllUnits[i]);
		if (Unit && Unit->UnitIndex == UnitIndex && CanCommandUnit(Unit))
		{
			Unit->LevelUp();
		}
	}
}

void AWidgetController::LevelUpUnitByTag_Implementation(const int32 UnitIndex)
{
	if (!RTSGameMode) return;

	ForEachUnitSharingTalentTag(UnitIndex, [&](AUnitBase* Unit)
	{
		Unit->LevelUp();
	});
}

void AWidgetController::ResetTalentsUnit_Implementation(const int32 UnitIndex)
{
	if (!RTSGameMode) return;
	
	for (int32 i = 0; i < RTSGameMode->AllUnits.Num(); i++)
	{
		AUnitBase* Unit = Cast<AUnitBase>(RTSGameMode->AllUnits[i]);
		if (Unit && Unit->UnitIndex == UnitIndex && CanCommandUnit(Unit))
		{
			Unit->ResetTalents();
		}
	}
}

void AWidgetController::ResetTalentsUnitByTag_Implementation(const int32 UnitIndex)
{
	if (!RTSGameMode) return;

	ForEachUnitSharingTalentTag(UnitIndex, [&](AUnitBase* Unit)
	{
		Unit->ResetTalents();
	});
}

void AWidgetController::HandleInvestmentUnit_Implementation(const int32 UnitIndex, int32 InvestmentState)
{
	if (!RTSGameMode) return;
	
	for (int32 i = 0; i < RTSGameMode->AllUnits.Num(); i++)
	{
		AUnitBase* Unit = Cast<AUnitBase>(RTSGameMode->AllUnits[i]);
		if (Unit && Unit->UnitIndex == UnitIndex && CanCommandUnit(Unit))
		{
			InvestTalentPoint(Unit, InvestmentState);
		}
	}
}

void AWidgetController::HandleInvestmentUnitByTag(const int32 UnitIndex, int32 InvestmentState) // const int32 UnitIndex,
{
	HandleInvestmentUnitByTagServer(UnitIndex, InvestmentState);
}

void AWidgetController::HandleInvestmentUnitByTagServer_Implementation(const int32 UnitIndex, int32 InvestmentState) // const int32 UnitIndex,
{
	if (!RTSGameMode) return;

	ForEachUnitSharingTalentTag(UnitIndex, [&](AUnitBase* Unit)
	{
		InvestTalentPoint(Unit, InvestmentState);
	});
}

void AWidgetController::SpendAbilityPoints_Implementation(EGASAbilityInputID AbilityID, int Ability, const int32 UnitIndex)
{
	if (!RTSGameMode) return;
	
	for (int32 i = 0; i < RTSGameMode->AllUnits.Num(); i++)
	{
		AUnitBase* Unit = Cast<AUnitBase>(RTSGameMode->AllUnits[i]);
		if (Unit && Unit->UnitIndex == UnitIndex && CanCommandUnit(Unit))
		{
			Unit->SpendAbilityPoints(AbilityID, Ability);
		}
	}
}

void AWidgetController::SpendAbilityPointsByTag_Implementation(EGASAbilityInputID AbilityID, int Ability, const int32 UnitIndex)
{
	if (!RTSGameMode) return;
	
	FGameplayTag TargetTag;
	int TeamId = 0;
	// Find the target unit and get its tags
	for (int32 i = 0; i < RTSGameMode->AllUnits.Num(); i++)
	{
		AUnitBase* Unit = Cast<AUnitBase>(RTSGameMode->AllUnits[i]);
		if (Unit && Unit->UnitIndex == UnitIndex)
		{
			TargetTag = Unit->TalentTag;
			TeamId = Unit->TeamId;
			if (!CanCommandUnit(Unit))
			{
				return;
			}
			break;
		}
	}

	// If the chooser has selected a tier class, THIS one applies - otherwise the selection would be the same
	// for all four tabs, because the TalentTag depends on the clicked unit.
	if (ChooserTierTag.IsValid())
	{
		TargetTag = ChooserTierTag;
	}

	// Assignment without point requirement (02.09.2026): the AbilityChooser is a template per class,
	// not a spending of points. Previously units without points were silently
	// skipped - then the choice applied to part of the class and not to the rest.
	int32 Set = 0, Unchanged = 0;
	for (int32 i = 0; i < RTSGameMode->AllUnits.Num(); i++)
	{
		AUnitBase* Unit = Cast<AUnitBase>(RTSGameMode->AllUnits[i]);
		// Allow both notions of tag: the TalentTag describes the unit type, the
		// tier class is in UnitTags. ALevelUnit::DoesAttributeTreeNodeMatchUnit checks
		// both as well.
		if (Unit && (Unit->TalentTag == TargetTag || Unit->UnitTags.HasTag(TargetTag))
			&& (Unit->TeamId == TeamId))
		{
			if (Unit->ApplyAbilityFromTemplate(AbilityID, Ability)) ++Set;
			else ++Unchanged;
		}
	}

	// Remember the choice so UAbilityTemplateProcessor applies it to units built
	// later. Without this the player had to click again after every new unit.
	if (UWorld* WorldPtr = GetWorld())
	{
		if (UAbilityTemplateSubsystem* Templates = WorldPtr->GetSubsystem<UAbilityTemplateSubsystem>())
		{
			Templates->Remember(TeamId, TargetTag, Ability, AbilityID);
		}
	}

}

void AWidgetController::ResetAbility_Implementation(const int32 UnitIndex)
{
	if (!RTSGameMode) return;
	
	for (int32 i = 0; i < RTSGameMode->AllUnits.Num(); i++)
	{
		AUnitBase* Unit = Cast<AUnitBase>(RTSGameMode->AllUnits[i]);
		if (Unit && Unit->UnitIndex == UnitIndex && CanCommandUnit(Unit))
		{
			Unit->ResetAbility();
		}
	}
}

void AWidgetController::ResetAbilityByTag_Implementation(const int32 UnitIndex)
{
	if (!RTSGameMode) return;

	ForEachUnitSharingTalentTag(UnitIndex, [&](AUnitBase* Unit)
	{
		Unit->ResetAbility();
	});
}

void AWidgetController::SaveAbility_Implementation(const int32 UnitIndex, const FString& SlotName)
{
	if (!RTSGameMode) return;
	
	for (int32 i = 0; i < RTSGameMode->AllUnits.Num(); i++)
	{
		AUnitBase* Unit = Cast<AUnitBase>(RTSGameMode->AllUnits[i]);
		if (Unit && Unit->UnitIndex == UnitIndex)
		{
			Unit->SaveAbilityAndLevelData(SlotName);
		}
	}
}

void AWidgetController::LoadAbility_Implementation(const int32 UnitIndex, const FString& SlotName)
{
	if (!RTSGameMode) return;
	
	for (int32 i = 0; i < RTSGameMode->AllUnits.Num(); i++)
	{
		AUnitBase* Unit = Cast<AUnitBase>(RTSGameMode->AllUnits[i]);
		if (Unit && Unit->UnitIndex == UnitIndex)
		{
			Unit->LoadAbilityAndLevelData(SlotName);
		}
	}
}

void AWidgetController::LoadAbilityByTag_Implementation(const int32 UnitIndex, const FString& SlotName)
{
	if (!RTSGameMode) return;

	ForEachUnitSharingTalentTag(UnitIndex, [&](AUnitBase* Unit)
	{
		Unit->LoadAbilityAndLevelData(SlotName);
	});
}

void AWidgetController::AddWorkerToResource_Implementation(EResourceType ResourceType, int TeamId)
{
	AResourceGameMode* GameMode = Cast<AResourceGameMode>(UGameplayStatics::GetGameMode(GetWorld()));
	if (GameMode)
	{
		// Player "+": moves a worker here from the type with the most when all are assigned (no "-" first).
		// The old plain +1 (a no-op once every worker is assigned) stays for the RL agent.
		if (GameMode->bAutoWorkerDistribution)
		{
			GameMode->ShiftWorkerToResourceType(TeamId, ResourceType);
		}
		else
		{
			GameMode->AddMaxWorkersForResourceType(TeamId, ResourceType, 1);
		}
	}
}

void AWidgetController::RemoveWorkerFromResource_Implementation(EResourceType ResourceType, int TeamId)
{
	AResourceGameMode* GameMode = Cast<AResourceGameMode>(UGameplayStatics::GetGameMode(GetWorld()));
	if (GameMode)
	{
		GameMode->AddMaxWorkersForResourceType(TeamId, ResourceType, -1); // Assuming this function exists in GameMode
	}
}

void AWidgetController::Server_SetMaxResourceDistance_Implementation(float Distance)
{
	AResourceGameMode* GameMode = Cast<AResourceGameMode>(UGameplayStatics::GetGameMode(GetWorld()));
	if (GameMode && SelectableTeamId > 0)
	{
		GameMode->SetTeamMaxResourceDistance(SelectableTeamId, Distance);
	}
}

// ------------------------------------------------------------------------------------------
// Developer aid: fulfil the current win condition (see UCheatWidget).
// ------------------------------------------------------------------------------------------
void AWidgetController::Server_CheatWinCurrentLevel_Implementation()
{
	// The host may always use the developer cheat; a remote client only where the project allows the cheat widget
	// ([/Script/RTSUnitTemplate.CheatWidget] bShowCheatWidget, read from the server's config).
	if (!IsLocalController() && !GetDefault<UCheatWidget>()->bShowCheatWidget)
	{
		UE_LOG(LogRTSController, Warning, TEXT("Server_CheatWinCurrentLevel refused for remote client of team %d (cheats disabled)."), SelectableTeamId);
		return;
	}

	ARTSGameModeBase* GameMode = Cast<ARTSGameModeBase>(UGameplayStatics::GetGameMode(GetWorld()));
	if (!GameMode)
	{
		return;
	}

	ACameraControllerBase* CamPC = Cast<ACameraControllerBase>(this);
	AWinLoseConfigActor* Config =
		AWinLoseConfigActor::GetWinLoseConfigForTeam(GetWorld(), SelectableTeamId);
	if (!Config)
	{
		Config = GameMode->WinLoseConfigActor;
	}

	if (!CamPC || !Config)
	{
		return;
	}

	GameMode->TriggerWinLoseForPlayer(CamPC, true, Config);
}
