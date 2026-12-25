// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// ARTSGameModeBase: win/lose conditions (split from RTSGameModeBase.cpp, 22.12.2026 - no logic change).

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


void ARTSGameModeBase::InitializeWinLoseConfigActors()
{
	// Find all WinLoseConfigActors in the world
	WinLoseConfigActors.Empty();
	for (TActorIterator<AWinLoseConfigActor> It(GetWorld()); It; ++It)
	{
		AWinLoseConfigActor* Config = *It;
		if (Config)
		{
			WinLoseConfigActors.Add(Config);
			if (!WinLoseConfigActor)
			{
				WinLoseConfigActor = Config;
			}
		}
	}
}

void ARTSGameModeBase::CheckWinLoseConditionTimer()
{
	CheckWinLoseCondition(nullptr);
}

void ARTSGameModeBase::DataTableTimerStart()
{
	if(!DisableSpawn)SetupTimerFromDataTable_Implementation(FVector(0.f), nullptr);
	bInitialSpawnFinished = true;
}

void ARTSGameModeBase::TriggerWinLoseForTeam(int32 TeamId, bool bWon)
{
	// Once triggered stays triggered - otherwise a second trigger could
	// overwrite the result while the UI is already running.
	if (bWinLoseTriggered)
	{
		return;
	}

	UWorld* WorldPtr = GetWorld();
	if (!WorldPtr)
	{
		return;
	}

	int32 Reached = 0;
	for (FConstPlayerControllerIterator It = WorldPtr->GetPlayerControllerIterator(); It; ++It)
	{
		ACameraControllerBase* PC = Cast<ACameraControllerBase>(It->Get());
		if (!PC || PC->SelectableTeamId != TeamId)
		{
			continue;
		}

		// Find the configuration actor of this team; without team binding the first one applies.
		AWinLoseConfigActor* Config = nullptr;
		for (AWinLoseConfigActor* CandidateEntry : WinLoseConfigActors)
		{
			if (!IsValid(CandidateEntry))
			{
				continue;
			}
			if (CandidateEntry->TeamId == TeamId)
			{
				Config = CandidateEntry;
				break;
			}
			if (!Config)
			{
				Config = CandidateEntry;
			}
		}

		if (!Config)
		{
			return;
		}

		bWinLoseTriggered = true;
		TriggerWinLoseForPlayer(PC, bWon, Config);
		++Reached;
	}

}


void ARTSGameModeBase::TriggerWinLoseForPlayer(ACameraControllerBase* PC, bool bWon, AWinLoseConfigActor* Config)
{
	if (!PC || !Config) return;


	// Endless survival: the survived time belongs on the leaderboard, whether won
	// or lost - lost is the normal case here, the map does not end by itself.
	if (Config->bReportSurvivalScore)
	{
		ReportSurvivalTime(PC);
	}

	FString TargetMapName = Config->WinLoseTargetMapName.ToSoftObjectPath().GetLongPackageName();
	if (UGameInstance* GI = GetGameInstance())
	{
		if (UMapSwitchSubsystem* MapSwitchSub = GI->GetSubsystem<UMapSwitchSubsystem>())
		{
			if (Config->DestinationSwitchTagToEnable != NAME_None && !TargetMapName.IsEmpty())
			{
				MapSwitchSub->MarkSwitchEnabledForMap(TargetMapName, Config->DestinationSwitchTagToEnable);
			}

			// A level can open more than one door - see AdditionalSwitchTagsToEnable.
			if (!TargetMapName.IsEmpty())
			{
				for (const FName& ExtraTag : Config->AdditionalSwitchTagsToEnable)
				{
					if (ExtraTag != NAME_None)
					{
						MapSwitchSub->MarkSwitchEnabledForMap(TargetMapName, ExtraTag);
					}
				}
			}
		}
	}

	// This player is done from now on. Set BEFORE the query, otherwise they count themselves as
	// "still playing" and the spectate button would always be enabled.
	PC->bWinLoseResolved = true;
	// Freeze the match clock and the kill counter for this player (UGameTimerWidget).
	if (PC->MatchEndServerTime < 0.f)
	{
		if (const AResourceGameState* EndGS = GetGameState<AResourceGameState>())
		{
			PC->MatchEndServerTime = EndGS->GetServerWorldTimeSeconds();
			PC->MatchEndKills = EndGS->GetKillsForTeam(PC->SelectableTeamId);
			PC->ForceNetUpdate();
		}
	}
	PC->Client_SetSpectateAvailable(AreOtherPlayersStillPlaying(PC));

	TWeakObjectPtr<ACameraControllerBase> WeakPC = PC;
	TSubclassOf<UWinLoseWidget> WidgetClass = Config->WinLoseWidgetClass;
	FName Tag = Config->DestinationSwitchTagToEnable;

	if (bNextWinLoseImmediate)
	{
		// Surrender: right away, no timer - a timer would also wait out a paused game (Pause in the Esc menu).
		PC->Client_TriggerWinLoseUI(bWon, WidgetClass, TargetMapName, Tag);
	}
	else
	{
		GetWorldTimerManager().SetTimer(PC->WinLoseTimerHandle, [WeakPC, bWon, WidgetClass, TargetMapName, Tag]()
		{
			if (ACameraControllerBase* StrongPC = WeakPC.Get())
			{
				StrongPC->Client_TriggerWinLoseUI(bWon, WidgetClass, TargetMapName, Tag);
			}
		}, bWon ? Config->WinDelay : Config->LoseDelay, false);
	}

	// On defeat, hand the player a read-only spectate camera. Base EnterSpectate is a no-op;
	// the AExodusGameMode override performs the pawn swap + vision setup.
	if (!bWon && PC)
	{
		// From here on the player may only select (tooltips) - no move orders, no abilities.
		PC->bIsSpectating = true;
		PC->ForceNetUpdate();
		EnterSpectate(PC, /*bRevealAll=*/false);
	}
}

void ARTSGameModeBase::EnterSpectate(AController* Controller, bool bRevealAll)
{
	// Intentional no-op base implementation; AExodusGameMode overrides this.
}

bool ARTSGameModeBase::AreOtherPlayersStillPlaying(ACameraControllerBase* Except) const
{
	const UWorld* World = GetWorld();
	if (!World)
	{
		return false;
	}

	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		ACameraControllerBase* PC = Cast<ACameraControllerBase>(It->Get());
		if (!PC || PC == Except)
		{
			continue;
		}

		if (!PC->bWinLoseResolved)
		{
			return true;
		}
	}

	return false;
}

bool ARTSGameModeBase::IsAnyUnitWithTagAlive(const FGameplayTag& Tag, const TMap<FGameplayTag, int32>& AliveTagCounts) const
{
	return Tag.IsValid() && AliveTagCounts.Contains(Tag) && AliveTagCounts[Tag] > 0;
}

void ARTSGameModeBase::UpdateTagProgressForConfig(AWinLoseConfigActor* Config)
{
	if (!Config) return;

	FWinConditionData CurrentWinData = Config->GetCurrentWinConditionData();
	if (CurrentWinData.Condition == EWinLoseCondition::TaggedUnitsDestroyed || CurrentWinData.Condition == EWinLoseCondition::TaggedUnitsSpawned)
	{
		TArray<FTagProgress> NewTagProgress;
		const FGameplayTagContainer& TargetTags = CurrentWinData.WinLoseTargetTags.Num() > 0 ? CurrentWinData.WinLoseTargetTags : Config->WinLoseTargetTags;

		// Use a set to collect all tags we should track progress for
		TSet<FGameplayTag> AllTagsToTrack;
		for (auto TagIt = TargetTags.CreateConstIterator(); TagIt; ++TagIt)
		{
			AllTagsToTrack.Add(*TagIt);
		}
		for (const FGameplayTagCount& TagCount : CurrentWinData.TargetTagCounts)
		{
			AllTagsToTrack.Add(TagCount.Tag);
		}

		for (const FGameplayTag& TargetTag : AllTagsToTrack)
		{
			int32 AliveCount = 0;
			int32 DestroyedCount = 0;

			if (Config->TeamId != 0)
			{
				if (CurrentWinData.Condition == EWinLoseCondition::TaggedUnitsDestroyed)
				{
					for (auto& Pair : TeamTagsAliveCountMap)
					{
						if (Pair.Key != Config->TeamId)
						{
							AliveCount += Pair.Value.TagCounts.Contains(TargetTag) ? Pair.Value.TagCounts[TargetTag] : 0;
						}
					}
					for (auto& Pair : TeamTagsDestroyedCountMap)
					{
						if (Pair.Key != Config->TeamId)
						{
							DestroyedCount += Pair.Value.TagCounts.Contains(TargetTag) ? Pair.Value.TagCounts[TargetTag] : 0;
						}
					}
				}
				else // TaggedUnitsSpawned or other
				{
					if (TeamTagsAliveCountMap.Contains(Config->TeamId))
					{
						AliveCount = TeamTagsAliveCountMap[Config->TeamId].TagCounts.Contains(TargetTag) ? TeamTagsAliveCountMap[Config->TeamId].TagCounts[TargetTag] : 0;
					}
					if (TeamTagsDestroyedCountMap.Contains(Config->TeamId))
					{
						DestroyedCount = TeamTagsDestroyedCountMap[Config->TeamId].TagCounts.Contains(TargetTag) ? TeamTagsDestroyedCountMap[Config->TeamId].TagCounts[TargetTag] : 0;
					}
				}
			}
			else
			{
				AliveCount = TagsAliveCountMap.Contains(TargetTag) ? TagsAliveCountMap[TargetTag] : 0;
				DestroyedCount = TagsDestroyedCountMap.Contains(TargetTag) ? TagsDestroyedCountMap[TargetTag] : 0;
			}

			int32 TotalCount = AliveCount + DestroyedCount;

			FTagProgress Progress;
			Progress.Tag = TargetTag;
			Progress.AliveCount = AliveCount;
			Progress.TotalCount = TotalCount;

			// Determine TargetCount
			int32 TargetCount = 0;
			for (const FGameplayTagCount& TagCount : CurrentWinData.TargetTagCounts)
			{
				if (TagCount.Tag == TargetTag)
				{
					TargetCount = TagCount.Count;
					break;
				}
			}
			
			// Fallback to 1 if it's in the container but not in the count array
			if (TargetCount == 0 && TargetTags.HasTagExact(TargetTag))
			{
				TargetCount = 1;
			}

			Progress.TargetCount = TargetCount;
			NewTagProgress.Add(Progress);
		}
		Config->TagProgress = NewTagProgress;
	}
}

float ARTSGameModeBase::GetResource(int32 TeamId, EResourceType ResourceType) const
{
	return 0.f;
}

void ARTSGameModeBase::CheckWinLoseCondition(AUnitBase* DestroyedUnit)
{
	if (DestroyedUnit && bInitialSpawnFinished && !DestroyedUnit->DeadEffectsExecuted)
	{
		for (auto TagIt = DestroyedUnit->UnitTags.CreateConstIterator(); TagIt; ++TagIt)
		{
			TagsDestroyedCountMap.FindOrAdd(*TagIt)++;
			TeamTagsDestroyedCountMap.FindOrAdd(DestroyedUnit->TeamId).TagCounts.FindOrAdd(*TagIt)++;
		}

		// Kill counter. Right here, because DeadEffectsAndEvents() is the only place where
		// a death passes server-side and, thanks to DeadEffectsExecuted, exactly ONCE.
		// The number goes into the GameState so it also arrives on the client.
		// Not for a cosmetic death (KillSilently): the Xeno worker that turns into its finished building
		// counted as a kill of the player - in Level_6_Survive the counter rose before any fight.
		AResourceGameState* GS = GetGameState<AResourceGameState>();
		if (GS && !DestroyedUnit->bSuppressDeathEffects)
		{
			GS->AddUnitLoss(DestroyedUnit->TeamId);
		}
	}

	if (bWinLoseTriggered) return;
	
	// Prune invalid or destroyed config actors to avoid stale pointers
	WinLoseConfigActors.RemoveAllSwap([](AWinLoseConfigActor* C){ return C == nullptr || !IsValid(C); });
	
	if (WinLoseConfigActors.Num() == 0)
	{
		InitializeWinLoseConfigActors();
		if (WinLoseConfigActors.Num() == 0) return;
	}

	TArray<ABuildingBase*> AllBuildings;
	TagsAliveCountMap.Empty();
	TeamTagsAliveCountMap.Empty();
	bool bNeedBuildings = false;
	bool bNeedTags = false;

	for (AWinLoseConfigActor* Config : WinLoseConfigActors)
	{
		if (!IsValid(Config)) { continue; }
		EWinLoseCondition CurrentWinCondition = Config->GetCurrentWinCondition();
		if (CurrentWinCondition == EWinLoseCondition::AllBuildingsDestroyed || 
			Config->LoseCondition == EWinLoseCondition::AllBuildingsDestroyed)
		{
			bNeedBuildings = true;
		}
		
		if (CurrentWinCondition == EWinLoseCondition::TaggedUnitsDestroyed ||
			CurrentWinCondition == EWinLoseCondition::TaggedUnitsSpawned ||
			Config->LoseCondition == EWinLoseCondition::TaggedUnitsDestroyed || 
			Config->LoseCondition == EWinLoseCondition::TaggedUnitsSpawned ||
			Config->WinLoseTargetTags.Num() > 0)
		{
			bNeedTags = true;
		}

		for (const FWinConditionData& ConditionData : Config->WinConditions)
		{
			if (ConditionData.Condition == EWinLoseCondition::TaggedUnitsDestroyed || 
				ConditionData.Condition == EWinLoseCondition::TaggedUnitsSpawned ||
				ConditionData.WinLoseTargetTags.Num() > 0 ||
				ConditionData.TargetTagCounts.Num() > 0)
			{
				bNeedTags = true;
				break;
			}
		}
	}

	if (bNeedBuildings || bNeedTags)
	{
		for (TActorIterator<ASpawnerUnit> It(GetWorld()); It; ++It)
		{
			ASpawnerUnit* Spawner = *It;
			if (Spawner && Spawner != DestroyedUnit)
			{
				// Check if it's dead (if it has a state)
				if (AAbilityUnit* AbilityUnit = Cast<AAbilityUnit>(Spawner))
				{
					if (AbilityUnit->GetUnitState() == UnitData::Dead)
					{
						continue;
					}
				}

				if (ABuildingBase* Building = Cast<ABuildingBase>(Spawner))
				{
					AllBuildings.Add(Building);
				}
				
				for (auto TagIt = Spawner->UnitTags.CreateConstIterator(); TagIt; ++TagIt)
				{
					TagsAliveCountMap.FindOrAdd(*TagIt)++;
					TeamTagsAliveCountMap.FindOrAdd(Spawner->TeamId).TagCounts.FindOrAdd(*TagIt)++;
					TagsEverAliveMap.FindOrAdd(*TagIt) = 1;
					TeamTagsEverAliveMap.FindOrAdd(Spawner->TeamId).TagCounts.FindOrAdd(*TagIt) = 1;
				}
			}
		}

		if (bNeedBuildings)
		{
			if (!bBuildingsEverExisted && AllBuildings.Num() > 0)
			{
				bBuildingsEverExisted = true;
			}
		}
	}

	// Update TagProgress for ALL configs so UI is correct even during delay
	for (AWinLoseConfigActor* Config : WinLoseConfigActors)
	{
		if (!IsValid(Config)) { continue; }
		UpdateTagProgressForConfig(Config);
	}

	// Win and lose wait for different things (12.12.2026): a WIN only counts once the first spawn ran (else an empty
	// map is "all enemies destroyed"), but a LOSS must not wait for it - in Level_6_Survive DelaySpawnTableTime is
	// 180 s, and a data center destroyed in minute one only lost the game at second 201.
	const float SinceStart = GetWorld()->GetTimeSeconds();
	const bool bWinCheckOpen = bInitialSpawnFinished && SinceStart >= (float)GatherControllerTimer + 10.f + DelaySpawnTableTime;
	const bool bLoseCheckOpen = SinceStart >= (float)GatherControllerTimer + 10.f;
	if (!bWinCheckOpen && !bLoseCheckOpen) return;

	bool bAnyWon = false;
	bool bAnyLost = false;
	TArray<int32> LosingTeams;
	TSet<AWinLoseConfigActor*> AdvancedConfigs;

	for (FConstControllerIterator It = GetWorld()->GetControllerIterator(); It; ++It)
	{
		ACameraControllerBase* PC = Cast<ACameraControllerBase>(It->Get());
		if (!PC) continue;

		int32 PlayerTeamId = PC->SelectableTeamId;

		for (AWinLoseConfigActor* Config : WinLoseConfigActors)
		{
			if (!IsValid(Config)) continue;
			if (AdvancedConfigs.Contains(Config)) continue;
			if (Config->TeamId != 0 && Config->TeamId != PlayerTeamId) continue;

			bool bLocalTriggered = false;
			bool bWon = false;

			// 1. Check Win Condition
			bool bAdvancedInLoop = bWinCheckOpen;
			while (bAdvancedInLoop)
			{
				bAdvancedInLoop = false;
				FWinConditionData CurrentWinData = Config->GetCurrentWinConditionData();
				EWinLoseCondition CurrentWinCondition = CurrentWinData.Condition;

				bool bStepMet = false;
				bool bStepWon = false;

				if (CurrentWinCondition == EWinLoseCondition::AllBuildingsDestroyed)
				{
					bool bFriendlyBuildingsExist = false;
					bool bEnemyBuildingsExist = false;

					for (ABuildingBase* Building : AllBuildings)
					{
						if (Building->TeamId == PlayerTeamId) bFriendlyBuildingsExist = true;
						else bEnemyBuildingsExist = true;
					}

					if (!bEnemyBuildingsExist && bFriendlyBuildingsExist)
					{
						bStepMet = true;
						bStepWon = true;
					}
				}
				else if (CurrentWinCondition == EWinLoseCondition::TaggedUnitsDestroyed)
				{
					bool bAllTagsMet = true;
					bool bLastDestroyedWasFriendly = false;

					const FGameplayTagContainer& TargetTags = CurrentWinData.WinLoseTargetTags.Num() > 0 ? CurrentWinData.WinLoseTargetTags : Config->WinLoseTargetTags;
					if (TargetTags.Num() == 0 || Config->TagProgress.Num() == 0) bAllTagsMet = false;

					for (const FTagProgress& Progress : Config->TagProgress)
					{
						if (Progress.TotalCount > 0 && Progress.AliveCount == 0)
						{
							if (DestroyedUnit && DestroyedUnit->UnitTags.HasTagExact(Progress.Tag) && DestroyedUnit->TeamId == PlayerTeamId)
							{
								bLastDestroyedWasFriendly = true;
							}
						}
						else
						{
							bAllTagsMet = false;
						}
					}

					if (bAllTagsMet)
					{
						bStepMet = true;
						bStepWon = !bLastDestroyedWasFriendly;
					}
				}
				else if (CurrentWinCondition == EWinLoseCondition::TaggedUnitsSpawned)
				{
					bool bAllTagsMet = true;
					if (Config->TagProgress.Num() == 0) bAllTagsMet = false;

					for (const FTagProgress& Progress : Config->TagProgress)
					{
						if (Progress.TotalCount < Progress.TargetCount)
						{
							bAllTagsMet = false;
							break;
						}
					}

					if (bAllTagsMet)
					{
						bStepMet = true;
						bStepWon = true;
					}
				}
				else if (CurrentWinCondition == EWinLoseCondition::TeamReachedGameTime)
				{
					float CurrentTime = GetWorld()->GetTimeSeconds();
					if (AResourceGameState* GS = GetGameState<AResourceGameState>())
					{
						if (GS->MatchStartTime > 0)
						{
							CurrentTime = GS->GetServerWorldTimeSeconds() - GS->MatchStartTime;
						}
					}

					if (CurrentTime >= CurrentWinData.TargetGameTime)
					{
						bStepMet = true;
						bStepWon = (PlayerTeamId == Config->TeamId || Config->TeamId == 0);
					}
				}
				else if (CurrentWinCondition == EWinLoseCondition::TeamReachedLocation)
				{
					// If ANY living unit of the team reaches the target location, the stage is fulfilled.
					// Measured in X/Y: the target lies on a mountain, and a height check
					// would sometimes trigger and sometimes not, depending on capsule centre and ground unevenness.
					const float RadiusSquare = FMath::Square(FMath::Max(1.f, CurrentWinData.TargetLocationRadius));
					for (AActor* ActorRef : AllUnits)   // AllUnits is TArray<AActor*>, not typed
					{
						AUnitBase* UnitActor = Cast<AUnitBase>(ActorRef);
						if (!IsValid(UnitActor) || UnitActor->TeamId != PlayerTeamId || UnitActor->GetUnitState() == UnitData::Dead)
						{
							continue;
						}
						const FVector Delta = UnitActor->GetMassActorLocation() - CurrentWinData.TargetLocation;
						if (FVector2D(Delta.X, Delta.Y).SizeSquared() <= RadiusSquare)
						{
							bStepMet = true;
							bStepWon = true;
							break;
						}
					}
				}
				else if (CurrentWinCondition == EWinLoseCondition::TeamReachedResourceCount)
				{
					const FBuildingCost& Target = CurrentWinData.TargetResourceCount;
					if ((Target.PrimaryCost <= 0 || GetResource(PlayerTeamId, EResourceType::Primary) >= Target.PrimaryCost) &&
						(Target.SecondaryCost <= 0 || GetResource(PlayerTeamId, EResourceType::Secondary) >= Target.SecondaryCost) &&
						(Target.TertiaryCost <= 0 || GetResource(PlayerTeamId, EResourceType::Tertiary) >= Target.TertiaryCost) &&
						(Target.RareCost <= 0 || GetResource(PlayerTeamId, EResourceType::Rare) >= Target.RareCost) &&
						(Target.EpicCost <= 0 || GetResource(PlayerTeamId, EResourceType::Epic) >= Target.EpicCost) &&
						(Target.LegendaryCost <= 0 || GetResource(PlayerTeamId, EResourceType::Legendary) >= Target.LegendaryCost))
					{
						bStepMet = true;
						bStepWon = true;
					}
				}

				if (bStepMet && bStepWon)
				{
					if (!Config->IsLastWinCondition())
					{
						Config->AdvanceToNextWinCondition();
						AdvancedConfigs.Add(Config);
						UpdateTagProgressForConfig(Config); // Refresh data for the next step immediately
						bAdvancedInLoop = true;
					}
					else
					{
						bLocalTriggered = true;
						bWon = true;
						break;
					}
				}
			}

			// 2. Check Lose Condition (if Win Condition didn't trigger)
			if (!bLocalTriggered && bLoseCheckOpen && Config->LoseCondition != EWinLoseCondition::None)
			{
				if (Config->LoseCondition == EWinLoseCondition::AllBuildingsDestroyed)
				{
					bool bTeamBuildingsExist = false;
					for (ABuildingBase* Building : AllBuildings)
					{
						if (Building->TeamId == PlayerTeamId)
						{
							bTeamBuildingsExist = true;
							break;
						}
					}

					// Only once the team ever had buildings: the loss check now opens before the start base is placed.
					if (!bTeamBuildingsExist && bBuildingsEverExisted)
					{
						bLocalTriggered = true;
						bWon = false;
					}
				}
				else if (Config->LoseCondition == EWinLoseCondition::TaggedUnitsDestroyed)
				{
					bool bAllTagsMet = true;
					if (Config->WinLoseTargetTags.Num() == 0) bAllTagsMet = false;

					for (auto TagIt = Config->WinLoseTargetTags.CreateConstIterator(); TagIt; ++TagIt)
					{
						const FGameplayTag& TargetTag = *TagIt;
						int32 AliveCount = 0;
						int32 DestroyedCount = 0;

						if (Config->TeamId != 0)
						{
							if (TeamTagsAliveCountMap.Contains(Config->TeamId))
							{
								AliveCount = TeamTagsAliveCountMap[Config->TeamId].TagCounts.Contains(TargetTag) ? TeamTagsAliveCountMap[Config->TeamId].TagCounts[TargetTag] : 0;
							}
							if (TeamTagsDestroyedCountMap.Contains(Config->TeamId))
							{
								DestroyedCount = TeamTagsDestroyedCountMap[Config->TeamId].TagCounts.Contains(TargetTag) ? TeamTagsDestroyedCountMap[Config->TeamId].TagCounts[TargetTag] : 0;
							}
						}
						else
						{
							AliveCount = TagsAliveCountMap.Contains(TargetTag) ? TagsAliveCountMap[TargetTag] : 0;
							DestroyedCount = TagsDestroyedCountMap.Contains(TargetTag) ? TagsDestroyedCountMap[TargetTag] : 0;
						}

						int32 TotalCount = AliveCount + DestroyedCount;
						if (TotalCount == 0)
						{
							// Died before the destroyed maps counted (e.g. the base fell during the start
							// phase): it still existed, so all of it being gone is a loss.
							const FTagCountMap* EverTeam = Config->TeamId != 0 ? TeamTagsEverAliveMap.Find(Config->TeamId) : nullptr;
							const int32* Ever = Config->TeamId != 0 ? (EverTeam ? EverTeam->TagCounts.Find(TargetTag) : nullptr)
							                                        : TagsEverAliveMap.Find(TargetTag);
							TotalCount = Ever ? *Ever : 0;
						}

						if (!(TotalCount > 0 && AliveCount == 0))
						{
							bAllTagsMet = false;
							break;
						}
					}

					if (bAllTagsMet)
					{
						bLocalTriggered = true;
						bWon = false;
					}
				}
				else if (Config->LoseCondition == EWinLoseCondition::TeamReachedGameTime)
				{
					float CurrentTime = GetWorld()->GetTimeSeconds();
					if (AResourceGameState* GS = GetGameState<AResourceGameState>())
					{
						if (GS->MatchStartTime > 0)
						{
							CurrentTime = GS->GetServerWorldTimeSeconds() - GS->MatchStartTime;
						}
					}

					if (CurrentTime >= Config->TargetGameTime)
					{
						if (PlayerTeamId == Config->TeamId || Config->TeamId == 0)
						{
							bLocalTriggered = true;
							bWon = false;
						}
					}
				}
				else if (Config->LoseCondition == EWinLoseCondition::TeamReachedResourceCount)
				{
					const FBuildingCost& Target = Config->TargetResourceCount;
					if ((Target.PrimaryCost <= 0 || GetResource(PlayerTeamId, EResourceType::Primary) >= Target.PrimaryCost) &&
						(Target.SecondaryCost <= 0 || GetResource(PlayerTeamId, EResourceType::Secondary) >= Target.SecondaryCost) &&
						(Target.TertiaryCost <= 0 || GetResource(PlayerTeamId, EResourceType::Tertiary) >= Target.TertiaryCost) &&
						(Target.RareCost <= 0 || GetResource(PlayerTeamId, EResourceType::Rare) >= Target.RareCost) &&
						(Target.EpicCost <= 0 || GetResource(PlayerTeamId, EResourceType::Epic) >= Target.EpicCost) &&
						(Target.LegendaryCost <= 0 || GetResource(PlayerTeamId, EResourceType::Legendary) >= Target.LegendaryCost))
					{
						bLocalTriggered = true;
						bWon = false;
					}
				}
			}

			if (bLocalTriggered)
			{
				bWinLoseTriggered = true;
				if (bWon) bAnyWon = true; else { bAnyLost = true; LosingTeams.AddUnique(PlayerTeamId); }
				TriggerWinLoseForPlayer(PC, bWon, Config);
				break; // Found a trigger for this player
			}
		}
	}

	// Last team standing logic
	if (bAnyLost)
	{
		for (AWinLoseConfigActor* Config : WinLoseConfigActors)
		{
			if (!IsValid(Config)) continue;
			if (Config->TeamId == 0) // Global lose condition
			{
				TArray<int32> RemainingTeams;
				for (FConstControllerIterator It = GetWorld()->GetControllerIterator(); It; ++It)
				{
					ACameraControllerBase* PC = Cast<ACameraControllerBase>(It->Get());
					if (PC && PC->SelectableTeamId != 0 && !LosingTeams.Contains(PC->SelectableTeamId))
					{
						RemainingTeams.AddUnique(PC->SelectableTeamId);
					}
				}

				if (RemainingTeams.Num() == 1)
				{
					int32 WinningTeamId = RemainingTeams[0];
					for (FConstControllerIterator It = GetWorld()->GetControllerIterator(); It; ++It)
					{
						ACameraControllerBase* PC = Cast<ACameraControllerBase>(It->Get());
						if (PC && PC->SelectableTeamId == WinningTeamId && !PC->WinLoseTimerHandle.IsValid())
						{
							TriggerWinLoseForPlayer(PC, true, Config);
							bAnyWon = true;
						}
					}
				}
			}
		}
	}

	if (bAnyWon && IsValid(WinLoseConfigActor)) WinLoseConfigActor->OnYouWonTheGame.Broadcast();
	if (bAnyLost && IsValid(WinLoseConfigActor)) WinLoseConfigActor->OnYouLostTheGame.Broadcast();
}

void ARTSGameModeBase::Multicast_TriggerWinLoseUI_Implementation(bool bWon, TSubclassOf<class UWinLoseWidget> InWidgetClass, const FString& InMapName, FName DestinationSwitchTagToEnable)
{
}
