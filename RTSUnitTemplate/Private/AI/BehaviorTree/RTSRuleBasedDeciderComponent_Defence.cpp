// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// URTSRuleBasedDeciderComponent: base defence and network-brain commands (split from RTSRuleBasedDeciderComponent.cpp, 22.12.2026 - no logic change).

#include "AI/BehaviorTree/RTSRuleBasedDeciderComponent.h"
#include "Core/RTSLog.h"
#include "GameFramework/Pawn.h"
#include "AIController.h"
#include "AI/RL/InferenceComponent.h"
#include "Serialization/JsonSerializer.h"
#include "Dom/JsonObject.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Engine/DataTable.h"
#include "TimerManager.h"
#include "AI/RLAgent.h"
#include "Components/CapsuleComponent.h"
#include "Kismet/GameplayStatics.h"
#include "GameStates/ResourceGameState.h"
#include "GameModes/ResourceGameMode.h"
#include "GAS/GameplayAbilityBase.h"
#include "GameModes/RTSGameModeBase.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "Characters/Unit/UnitBase.h"
#include "Characters/Unit/BuildingBase.h"
#include "Characters/Unit/AbilityUnit.h"
#include "Actors/WorkArea.h"
#include "GameplayTagContainer.h"
#include "AI/RL/RLRecorderSubsystem.h"
#include "Engine/GameInstance.h"
#include "EngineUtils.h"
#include "NavigationSystem.h"
#include "Characters/Unit/UnitBase.h"
#include "Controller/PlayerController/ControllerBase.h"
#include "AI/BehaviorTree/RTSBTController.h"
#include "RTSRuleBasedDeciderComponent_Vars.h"
#include "RTSRuleBasedDeciderComponent_Internal.h"


void URTSRuleBasedDeciderComponent::EvaluateDefence()
{
	UWorld* World = GetWorld();
	if (!bEnableDefence || !World)
	{
		return;
	}

	// Workers pulled into a defence are only ever told to RUN at the threat - there is no way back.
	// Once the fight is over they stand around at the rally point and the team's income silently
	// stops. Runs every defence tick, before any new threat is evaluated: anything that is idle,
	// owns no resource place and is not busy building goes back to work.
	if (AResourceGameMode* RGM = Cast<AResourceGameMode>(World->GetAuthGameMode()))
	{
		const int32 SweepTeam = ResolveOwningTeamId();
		if (ARTSGameModeBase* GM = Cast<ARTSGameModeBase>(World->GetAuthGameMode()))
		{
			for (AActor* A : GM->AllUnits)
			{
				AUnitBase* W = Cast<AUnitBase>(A);
				if (!W || !W->IsWorker || W->TeamId != SweepTeam) continue;
				// A worker sitting in a transporter matches every condition below - it is Idle, owns no
				// resource place and is not building - so this sweep marched the reactor crew back out
				// while they were still hidden. Cargo is not idle.
				if (W->IsInsideTransport) continue;
				if (W->GetUnitState() != UnitData::Idle && W->GetUnitState() != UnitData::Run) continue;
				if (W->ResourcePlace || W->BuildArea || W->CurrentDraggedWorkArea) continue;

				W->SetUEPathfinding = true;
				W->SetUnitState(UnitData::GoToResourceExtraction);
				W->SwitchEntityTagByState(UnitData::GoToResourceExtraction, W->UnitStatePlaceholder);
			}
		}
	}

	const int32 MyTeamId = ResolveOwningTeamId();
	if (MyTeamId < 0)
	{
		return;
	}

	// 1. Where is our base being hit? Take the enemy that is closest to any of our buildings.
	TArray<FVector> OwnBuildings;
	for (TActorIterator<ABuildingBase> It(World); It; ++It)
	{
		ABuildingBase* Building = *It;
		if (IsValid(Building) && Building->TeamId == MyTeamId && Building->GetUnitState() != UnitData::Dead)
		{
			OwnBuildings.Add(Building->GetActorLocation());
		}
	}
	if (OwnBuildings.Num() == 0)
	{
		return;
	}

	const float TriggerSq = DefenceTriggerRadius * DefenceTriggerRadius;
	FVector ThreatLocation = FVector::ZeroVector;
	double BestDistSq = TNumericLimits<double>::Max();

	for (TActorIterator<AUnitBase> It(World); It; ++It)
	{
		AUnitBase* Unit = *It;
		if (!IsValid(Unit) || Unit->TeamId == MyTeamId || Unit->TeamId <= 0) continue;
		if (Unit->GetUnitState() == UnitData::Dead || Unit->bIsBuilding) continue;

		const FVector Loc = Unit->GetMassActorLocation();
		for (const FVector& Building : OwnBuildings)
		{
			const double DistSq = FVector::DistSquared2D(Loc, Building);
			if (DistSq <= TriggerSq && DistSq < BestDistSq)
			{
				BestDistSq = DistSq;
				ThreatLocation = Loc;
			}
		}
	}

	if (BestDistSq == TNumericLimits<double>::Max())
	{
		return; // nobody in our base
	}

	// 2. Everything that can fight goes there. Units already fighting are left alone - re-issuing a move
	// every few seconds would pull them out of combat over and over.
	TArray<AUnitBase*> Fighters;
	TArray<AUnitBase*> Workers;

	// Is an attack currently running whose commitment window is still open? Only then are marching
	// units withheld from defence - after it expires, defence may use everything again.
	bool bAttackRuns = false;
	if (AttackCommitSeconds > 0.f && LastAttackCommandTime >= 0.f)
	{
		bAttackRuns = (World->GetTimeSeconds() - LastAttackCommandTime) < AttackCommitSeconds;
	}
	int32 SkippedWhileApproaching = 0;
	for (TActorIterator<AUnitBase> It(World); It; ++It)
	{
		AUnitBase* Unit = *It;
		if (!IsValid(Unit) || Unit->TeamId != MyTeamId) continue;
		if (Unit->bIsBuilding || Unit->bIsConstructionUnit) continue;

		const TEnumAsByte<UnitData::EState> State = Unit->GetUnitState();
		if (State == UnitData::Dead || State == UnitData::Attack || State == UnitData::Chase ||
			State == UnitData::Casting || State == UnitData::Build)
		{
			continue;
		}

		// Units currently marching off to an attack stay with the attack.
		//
		// The state filter above lets them through: a marching army is in state Run,
		// not Attack. Without this exception defence pulls them back halfway, the
		// next attack rule sends them off again - the back-and-forth between the bases
		// reported by the user. The commitment window is the same one that already prevents retargeting.
		if (bAttackRuns && MarchingUnits.Contains(Unit))
		{
			++SkippedWhileApproaching;
			continue;
		}

		if (Unit->IsWorker)
		{
			Workers.Add(Unit);
		}
		else
		{
			Fighters.Add(Unit);
		}
	}

	if (SkippedWhileApproaching > 0)
	{
		UE_LOG(LogRTSAI, Warning,
			TEXT("[Verteidigung] %d Einheiten bleiben im Anmarsch und werden nicht zurueckgerufen."),
			SkippedWhileApproaching);
	}

	TArray<AUnitBase*>& Defenders = Fighters;
	if (Fighters.Num() == 0)
	{
		if (!bDefendWithWorkersAsLastResort)
		{
			return;
		}
		// Keep the economy alive: only the surplus above MinWorkersKeptMining picks up the fight.
		const int32 Spare = Workers.Num() - MinWorkersKeptMining;
		if (Spare <= 0)
		{
			return;
		}
		Workers.SetNum(Spare);
		Defenders = Workers;
	}

	if (Defenders.Num() == 0)
	{
		return;
	}

	// 3. The rally point has to be reachable, or they walk at it and stop - the same trap the attack
	// positions had.
	FVector Target = ThreatLocation;
	if (UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(World))
	{
		FNavLocation NavLoc;
		if (NavSys->ProjectPointToNavigation(Target, NavLoc, FVector(500.f, 500.f, 500.f)) ||
			NavSys->ProjectPointToNavigation(Target, NavLoc, FVector(2000.f, 2000.f, 1000.f)))
		{
			Target = NavLoc.Location;
		}
		else
		{
			return;
		}
	}

	AControllerBase* Controller = nullptr;
	if (APawn* OwnerPawn = Cast<APawn>(GetOwner()))
	{
		Controller = Cast<AControllerBase>(OwnerPawn->GetController());
	}

	for (AUnitBase* Defender : Defenders)
	{
		Defender->SetUEPathfinding = true;
		Defender->RunLocation = Target;
		if (Controller)
		{
			Controller->MoveToLocationUEPathFinding(Defender, Target);
		}
		Defender->SetUnitState(UnitData::Run);
		Defender->SwitchEntityTagByState(UnitData::Run, Defender->UnitStatePlaceholder);
		// Let them acquire targets on the way instead of running past the enemy.
		Defender->SetToggleUnitDetection(true);
	}

}

void URTSRuleBasedDeciderComponent::TickDefenceForNetworkBrain()
{
	if (GRLNetDefence == 0)
	{
		return;
	}
	UWorld* World = GetWorld();
	if (!World || World->GetNetMode() == NM_Client)
	{
		return;
	}
	ApplyTeamTableOverrides();
	const float Now = World->GetTimeSeconds();
	if (Now - LastDefenceCheckTimeSeconds >= DefenceCheckIntervalSeconds)
	{
		LastDefenceCheckTimeSeconds = Now;
		EvaluateDefence();
	}
}

bool URTSRuleBasedDeciderComponent::ExecuteNetworkAttackCommand(const FGameStateData& GS)
{
	UWorld* World = GetWorld();
	if (!World || World->GetNetMode() == NM_Client || !bUseAttackDataTableRules || !AttackRulesDataTable)
	{
		return false;
	}
	ApplyTeamTableOverrides();
	UInferenceComponent* Inference = GetInferenceComponent();
	if (!Inference)
	{
		return false;
	}
	// The attack positions are refreshed by a timer the rule path starts; make sure they exist.
	if (AttackPositions.Num() == 0)
	{
		PopulateAttackPositions();
	}
	const bool bIssued = EvaluateAttackRulesFromDataTable(GS, Inference);
	UE_LOG(LogRTSAI, Log, TEXT("[NetCommand] Team=%d attack -> %s"), ResolveOwningTeamId(),
		bIssued ? TEXT("order issued") : TEXT("no attack row qualified"));
	return bIssued;
}

bool URTSRuleBasedDeciderComponent::ExecuteNetworkDefendCommand()
{
	UWorld* World = GetWorld();
	if (!World || World->GetNetMode() == NM_Client)
	{
		return false;
	}
	ApplyTeamTableOverrides();
	const int32 MyTeamId = ResolveOwningTeamId();
	if (MyTeamId < 0)
	{
		return false;
	}

	// 1. A threat in the base is answered right away (same code as the automatic defence).
	LastDefenceCheckTimeSeconds = World->GetTimeSeconds();
	EvaluateDefence();

	// 2. Fighters standing idle far away from every own building walk back to the base centre.
	TArray<FVector> OwnBuildings;
	FVector Centre = FVector::ZeroVector;
	for (TActorIterator<ABuildingBase> It(World); It; ++It)
	{
		const ABuildingBase* Building = *It;
		if (IsValid(Building) && Building->TeamId == MyTeamId && Building->GetUnitState() != UnitData::Dead)
		{
			OwnBuildings.Add(Building->GetActorLocation());
			Centre += Building->GetActorLocation();
		}
	}
	if (OwnBuildings.Num() == 0)
	{
		return false;
	}
	Centre /= OwnBuildings.Num();
	if (UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(World))
	{
		FNavLocation NavLoc;
		if (!NavSys->ProjectPointToNavigation(Centre, NavLoc, FVector(2000.f, 2000.f, 1000.f)))
		{
			return false;
		}
		Centre = NavLoc.Location;
	}

	AControllerBase* Controller = nullptr;
	if (APawn* OwnerPawn = Cast<APawn>(GetOwner()))
	{
		Controller = Cast<AControllerBase>(OwnerPawn->GetController());
	}

	const float RecallSq = DefendCommandRecallDistance * DefendCommandRecallDistance;
	int32 Recalled = 0;
	for (TActorIterator<AUnitBase> It(World); It; ++It)
	{
		AUnitBase* Unit = *It;
		if (!IsValid(Unit) || Unit->TeamId != MyTeamId || Unit->bIsBuilding || Unit->bIsConstructionUnit || Unit->IsWorker)
		{
			continue;
		}
		const TEnumAsByte<UnitData::EState> State = Unit->GetUnitState();
		if (State != UnitData::Idle && State != UnitData::Run && State != UnitData::PatrolIdle && State != UnitData::PatrolRandom)
		{
			continue; // fighting, casting or dead units are left alone
		}
		const FVector Loc = Unit->GetMassActorLocation();
		bool bNearBase = false;
		for (const FVector& Building : OwnBuildings)
		{
			if (FVector::DistSquared2D(Loc, Building) <= RecallSq)
			{
				bNearBase = true;
				break;
			}
		}
		if (bNearBase)
		{
			continue;
		}
		Unit->SetUEPathfinding = true;
		Unit->RunLocation = Centre;
		if (Controller)
		{
			Controller->MoveToLocationUEPathFinding(Unit, Centre);
		}
		Unit->SetUnitState(UnitData::Run);
		Unit->SwitchEntityTagByState(UnitData::Run, Unit->UnitStatePlaceholder);
		Unit->SetToggleUnitDetection(true);
		MarchingUnits.Remove(Unit);
		++Recalled;
	}
	UE_LOG(LogRTSAI, Log, TEXT("[NetCommand] Team=%d defend -> %d fighters recalled to (%.0f, %.0f)"),
		MyTeamId, Recalled, Centre.X, Centre.Y);
	return Recalled > 0;
}
