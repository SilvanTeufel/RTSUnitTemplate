// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// ARTSGameModeBase: data-table spawning, difficulty/pressure scaling, unit indices (split from RTSGameModeBase.cpp, 22.12.2026 - no logic change).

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


void ARTSGameModeBase::SetupTimerFromDataTable_Implementation(FVector Location, AUnitBase* UnitToChase)
{
	// [WellenDiag] The wave path so far logged NOTHING. When it was reported on 19.09.2026
	// that no enemies appear at all on Level_6_Survive any more, the tables,
	// rows and order could be shown from outside to be correct - but not whether this
	// function is called at all and how many timers it arms in the end.
	// Exactly this gap is closed by the three lines here.
	int32 DiagRowsTotal = 0;
	int32 DiagTimersArmed = 0;
	int32 DiagNoLoop = 0;
	int32 DiagBadInterval = 0;


	for (UDataTable* UnitSpawnParameter : UnitSpawnParameters)
	{
		if (UnitSpawnParameter && HasAuthority())
		{
			TArray<FName> RowNames = UnitSpawnParameter->GetRowNames();
			for (const FName& RowName : RowNames)
			{
				FUnitSpawnParameter* SpawnParameterPtr = UnitSpawnParameter->FindRow<FUnitSpawnParameter>(RowName, TEXT(""));

				if (SpawnParameterPtr) 
				{
					FUnitSpawnParameter SpawnParameter = *SpawnParameterPtr; // Copy the struct


					// Use a weak pointer for the GameMode to ensure it's still valid when the timer fires
					TWeakObjectPtr<ARTSGameModeBase> WeakThis(this);
				
					// Set the timer
					if (SpawnParameter.ShouldLoop)
					{
	

						auto TimerCallback = [WeakThis, SpawnParameter, Location, UnitToChase]()
						{
							// Check if the GameMode is still valid
							if (!WeakThis.IsValid()) return;

							// Now call SpawnUnits_Implementation with all the parameters
							WeakThis->SpawnUnits_Implementation(SpawnParameter, Location, UnitToChase);
						};
					
						FTimerHandle TimerHandle;
						//SpawnTimerHandles.Add(TimerHandle);
						GetWorld()->GetTimerManager().SetTimer(TimerHandle, TimerCallback, SpawnParameter.LoopTime, true,
							SpawnParameter.FirstSpawnDelay > 0.f ? SpawnParameter.FirstSpawnDelay : -1.f);

						FTimerHandleMapping TimerMap;
						TimerMap.Id = SpawnParameter.Id;
						TimerMap.Timer = TimerHandle;
						TimerMap.SkipTimer = false;
						SpawnTimerHandleMap.Add(TimerMap);
						TimerIndex++;

						// [WellenDiag] SetTimer with a rate <= 0 arms NO timer and
						// does not report it. Therefore the tick is counted here instead of assumed.
						if (SpawnParameter.LoopTime > 0.f)
						{
							DiagTimersArmed++;
						}
						else
						{
							DiagBadInterval++;
						}
					}
					else
					{
						DiagNoLoop++;
					}

					DiagRowsTotal++;
				}

			}
		}
	}

}

void ARTSGameModeBase::SetupUnitsFromDataTable_Implementation(FVector Location, AUnitBase* UnitToChase, const TArray<class UDataTable*>& UnitTable) // , int TeamId , const FString& WaypointTag, int32 UnitIndex, AUnitBase* SummoningUnit, int SummonIndex
{
	for (UDataTable* UnitSpawnParameter : UnitTable)
	{
		if (UnitSpawnParameter && HasAuthority())
		{
			TArray<FName> RowNames = UnitSpawnParameter->GetRowNames();
			for (const FName& RowName : RowNames)
			{
				FUnitSpawnParameter* SpawnParameterPtr = UnitSpawnParameter->FindRow<FUnitSpawnParameter>(RowName, TEXT(""));

				if (SpawnParameterPtr) 
				{
					FUnitSpawnParameter SpawnParameter = *SpawnParameterPtr; // Copy the struct
					SpawnUnits_Implementation(SpawnParameter, Location, UnitToChase);
				}

			}
		}
	}
}

FTimerHandleMapping ARTSGameModeBase::GetTimerHandleMappingById(int32 SearchId)
{
	for (FTimerHandleMapping& TimerMap : SpawnTimerHandleMap)
	{
		if (TimerMap.Id == SearchId)
		{
			return TimerMap; // Return a pointer to the struct
		}
	}

	return FTimerHandleMapping(); // Return nullptr if not found
}

void ARTSGameModeBase::SetSkipTimerMappingById(int32 SearchId, bool Value)
{
	for (FTimerHandleMapping& TimerMap : SpawnTimerHandleMap)
	{
		if (TimerMap.Id == SearchId)
		{
			TimerMap.SkipTimer = Value; // Return a pointer to the struct
		}
	}
}

void ARTSGameModeBase::SpawnUnitFromDataTable(int id, FVector Location, AUnitBase* UnitToChase) // , int TeamId, AWaypoint* Waypoint
{

	
	for (UDataTable* UnitSpawnParameter : UnitSpawnParameters)
	{
		if (UnitSpawnParameter)
		{
			TArray<FName> RowNames = UnitSpawnParameter->GetRowNames();
			for (const FName& RowName : RowNames)
			{
				FUnitSpawnParameter* SpawnParameter = UnitSpawnParameter->FindRow<FUnitSpawnParameter>(RowName, TEXT(""));
				if (SpawnParameter && SpawnParameter->Id == id)
				{
					SpawnUnits_Implementation(*SpawnParameter, Location, UnitToChase);
				}
			}
		}
	}
}

AUnitBase* ARTSGameModeBase::SpawnSingleUnitFromDataTable(int id, FVector Location, AUnitBase* UnitToChase, int TeamId,
	AWaypoint* Waypoint)
{
	for (UDataTable* UnitSpawnParameter : UnitSpawnParameters)
	{
		if (UnitSpawnParameter)
		{
			TArray<FName> RowNames = UnitSpawnParameter->GetRowNames();
			for (const FName& RowName : RowNames)
			{
				FUnitSpawnParameter* SpawnParameter = UnitSpawnParameter->FindRow<FUnitSpawnParameter>(RowName, TEXT(""));
				if (SpawnParameter && SpawnParameter->Id == id)
				{
					AUnitBase* Spawned = SpawnSingleUnit(*SpawnParameter, Location, UnitToChase, TeamId, Waypoint);

					// Send it to the producing building's rally point. Deliberately only here and not in
					// SpawnSingleUnit: this is the production entry point the abilities call, while the
					// level spawn tables go through SpawnUnits_Implementation and must keep their own
					// waypoint/patrol behaviour untouched.
					if (Spawned && !Waypoint)
					{
						ABuildingBase* Producer = nullptr;
						double BestDistSq = TNumericLimits<double>::Max();
						for (TActorIterator<ABuildingBase> It(GetWorld()); It; ++It)
						{
							ABuildingBase* Building = *It;
							if (!IsValid(Building) || Building->TeamId != Spawned->TeamId) continue;

							const double DistSq = FVector::DistSquared2D(Building->GetActorLocation(), Location);
							if (DistSq < BestDistSq)
							{
								BestDistSq = DistSq;
								Producer = Building;
							}
						}

						// Only if the spawn really came out of that building - otherwise this is some other
						// kind of summon and none of our business.
						if (Producer && BestDistSq <= FMath::Square(1500.f))
						{
							Producer->ApplyRallyPointToUnit(Spawned);
						}
					}

					return Spawned;
				}
			}
		}
	}
	return nullptr;
}

bool ARTSGameModeBase::IsUnitWithIndexDead(int32 UnitIndex)
{
	for (int32 i = UnitSpawnDataSets.Num() - 1; i >= 0; --i)
	{
		FUnitSpawnData& UnitData = UnitSpawnDataSets[i];
	
		// Assuming AUnitBase has a method to check if the unit is dead
		if (UnitData.UnitBase && UnitData.UnitBase->GetUnitState() == UnitData::Dead && UnitData.UnitBase->UnitIndex == UnitIndex)
		{
			// Check if the index is not already in the array
			return true;
		}
	}
	return false;
}

bool ARTSGameModeBase::RemoveDeadUnitWithIndexFromDataSet(int32 UnitIndex)
{
	for (int32 i = UnitSpawnDataSets.Num() - 1; i >= 0; --i)
	{
		FUnitSpawnData& UnitData = UnitSpawnDataSets[i];
	
			// Assuming AUnitBase has a method to check if the unit is dead
			if (UnitData.UnitBase && UnitData.UnitBase->GetUnitState() == UnitData::Dead && UnitData.UnitBase->UnitIndex == UnitIndex)
			{
				// Check if the index is not already in the array
			
				//UnitData.UnitBase->SaveLevelDataAndAttributes(FString::FromInt(UnitData.UnitBase->UnitIndex));
				UnitData.UnitBase->SaveAbilityAndLevelData(FString::FromInt(UnitData.UnitBase->UnitIndex));
	
		
				AllUnits.Remove(UnitData.UnitBase);
					

				
				UnitSpawnDataSets.RemoveAt(i);
				return true;
			}
		}
	return false;
}

int32 ARTSGameModeBase::CountAliveUnitsForTeam(int32 InTeamId, bool bInvert) const
{
	int32 Count = 0;
	for (AActor* Actor : AllUnits)
	{
		const AUnitBase* Unit = Cast<AUnitBase>(Actor);
		if (!IsValid(Unit) || Unit->GetUnitState() == UnitData::Dead)
		{
			continue;
		}

		const bool bMatches = bInvert ? (Unit->TeamId != InTeamId) : (Unit->TeamId == InTeamId);
		if (bMatches)
		{
			++Count;
		}
	}
	return Count;
}

float ARTSGameModeBase::GetAdaptiveSpawnMultiplier(const FUnitSpawnParameter& SpawnParameter) const
{
	if (!SpawnParameter.bAdaptiveSpawn || SpawnParameter.AdaptiveStrength <= 0.f)
	{
		return 1.f;
	}

	const int32 Own = CountAliveUnitsForTeam(SpawnParameter.TeamId);
	const int32 Opponent = (SpawnParameter.AdaptiveOpponentTeamId >= 0)
		? CountAliveUnitsForTeam(SpawnParameter.AdaptiveOpponentTeamId)
		: CountAliveUnitsForTeam(SpawnParameter.TeamId, /*bInvert=*/true);

	// Nothing to measure against yet (opening seconds) - stay neutral rather than
	// spiking to the upper clamp on an empty battlefield.
	if (Opponent <= 0)
	{
		return 1.f;
	}

	const float Desired = FMath::Max(1.f, Opponent * FMath::Max(0.05f, SpawnParameter.AdaptiveTargetRatio));
	const float Actual = FMath::Max(1.f, static_cast<float>(Own));

	// Ratio form (not a difference): behind by 3x asks for 3x the reinforcements, ahead by
	// 3x throttles to a third. Symmetric, which is what stops either side snowballing.
	const float Multiplier = FMath::Pow(Desired / Actual, SpawnParameter.AdaptiveStrength);

	const float MinMul = FMath::Max(0.f, SpawnParameter.AdaptiveMinMultiplier);
	const float MaxMul = FMath::Max(MinMul, SpawnParameter.AdaptiveMaxMultiplier);
	return FMath::Clamp(Multiplier, MinMul, MaxMul);
}

int32 ARTSGameModeBase::GetEnemyLevelBonus() const
{
	const UWorld* World = GetWorld();
	if (!bUseEnemyLevelBonus || !World)
	{
		return 0;
	}
	// Same match clock as the win condition: counted from the end of the loading screen.
	float MatchSeconds = World->GetTimeSeconds();
	if (const AResourceGameState* GS = GetGameState<AResourceGameState>(); GS && GS->MatchStartTime > 0)
	{
		MatchSeconds = GS->GetServerWorldTimeSeconds() - GS->MatchStartTime;
	}
	if (MatchSeconds < EnemyLevelBonusStartSeconds)
	{
		return 0;
	}
	const int32 Steps = 1 + FMath::FloorToInt((MatchSeconds - EnemyLevelBonusStartSeconds) / FMath::Max(1.f, EnemyLevelBonusIntervalSeconds));
	return Steps * FMath::Max(1, EnemyLevelBonusPerStep);
}

bool ARTSGameModeBase::IsHumanPlayerTeam(int32 InTeamId) const
{
	for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
	{
		// A human has a UPlayer (local player or net connection). The AI opponents (RLAgent) are player
		// controllers too, but without one.
		const AControllerBase* PC = Cast<AControllerBase>(It->Get());
		if (PC && PC->Player && PC->SelectableTeamId == InTeamId)
		{
			return true;
		}
	}
	return false;
}

void ARTSGameModeBase::ApplyEnemyLevelBonus(AUnitBase* Unit, int32 EarnedLevel)
{
	if (!Unit || !bUseEnemyLevelBonus || IsHumanPlayerTeam(Unit->TeamId))
	{
		return;
	}
	const int32 Bonus = GetEnemyLevelBonus();
	if (Bonus <= 0)
	{
		return;
	}
	const int32 MaxLevel = FMath::Max(1, EnemyLevelBonusMaxLevel);
	const int32 Target = FMath::Min(FMath::Max(EarnedLevel, Unit->LevelData.CharacterLevel) + Bonus, MaxLevel);
	Unit->LevelUpData.MaxCharacterLevel = FMath::Max(Unit->LevelUpData.MaxCharacterLevel, MaxLevel);
	// After the Mass setup, which resets the attributes once more - same as the start loadout bonus.
	TWeakObjectPtr<AUnitBase> WeakUnit(Unit);
	Unit->RunAfterAttributeInit([WeakUnit, Target, Bonus]()
	{
		AUnitBase* U = WeakUnit.Get();
		if (!U)
		{
			return;
		}
		++U->ActiveInvestments;
		U->RaiseToLevel(Target);
		--U->ActiveInvestments;
		if (U->Attributes)
		{
			// A fresh spawn starts with full health at its new level.
			U->Attributes->SetHealth(U->Attributes->GetMaxHealth());
		}
	});
}

void ARTSGameModeBase::NoteGatheredResources(int32 InTeamId, float Amount)
{
	if (InTeamId < 0 || Amount <= 0.f)
	{
		return;
	}
	if (TeamGatheredTotal.Num() <= InTeamId)
	{
		TeamGatheredTotal.SetNumZeroed(InTeamId + 1);
	}
	TeamGatheredTotal[InTeamId] += Amount;
}

float ARTSGameModeBase::GetPressureSpawnMultiplier(const FUnitSpawnParameter& SpawnParameter) const
{
	return (bUsePlayerPressureSpawns && SpawnParameter.TeamId != PressureTeamId) ? PlayerPressureMultiplier : 1.f;
}

void ARTSGameModeBase::UpdatePlayerPressure()
{
	const UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	const double Now = World->GetTimeSeconds();
	const float Gathered = TeamGatheredTotal.IsValidIndex(PressureTeamId) ? TeamGatheredTotal[PressureTeamId] : 0.f;
	int32 Lost = 0;
	if (const AResourceGameState* State = World->GetGameState<AResourceGameState>())
	{
		Lost = State->TeamUnitsLost.IsValidIndex(PressureTeamId) ? State->TeamUnitsLost[PressureTeamId] : 0;
	}
	PressureSamples.Add({ Now, Gathered, Lost });
	// Oldest sample still inside the window is the reference.
	while (PressureSamples.Num() > 2 && Now - PressureSamples[1].Time >= PressureWindowSeconds)
	{
		PressureSamples.RemoveAt(0, EAllowShrinking::No);
	}
	const FPressureSample& Ref = PressureSamples[0];
	const double Span = Now - Ref.Time;
	if (Span < FMath::Min(30.0, (double)PressureWindowSeconds))
	{
		return;   // too little to judge yet - stay where we are
	}

	const float IncomePerMinute = (Gathered - Ref.Gathered) * 60.f / static_cast<float>(Span);
	const int32 LostInWindow = FMath::Max(0, Lost - Ref.Lost);
	const int32 Army = CountAliveUnitsForTeam(PressureTeamId);
	const float LossShare = static_cast<float>(LostInWindow) / static_cast<float>(FMath::Max(1, Army + LostInWindow));

	const float IncomeScore = FMath::Clamp((IncomePerMinute - PressureIncomeNeutralPerMinute)
		/ FMath::Max(1.f, PressureIncomeHighPerMinute - PressureIncomeNeutralPerMinute), 0.f, 1.f);
	const float LossScore = FMath::Clamp(LossShare / FMath::Max(0.01f, PressureLossShareForFullReduction), 0.f, 1.f);
	// Losses (units that died) make the waves smaller. Income only raises them when bPressureIncomeRaisesWaves
	// is on - by default a growing economy or army never makes the game harder, only dying units count.
	// The opening economy says nothing about the defence: during the grace period the waves can only get easier.
	const bool bInGrace = Now < PressureGraceSeconds;
	const float Bonus = (bInGrace || !bPressureIncomeRaisesWaves) ? 0.f : PressureMaxBonus * IncomeScore * (1.f - LossScore);
	const float Target = FMath::Clamp(1.f + Bonus - PressureMaxReduction * LossScore,
		1.f - PressureMaxReduction, 1.f + PressureMaxBonus);
	const float Old = PlayerPressureMultiplier;
	PlayerPressureMultiplier = FMath::Clamp(Target, Old - PressureMaxStepDown, Old + PressureMaxStep);

	// On every change, and once a minute anyway (the income level is what the thresholds are tuned by).
	if (!FMath::IsNearlyEqual(Old, PlayerPressureMultiplier, 0.005f) || Now - LastPressureLogTime >= 60.0)
	{
		LastPressureLogTime = Now;
	}
}

int32 ARTSGameModeBase::CheckAndRemoveDeadUnits(int32 SpawnParaId)
{
	int32 CountOfSpecificID = 0;
	bool FoundDeadUnit = false;
	
	for (int32 i = UnitSpawnDataSets.Num() - 1; i >= 0; --i)
	{
		FUnitSpawnData& UnitData = UnitSpawnDataSets[i];
		if(UnitData.Id == SpawnParaId)
		{
			// A unit leaves the roster in two ways, and both have to free the Id's budget:
			//   1. it dies normally  -> state becomes Dead (save its progression first), or
			//   2. its actor is gone -> DestroyActor / level teardown / GC.
			// Case 2 used to fall into the else branch below and keep counting as ALIVE, because the
			// only test was "pointer set AND state == Dead". Anything that clears a round with
			// DestroyActor (the Arena's AdvanceRound does exactly that) therefore leaked one phantom
			// entry per unit per round, and once the phantoms reached MaxUnitSpawnCount the row stopped
			// spawning entirely - silently, since SpawnUnits just skips the block.
			const bool bUnitGone = !IsValid(UnitData.UnitBase);
			const bool bUnitDead = !bUnitGone && UnitData.UnitBase->GetUnitState() == UnitData::Dead;

			if (bUnitGone || bUnitDead)
			{
				if (bUnitDead)
				{
					// Save data for the dead unit (do not reuse index). Only reachable while the actor
					// is still valid - a destroyed one has nothing left to save.
					UnitData.UnitBase->SaveAbilityAndLevelData(FString::FromInt(UnitData.UnitBase->UnitIndex));
				}
				FoundDeadUnit = true;

				AllUnits.Remove(UnitData.UnitBase);

				UnitSpawnDataSets.RemoveAt(i);
			}
			else //if (UnitData.Id == SpawnParaId)
			{
				CountOfSpecificID++;
			}
		}
	}

	if(CountOfSpecificID == 0 && FoundDeadUnit)
	{
		SetSkipTimerMappingById(SpawnParaId, true);
	}

	return CountOfSpecificID;
}

int ARTSGameModeBase::AssignNewHighestIndex(AUnitBase* Unit)
{
	HighestUnitIndex++;
	Unit->SetUnitIndex(HighestUnitIndex);
	// Every unit that appears passes here - the chosen difficulty weakens the enemies' ones.
	if (StartLoadout)
	{
		StartLoadout->ApplyDifficultyTo(Unit);
	}
	return HighestUnitIndex;
}

int ARTSGameModeBase::AddUnitIndexAndAssignToAllUnitsArray(AUnitBase* UnitBase)
{
	int Index = AssignNewHighestIndex(UnitBase);
	AllUnits.Add(UnitBase);
	return Index;
}

void ARTSGameModeBase::AddUnitIndexAndAssignToAllUnitsArrayWithIndex(AUnitBase* UnitBase, int32 /*Index*/, FUnitSpawnParameter /*SpawnParameter*/)
{
	// Always assign a new unique UnitIndex and add to AllUnits. Do not reuse indices.
	AssignNewHighestIndex(UnitBase);
	AllUnits.Add(UnitBase);
}

void ARTSGameModeBase::AssignWaypointToUnit(AUnitBase* UnitBase, const FString& WaypointTag)
{
	if (UnitBase == nullptr)
	{
		return;
	}

	// Find Waypoints with the specified tag
	TArray<AActor*> FoundWaypoints;
	UGameplayStatics::GetAllActorsOfClass(GetWorld(), AWaypoint::StaticClass(), FoundWaypoints);

	// Filter waypoints by tag
	AWaypoint* SelectedWaypoint = nullptr;
	for (AActor* Actor : FoundWaypoints)
	{
		AWaypoint* Waypoint = Cast<AWaypoint>(Actor);
		if (Waypoint && Waypoint->Tag == WaypointTag)
		{
			SelectedWaypoint = Waypoint;
			break; // or choose waypoints based on some other criteria
		}
	}

	// Assign the found waypoint to the unit
	if (SelectedWaypoint != nullptr)
	{
		UnitBase->NextWaypoint = SelectedWaypoint;
	}

}


FVector ARTSGameModeBase::CalcLocation(FVector Offset, FVector MinRange, FVector MaxRange)
{
	int MultiplierA;
	const float randChooserA = FMath::RandRange(1, 10);
	if(randChooserA <= 5)
	{
		MultiplierA = -1;
	}else
	{
		MultiplierA = 1;
	}

	int MultiplierB;
	const float randChooserB = FMath::RandRange(1, 10);
	if(randChooserB <= 5)
	{
		MultiplierB = -1;
	}else
	{
		MultiplierB = 1;
	}
				
	const float RandomOffsetX = FMath::RandRange(MinRange.X, MaxRange.X);
	const float RandomOffsetY = FMath::RandRange(MinRange.Y, MaxRange.Y);
	const float RandomOffsetZ = FMath::RandRange(MinRange.Z, MaxRange.Z);
				
	const float X = RandomOffsetX*MultiplierA+Offset.X; 
	const float Y = RandomOffsetY*MultiplierB+Offset.Y; 
	const float Z = RandomOffsetZ+Offset.Z;

	FVector ResultValue(X, Y, Z);

	// FIX (22.08.2026): pull spawn points onto the navigation mesh.
	//
	// The scatter above rolls freely in the rectangle MinRange..MaxRange without checking whether the
	// hit point is walkable at all. In the Prologue the mesh is a narrow, winding
	// road between asteroid fields - a large part of the rolls lands beside it there.
	// A unit beside the mesh finds no path, stands still and looks in game like
	// "spawned and disappeared again".
	//
	// If the projection fails (no navigation system, level entirely without NavMesh), the
	// rolled point stays unchanged - the spawn must not fail because of it.
	//
	// The height stays untouched: the callers set Z themselves (from UnitOffset.Z or the
	// waypoint height), and a Z height reported back by the mesh would pull flying units
	// to the ground.
	if (UWorld* WorldPtr = GetWorld())
	{
		if (UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(WorldPtr))
		{
			const FVector SearchArea(
				FMath::Max(MaxRange.X, 1000.f),
				FMath::Max(MaxRange.Y, 1000.f),
				1000.f);

			FNavLocation ProjectedPoint;
			if (NavSys->ProjectPointToNavigation(ResultValue, ProjectedPoint, SearchArea))
			{
				ResultValue.X = ProjectedPoint.Location.X;
				ResultValue.Y = ProjectedPoint.Location.Y;
			}
		}
	}

	return ResultValue;
}
