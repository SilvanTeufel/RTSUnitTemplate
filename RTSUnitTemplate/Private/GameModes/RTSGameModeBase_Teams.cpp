// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// ARTSGameModeBase: team ids, waypoints, human controller setup (split from RTSGameModeBase.cpp, 22.12.2026 - no logic change).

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


void ARTSGameModeBase::SetTeamIdAndDefaultWaypoint_Implementation(int Id, AWaypoint* Waypoint, ACameraControllerBase* CameraControllerBase)
{

	if(CameraControllerBase)
	{
		CameraControllerBase->Multi_SetControllerTeamId(Id);
		CameraControllerBase->Multi_SetControllerDefaultWaypoint(Waypoint);
	}
	
}

void ARTSGameModeBase::FillUnitArrays()
{
	TArray <AActor*> GatheredUnits;
	UGameplayStatics::GetAllActorsOfClass(GetWorld(), AUnitBase::StaticClass(), GatheredUnits);
	
	for(int i = 0; i < GatheredUnits.Num(); i++)
	{
		HighestUnitIndex++;
	
		AUnitBase* Unit = Cast<AUnitBase>(GatheredUnits[i]);
		FGameplayTag CameraUnitTag = FGameplayTag::RequestGameplayTag(FName(TEXT("Character.CameraUnit")));
		if (Unit)
		{
			Unit->SetUnitIndex(HighestUnitIndex);
			AllUnits.Add(Unit);

			if (Unit && Unit->UnitTags.HasTagExact(CameraUnitTag))
			{
				CameraUnits.Add(Unit);
			}
		}

		ASpeakingUnit* SpeakingUnit = Cast<ASpeakingUnit>(Unit);
		if(SpeakingUnit)
			SpeakingUnits.Add(SpeakingUnit);

		AWorkingUnitBase* WorkingUnit = Cast<AWorkingUnitBase>(Unit);
		if(WorkingUnit)
			WorkingUnits.Add(WorkingUnit);
	}
}

bool ARTSGameModeBase::SetupHumanController(ACameraControllerBase* CameraControllerBase, TArray<APlayerStartBase*>& PlayerStarts, UPlayerTeamSubsystem* TeamSubsystem, int32& PlayerIndex)
{
	if (CameraControllerBase->CameraBase)
	{
		CameraControllerBase->CameraBase->BlockControls = true;
	}

	// 1) Get TeamId from Lobby subsystem (if any)
	int32 LobbyTeamId = 0;
	if (TeamSubsystem && CameraControllerBase->PlayerState)
	{
		// bConsume=true: remove the entry after using it
		TeamSubsystem->GetTeamForPlayer(CameraControllerBase, LobbyTeamId, true);
	}

	// 2) Find appropriate PlayerStart
	APlayerStartBase* CustomPlayerStart = nullptr;
	if (LobbyTeamId != 0)
	{
		for (APlayerStartBase* Start : PlayerStarts)
		{
			if (Start && Start->SelectableTeamId == LobbyTeamId && !Start->bIsAi)
			{
				CustomPlayerStart = Start; // prefer human-designated starts
				break;
			}
		}
		// If no non-AI start found for this team, allow any start with that team id
		if (!CustomPlayerStart)
		{
			for (APlayerStartBase* Start : PlayerStarts)
			{
				if (Start && Start->SelectableTeamId == LobbyTeamId)
				{
					CustomPlayerStart = Start;
					break;
				}
			}
		}
	}

	// Fallback: when no lobby selection present or not found
	if (!CustomPlayerStart && PlayerStarts.Num() > 0)
	{
		// If no lobby selection, prefer a non-AI PlayerStart for humans when available
		if (LobbyTeamId == 0)
		{
			for (APlayerStartBase* Start : PlayerStarts)
			{
				if (Start && !Start->bIsAi)
				{
					CustomPlayerStart = Start;
					break;
				}
			}
		}
		// If still none, fallback to index-based selection
		if (!CustomPlayerStart)
		{
			CustomPlayerStart = PlayerStarts[PlayerIndex % PlayerStarts.Num()];
			LobbyTeamId = CustomPlayerStart->SelectableTeamId; // adopt team id from the start
		}
	}

	if (!CustomPlayerStart)
	{
		if (CameraControllerBase->CameraBase)
		{
			CameraControllerBase->CameraBase->BlockControls = false;
		}
		return false;
	}

	// Ensure this PlayerStart isn't assigned to another controller in this pass
	PlayerStarts.RemoveSingle(CustomPlayerStart);
	// 3) Apply customizations and set team/waypoint
	ApplyCustomizationsFromPlayerStart(CameraControllerBase, CustomPlayerStart);

	const int32 FinalTeamId = CustomPlayerStart->SelectableTeamId;

	SetTeamIdAndDefaultWaypoint_Implementation(FinalTeamId, CustomPlayerStart->DefaultWaypoint, CameraControllerBase);

	// 4) Remaining initialization
	CameraControllerBase->Multi_SetMyTeamUnits(AllUnits);
	CameraControllerBase->Multi_SetCamLocation(CustomPlayerStart->GetActorLocation());

	// Find camera unit by tag
	FName SpecificCameraUnitTagName = FName(*FString::Printf(TEXT("Character.CameraUnit.%d"), PlayerIndex));
	FGameplayTag SpecificCameraUnitTag = FGameplayTag::RequestGameplayTag(SpecificCameraUnitTagName);
	CameraControllerBase->SetCameraUnitWithTag_Implementation(SpecificCameraUnitTag, CameraControllerBase->SelectableTeamId);
	CameraControllerBase->Multi_SetCameraOnly();
	CameraControllerBase->Client_InitializeMainHUD();
	
	CameraControllerBase->Multi_HideEnemyWaypoints();
	CameraControllerBase->Multi_InitFogOfWar();
	CameraControllerBase->Multi_SetupPlayerMiniMap();

	if (CameraControllerBase->CameraBase)
	{
		CameraControllerBase->CameraBase->BlockControls = false;
	}

	CameraControllerBase->AgentInit();

	CameraControllerBase->bRTSPlayerInitialized = true;
	PlayerIndex++;
	return true;
}

void ARTSGameModeBase::SetTeamIdsAndWaypoints_Implementation()
{
	
	// Gather all PlayerStarts in the level
	TArray<APlayerStartBase*> PlayerStarts;
	for (TActorIterator<APlayerStartBase> It(GetWorld()); It; ++It)
	{
		PlayerStarts.Add(*It);
	}
	for (int32 i = 0; i < PlayerStarts.Num(); ++i)
	{
		const APlayerStartBase* PS = PlayerStarts[i];
	}

	// Team assignment subsystem (server)
	UPlayerTeamSubsystem* TeamSubsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UPlayerTeamSubsystem>() : nullptr;

	int32 PlayerIndex = 0;
	TSet<int32> OccupiedTeamIds; // teams that already have a controller assigned

	// First, assign existing player controllers (humans)
	for (FConstControllerIterator It = GetWorld()->GetControllerIterator(); It; ++It)
	{
		ACameraControllerBase* CameraControllerBase = Cast<ACameraControllerBase>(It->Get());
		if (!CameraControllerBase || CameraControllerBase->bRTSPlayerInitialized)
		{
			continue;
		}
		if (SetupHumanController(CameraControllerBase, PlayerStarts, TeamSubsystem, PlayerIndex))
		{
			OccupiedTeamIds.Add(CameraControllerBase->SelectableTeamId);
		}
	}

	// Remember free non-AI starts: whoever joins later gets one of them (InitializeLateJoiningPlayer).
	FreePlayerStarts.Reset();
	for (APlayerStartBase* Start : PlayerStarts)
	{
		if (Start && !Start->bIsAi)
		{
			FreePlayerStarts.Add(Start);
		}
	}

	// AI slots from the lobby (UPlayerTeamSubsystem::SetAISlots): each takes a start of its team that is not an AI
	// start yet - first one no human stands on - and turns it into one for the loop below.
	if (TeamSubsystem)
	{
		TSet<APlayerStartBase*> HumanStarts;
		for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
		{
			const APawn* Pawn = It->Get() ? It->Get()->GetPawn() : nullptr;
			for (APlayerStartBase* Start : PlayerStarts)
			{
				if (Pawn && Start && FVector::Dist2D(Pawn->GetActorLocation(), Start->GetActorLocation()) < 50.f)
				{
					HumanStarts.Add(Start);
				}
			}
		}
		for (const int32 AITeam : TeamSubsystem->ConsumeAISlots())
		{
			APlayerStartBase* Chosen = nullptr;
			for (int32 Pass = 0; Pass < 2 && !Chosen; ++Pass)
			{
				for (APlayerStartBase* Start : PlayerStarts)
				{
					if (Start && !Start->bIsAi && Start->SelectableTeamId == AITeam && (Pass == 1 || !HumanStarts.Contains(Start)))
					{
						Chosen = Start;
						break;
					}
				}
			}
			if (!Chosen)
			{
				continue;
			}
			Chosen->bIsAi = true;
			FreePlayerStarts.Remove(Chosen);
		}
	}

	// Now ensure AI players are spawned for AI-designated PlayerStarts whose teams have no controller
	for (APlayerStartBase* Start : PlayerStarts)
	{
		if (!Start || !Start->bIsAi)
		{
			continue;
		}

		const int32 TeamId = Start->SelectableTeamId;
		// Allow multiple PlayerControllers per TeamId and AI coexisting with humans/controllers.

		UClass* PawnClass = AIPlayerPawnClass ? *AIPlayerPawnClass : ARLAgent::StaticClass();
		if (!PawnClass)
		{
			continue;
		}

		// Spawn a PlayerController for the AI (configurable class)
		UClass* AIControllerClass = AIPlayerControllerClass ? *AIPlayerControllerClass : ACameraControllerBase::StaticClass();
		ACameraControllerBase* AIPC = GetWorld()->SpawnActor<ACameraControllerBase>(AIControllerClass);
		if (!AIPC)
		{
			continue;
		}

		AIPC->bIsAi = true;
		
		// Spawn the AI pawn at the PlayerStart
		FTransform SpawnTransform = Start->GetActorTransform();
		APawn* AIPawn = GetWorld()->SpawnActor<APawn>(PawnClass, SpawnTransform);
		if (!AIPawn)
		{
			AIPC->Destroy();
			continue;
		}

		// Ensure AIController will not steal possession: keep PlayerController as owner
		AIPawn->AutoPossessAI = EAutoPossessAI::Disabled;
		AIPawn->AIControllerClass = nullptr;

		AIPC->Possess(AIPawn);
		AIPC->SoundMultiplier = 0.0f;

		// Ensure the AI PlayerController has a HUD (use the standard HUDClass from this GameMode)
		if (!AIPC->GetHUD())
		{
			AIPC->SpawnDefaultHUD();
		}
		else
		{
		}

		AIPC->HUDBase = Cast<APathProviderHUD>(AIPC->GetHUD());
		if (!AIPC->HUDBase)
		{
			// Fallback for server‑spawned AI PCs without a local viewport: manually spawn the HUD actor and bind it
			UClass* HUDToSpawn = HUDClass ? *HUDClass : APathProviderHUD::StaticClass();
			if (!HUDToSpawn->IsChildOf(AHUD::StaticClass()))
			{
				HUDToSpawn = APathProviderHUD::StaticClass();
			}
			FActorSpawnParameters HUDSpawnParams;
			HUDSpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
			AHUD* SpawnedHUD = GetWorld()->SpawnActor<AHUD>(HUDToSpawn, FTransform::Identity, HUDSpawnParams);
			if (SpawnedHUD)
			{
				SpawnedHUD->SetOwner(AIPC);
				SpawnedHUD->PlayerOwner = AIPC;
				AIPC->HUDBase = Cast<APathProviderHUD>(SpawnedHUD);
			}
			else
			{
			}
		}
		
		// Spawn a non-possessing AIController that runs the Behavior Tree as an orchestrator
		UClass* OrchestratorClass = AIOrchestratorClass ? *AIOrchestratorClass : (UClass*)ARTSBTController::StaticClass();
		{
			FTransform OrchestratorTransform = FTransform::Identity;
			ARTSBTController* Orchestrator = GetWorld()->SpawnActorDeferred<ARTSBTController>(OrchestratorClass, OrchestratorTransform, nullptr, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
			
			if (Orchestrator)
			{
				// Set the TeamId on the orchestrator BEFORE FinishSpawning (so it's ready in BeginPlay)
				Orchestrator->OrchestratorTeamId = TeamId;
				UGameplayStatics::FinishSpawningActor(Orchestrator, OrchestratorTransform);


				// If the orchestrator doesn't have a BT assigned, but the GameMode provides one, wire it up now
				if (!Orchestrator->StrategyBehaviorTree && AIBehaviorTree)
				{
					Orchestrator->StrategyBehaviorTree = AIBehaviorTree;
					UBlackboardComponent* OutBB = nullptr;
					if (Orchestrator->UseBlackboard(AIBehaviorTree->BlackboardAsset, OutBB))
					{
						const bool bStarted = Orchestrator->RunBehaviorTree(AIBehaviorTree);
						if (!bStarted)
						{
							UE_LOG(LogRTSGameMode, Error, TEXT("[GM] RunBehaviorTree failed when starting orchestrator with provided AIBehaviorTree '%s'"), *GetNameSafe(AIBehaviorTree));
						}
					}
					else
					{
						UE_LOG(LogRTSGameMode, Error, TEXT("[GM] UseBlackboard failed for orchestrator. Ensure AIBehaviorTree has a Blackboard asset assigned."));
					}
				}
			}
			else
			{
			}
		}

		// Apply customizations and set team/waypoint
		ApplyCustomizationsFromPlayerStart(AIPC, Start);
		SetTeamIdAndDefaultWaypoint_Implementation(TeamId, Start->DefaultWaypoint, AIPC);
		OccupiedTeamIds.Add(TeamId);

		// Do same initialization as humans so the AI controller can act
		AIPC->Multi_SetMyTeamUnits(AllUnits);
		AIPC->Multi_SetCamLocation(Start->GetActorLocation());

		FName SpecificCameraUnitTagNameAI = FName(*FString::Printf(TEXT("Character.CameraUnit.%d"), PlayerIndex));
		FGameplayTag SpecificCameraUnitTagAI = FGameplayTag::RequestGameplayTag(SpecificCameraUnitTagNameAI);
		AIPC->SetCameraUnitWithTag_Implementation(SpecificCameraUnitTagAI, AIPC->SelectableTeamId);
		AIPC->Multi_SetCameraOnly();
		AIPC->Multi_HideEnemyWaypoints();
		AIPC->Multi_InitFogOfWar();
		AIPC->Multi_SetupPlayerMiniMap();
		if (AIPC->CameraBase)
		{
			AIPC->CameraBase->BlockControls = false;
		}
		AIPC->AgentInit();
		AIPC->bRTSPlayerInitialized = true;
		PlayerIndex++;
	}

	NextPlayerIndex = PlayerIndex;
	bControllersGathered = true;

	if (StartLoadout)
	{
		StartLoadout->OnControllersGathered();
		if (!LoadingWidgetClass)
		{
			StartLoadout->BeginSelection();   // no loading screen: right away
		}
	}

	NavInitialisation();

	// Initialize MainHUD
	/*
	for (FConstControllerIterator It = GetWorld()->GetControllerIterator(); It; ++It)
	{
		if (ACameraControllerBase* PC = Cast<ACameraControllerBase>(It->Get()))
		{
			PC->Client_InitializeMainHUD();
		}
	}
	*/
	InitializeWinLoseConfigActors();
	for (FConstControllerIterator It = GetWorld()->GetControllerIterator(); It; ++It)
	{
		if (ACameraControllerBase* PC = Cast<ACameraControllerBase>(It->Get()))
		{
			PC->Client_InitializeWinLoseSystem();
		}
	}
}
