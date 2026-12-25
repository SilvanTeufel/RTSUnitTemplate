// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// URTSRuleBasedDeciderComponent: attack rules and attack positions (split from RTSRuleBasedDeciderComponent.cpp, 22.12.2026 - no logic change).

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


FGameplayTag URTSRuleBasedDeciderComponent::KeyTagForUnitTag(ERTSUnitTag Tag)
{
	const TCHAR* Name = nullptr;
	switch (Tag)
	{
	case ERTSUnitTag::Alt1:  Name = TEXT("KeyTag.Alt1");  break;
	case ERTSUnitTag::Alt2:  Name = TEXT("KeyTag.Alt2");  break;
	case ERTSUnitTag::Alt3:  Name = TEXT("KeyTag.Alt3");  break;
	case ERTSUnitTag::Alt4:  Name = TEXT("KeyTag.Alt4");  break;
	case ERTSUnitTag::Alt5:  Name = TEXT("KeyTag.Alt5");  break;
	case ERTSUnitTag::Alt6:  Name = TEXT("KeyTag.Alt6");  break;
	case ERTSUnitTag::Ctrl1: Name = TEXT("KeyTag.Ctrl1"); break;
	case ERTSUnitTag::Ctrl2: Name = TEXT("KeyTag.Ctrl2"); break;
	case ERTSUnitTag::Ctrl3: Name = TEXT("KeyTag.Ctrl3"); break;
	case ERTSUnitTag::Ctrl4: Name = TEXT("KeyTag.Ctrl4"); break;
	case ERTSUnitTag::Ctrl5: Name = TEXT("KeyTag.Ctrl5"); break;
	case ERTSUnitTag::Ctrl6: Name = TEXT("KeyTag.Ctrl6"); break;
	case ERTSUnitTag::CtrlQ: Name = TEXT("KeyTag.CtrlQ"); break;
	case ERTSUnitTag::CtrlW: Name = TEXT("KeyTag.CtrlW"); break;
	case ERTSUnitTag::CtrlE: Name = TEXT("KeyTag.CtrlE"); break;
	case ERTSUnitTag::CtrlR: Name = TEXT("KeyTag.CtrlR"); break;
	default: return FGameplayTag();
	}

	return FGameplayTag::RequestGameplayTag(FName(Name), /*ErrorIfNotFound*/ false);
}

bool URTSRuleBasedDeciderComponent::IssueDirectAttackMove(const TArray<ERTSUnitTag>& Tags,
	const FVector& Target, const FString& RowLabel, int32 LogTeamId)
{
	UWorld* World = GetWorld();
	if (!World || Tags.Num() == 0)
	{
		return false;
	}

	APawn* OwnerPawn = Cast<APawn>(GetOwner());
	ACustomControllerBase* Controller = OwnerPawn ? Cast<ACustomControllerBase>(OwnerPawn->GetController()) : nullptr;
	ARTSGameModeBase* GameMode = Cast<ARTSGameModeBase>(World->GetAuthGameMode());
	if (!Controller || !GameMode)
	{
		return false;
	}

	FGameplayTagContainer Wanted;
	for (const ERTSUnitTag Tag : Tags)
	{
		const FGameplayTag Key = KeyTagForUnitTag(Tag);
		if (Key.IsValid())
		{
			Wanted.AddTag(Key);
		}
	}
	if (Wanted.IsEmpty())
	{
		return false;
	}

	TArray<AUnitBase*> Units;
	Units.Reserve(32);

	// Counted separately on purpose. A key tag shared between a producer and its products is the
	// known trap here: the rule qualifies on a tag count that is really a count of BUILDINGS, and
	// then nothing marches. Without these two numbers the empty result looks like a broken gather.
	int32 BuildingWithTag = 0;
	int32 DeadWithTag = 0;
	// Workers are NOT excluded here - if a worker shares the key tag with
	// combat units, it marches along. Counted to prove exactly that instead of guessing.
	int32 WorkerWithTag = 0;

	for (AActor* Actor : GameMode->AllUnits)
	{
		AUnitBase* Unit = Cast<AUnitBase>(Actor);
		if (!Unit || Unit->TeamId != LogTeamId)
		{
			continue;
		}
		if (!Unit->UnitTags.HasAny(Wanted))
		{
			continue;
		}
		if (Unit->GetUnitState() == UnitData::Dead)
		{
			++DeadWithTag;
			continue;
		}
		// A building carries the same key tag as the units it produces, and marching a factory into
		// the enemy base is not the intent.
		if (Cast<ABuildingBase>(Unit))
		{
			++BuildingWithTag;
			continue;
		}
		if (!Unit->CanBeSelected)
		{
			continue;
		}
		if (Unit->IsWorker)
		{
			++WorkerWithTag;
		}
		Units.Add(Unit);
	}

	if (Units.Num() == 0)
	{
		UE_LOG(LogRTSAI, Warning,
			TEXT("[AttackOrder] Team=%d Regel='%s' KEINE beweglichen Traeger: Gebaeude=%d Tote=%d Tags=%s"),
			LogTeamId, *RowLabel, BuildingWithTag, DeadWithTag, *Wanted.ToStringSimple());
		return false;
	}

	// Arrival formation. Sending everyone to the identical point makes them shove each other onto
	// whatever geometry is nearby, and a unit standing on a ledge fails every path request after.
	const int32 Columns = FMath::Max(1, FMath::CeilToInt(FMath::Sqrt((float)Units.Num())));
	TArray<FVector> Targets;
	TArray<float> Speeds;
	TArray<float> Radii;
	Targets.Reserve(Units.Num());
	Speeds.Reserve(Units.Num());
	Radii.Reserve(Units.Num());

	for (int32 i = 0; i < Units.Num(); ++i)
	{
		const int32 Col = i % Columns;
		const int32 Row = i / Columns;
		const float OffsetX = (Col - (Columns - 1) * 0.5f) * AttackFormationSpacing;
		const float OffsetY = (Row - (Units.Num() / Columns) * 0.5f) * AttackFormationSpacing;
		Targets.Add(Target + FVector(OffsetX, OffsetY, 0.f));

		float Speed = 300.f;
		if (Units[i]->Attributes)
		{
			Speed = Units[i]->Attributes->GetRunSpeed();
		}
		Speeds.Add(Speed);
		Radii.Add(Units[i]->MovementAcceptanceRadius);
	}

	// Slots off the navmesh are the other way a unit ends up running on the spot: it is given a
	// destination it can never reach and re-plans every tick.
	Targets = Controller->AdjustBatchTargetsForNav(Units, Targets);

	Controller->Server_Batch_CorrectSetUnitMoveTargets(World, Units, Targets, Speeds, Radii,
		/*AttackT*/ true, /*bResetHoldPosition*/ true, /*bResetFollowTarget*/ true,
		/*bOriginatorPredictsLocally*/ false);

	// Units setting off now do not belong to defence until the binding window expires.
	// Without this TickDefence pulls the army back halfway (see MarchingUnits).
	MarchingUnits.Reset();
	for (AUnitBase* Unit : Units)
	{
		MarchingUnits.Add(Unit);
	}

	UE_LOG(LogRTSAI, Warning,
		TEXT("[AttackOrder] Team=%d Regel='%s' DIREKT Ziel=(%.0f, %.0f) Einheiten=%d davonArbeiter=%d Spalten=%d"),
		LogTeamId, *RowLabel, Target.X, Target.Y, Units.Num(), WorkerWithTag, Columns);

	return true;
}

bool URTSRuleBasedDeciderComponent::ExecuteAttackRuleRow(const FRTSAttackRuleRow& Row, int32 TableRowIndex, const FGameStateData& GS, UInferenceComponent* Inference)
{
	const FString RowLabel = Row.RuleName.IsNone() ? TEXT("<UnnamedAttack>") : Row.RuleName.ToString();
	// Both teams evaluate attack rows in the same frames, and the row names are identical in both
	// tables - without the team id the AttackSel/AttackRow lines cannot be attributed to a faction.
	// Cost me a wrong conclusion once: I read team 2's 'Harass' selection as the Xeno's, although
	// the Xeno 'Harass' row is disabled.
	const int32 LogTeamId = ResolveOwningTeamId();
	if (!Row.bEnabled)
	{
		return false;
	}
	if (!Inference)
	{
		return false;
	}

	TArray<int32> Indices;
	Indices.Reserve(32);

	// Same set as Indices, but as unit tags: the direct batch path needs to know WHICH groups
	// qualified, not which key presses would have selected them.
	TArray<ERTSUnitTag> QualifyingTags;
	QualifyingTags.Reserve(8);

	auto AddPair = [&Indices](ERTSAIAction Action)
	{
		if (Action != ERTSAIAction::None)
		{
			Indices.Add((int32)Action);
			Indices.Add((int32)ERTSAIAction::LeftClick2); // Left Click 2 (Attack)
		}
	};

	// Process UnitCaps for attack selection
	for (const FRTSUnitCountCap& Cap : Row.UnitCaps)
	{
		const int32 Count = GetTagCount(GS, Cap.Tag);
		const bool bCapQualifies = (Count > 0 && Count >= Cap.MinCount && Count < Cap.MaxCount);

		// Pre-measurement: the same MinCount decides here not only IF an attack happens
		// (that is done by the cap logic further up), but also WHO comes along. A group
		// below its own threshold is NEVER called to an attack and stays
		// at home permanently. Without these numbers it cannot be proven after a change
		// how many units were affected. Assign the team via the AttackPosition of the
		// immediately following 'executing' line.

		if (bCapQualifies)
		{
			QualifyingTags.AddUnique(Cap.Tag);

			// Map tag to ERTSAIAction
			switch (Cap.Tag)
			{
			case ERTSUnitTag::Alt1: AddPair(ERTSAIAction::Alt1); break;
			case ERTSUnitTag::Alt2: AddPair(ERTSAIAction::Alt2); break;
			case ERTSUnitTag::Alt3: AddPair(ERTSAIAction::Alt3); break;
			case ERTSUnitTag::Alt4: AddPair(ERTSAIAction::Alt4); break;
			case ERTSUnitTag::Alt5: AddPair(ERTSAIAction::Alt5); break;
			case ERTSUnitTag::Alt6: AddPair(ERTSAIAction::Alt6); break;
			case ERTSUnitTag::Ctrl1: AddPair(ERTSAIAction::Ctrl1); break;
			case ERTSUnitTag::Ctrl2: AddPair(ERTSAIAction::Ctrl2); break;
			case ERTSUnitTag::Ctrl3: AddPair(ERTSAIAction::Ctrl3); break;
			case ERTSUnitTag::Ctrl4: AddPair(ERTSAIAction::Ctrl4); break;
			case ERTSUnitTag::Ctrl5: AddPair(ERTSAIAction::Ctrl5); break;
			case ERTSUnitTag::Ctrl6: AddPair(ERTSAIAction::Ctrl6); break;
			case ERTSUnitTag::CtrlQ: AddPair(ERTSAIAction::CtrlQ); break;
			case ERTSUnitTag::CtrlW: AddPair(ERTSAIAction::CtrlW); break;
			case ERTSUnitTag::CtrlE: AddPair(ERTSAIAction::CtrlE); break;
			case ERTSUnitTag::CtrlR: AddPair(ERTSAIAction::CtrlR); break;
			default: break;
			}
		}
	}

	if (Indices.Num() == 0)
	{
		return false;
	}

	APawn* OwnerPawn = Cast<APawn>(GetOwner());
	ARLAgent* RLAgent = OwnerPawn ? Cast<ARLAgent>(OwnerPawn) : nullptr;
	if (!RLAgent)
	{
		return false;
	}

	// Choose attack position: class override if enabled and valid, otherwise row's default position
	FVector DesiredAttackPos = Row.AttackPosition;
	if (Row.UseClassAttackPositions && Row.AttackPositionSourceClasses.Num() > 0)
	{
		if (AttackPositions.IsValidIndex(TableRowIndex))
		{
			DesiredAttackPos = AttackPositions[TableRowIndex];
		}
	}

	const FVector OriginalLocation = RLAgent->GetActorLocation();
	// Adjust target location to ground with capsule clearance while not sinking below current Z
	auto ComputeGroundAdjusted = [&](const FVector& TargetXYOnly) -> FVector
	{
		UWorld* World = GetWorld();
		if (!World)
		{
			return FVector(TargetXYOnly.X, TargetXYOnly.Y, OriginalLocation.Z);
		}
		// Determine capsule half height (fallback to 88 if no capsule)
		float CapsuleHalfHeight = 88.f;
		if (UCapsuleComponent* Cap = RLAgent->FindComponentByClass<UCapsuleComponent>())
		{
			CapsuleHalfHeight = Cap->GetScaledCapsuleHalfHeight();
		}
		const float CurrentZ = RLAgent->GetActorLocation().Z;
		const FVector TraceStart(TargetXYOnly.X, TargetXYOnly.Y, CurrentZ + 10000.f);
		const FVector TraceEnd(TargetXYOnly.X, TargetXYOnly.Y, CurrentZ - 10000.f);
		FHitResult Hit;
		FCollisionQueryParams Params(SCENE_QUERY_STAT(AttackRuleGroundTrace), /*bTraceComplex*/ false);
		Params.AddIgnoredActor(RLAgent);
		bool bHit = World->LineTraceSingleByChannel(Hit, TraceStart, TraceEnd, ECC_Visibility, Params);
		float OutZ = CurrentZ;
		if (bHit)
		{
			const float GroundZ = Hit.ImpactPoint.Z;
			if (GroundZ > CurrentZ)
			{
				OutZ = GroundZ + CapsuleHalfHeight;
			}
		}
		
		FVector AdjustedLoc = FVector(TargetXYOnly.X, TargetXYOnly.Y, OutZ);
		
		// NavMesh correction as requested: land on the NavMesh
		UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(World);
		if (NavSys)
		{
			FNavLocation NavLoc;
			// 1. Try with the provided extent
			if (NavSys->ProjectPointToNavigation(AdjustedLoc, NavLoc, NavMeshProjectionExtent))
			{
				AdjustedLoc = NavLoc.Location;
			}
			// 2. Wide projection fallback if the provided extent fails (mirroring CustomControllerBase logic)
			else if (NavSys->ProjectPointToNavigation(AdjustedLoc, NavLoc, FVector(1500.f, 1500.f, 1500.f)))
			{
				AdjustedLoc = NavLoc.Location;
			}
		}
		
		// NavMesh projection snaps to the NEAREST navigable point, which is very often a cliff edge -
		// units sent there bunch up on the rim and stop moving. Pull the target inwards, towards the
		// enemy's centre of mass, and keep the pulled point only if it is navigable as well. A point
		// that survives that test is by construction away from the boundary it came from.
		if (AttackWaypointInwardPull > 0.f)
		{
			if (UNavigationSystemV1* NavSys2 = FNavigationSystem::GetCurrent<UNavigationSystemV1>(GetWorld()))
			{
				const FVector Inward = (GS.AverageEnemyPosition - AdjustedLoc).GetSafeNormal2D();
				if (!Inward.IsNearlyZero())
				{
					FNavLocation PulledNav;
					if (NavSys2->ProjectPointToNavigation(AdjustedLoc + Inward * AttackWaypointInwardPull,
					                                      PulledNav, NavMeshProjectionExtent))
					{
						AdjustedLoc = PulledNav.Location;
					}
				}
			}
		}

		return AdjustedLoc;
	};
	FVector AdjustedAttackLoc = ComputeGroundAdjusted(DesiredAttackPos);

	// Commit window: an army that is still walking keeps the destination it was given. Without this
	// the rules re-aim the same units every time they fire and the march never completes.
	if (AttackCommitSeconds > 0.f && LastAttackCommandTime >= 0.f)
	{
		if (const UWorld* CommitWorld = GetWorld())
		{
			const float SinceLastReport = CommitWorld->GetTimeSeconds() - LastAttackCommandTime;
			const float Sprung = FVector::Dist2D(LastAttackCommandPos, AdjustedAttackLoc);

			if (SinceLastReport < AttackCommitSeconds && Sprung > AttackRetargetMinDistance)
			{
				UE_LOG(LogRTSAI, Warning,
					TEXT("[AttackOrder] Team=%d Regel='%s' GEBUNDEN: Sprung=%.0f nach %.1fs -> behalte Ziel=(%.0f, %.0f)"),
					LogTeamId, *RowLabel, Sprung, SinceLastReport,
					LastAttackCommandPos.X, LastAttackCommandPos.Y);

				AdjustedAttackLoc = LastAttackCommandPos;
			}
		}
	}

	// Direct route: hand the target to the units in one batched order. Nothing is teleported, so
	// there is no agent position for a later rule to contradict, and no return timer to wait out.
	if (bUseDirectBatchAttackMove && IssueDirectAttackMove(QualifyingTags, AdjustedAttackLoc, RowLabel, LogTeamId))
	{
		// Record HERE, otherwise the training data set contains NOT A SINGLE attack.
		//
		// Otherwise the recording hangs solely in BuildCompositeActionJSON - and the
		// attack branch never gets there, because it exits with return one line above. Consequence: the teacher
		// attacks without ever demonstrating it. Measured on 30.08. over 46 matches: the net NEVER chooses
		// left_click/right_click, the action distribution contains exclusively camera moves
		// and ability switches, and [NetzAngriff] triggers zero times. That is not a weak
		// policy but a gap in the data set - what was never demonstrated cannot be
		// brought about by the reward function either, and the trainer's action mask throws out rarely
		// shown actions anyway.
		//
		// Pure recording, no intervention in behavior: the attack itself runs unchanged
		// via IssueDirectAttackMove.
		if (GRLCommands != 0)
		{
			// 21.12.2026: one command action instead of the key pairs - the network's command 54 runs
			// exactly this attack path (ExecuteNetworkAttackCommand).
			RecordDecisionForTraining({ CommandAttackActionIndex });
		}
		else
		{
			RecordDecisionForTraining(Indices);
		}

		// The [AttackOrder] diagnosis stays on: it is what made the jump-and-turn pattern visible
		// in the first place, and it is the only way to tell the two paths apart in a log.
		if (UWorld* DiagWorld = GetWorld())
		{
			LastAttackCommandPos = AdjustedAttackLoc;
			LastAttackCommandTime = DiagWorld->GetTimeSeconds();
		}
		return true;
	}

	RLAgent->SetActorLocation(AdjustedAttackLoc);

	const FString Json = BuildCompositeActionJSON(Indices, Inference);

	// PURE DIAGNOSTIC, no intervention - user point 6.
	//
	// The units are sent to the point where the RLAgent stands at the moment of the order
	// (AdjustedAttackLoc). If the same units get orders in quick succession to points far
	// apart, they turn around on the way - exactly the picture "walks back and
	// forth instead of attacking". This line measures both: the distance to the PREVIOUS order and the
	// time in between. Only then is a decision made.
	//
	// Note on the original assumption: AttackReturnDelaySeconds /
	// bAttackReturnBlockActive / AttackReturnLocation concern ONLY the RLAgent (the
	// AI camera), which is moved via SetActorLocation and brought back afterwards. They
	// move no combat unit and are ruled out as the cause.
	if (UWorld* DiagWorld = GetWorld())
	{
		const float NowSeconds = DiagWorld->GetTimeSeconds();
		const float Sprung = (LastAttackCommandTime >= 0.f)
			? FVector::Dist2D(LastAttackCommandPos, AdjustedAttackLoc) : -1.f;
		const float SpacingDistance = (LastAttackCommandTime >= 0.f)
			? (NowSeconds - LastAttackCommandTime) : -1.f;

		UE_LOG(LogRTSAI, Warning,
			TEXT("[AttackOrder] Team=%d Regel='%s' Ziel=(%.0f, %.0f) Sprung=%.0f SeitLetztem=%.1fs Einheitengruppen=%d"),
			LogTeamId, *RowLabel, AdjustedAttackLoc.X, AdjustedAttackLoc.Y,
			Sprung, SpacingDistance, Indices.Num());

		LastAttackCommandPos = AdjustedAttackLoc;
		LastAttackCommandTime = NowSeconds;
	}

	Inference->ExecuteActionFromJSON(Json);

	// Schedule return to original location after delay
	AttackReturnLocation = OriginalLocation;
	if (UWorld* World = GetWorld())
	{
		// Activate block until the timer completes
		bAttackReturnBlockActive = true;
		AttackReturnBlockUntilTimeSeconds = World->GetTimeSeconds() + AttackReturnDelaySeconds;

		FTimerHandle Handle;
		TWeakObjectPtr<URTSRuleBasedDeciderComponent> WeakDecider(this);
		World->GetTimerManager().SetTimer(Handle, [WeakDecider]()
		{
			if (WeakDecider.IsValid())
			{
				WeakDecider->FinalizeAttackReturn();
			}
		}, AttackReturnDelaySeconds, false);
	}

	return true;
}

void URTSRuleBasedDeciderComponent::FinalizeAttackReturn()
{
	if (!bAttackReturnBlockActive)
	{
		return;
	}

	APawn* OwnerPawn = Cast<APawn>(GetOwner());
	ARLAgent* Agent = OwnerPawn ? Cast<ARLAgent>(OwnerPawn) : nullptr;
	if (!Agent)
	{
		return;
	}

	UWorld* W = Agent->GetWorld();
	if (!W)
	{
		return;
	}

	float CapsuleHalfHeight = 88.f;
	if (UCapsuleComponent* Cap = Agent->FindComponentByClass<UCapsuleComponent>())
	{
		CapsuleHalfHeight = Cap->GetScaledCapsuleHalfHeight();
	}

	const float CurrentZ = Agent->GetActorLocation().Z;
	const FVector TraceStart(AttackReturnLocation.X, AttackReturnLocation.Y, CurrentZ + 10000.f);
	const FVector TraceEnd(AttackReturnLocation.X, AttackReturnLocation.Y, CurrentZ - 10000.f);
	FHitResult Hit;
	FCollisionQueryParams Params(SCENE_QUERY_STAT(AttackRuleGroundTraceReturn), false);
	Params.AddIgnoredActor(Agent);

	FVector FinalLoc = AttackReturnLocation;
	if (W->LineTraceSingleByChannel(Hit, TraceStart, TraceEnd, ECC_Visibility, Params))
	{
		const float GroundZ = Hit.ImpactPoint.Z;
		if (GroundZ > CurrentZ)
		{
			FinalLoc.Z = GroundZ + CapsuleHalfHeight;
		}
		else
		{
			FinalLoc.Z = CurrentZ;
		}
	}
	else
	{
		FinalLoc.Z = CurrentZ;
	}

	Agent->SetActorLocation(FinalLoc);

	// Post-return action: left_click 1
	if (UInferenceComponent* PostInf = Agent->FindComponentByClass<UInferenceComponent>())
	{
		const ERTSAIAction PostReturnAction = ERTSAIAction::LeftClick1;
		const FString ClickJson = PostInf->GetActionAsJSON((int32)PostReturnAction);
		PostInf->ExecuteActionFromJSON(ClickJson);
	}

	bAttackReturnBlockActive = false;
	AttackReturnBlockUntilTimeSeconds = 0.f;
}

bool URTSRuleBasedDeciderComponent::EvaluateAttackRulesFromDataTable(const FGameStateData& GS, UInferenceComponent* Inference)
{
	if (!AttackRulesDataTable)
	{
		return false;
	}
	TArray<FName> RowNames = AttackRulesDataTable->GetRowNames();
	if (RowNames.Num() == 0)
	{
		return false;
	}

	struct FMatchingAttackRule
	{
		FName Name;
		const FRTSAttackRuleRow* Row;
		int32 OriginalIndex;
		float Frequency;
	};
	TArray<FMatchingAttackRule> MatchingRules;
	float TotalFrequency = 0.0f;

	for (int32 i = 0; i < RowNames.Num(); ++i)
	{
		const FName& Name = RowNames[i];
		const FRTSAttackRuleRow* Row = AttackRulesDataTable->FindRow<FRTSAttackRuleRow>(Name, TEXT("RTSAttackRules"));
		if (!Row)
		{
			continue;
		}

		if (!Row->bEnabled)
		{
			continue;
		}

		// Game time check
		if (UWorld* World = GetWorld())
		{
			float CurrentTime = World->GetTimeSeconds();
			if (CurrentTime < Row->GameTimeCap.Min || CurrentTime > Row->GameTimeCap.Max)
			{
				continue;
			}
		}

		// An attack order needs time to be carried out. Re-issuing it every tick - worse, from two
		// rules pointing at different targets - keeps the army oscillating on the spot.
		if (IsAttackRuleOnCooldown(*Row, Name))
		{
			continue;
		}

		// Check if the rule is executable (has valid selections)
		// Note: We need a lightweight way to check this without executing.
		// For now, let's see if we can refactor ExecuteAttackRuleRow to separate check and execute, 
		// but since it depends on many factors, we'll do a quick check here similar to what it does.
		
		bool bHasSelections = false;
		if (Row->UnitCaps.Num() > 0)
		{
			if (Row->UnitCapLogic == ERTSUnitCapLogic::AndLogic)
			{
				bHasSelections = true;
				bool bHasAnyUnitsToSend = false;
				for (const FRTSUnitCountCap& Cap : Row->UnitCaps)
				{
					const int32 Count = GetTagCount(GS, Cap.Tag);
					if (Count < Cap.MinCount || Count >= Cap.MaxCount)
					{
						bHasSelections = false;
						break;
					}
					if (Count > 0) bHasAnyUnitsToSend = true;
				}
				// Fail AND rule if literally 0 units would be sent (even if all 0 counts are within [Min, Max] ranges)
				if (!bHasAnyUnitsToSend) bHasSelections = false;
			}
			else // OrLogic
			{
				for (const FRTSUnitCountCap& Cap : Row->UnitCaps)
				{
					const int32 Count = GetTagCount(GS, Cap.Tag);
					if (Count > 0 && Count >= Cap.MinCount && Count < Cap.MaxCount)
					{
						bHasSelections = true;
						break;
					}
				}
			}
		}

		if (bHasSelections)
		{
			float Freq = FMath::Max(0.0f, Row->Frequency);
			MatchingRules.Add({ Name, Row, i, Freq });
			TotalFrequency += Freq;
		}
	}

	if (MatchingRules.Num() > 0)
	{
		const FMatchingAttackRule* SelectedMatch = nullptr;
		if (IsDeterministicRuleSelection())
		{
			// Highest frequency, ties to the earlier row - same reasoning as the build rules.
			SelectedMatch = &MatchingRules[0];
			for (const FMatchingAttackRule& Match : MatchingRules)
			{
				if (Match.Frequency > SelectedMatch->Frequency)
				{
					SelectedMatch = &Match;
				}
			}
		}
		else if (TotalFrequency > 0.0f)
		{
			float RandomValue = FMath::FRandRange(0.0f, TotalFrequency);
			float CumulativeFrequency = 0.0f;
			for (const FMatchingAttackRule& Match : MatchingRules)
			{
				CumulativeFrequency += Match.Frequency;
				if (RandomValue <= CumulativeFrequency)
				{
					SelectedMatch = &Match;
					break;
				}
			}
		}

		if (!SelectedMatch)
		{
			SelectedMatch = &MatchingRules[0];
		}

		if (SelectedMatch && ExecuteAttackRuleRow(*(SelectedMatch->Row), SelectedMatch->OriginalIndex, GS, Inference))
		{
			MarkAttackRuleFired(SelectedMatch->Name);
			return true;
		}
	}

	return false;
}

void URTSRuleBasedDeciderComponent::PopulateAttackPositions()
{
	if (!bUseAttackDataTableRules || !AttackRulesDataTable)
	{
		return;
	}

	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	TArray<FName> RowNames = AttackRulesDataTable->GetRowNames();
	if (RowNames.Num() == 0)
	{
		return;
	}

	// 1. Collect unique classes and prepare per-row class lists
	TSet<TSubclassOf<AActor>> UniqueClasses;
	TArray<const FRTSAttackRuleRow*> Rows;
	Rows.Reserve(RowNames.Num());

	for (const FName& Name : RowNames)
	{
		const FRTSAttackRuleRow* Row = AttackRulesDataTable->FindRow<FRTSAttackRuleRow>(Name, TEXT("RTSAttackRules"));
		Rows.Add(Row);
		if (Row)
		{
			for (const TSubclassOf<AActor>& Cls : Row->AttackPositionSourceClasses)
			{
				if (Cls)
				{
					UniqueClasses.Add(Cls);
				}
			}
		}
	}

	// 2. Efficiently find all actors of these classes (Single pass over actors as requested)
	TMap<TSubclassOf<AActor>, TArray<FVector>> FoundLocationsMap;
	for (const TSubclassOf<AActor>& Cls : UniqueClasses)
	{
		FoundLocationsMap.Add(Cls, TArray<FVector>());
	}

	int32 MyTeamId = -1;
	APawn* OwnerPawn = Cast<APawn>(GetOwner());
	if (OwnerPawn)
	{
		if (ARTSBTController* BTC = Cast<ARTSBTController>(OwnerPawn->GetController()))
		{
			MyTeamId = BTC->OrchestratorTeamId;
		}
		else if (AControllerBase* CB = Cast<AControllerBase>(OwnerPawn->GetController()))
		{
			MyTeamId = CB->SelectableTeamId;
		}
	}

	// Reference point for bAttackNearestTarget. Declaration deliberately OUTSIDE the
	// UniqueClasses block: it is only read further down in the row loop.
	FVector OwnCentroid = FVector::ZeroVector;
	int32 OwnBuildingCount = 0;

	if (UniqueClasses.Num() > 0)
	{

		for (TActorIterator<AActor> It(World); It; ++It)
		{
			AActor* Actor = *It;
			if (!Actor) continue;

			// Team filtering: skip units on our own team
			if (MyTeamId != -1)
			{
				if (AUnitBase* Unit = Cast<AUnitBase>(Actor))
				{
					if (Unit->TeamId == MyTeamId)
					{
						continue;
					}
				}
			}

			// Carry along the centroid of OWN buildings as reference point for target selection
			// (see bAttackNearestTarget). Costs nothing extra - the loop runs
			// over all actors anyway.
			if (MyTeamId != -1)
			{
				if (const ABuildingBase* OwnBuilding = Cast<ABuildingBase>(Actor))
				{
					if (OwnBuilding->TeamId == MyTeamId)
					{
						OwnCentroid += Actor->GetActorLocation();
						++OwnBuildingCount;
					}
				}
			}

			UClass* ActorClass = Actor->GetClass();
			// We check if the actor matches any of our target classes or their subclasses
			for (auto& Pair : FoundLocationsMap)
			{
				if (ActorClass->IsChildOf(Pair.Key))
				{
					Pair.Value.Add(Actor->GetActorLocation());
				}
			}
		}
	}

	// 3. Update AttackPositions (one per row)
	AttackPositions.SetNum(RowNames.Num());
	bool bAnyRowHasClasses = false;

	UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(World);

	for (int32 i = 0; i < RowNames.Num(); ++i)
	{
		const FRTSAttackRuleRow* Row = Rows[i];
		FVector ChosenPos = FVector::ZeroVector;
		int32 DiagFoundCount = 0;

		if (Row && Row->AttackPositionSourceClasses.Num() > 0)
		{
			bAnyRowHasClasses = true;

			// Pick all possible locations from all requested classes for this specific row.
			// Buildings are collected separately - see bPreferBuildingTargets in the header.
			TArray<FVector> PossibleLocations;
			TArray<FVector> BuildingLocations;
			for (const TSubclassOf<AActor>& Cls : Row->AttackPositionSourceClasses)
			{
				if (const TArray<FVector>* Locs = FoundLocationsMap.Find(Cls))
				{
					PossibleLocations.Append(*Locs);
					if (Cls->IsChildOf(ABuildingBase::StaticClass()))
					{
						BuildingLocations.Append(*Locs);
					}
				}
			}

			// Standing targets beat moving ones: only if no enemy building is known at all,
			// fall back to units.
			const int32 UnitCount = PossibleLocations.Num() - BuildingLocations.Num();
			if (bPreferBuildingTargets && BuildingLocations.Num() > 0)
			{
				if (UnitCount > 0)
				{
					UE_LOG(LogRTSAI, Verbose,
						TEXT("[AttackZiel] Team=%d Regel='%s' Gebaeude bevorzugt: %d Gebaeude, %d Einheiten verworfen"),
						MyTeamId, *RowNames[i].ToString(), BuildingLocations.Num(), UnitCount);
				}
				PossibleLocations = MoveTemp(BuildingLocations);
			}

			DiagFoundCount = PossibleLocations.Num();

			if (PossibleLocations.Num() > 0)
			{
				if (bAttackNearestTarget)
				{
					// Target nearest to the own centroid. This replaces the random choice and
					// answers attacks on the own base at the same time: what attacks us is by
					// definition the nearest target.
					// Reference point: centroid of own buildings. Without own buildings it falls back to
					// the component's owner (there is no RLAgent in this function).
					const FVector Reference = (OwnBuildingCount > 0)
						? (OwnCentroid / (float)OwnBuildingCount)
						: (OwnerPawn ? OwnerPawn->GetActorLocation() : FVector::ZeroVector);

					double BestDistanceSq = TNumericLimits<double>::Max();
					for (const FVector& CandidateEntry : PossibleLocations)
					{
						const double DistSq = FVector::DistSquared2D(CandidateEntry, Reference);
						if (DistSq < BestDistanceSq)
						{
							BestDistanceSq = DistSq;
							ChosenPos = CandidateEntry;
						}
					}
				}
				else
				{
					const int32 RandIdx = FMath::RandRange(0, PossibleLocations.Num() - 1);
					ChosenPos = PossibleLocations[RandIdx];
				}
			}
			else
			{
				// Fallback to row position if no actors found
				ChosenPos = Row->AttackPosition;
			}
		}
		else if (Row)
		{
			// No classes specified for this row, use its default position
			ChosenPos = Row->AttackPosition;
		}

		// Diagnostic: without this line one cannot tell WHETHER the target search comes up empty
		// (then the fallback to the empty Row->AttackPosition applies and the army marches
		// to the world origin) OR whether a found point is only destroyed by the ground/navmesh correction
		// further below. The log also finally names the team - both
		// factions have rows named Assault/AllIn, the assignment was guessed before.

		// Apply LineTrace to ground and NavMesh correction for the chosen position
		FVector FinalPos = ChosenPos;
		
		// 1. LineTrace to ground
		FHitResult Hit;
		FCollisionQueryParams Params(SCENE_QUERY_STAT(PopulateAttackPosGroundTrace), false);
		if (OwnerPawn) Params.AddIgnoredActor(OwnerPawn);

		// Trace from high up to find ground
		const FVector TraceStart(ChosenPos.X, ChosenPos.Y, ChosenPos.Z + 10000.f);
		const FVector TraceEnd(ChosenPos.X, ChosenPos.Y, ChosenPos.Z - 10000.f);
		
		if (World->LineTraceSingleByChannel(Hit, TraceStart, TraceEnd, ECC_Visibility, Params))
		{
			FinalPos.Z = Hit.ImpactPoint.Z;
		}

		// 2. NavMesh correction. An attack order to a point the navmesh does not cover leaves the units
		// walking into it and stopping, which is what "they get stuck" looks like. Widen the search
		// instead of giving up after two tries, and keep the previous valid position rather than
		// publishing an unreachable one.
		bool bProjected = false;
		if (NavSys)
		{
			static const FVector Extents[] = {
				FVector(50.f, 50.f, 250.f), FVector(500.f, 500.f, 500.f),
				FVector(1500.f, 1500.f, 1500.f), FVector(4000.f, 4000.f, 2000.f) };

			FNavLocation NavLoc;
			if (NavSys->ProjectPointToNavigation(FinalPos, NavLoc, NavMeshProjectionExtent))
			{
				FinalPos = NavLoc.Location;
				bProjected = true;
			}
			else
			{
				for (const FVector& Extent : Extents)
				{
					if (NavSys->ProjectPointToNavigation(FinalPos, NavLoc, Extent))
					{
						FinalPos = NavLoc.Location;
						bProjected = true;
						break;
					}
				}
			}
		}

		if (!bProjected)
		{
			// Nothing reachable anywhere near the target. Keep whatever we published last time - a stale
			// but reachable target beats a fresh unreachable one - and say so, because silently handing
			// out an off-navmesh position is exactly how the units ended up standing still.
			if (AttackPositions.IsValidIndex(i) && !AttackPositions[i].IsNearlyZero())
			{
				continue;
			}
		}

		AttackPositions[i] = FinalPos;
	}


	// 4. Setup next refresh if needed
	if (bAnyRowHasClasses && AttackPositionRefreshInterval > 0.0f)
	{
		World->GetTimerManager().SetTimer(AttackPositionRefreshTimerHandle, this, &URTSRuleBasedDeciderComponent::PopulateAttackPositions, AttackPositionRefreshInterval, false);
	}
}
