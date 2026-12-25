// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// ARTSGameModeBase: login, late joiners, loading screens, player start customizations (split from RTSGameModeBase.cpp, 22.12.2026 - no logic change).

#include "GameModes/RTSGameModeBase.h"
#include "Core/RTSLog.h"
#include "System/SurvivalScoreSubsystem.h"
#include "Actors/BossWaveSpawner.h"
#include "GameFramework/PlayerState.h"
#include "GameStates/ResourceGameState.h"
#include "Actors/WinLoseConfigActor.h"
#include "PlayerStart/PlayerStartBase.h"
#include "Characters/Camera/CameraBase.h"
#include "Characters/Unit/BuildingBase.h"
#include "Widgets/WinLoseWidget.h"
#include "Widgets/LoadingWidget.h"
#include "EngineUtils.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "Hud/PathProviderHUD.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/WidgetComponent.h"
#include "AIController.h"
#include "MassReplicationFragments.h"
#include "MassSignalSubsystem.h"
#include "Actors/Waypoint.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Characters/Camera/ExtendedCameraBase.h"
#include "AI/RLAgent.h"
#include "Kismet/GameplayStatics.h"
#include "Net/UnrealNetwork.h"
#include "System/PlayerTeamSubsystem.h"
#include "Procedural/ProceduralPondComponent.h"
#include "Procedural/FullProceduralMapComponent.h"
#include "Components/StartLoadoutComponent.h"
#include "AI/BehaviorTree/RTSBTController.h"
#include "BehaviorTree/BlackboardComponent.h"
#include "NavigationSystem.h"
#include "Actors/FogActor.h"
#include "NavMesh/NavMeshPath.h" // For FPathFindingQuery, FNavPathPoint etc.
#include "NavFilters/NavigationQueryFilter.h" // For UNavigationQueryFilter
#include "AI/Navigation/NavigationTypes.h" // For FPathFindingResult
#include "Engine/Engine.h"
#include "Mass/Signals/MySignals.h"
#include "Mass/States/ChaseStateProcessor.h"
#include "System/MapSwitchSubsystem.h"
#include "Engine/GameInstance.h"
#include "MassEntitySubsystem.h"
#include "MassEntityManager.h"
#include "MassCommandBuffer.h"
#include "MassExecutionContext.h"
#include "Mass/UnitMassTag.h"



void ARTSGameModeBase::PostLogin(APlayerController* NewPlayer)
{
	Super::PostLogin(NewPlayer);
	
	if (NewPlayer)
	{
		SetupLoadingWidgetForPlayer(NewPlayer);

		// Connected after gathering: SetTeamIdsAndWaypoints no longer reaches them, so set them up individually.
		ACameraControllerBase* CameraPC = Cast<ACameraControllerBase>(NewPlayer);
		if (bInitializeLateJoiners && bControllersGathered && CameraPC && !CameraPC->bIsAi && !CameraPC->bRTSPlayerInitialized)
		{
			TryInitializeLateJoiner(CameraPC, 0);
		}
	}
}

void ARTSGameModeBase::TryInitializeLateJoiner(TWeakObjectPtr<ACameraControllerBase> CameraControllerBase, int32 Attempt)
{
	ACameraControllerBase* PC = CameraControllerBase.Get();
	if (!PC || PC->bRTSPlayerInitialized)
	{
		return;
	}
	// Camera pawn and PlayerState arrive only shortly after PostLogin - until then check every 0.25 s (max. 10 s).
	if ((!PC->GetPawn() || !PC->PlayerState) && Attempt < 40)
	{
		FTimerHandle Retry;
		GetWorldTimerManager().SetTimer(Retry, FTimerDelegate::CreateUObject(this, &ARTSGameModeBase::TryInitializeLateJoiner, CameraControllerBase, Attempt + 1), 0.25f, false);
		return;
	}
	PC->InitCameraHUDGameMode();
	InitializeLateJoiningPlayer(PC);
}

bool ARTSGameModeBase::InitializeLateJoiningPlayer(ACameraControllerBase* CameraControllerBase)
{
	if (!HasAuthority() || !CameraControllerBase || CameraControllerBase->bRTSPlayerInitialized)
	{
		return false;
	}
	if (!bControllersGathered)
	{
		// Still before gathering: SetTeamIdsAndWaypoints catches them anyway.
		return false;
	}

	UPlayerTeamSubsystem* TeamSubsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UPlayerTeamSubsystem>() : nullptr;
	TArray<APlayerStartBase*> PlayerStarts;
	for (APlayerStartBase* Start : FreePlayerStarts)
	{
		if (Start)
		{
			PlayerStarts.Add(Start);
		}
	}

	if (!SetupHumanController(CameraControllerBase, PlayerStarts, TeamSubsystem, NextPlayerIndex))
	{
		return false;
	}
	FreePlayerStarts.Reset();
	FreePlayerStarts.Append(PlayerStarts);

	CameraControllerBase->Client_InitializeWinLoseSystem();
	return true;
}

void ARTSGameModeBase::HandleSeamlessTravelPlayer(AController*& C)
{
	ACameraControllerBase* CameraPC = Cast<ACameraControllerBase>(C);
	if (CameraPC && CameraPC->bIsAi)
	{
		// AI PlayerController should not travel to the new level
		
		if (APawn* Pawn = CameraPC->GetPawn())
		{
			Pawn->Destroy();
		}
		CameraPC->Destroy();
		C = nullptr;
	}
	else
	{
		Super::HandleSeamlessTravelPlayer(C);
	}
}

void ARTSGameModeBase::HandleLoadingScreenFinished()
{
	OnLoadingScreenFinished.Broadcast();
	// The start loadout opens when the players see the map.
	if (StartLoadout)
	{
		StartLoadout->BeginSelection();
	}
}

void ARTSGameModeBase::SetupLoadingWidgetForPlayer(APlayerController* NewPlayer)
{
	if (AResourceGameState* GS = GetGameState<AResourceGameState>())
	{
		if (GS->LoadingWidgetConfig.WidgetClass && GS->LoadingWidgetConfig.Duration > 0.f && GS->LoadingWidgetConfig.ServerWorldTimeStart >= 0.f)
		{
			if (ACameraControllerBase* CameraPC = Cast<ACameraControllerBase>(NewPlayer))
			{
				float CurrentServerTime = GS->GetServerWorldTimeSeconds();
				float Elapsed = CurrentServerTime - GS->LoadingWidgetConfig.ServerWorldTimeStart;
				float Remaining = GS->LoadingWidgetConfig.Duration - Elapsed;

				if (Remaining > 0.05f)
				{
					CameraPC->Client_ShowLoadingWidget(GS->LoadingWidgetConfig.WidgetClass, GS->LoadingWidgetConfig.Duration, GS->LoadingWidgetConfig.ServerWorldTimeStart, GS->LoadingWidgetConfig.TriggerId);
				}
			}
		}
	}
}

void ARTSGameModeBase::ApplyCustomizationsFromPlayerStart(APlayerController* PC, const APlayerStartBase* CustomStart)
{
	if (!PC || !CustomStart)
	{
		return;
	}

	// --- Update the PlayerController with sound settings ---
	ACameraControllerBase* CameraController = Cast<ACameraControllerBase>(PC);
	if (CameraController)
	{
		// Check each sound property in the CustomStart. If available, use it; otherwise, use the current controller setting.
		USoundBase* NewWaypointSound = CustomStart->WaypointSound ? CustomStart->WaypointSound : CameraController->WaypointSound;
		USoundBase* NewRunSound = CustomStart->RunSound ? CustomStart->RunSound : CameraController->RunSound;
		USoundBase* NewAbilitySound = CustomStart->AbilitySound ? CustomStart->AbilitySound : CameraController->AbilitySound;
		USoundBase* NewAttackSound = CustomStart->AttackSound ? CustomStart->AttackSound : CameraController->AttackSound;
		USoundBase* NewDropWorkAreaFailedSound = CustomStart->DropWorkAreaFailedSound ? CustomStart->DropWorkAreaFailedSound : CameraController->DropWorkAreaFailedSound;
		USoundBase* NewDropWorkAreaSound = CustomStart->DropWorkAreaSound ? CustomStart->DropWorkAreaSound : CameraController->DropWorkAreaSound;

		// Update the controller's properties on the server.
		CameraController->WaypointSound = NewWaypointSound;
		CameraController->RunSound = NewRunSound;
		CameraController->AbilitySound = NewAbilitySound;
		CameraController->AttackSound = NewAttackSound;
		CameraController->DropWorkAreaFailedSound = NewDropWorkAreaFailedSound;
		CameraController->DropWorkAreaSound = NewDropWorkAreaSound;

		// Now push the updated settings to the client via a client RPC.
		CameraController->Client_ApplyCustomizations(
			NewWaypointSound,
			NewRunSound,
			NewAbilitySound,
			NewAttackSound,
			NewDropWorkAreaFailedSound,
			NewDropWorkAreaSound);
        
		
	}
	else
	{
	}
	// --- Update widget settings on the pawn ---
	APawn* Pawn = PC->GetPawn();
	if (Pawn)
	{
		AExtendedCameraBase* CameraPawn = Cast<AExtendedCameraBase>(Pawn);
		if (CameraPawn)
		{
			
			// Update the WidgetSelector widget component if a new widget class is provided.
			if (CustomStart->SelectorWidget)
			{
				CameraPawn->UnitSelectorWidget = CustomStart->SelectorWidget;
			}
    
			// Update the TaggedSelector widget component.
			if (CustomStart->TaggedUnitSelector)
			{
				CameraPawn->TaggedSelectorWidget = CustomStart->TaggedUnitSelector;
			}
    
			// Update the ResourceWidget widget component.
			if (CustomStart->ResourceWidget)
			{
				CameraPawn->ResourceWidget = CustomStart->ResourceWidget;
			}

			// Call Client RPC to update widgets on the client
			CameraPawn->Client_UpdateWidgets(CustomStart->SelectorWidget, CustomStart->TaggedUnitSelector, CustomStart->ResourceWidget);
		}
		else
		{
		}
	}
	else
	{
	}
}
