// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// URTSRuleBasedDeciderComponent: action selection, wander actions, training recording, JSON actions (split from RTSRuleBasedDeciderComponent.cpp, 22.12.2026 - no logic change).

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


static FORCEINLINE int32 ArgMax2D(const FVector2D& V)
{
	return (FMath::Abs(V.X) >= FMath::Abs(V.Y)) ? (V.X >= 0 ? 0 : 1) : (V.Y >= 0 ? 2 : 3);
}

int32 URTSRuleBasedDeciderComponent::PickWanderActionIndex(const FGameStateData& GS) const
{
	/*
	// If bias is enabled and we have a meaningful direction to the enemy average position, choose among 4 directions
	if (bBiasTowardEnemy)
	{
		const FVector Delta3D = GS.AverageEnemyPosition - GS.AgentPosition;
		if (Delta3D.Size2D() > EnemyBiasMinDistance)
		{
			const FVector2D Delta(Delta3D.X, Delta3D.Y);
			// Map axis preference to indices: 0:X+, 1:X-, 2:Y+, 3:Y-
			const int32 AxisCase = ArgMax2D(Delta);
			switch (AxisCase)
			{
				case 0: return (int32)MoveRightAction; // X+
				case 1: return (int32)MoveLeftAction;  // X-
				case 2: return (int32)MoveUpAction;    // Y+
				case 3: return (int32)MoveDownAction;  // Y-
				default: break;
			}
		}
	}
	*/

	// Recording mode: a die roll here would put the same state in the training set with four different
	// answers. Steer toward the enemy instead - deterministic, and unlike a hash of the position it is
	// behaviour worth teaching.
	if (IsDeterministicRuleSelection())
	{
		const FVector Delta3D = GS.AverageEnemyPosition - GS.AgentPosition;
		if (Delta3D.Size2D() > KINDA_SMALL_NUMBER)
		{
			switch (ArgMax2D(FVector2D(Delta3D.X, Delta3D.Y)))
			{
				case 0: return (int32)MoveRightAction;
				case 1: return (int32)MoveLeftAction;
				case 2: return (int32)MoveUpAction;
				default: return (int32)MoveDownAction;
			}
		}

		if (RandomWanderActions.Num() > 0)
		{
			return (int32)RandomWanderActions[0];
		}
	}

	// Fallback: random from provided indices
	if (RandomWanderActions.Num() > 0)
	{
		const int32 Idx = FMath::RandRange(0, RandomWanderActions.Num()-1);
		return (int32)RandomWanderActions[Idx];
	}

	// Final fallback to MoveUpAction
	return (int32)MoveUpAction;
}

void URTSRuleBasedDeciderComponent::RecordDecisionForTraining(const TArray<int32>& Indices, int32 AbilityArrayIndex) const
{
	if (!bHasCachedRecordingState)
	{
		return;
	}

	const UWorld* World = GetWorld();
	UGameInstance* GameInstance = World ? World->GetGameInstance() : nullptr;
	URLRecorderSubsystem* Recorder = GameInstance ? GameInstance->GetSubsystem<URLRecorderSubsystem>() : nullptr;
	if (!Recorder || !Recorder->IsRecording())
	{
		return;
	}

	// One line per action, because the network also emits one action per inference step. The two halves of
	// a composite decision ("select the workers, then press ability 3") share a world state, so each sample
	// carries the action that preceded it - otherwise the same state would appear with two different
	// answers and the pair could never be learned.
	// Keep dice decisions out of the training data if configured so. See
	// bLastDecisionWasWander: the wander path is half of all decisions and carries
	// no intent that could be imitated.
	if (GRLRecordWander == 0 && bLastDecisionWasWander)
	{
		return;
	}

	const int32 TeamId = ResolveOwningTeamId();
	FGameStateData StateForSample = CachedRecordingState;

	for (int32 Index : Indices)
	{
		if (Index < 0 || Index == (int32)ERTSAIAction::None)
		{
			continue;
		}

		// An ability press in array 1..3 is its own action for the network (36 + (Array-1)*6 + Slot);
		// the JSON stamps the array on the executed action, the sample has to say the same.
		int32 SampleIndex = Index;
		if (Index >= (int32)ERTSAIAction::Ability1 && Index <= (int32)ERTSAIAction::Ability6
			&& AbilityArrayIndex >= 1 && AbilityArrayIndex <= 3)
		{
			SampleIndex = 36 + (AbilityArrayIndex - 1) * 6 + (Index - (int32)ERTSAIAction::Ability1);
		}

		StateForSample.LastActionIndex = LastRecordedActionIndex;
		Recorder->RecordSample(TeamId, UInferenceComponent::StateToArray(StateForSample), SampleIndex, ERLSampleSource::RuleBased);
		LastRecordedActionIndex = SampleIndex;
	}
}

FString URTSRuleBasedDeciderComponent::BuildCompositeActionJSON(const TArray<int32>& Indices, UInferenceComponent* Inference,
                                                               int32 AbilityArrayIndexOverride,
                                                               bool bAimAtTransporter) const
{
	if (!Inference || Indices.Num() == 0)
	{
		return TEXT("{}");
	}

	if (bDeferRecording)
	{
		// Table scan: every matching row builds its JSON, but only ONE of them fires. Recording here wrote the
		// whole matching set as the teacher's answer (4 or more select/ability pairs on 42 % of all decision
		// points, measured 25.10.2026); the fired row is recorded by EvaluateRulesFromDataTable instead.
		DeferredIndices = Indices;
		DeferredAbilityArray = AbilityArrayIndexOverride;
	}
	else
	{
		RecordDecisionForTraining(Indices, AbilityArrayIndexOverride);
	}

	if (Indices.Num() == 1 && AbilityArrayIndexOverride < 0 && !bAimAtTransporter)
	{
		return Inference->GetActionAsJSON(Indices[0]);
	}

	if (Indices.Num() == 1)
	{
		TSharedRef<TJsonReader<>> SingleReader = TJsonReaderFactory<>::Create(Inference->GetActionAsJSON(Indices[0]));
		TSharedPtr<FJsonObject> SingleObj;
		if (FJsonSerializer::Deserialize(SingleReader, SingleObj) && SingleObj.IsValid())
		{
			if (AbilityArrayIndexOverride >= 0) SingleObj->SetNumberField(TEXT("ability_array_index"), AbilityArrayIndexOverride);
			if (bAimAtTransporter) SingleObj->SetBoolField(TEXT("aim_at_transporter"), true);
			FString SingleOut;
			auto SingleWriter = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&SingleOut);
			FJsonSerializer::Serialize(SingleObj.ToSharedRef(), SingleWriter);
			return SingleOut;
		}
		return Inference->GetActionAsJSON(Indices[0]);
	}

	// Build an array of action objects
	TArray<TSharedPtr<FJsonValue>> JsonValues;
	JsonValues.Reserve(Indices.Num());

	for (int32 Idx : Indices)
	{
		// Skip None/out-of-range sentinels (ERTSAIAction::None == 255) so a misconfigured action
		// no longer spams "Invalid ActionIndex 255 provided" on every decision tick.
		if (Idx < 0 || Idx == (int32)ERTSAIAction::None)
		{
			continue;
		}
		const FString ActionJson = Inference->GetActionAsJSON(Idx);
		TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(ActionJson);
		TSharedPtr<FJsonObject> Obj;
		if (FJsonSerializer::Deserialize(Reader, Obj) && Obj.IsValid())
		{
			if (AbilityArrayIndexOverride >= 0)
			{
				Obj->SetNumberField(TEXT("ability_array_index"), AbilityArrayIndexOverride);
			}
			if (bAimAtTransporter)
			{
				Obj->SetBoolField(TEXT("aim_at_transporter"), true);
			}
			JsonValues.Add(MakeShared<FJsonValueObject>(Obj));
		}
	}

	FString Out;
	auto Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Out);
	FJsonSerializer::Serialize(JsonValues, Writer);
	return Out;
}

FString URTSRuleBasedDeciderComponent::ChooseJsonActionRuleBased(const FGameStateData& GameState)
{
	// No-op once resolved; covers the case where possession was still pending on the first tick.
	ApplyTeamTableOverrides();

	// Defence runs before anything else and outside the rule system: a raid has to be answered even
	// while the build rules are on cooldown or an attack-return block is active.
	if (UWorld* DefenceWorld = GetWorld())
	{
		const float Now = DefenceWorld->GetTimeSeconds();
		if (Now - LastDefenceCheckTimeSeconds >= DefenceCheckIntervalSeconds)
		{
			LastDefenceCheckTimeSeconds = Now;
			EvaluateDefence();
		}
	}

	// Every path below funnels through BuildCompositeActionJSON, which records the decision. It needs the
	// state that caused it, and only this entry point has it.
	CachedRecordingState = GameState;
	bHasCachedRecordingState = true;

	UInferenceComponent* Inference = GetInferenceComponent();
	if (!Inference)
	{
		if (bDebug) UE_LOG(LogRTSAI, Error, TEXT("URTSRuleBasedDeciderComponent: No UInferenceComponent found on owning pawn. Returning {}."));
		return TEXT("{}");
	}

	// If we are in the middle of an attack-return block, do not produce any actions until timer finishes
	{
		UWorld* World = GetWorld();
		const float Now = World ? World->GetTimeSeconds() : 0.f;
		if (bAttackReturnBlockActive)
		{
			if (Now < AttackReturnBlockUntilTimeSeconds)
			{
				const float Remaining = AttackReturnBlockUntilTimeSeconds - Now;
				return TEXT("{}");
			}

			// Safety: block expired but timer didn't clear it yet.
			// Force return move now and clear the block.
			FinalizeAttackReturn();

			// Fall through to evaluate rules normally now that we are supposedly back
		}
	}

	// Inventory report - pure diagnostics, intervenes in nothing.
	if (InventoryReportIntervalSeconds > 0.f)
	{
		if (const UWorld* InventoryWorld = GetWorld())
		{
			const float NowSeconds = InventoryWorld->GetTimeSeconds();
			if (LastInventoryReport < 0.f || NowSeconds - LastInventoryReport >= InventoryReportIntervalSeconds)
			{
				LastInventoryReport = NowSeconds;

				const int32 Combat = GameState.Ctrl1TagFriendlyUnitCount
					+ GameState.Ctrl2TagFriendlyUnitCount + GameState.Ctrl3TagFriendlyUnitCount;

				// The ACTUAL number of buildings and units, independent of any tag.
				// Reason: Ctrl5 drops from 9 to 0 for the Xeno, and MINUTES before the enemy
				// gives the first attack order. Either the buildings really disappear - or
				// only their KeyTag, and then the whole chain is a tagging error. These two
				// numbers side by side decide that in a single match.
				int32 RealBuildings = 0;
				int32 RealUnits = 0;
				int32 LogisticsUnits = 0;
				float ExtractorStorage = 0.f;
				float ExtractorCapacity = 0.f;
				int32 ExtractorCount = 0;
				int32 ProductionTotal = 0;
				int32 ProductionBusy = 0;
				const FGameplayTag ProductionTag = FGameplayTag::RequestGameplayTag(FName(TEXT("KeyTag.CtrlQ")), false);
				TMap<FString, int32> BuildingClasses;
				if (const ARTSGameModeBase* InventoryGM = Cast<ARTSGameModeBase>(InventoryWorld->GetAuthGameMode()))
				{
					const int32 OwnTeamIndex = ResolveOwningTeamId();
					for (AActor* Actor : InventoryGM->AllUnits)
					{
						const AUnitBase* U = Cast<AUnitBase>(Actor);
						if (!U || U->TeamId != OwnTeamIndex || U->GetUnitState() == UnitData::Dead)
						{
							continue;
						}
						if (Cast<ABuildingBase>(U))
						{
							++RealBuildings;
							FString ClassName = GetNameSafe(U->GetClass());
							ClassName.RemoveFromStart(TEXT("BP_BuildingBase_"));
							ClassName.RemoveFromEnd(TEXT("_C"));
							++BuildingClasses.FindOrAdd(ClassName);
							// Fill level of the extractors: full means logistics cannot keep up with hauling away.
							if (const ABuildingBase* BB = Cast<ABuildingBase>(U))
							{
								if (BB->ExtractsByItself())
								{
									++ExtractorCount;
									ExtractorStorage += BB->GetStoredResourceTotal();
									ExtractorCapacity += BB->StorageCapacity;
								}
							}
							// Utilization of the production buildings (KeyTag CtrlQ): how many are casting right now?
							if (ProductionTag.IsValid() && U->UnitTags.HasTagExact(ProductionTag))
							{
								++ProductionTotal;
								if (U->GetUnitState() == UnitData::Casting) { ++ProductionBusy; }
							}
						}
						else
						{
							++RealUnits;
							if (const AAbilityUnit* AU = Cast<AAbilityUnit>(U))
							{
								if (AU->UnitRole == EUnitRole::Logistics) { ++LogisticsUnits; }
							}
						}
					}
				}

				UE_LOG(LogRTSAI, Warning,
					TEXT("[Bestand] t=%.0f Team=%d Ctrl1=%d Ctrl2=%d Ctrl3=%d (Kampf=%d) Ctrl5=%d CtrlQ=%d CtrlW=%d | ECHT Gebaeude=%d Einheiten=%d"),
					NowSeconds, ResolveOwningTeamId(),
					GameState.Ctrl1TagFriendlyUnitCount, GameState.Ctrl2TagFriendlyUnitCount,
					GameState.Ctrl3TagFriendlyUnitCount, Combat,
					GameState.Ctrl5TagFriendlyUnitCount, GameState.CtrlQTagFriendlyUnitCount,
					GameState.CtrlWTagFriendlyUnitCount, RealBuildings, RealUnits);

				// Economy: stock per resource (Pr/Se/Te/Ra) and logistics units. Plus the buildings per
				// class, so the eco chain (extractor -> storage -> converter) can be read without reconstruction from
				// individual events (trap 5 in the measurement protocol: don't count events from samples).
				FString ClassText;
				BuildingClasses.KeySort([](const FString& A, const FString& B) { return A < B; });
				for (const TPair<FString, int32>& KV : BuildingClasses)
				{
					ClassText += FString::Printf(TEXT("%s=%d "), *KV.Key, KV.Value);
				}
				float ResPr = 0.f, ResSe = 0.f, ResTe = 0.f, ResRa = 0.f, MaxRa = 0.f;
				if (AResourceGameMode* InventoryRM = Cast<AResourceGameMode>(InventoryWorld->GetAuthGameMode()))
				{
					const int32 BT = ResolveOwningTeamId();
					ResPr = InventoryRM->GetResource(BT, EResourceType::Primary);
					ResSe = InventoryRM->GetResource(BT, EResourceType::Secondary);
					ResTe = InventoryRM->GetResource(BT, EResourceType::Tertiary);
					ResRa = InventoryRM->GetResource(BT, EResourceType::Rare);
					MaxRa = InventoryRM->GetMaxResource(EResourceType::Rare, BT);
				}
				UE_LOG(LogRTSAI, Warning, TEXT("[BestandEco] t=%.0f Team=%d Res=%.0f/%.0f/%.0f/%.0f Logistik=%d RareMax=%.0f Prod=%d/%d ExtrLager=%.0f/%.0f(%d) | %s"),
					NowSeconds, ResolveOwningTeamId(), ResPr, ResSe, ResTe, ResRa, LogisticsUnits, MaxRa, ProductionBusy, ProductionTotal, ExtractorStorage, ExtractorCapacity, ExtractorCount, *ClassText);
			}
		}
	}

	// Attack rules have priority but are throttled by AttackRuleCheckIntervalSeconds.
	if (bUseAttackDataTableRules && AttackRulesDataTable)
	{
		UWorld* World = GetWorld();
		const float Now = World ? World->GetTimeSeconds() : 0.f;
		const float SinceLast = Now - LastAttackRuleCheckTimeSeconds;
		if (SinceLast >= AttackRuleCheckIntervalSeconds)
		{
			LastAttackRuleCheckTimeSeconds = Now; // mark the attempt time regardless of outcome
			if (EvaluateAttackRulesFromDataTable(GameState, Inference))
			{
				// Actions executed internally; no external JSON needed
				return TEXT("{}");
			}
		}
		else
		{
		}
	}

	// Helper lambdas for paths
	auto TryTable = [&]() -> FString
	{
		if (bUseDataTableRules && RulesDataTable)
		{
			const FString TableResult = EvaluateRulesFromDataTable(GameState, Inference);
			if (!TableResult.IsEmpty() && TableResult != TEXT("{}"))
			{
				return TableResult;
			}
		}
		return TEXT("{}");
	};

	auto TryWander = [&]() -> FString
	{
		if (GRTSWanderPath == 0)
		{
			return TEXT("{}");
		}

		if (bEnableWander)
		{
			// First pick a base candidate according to existing rules
			const int32 BaseIdx = PickWanderActionIndex(GameState);
			int32 ChosenIdx = BaseIdx;
			// Initialize tracking if first time
			if (LastWanderActionIndex == INDEX_NONE)
			{
				LastWanderActionIndex = BaseIdx;
				WanderActionRepeatCount = 0; // will be incremented below when we emit
			}
			// Enforce repeating the same direction at least WanderMinSameDirectionRepeats times before switching
			const bool bForceKeepLast = (LastWanderActionIndex != INDEX_NONE) && (LastWanderActionIndex != BaseIdx) && (WanderActionRepeatCount < WanderMinSameDirectionRepeats);
			ChosenIdx = bForceKeepLast ? LastWanderActionIndex : BaseIdx;
			// Update tracking based on the actually chosen direction
			if (ChosenIdx == LastWanderActionIndex)
			{
				WanderActionRepeatCount = FMath::Max(1, WanderActionRepeatCount + 1);
			}
			else
			{
				LastWanderActionIndex = ChosenIdx;
				WanderActionRepeatCount = 1;
			}
			if (bWanderTwoStep)
			{
				TArray<int32> Steps;
				// Guard the selection step like the ability step below: a None-configured
				// WanderSelectionAction (==255) must not be serialized (that was the per-tick 255 source).
				if (WanderSelectionAction != ERTSAIAction::None)
				{
					Steps.Add((int32)WanderSelectionAction);
				}
				// If a specific ability is provided, use it; otherwise use the movement as the second step
				Steps.Add((WanderAbilityAction != ERTSAIAction::None) ? (int32)WanderAbilityAction : ChosenIdx);
				bLastDecisionWasWander = true;
				return BuildCompositeActionJSON(Steps, Inference);
			}
			bLastDecisionWasWander = true;
			return Inference->GetActionAsJSON(ChosenIdx);
		}
		return TEXT("{}");
	};

	// Alternate which path is attempted first each call (static toggle survives between calls).
	// In recording mode the order is fixed to the rule table: the alternation depends on call count rather
	// than on game state, so the same state would otherwise land in the training set as a build decision
	// one moment and a camera wander the next. (Note the toggle is a function-local static, i.e. shared by
	// every decider in the level - both AI teams flip it for each other.)
	static bool bTryTableFirstNext = true;
	const bool bTryTableFirst = IsDeterministicRuleSelection() ? true : bTryTableFirstNext;
	bTryTableFirstNext = !bTryTableFirstNext;

	bLastDecisionWasWander = false;

	FString Result;
	if (bTryTableFirst)
	{
		Result = TryTable();
		if (Result.IsEmpty() || Result == TEXT("{}"))
		{
			Result = TryWander();
		}
	}
	else
	{
		Result = TryWander();
		if (Result.IsEmpty() || Result == TEXT("{}"))
		{
			Result = TryTable();
		}
	}

	if (Result.IsEmpty() || Result == TEXT("{}"))
	{
	}
	return Result;
}
