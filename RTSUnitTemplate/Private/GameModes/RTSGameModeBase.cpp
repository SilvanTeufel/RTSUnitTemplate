// Copyright 2023 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.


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

// Defined further down; seeds the spawn-time StoredLocation anchor from the unit's waypoint.
static void SeedSpawnStoredLocationFromWaypoint(AUnitBase* UnitBase);



ARTSGameModeBase::ARTSGameModeBase()
{
	ProceduralPonds = CreateDefaultSubobject<UProceduralPondComponent>(TEXT("ProceduralPonds"));
	FullProcedural = CreateDefaultSubobject<UFullProceduralMapComponent>(TEXT("FullProcedural"));
	StartLoadout = CreateDefaultSubobject<UStartLoadoutComponent>(TEXT("StartLoadout"));
}

void ARTSGameModeBase::StartPlay()
{
	// Full procedural map first (AResourceGameMode::StartPlay has already done it before its resources; then this
	// does nothing). Everything below and every BeginPlay sees the new terrain and the moved bases.
	const bool bFullProcedural = HasAuthority() && FullProcedural && FullProcedural->PrepareMap();

	// The ponds are drawn by the landscape material (MPC + Static Switch "ProceduralPonds") by world position - that
	// works on a generated terrain as well, as long as its material has the switch on. After the moved bases and
	// the resources, so they keep clear of them.
	if (HasAuthority() && ProceduralPonds && ProceduralPonds->bEnabled)
	{
		ProceduralPonds->GeneratePonds();
	}
	if (bFullProcedural)
	{
		FullProcedural->FinishMap();
	}
	Super::StartPlay();
}

void ARTSGameModeBase::BeginPlay()
{
	// Right at the front, before anything draws randomness - Super::BeginPlay() already spawns.
	// See the comment at FixedRandomStartValue: without this every further PIE run
	// in the same editor continues in the random stream of the previous one.
	if (FixedRandomStartValue != 0)
	{
		FMath::RandInit(FixedRandomStartValue);
		FMath::SRandInit(FixedRandomStartValue);
	}

	Super::BeginPlay();

	if (bUsePlayerPressureSpawns)
	{
		GetWorldTimerManager().SetTimer(PressureTimer, this, &ARTSGameModeBase::UpdatePlayerPressure,
			FMath::Max(1.f, PressureUpdateInterval), true, FMath::Max(1.f, PressureUpdateInterval));
	}

	TagsDestroyedCountMap.Empty();
	TagsAliveCountMap.Empty();
	TeamTagsDestroyedCountMap.Empty();
	TeamTagsAliveCountMap.Empty();
	bWinLoseTriggered = false;

	FillUnitArrays();

	FTimerHandle TimerHandleGatherController;
	if (GatherControllerTimer > 0)
	{
		GetWorldTimerManager().SetTimer(TimerHandleGatherController, this, &ARTSGameModeBase::SetTeamIdsAndWaypoints, GatherControllerTimer, false);
	}
	else
	{
		// SetTimer with 0 starts no timer - then team, fog and minimap would be missing entirely.
		GetWorldTimerManager().SetTimerForNextTick(this, &ARTSGameModeBase::SetTeamIdsAndWaypoints);
	}

	// Show loading widget via GameState (robust for late joiners)
	if (LoadingWidgetClass)
	{
		if (AResourceGameState* GS = GetGameState<AResourceGameState>())
		{
			float WidgetDuration = FMath::Max(10.f, (float)GatherControllerTimer + 5.f + (AllUnits.Num() * LoadingTimePerUnit));
			
			if (WidgetDuration > 40.f)
				WidgetDuration = MaxLoadingTime;
			
			const int32 NewTriggerId = FMath::RandRange(1, 2147483647);

			GS->LoadingWidgetConfig.WidgetClass = LoadingWidgetClass;
			GS->LoadingWidgetConfig.Duration = WidgetDuration;
			GS->LoadingWidgetConfig.TriggerId = NewTriggerId;
			GS->LoadingWidgetConfig.ServerWorldTimeStart = GS->GetServerWorldTimeSeconds();
			GS->MatchStartTime = GS->LoadingWidgetConfig.ServerWorldTimeStart + WidgetDuration;
			
			// Trigger for local host immediately
			GS->OnRep_LoadingWidgetConfig();

			FTimerHandle ReleaseEffectAreasTimer;
			GetWorldTimerManager().SetTimer(ReleaseEffectAreasTimer, this, &ARTSGameModeBase::ReleaseEffectAreas, WidgetDuration, false);

			// Same duration as the loading screen: from here it is gone and the match is visible.
			FTimerHandle LoadingFinishedTimer;
			GetWorldTimerManager().SetTimer(LoadingFinishedTimer, this, &ARTSGameModeBase::HandleLoadingScreenFinished, WidgetDuration, false);
		}
		else
		{
		}
	}
	else
	{
	}

	FTimerHandle TimerHandleStartDataTable;
	GetWorldTimerManager().SetTimer(TimerHandleStartDataTable, this, &ARTSGameModeBase::DataTableTimerStart, GatherControllerTimer+5.f+DelaySpawnTableTime, false);

	GetWorldTimerManager().SetTimer(WinLoseTimerHandle, this, &ARTSGameModeBase::CheckWinLoseConditionTimer, 1.0f, true);
}

void ARTSGameModeBase::ReleaseEffectAreas()
{
	if (UMassEntitySubsystem* MassSubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>())
	{
		FMassEntityManager& EntityManager = MassSubsystem->GetMutableEntityManager();
		FMassEntityQuery ReleaseQuery(EntityManager.AsShared());
		ReleaseQuery.AddTagRequirement<FMassEffectAreaLoadingTag>(EMassFragmentPresence::All);

		TArray<FMassEntityHandle> EntitiesToRelease;
		FMassExecutionContext Context(EntityManager);
		ReleaseQuery.ForEachEntityChunk(Context, [&EntitiesToRelease](FMassExecutionContext& ChunkContext)
		{
			const int32 NumEntities = ChunkContext.GetNumEntities();
			for (int32 i = 0; i < NumEntities; ++i)
			{
				EntitiesToRelease.Add(ChunkContext.GetEntity(i));
			}
		});

		if (EntitiesToRelease.Num() > 0)
		{
			for (const FMassEntityHandle& Entity : EntitiesToRelease)
			{
				// FIX: Use Defer()
				EntityManager.Defer().RemoveTag<FMassEffectAreaLoadingTag>(Entity);
			}
		}
	}
}

void ARTSGameModeBase::NavInitialisation()
{
    UWorld* World = GetWorld();

	if (!World)
	{
		// This should almost never happen in a GameMode, but good to check
		UE_LOG(LogRTSGameMode, Error, TEXT("NavInitialisation: GetWorld() returned NULL!"));
		return;
	}
	
    UNavigationSystemV1* NavSystem = UNavigationSystemV1::GetCurrent(World);
    if (NavSystem)
    {
        ANavigationData* NavData = NavSystem->GetDefaultNavDataInstance(); // Default NavData instance
        if (NavData)
        {
            // Try to find two random, reachable points on the NavMesh.
            FNavLocation PointA, PointB;
            bool bFoundPointA = NavSystem->GetRandomReachablePointInRadius(NavData->GetBounds().GetCenter(), 
                                                                            NavData->GetBounds().GetExtent().Size() / 2.0f, 
                                                                            PointA);
            bool bFoundPointB = NavSystem->GetRandomReachablePointInRadius(PointA.Location, 
                                                                            5000.0f, 
                                                                            PointB); // Second point near the first

            if (bFoundPointA && bFoundPointB && PointA.Location != PointB.Location)
            {

                // Use the controlled Pawn as the navigation agent - if there is one.
                //
                // On a dedicated server there is NO PlayerController yet at this point:
                // a client has yet to connect. The direct access that
                // used to be here
                //     World->GetFirstPlayerController()->GetPawn()
                // therefore killed the server at startup with EXCEPTION_ACCESS_VIOLATION;
                // the check for !Pawn came one line too late.
                APlayerController* PC = World->GetFirstPlayerController();
                APawn* Pawn = PC ? PC->GetPawn() : nullptr;
                INavAgentInterface* NavAgent = Cast<INavAgentInterface>(Pawn);

            	// Create a default query filter
            	FSharedConstNavQueryFilter QueryFilter = NavData->GetQueryFilter(UNavigationQueryFilter::StaticClass());

            	// The only pointer in this block that was never checked, and the warm-up query dereferences
            	// it. NavInitialisation crashed here with an access violation during level start; a missing
            	// filter is not worth taking the session down for, the query is only a warm-up.
            	if (!QueryFilter.IsValid())
            	{
            		return;
            	}

                // Without a nav agent (headless) the warm-up query is issued with this GameMode
                // instance as owner. The result is of no interest anyway - the
                // only purpose is to warm up the navigation system once -
                // and this way it happens on the server just like in the standalone game.
                FPathFindingQuery DummyQuery = NavAgent
                    ? FPathFindingQuery(*NavAgent, *NavData, PointA.Location, PointB.Location, QueryFilter)
                    : FPathFindingQuery(this, *NavData, PointA.Location, PointB.Location, QueryFilter);
                FPathFindingResult PathResult = NavSystem->FindPathSync(DummyQuery);

            	if (PathResult.IsSuccessful())
            	{
            		PathfindingIsRdy = true;
            	}
            	
            }
            else
            {
                // Optional: try with fixed coordinates known to be valid.
            }
        }
        else
        {
        }
    }
    else
    {
    }
}


void ARTSGameModeBase::GetLifetimeReplicatedProps(TArray< FLifetimeProperty > & OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	//DOREPLIFETIME(ARTSGameModeBase, SpawnTimerHandleMap);
	DOREPLIFETIME(ARTSGameModeBase, TimerIndex);
	DOREPLIFETIME(ARTSGameModeBase, AllUnits);
	DOREPLIFETIME(ARTSGameModeBase, CameraUnits);
}

int32 FindMatchingIndex(const TArray<int32>& IdArray, int32 SearchId)
{
	int32 Index = INDEX_NONE; // Initialize Index with an invalid value

	for (int32 i = 0; i < IdArray.Num(); ++i)
	{
		if (IdArray[i] == SearchId)
		{
			Index = i;
			break;
		}
	}

	return Index; // Return the found index, or INDEX_NONE if not found
}

AUnitBase* ARTSGameModeBase::SpawnSingleUnit(FUnitSpawnParameter SpawnParameter, FVector Location,
	AUnitBase* UnitToChase, int TeamId, AWaypoint* Waypoint)
{
	if (!SpawnParameter.UnitBaseClass) return nullptr;
	// Waypoint spawn
	const FVector FirstLocation = CalcLocation(SpawnParameter.UnitOffset+Location, SpawnParameter.UnitMinRange, SpawnParameter.UnitMaxRange);

	FTransform EnemyTransform;
	
	EnemyTransform.SetLocation(FVector(FirstLocation.X, FirstLocation.Y, SpawnParameter.UnitOffset.Z));
		
		
	const auto UnitBase = Cast<AUnitBase>
		(UGameplayStatics::BeginDeferredActorSpawnFromClass
		(this, SpawnParameter.UnitBaseClass, EnemyTransform, ESpawnActorCollisionHandlingMethod::AlwaysSpawn));
	
	
	if (UnitBase != nullptr)
	{
		if(UnitBase->UnitToChase)
		{
			UnitBase->UnitToChase = UnitToChase;
			UnitBase->SetUnitState(UnitData::Chase);
		}

		// Check and apply CharacterMesh
		if (SpawnParameter.CharacterMesh)
		{
			UnitBase->MeshAssetPath = SpawnParameter.CharacterMesh->GetPathName();
		}

		// Check and apply Material
		if (SpawnParameter.Material)
		{
			UnitBase->MeshMaterialPath = SpawnParameter.Material->GetPathName();
		}

		if (SpawnParameter.TeamId)
		{
			UnitBase->TeamId = SpawnParameter.TeamId;
		}

		if(TeamId)
		{
			UnitBase->TeamId = TeamId;
		}

		// Rows only dictate the mesh rotation when they say so; otherwise the unit's own
		// class default stands, exactly as it does for hand-placed units.
		if (SpawnParameter.bOverrideServerMeshRotation)
		{
			UnitBase->ServerMeshRotation = SpawnParameter.ServerMeshRotation;
		}
			
		UnitBase->OnRep_MeshAssetPath();
		UnitBase->OnRep_MeshMaterialPath();

		UnitBase->SetReplicateMovement(false);
		//SetReplicates(true);
		//UnitBase->GetMesh()->SetIsReplicated(true);

		// Does this have to be replicated?
		UnitBase->SetMeshRotationServer();
			
		AssignWaypointToUnit(UnitBase, SpawnParameter.WaypointTag);
		SeedSpawnStoredLocationFromWaypoint(UnitBase);


		if(Waypoint)
		{
			UnitBase->NextWaypoint = Waypoint;
		}
		UnitBase->UnitState = SpawnParameter.State;
		UnitBase->UnitStatePlaceholder = SpawnParameter.StatePlaceholder;

		if(SpawnParameter.SpawnAtWaypoint && UnitBase->NextWaypoint)
		{
			FVector NewLocation = CalcLocation(FVector(UnitBase->NextWaypoint->GetActorLocation().X, UnitBase->NextWaypoint->GetActorLocation().Y, UnitBase->NextWaypoint->GetActorLocation().Z+50.f), SpawnParameter.UnitMinRange, SpawnParameter.UnitMaxRange);
			UnitBase->SetActorLocation(NewLocation);
		}

		UnitBase->CanBeSelected = SpawnParameter.CanBeSelected;

		UGameplayStatics::FinishSpawningActor(UnitBase, EnemyTransform);
		
		if(SpawnParameter.Attributes)
		{
			UnitBase->DefaultAttributeEffect = SpawnParameter.Attributes;
		}

		UnitBase->InitializeAttributes();

		if (UnitBase->Attributes)
		{
			if (SpawnParameter.RunSpeed > 0)
			{
				UnitBase->Attributes->SetRunSpeed(SpawnParameter.RunSpeed);
			}
			if (SpawnParameter.BaseRunSpeed > 0)
			{
				UnitBase->Attributes->SetBaseRunSpeed(SpawnParameter.BaseRunSpeed);
			}
		}

		
		AddUnitIndexAndAssignToAllUnitsArray(UnitBase);

		UnitBase->ScheduleDelayedNavigationUpdate();
		
		return UnitBase;
	}

	return nullptr;
}


void ARTSGameModeBase::SpawnUnits_Implementation(FUnitSpawnParameter SpawnParameter, FVector Location, AUnitBase* UnitToChase) // , int TeamId, AWaypoint* Waypoint, int32 UnitIndex, AUnitBase* SummoningUnit, int SummonIndex
{

	if (!SpawnParameter.UnitBaseClass)
	{
		// [WellenDiag] Silent exit no. 1: a row without a class spawns nothing and says nothing.
		return;
	}

	// Chosen difficulty: a quiet start and fewer waves (FStartLoadoutDifficulty::EnemyGraceSeconds/WaveIntervalMultiplier).
	if (StartLoadout && StartLoadout->ShouldHoldEnemyWave(SpawnParameter.TeamId, SpawnParameter.Id, SpawnParameter.LoopTime))
	{
		return;
	}

	// LoadLevelAfterSpawn: remember what the row's units have reached before the dead leave the list.
	int32 EarnedLevel = 0;
	if (SpawnParameter.LoadLevelAfterSpawn)
	{
		int32& Earned = EarnedLevelBySpawnId.FindOrAdd(SpawnParameter.Id);
		for (const FUnitSpawnData& Data : UnitSpawnDataSets)
		{
			if (Data.Id == SpawnParameter.Id && IsValid(Data.UnitBase))
			{
				Earned = FMath::Max(Earned, Data.UnitBase->LevelData.CharacterLevel);
			}
		}
		EarnedLevel = Earned;
	}

	int UnitCount = CheckAndRemoveDeadUnits(SpawnParameter.Id);

	// Full procedural map: the table's positions belong to the old map - each one becomes one of the random
	// spawn points (UFullProceduralMapComponent::RemapSpawnOffset; the same position always the same point).
	if (Location.IsNearlyZero() && !SpawnParameter.SpawnAtWaypoint && FullProcedural && FullProcedural->IsMapActive())
	{
		SpawnParameter.UnitOffset = FullProcedural->RemapSpawnOffset(SpawnParameter.UnitOffset);
	}

	// Adaptive reinforcement. Returns exactly 1.0 when the row has bAdaptiveSpawn off, so
	// the effective values below are identical to the raw ones for every existing table.
	const float AdaptiveMultiplier = GetAdaptiveSpawnMultiplier(SpawnParameter);
	// The chosen difficulty thins the enemy waves out (FStartLoadoutDifficulty::EnemyCountMultiplier).
	const float DifficultyCountMultiplier = StartLoadout ? StartLoadout->GetEnemyCountMultiplier(SpawnParameter.TeamId) : 1.f;
	const float PressureMultiplier = GetPressureSpawnMultiplier(SpawnParameter) * DifficultyCountMultiplier;
	const int32 EffectiveMaxUnitSpawnCount = FMath::Max(1, FMath::RoundToInt(PressureMultiplier * (SpawnParameter.bAdaptiveSpawn && SpawnParameter.bAdaptiveScalesMaxCount
		? FMath::Max(1, FMath::RoundToInt(SpawnParameter.MaxUnitSpawnCount * AdaptiveMultiplier))
		: SpawnParameter.MaxUnitSpawnCount)));
	const int32 EffectiveUnitCount = FMath::Max(1, FMath::RoundToInt(PressureMultiplier * (SpawnParameter.bAdaptiveSpawn
		? FMath::Max(1, FMath::RoundToInt(SpawnParameter.UnitCount * AdaptiveMultiplier))
		: SpawnParameter.UnitCount)));

	FTimerHandleMapping TimerMap = GetTimerHandleMappingById(SpawnParameter.Id);

	// [WellenDiag] The tick fires - but whether units come out of it is decided by the two
	// comparisons below, and both were silent so far. This line shows per trigger whether the
	// row has already filled its own quota or whether it is skipped.

	if(UnitCount < EffectiveMaxUnitSpawnCount && TimerMap.SkipTimer && SpawnParameter.SkipTimerAfterDeath){
		SetSkipTimerMappingById(SpawnParameter.Id, false);
		return;
	}

	HighestSquadId++;

	if(UnitCount < EffectiveMaxUnitSpawnCount)
	{
		HighestSquadId++;
		int RandomCount = FMath::RoundToInt(FMath::RandRange(SpawnParameter.MinRandomCount, SpawnParameter.MaxRandomCount) * DifficultyCountMultiplier);
		for(int i = 0; i < EffectiveUnitCount + RandomCount; i++)
		{
			// Waypoint spawn
			const FVector FirstLocation = CalcLocation(SpawnParameter.UnitOffset+Location, SpawnParameter.UnitMinRange, SpawnParameter.UnitMaxRange);

			FTransform EnemyTransform;
			EnemyTransform.SetLocation(FVector(FirstLocation.X, FirstLocation.Y, SpawnParameter.UnitOffset.Z));
			
			const auto UnitBase = Cast<AUnitBase>
				(UGameplayStatics::BeginDeferredActorSpawnFromClass
				(this, SpawnParameter.UnitBaseClass, EnemyTransform, ESpawnActorCollisionHandlingMethod::AlwaysSpawn));

			
			/*
			if (SpawnParameter.UnitControllerBaseClass)
			{
				AAIController* ControllerBase = GetWorld()->SpawnActor<AAIController>(SpawnParameter.UnitControllerBaseClass, FTransform());
				ControllerBase->Possess(UnitBase);
			}*/

			
			if (UnitBase != nullptr)
			{
				if(UnitToChase != nullptr)
				{
					UnitBase->UnitToChase = UnitToChase;
					UnitBase->SetUnitState(UnitData::Chase);
				}

				// Check and apply CharacterMesh
				if (SpawnParameter.CharacterMesh)
				{
					UnitBase->MeshAssetPath = SpawnParameter.CharacterMesh->GetPathName();
				}

				// Check and apply Material
				if (SpawnParameter.Material)
				{
					UnitBase->MeshMaterialPath = SpawnParameter.Material->GetPathName();
				}
				
				if (SpawnParameter.TeamId)
				{
					UnitBase->TeamId = SpawnParameter.TeamId;
				}

				// Rows only dictate the mesh rotation when they say so; otherwise the unit's own
				// class default stands, exactly as it does for hand-placed units.
				if (SpawnParameter.bOverrideServerMeshRotation)
				{
					UnitBase->ServerMeshRotation = SpawnParameter.ServerMeshRotation;
				}
				
				UnitBase->OnRep_MeshAssetPath();
				UnitBase->OnRep_MeshMaterialPath();

				//UnitBase->SetReplicateMovement(true);
				//UnitBase->SetReplicates(true);
				//UnitBase->GetMesh()->SetIsReplicated(true);
				
				UnitBase->SetMeshRotationServer();
				
				AssignWaypointToUnit(UnitBase, SpawnParameter.WaypointTag);
				SeedSpawnStoredLocationFromWaypoint(UnitBase);

				// Passes the row switch on to the unit. Without an
				// AIdlePatrolEnforcer in the level the flag has no effect.
				UnitBase->bPreventIdling = SpawnParameter.bPreventIdling;

				/*
				if(Waypoint != nullptr)
				{
					UnitBase->NextWaypoint = Waypoint;
				}*/
				
				UnitBase->UnitState = SpawnParameter.State;
				UnitBase->UnitStatePlaceholder = SpawnParameter.StatePlaceholder;
				
				// Assign SquadId only when the DataTable row specifies squad spawning
				if (SpawnParameter.SpawnAsSquad)
				{
					UnitBase->SquadId = HighestSquadId;
				}
				else
				{
					UnitBase->SquadId = 0;
				}
				// Ensure proper healthbar ownership/state after squad decision
				UnitBase->EnsureSquadHealthbarState();
				if(SpawnParameter.SpawnAtWaypoint && UnitBase->NextWaypoint)
				{
					FVector NewLocation = CalcLocation(FVector(UnitBase->NextWaypoint->GetActorLocation().X, UnitBase->NextWaypoint->GetActorLocation().Y, UnitBase->NextWaypoint->GetActorLocation().Z+50.f), SpawnParameter.UnitMinRange, SpawnParameter.UnitMaxRange);
					UnitBase->SetActorLocation(NewLocation);
				}

				UnitBase->CanBeSelected = SpawnParameter.CanBeSelected;
				
				UGameplayStatics::FinishSpawningActor(UnitBase, EnemyTransform);

				/*
				APlayerController* MyPC = GetWorld()->GetFirstPlayerController();
				if (MyPC)
				{
					UnitBase->SpawnFogOfWarManagerTeamIndependent(MyPC);
				}
				*/
				
				
				if(SpawnParameter.Attributes)
				{
					UnitBase->DefaultAttributeEffect = SpawnParameter.Attributes;
				}
			
				UnitBase->InitializeAttributes();

				if (UnitBase->Attributes)
				{
					if (SpawnParameter.RunSpeed > 0)
					{
						UnitBase->Attributes->SetRunSpeed(SpawnParameter.RunSpeed);
					}
					if (SpawnParameter.BaseRunSpeed > 0)
					{
						UnitBase->Attributes->SetBaseRunSpeed(SpawnParameter.BaseRunSpeed);
					}
				}
			
				if (EarnedLevel > UnitBase->LevelData.CharacterLevel)
				{
					UnitBase->RaiseToLevel(EarnedLevel);
				}
				ApplyEnemyLevelBonus(UnitBase, EarnedLevel);

				//UnitBase->MassActorBindingComponent->SetupMassOnUnit();
				// Assign a new unique UnitIndex without reusing old ones
				AddUnitIndexAndAssignToAllUnitsArrayWithIndex(UnitBase, INDEX_NONE, SpawnParameter);

				FUnitSpawnData UnitSpawnDataSet;
				UnitSpawnDataSet.Id = SpawnParameter.Id;
				UnitSpawnDataSet.UnitBase = UnitBase;
				UnitSpawnDataSet.SpawnParameter = SpawnParameter;

				UnitBase->ScheduleDelayedNavigationUpdate();
				
				UnitSpawnDataSets.Add(UnitSpawnDataSet);
			}
			
		}
	}
	// Enemy spawn
}


// Seeds AMassUnitBase::SpawnStoredLocation with a random point inside the unit's waypoint area.
// StoredLocation is the anchor every return-to-post path uses; leaving it on the raw spawn
// position is what made units walk back to spawn after a fight. Randomised inside
// PatrolCloseOffset so a whole spawn wave does not share one anchor and pile up on it.
static void SeedSpawnStoredLocationFromWaypoint(AUnitBase* UnitBase)
{
	AMassUnitBase* MassUnit = Cast<AMassUnitBase>(UnitBase);
	if (!MassUnit || !UnitBase->NextWaypoint)
	{
		return;
	}

	const FVector WaypointLocation = UnitBase->NextWaypoint->GetActorLocation();
	const FVector2D Offset = UnitBase->NextWaypoint->PatrolCloseOffset;
	const float Radius = FMath::Max(0.f, (Offset.X + Offset.Y) * 0.5f);

	if (Radius <= KINDA_SMALL_NUMBER)
	{
		MassUnit->SpawnStoredLocation = WaypointLocation;
		return;
	}

	// sqrt keeps the points evenly spread over the disc instead of bunching in the middle.
	const float Angle = FMath::FRandRange(0.f, 2.f * PI);
	const float R = Radius * FMath::Sqrt(FMath::FRand());
	const FVector Scattered = WaypointLocation + FVector(R * FMath::Cos(Angle), R * FMath::Sin(Angle), 0.f);

	// Pull onto the navigation mesh. Second copy of the same scatter formula - the first is in
	// GetPatrolHomeLocation and was already projected on 19.08. This one stayed
	// untouched at first, which is why after the first fix there were still 200-500 failed queries per match,
	// all with an anchor point outside the NavMeshBoundsVolume.
	//
	// The waypoint in the test level is at (-10191, 8512), the volume ends at X=-12455: with a
	// PatrolCloseOffset of about 10000 (radius 5000) part of the anchors land outside. Every
	// way back there fails and is repeated every tick.
	//
	// There is no determinism promise to keep here (the scatter uses FRand anyway), so the
	// projection may move freely. If it fails, the scattered point stays.
	MassUnit->SpawnStoredLocation = Scattered;
	if (UWorld* WorldPtr = UnitBase->GetWorld())
	{
		if (UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(WorldPtr))
		{
			FNavLocation ProjectedPoint;
			if (NavSys->ProjectPointToNavigation(Scattered, ProjectedPoint, FVector(Radius, Radius, 1000.f)))
			{
				MassUnit->SpawnStoredLocation = ProjectedPoint.Location;
			}
		}
	}
}

void ARTSGameModeBase::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (EndPlayReason == EEndPlayReason::LevelTransition || EndPlayReason == EEndPlayReason::Quit)
	{
		// Clean up AI-specific actors that might not be handled by the engine transition
		TArray<AActor*> Orchestrators;
		UGameplayStatics::GetAllActorsOfClass(this, ARTSBTController::StaticClass(), Orchestrators);
		for (AActor* Actor : Orchestrators)
		{
			if (Actor)
			{
				Actor->Destroy();
			}
		}

		// AI PlayerControllers are handled in HandleSeamlessTravelPlayer for seamless travel,
		// but we can ensure they are gone here as well if they were missed or for non-seamless.
		for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
		{
			ACameraControllerBase* PC = Cast<ACameraControllerBase>(It->Get());
			if (PC && PC->bIsAi)
			{
				if (APawn* Pawn = PC->GetPawn())
				{
					Pawn->Destroy();
				}
				PC->Destroy();
			}
		}
	}

	Super::EndPlay(EndPlayReason);
	/*
	#if WITH_EDITOR
		// Get the world context
		if (UWorld* World = GetWorld())
		{
			// Get your custom subsystem
			if (URTSMassEntitySubsystem* MassSubsystem = World->GetSubsystem<URTSMassEntitySubsystem>())
			{
				// Call the reset function we created
				MassSubsystem->ForceResetForPIE();
			}
		}
	#endif
	*/
}

void ARTSGameModeBase::ReportSurvivalTime(ACameraControllerBase* PC)
{
	UGameInstance* GI = GetGameInstance();
	if (!GI || !PC)
	{
		return;
	}
	USurvivalScoreSubsystem* Leaderboard = GI->GetSubsystem<USurvivalScoreSubsystem>();
	if (!Leaderboard)
	{
		return;
	}

	float Seconds = GetWorld()->GetTimeSeconds();
	if (AResourceGameState* GS = GetGameState<AResourceGameState>())
	{
		if (GS->MatchStartTime > 0)
		{
			Seconds = GS->GetServerWorldTimeSeconds() - GS->MatchStartTime;
		}
	}

	// Count boss waves too, so the list does not only show a time.
	int32 Waves = 0;
	for (TActorIterator<ABossWaveSpawner> It(GetWorld()); It; ++It)
	{
		Waves = FMath::Max(Waves, It->WaveIndex);
	}

	// In PIE the map name carries a prefix (UEDPIE_0_...) that does not belong in the list.
	FString Map = GetWorld()->GetMapName();
	Map.RemoveFromStart(GetWorld()->StreamingLevelsPrefix);

	FString PlayerRef;
	if (PC->PlayerState)
	{
		PlayerRef = PC->PlayerState->GetPlayerName();
	}

	// Only Competitive enters the leaderboard - an easier difficulty just shows the time at the end.
	if (StartLoadout && StartLoadout->Difficulties.IsValidIndex(StartLoadout->ChosenDifficulty)
		&& !StartLoadout->Difficulties[StartLoadout->ChosenDifficulty].IsRanked())
	{
		Leaderboard->SetUnrankedRun(Map, Seconds, Waves, StartLoadout->Difficulties[StartLoadout->ChosenDifficulty].Name);
		return;
	}
	Leaderboard->SubmitScore(Map, PlayerRef, Seconds, Waves);
}
