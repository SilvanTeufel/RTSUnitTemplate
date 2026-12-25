// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// URTSRuleBasedDeciderComponent: build/economy rule evaluation (split from RTSRuleBasedDeciderComponent.cpp, 22.12.2026 - no logic change).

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


int32 URTSRuleBasedDeciderComponent::GetMaxFriendlyTagUnitCount(const FGameStateData& GS) const
{
	int32 MaxVal = 0;
	// Alt1..Alt6
	MaxVal = FMath::Max(MaxVal, GS.Alt1TagFriendlyUnitCount);
	MaxVal = FMath::Max(MaxVal, GS.Alt2TagFriendlyUnitCount);
	MaxVal = FMath::Max(MaxVal, GS.Alt3TagFriendlyUnitCount);
	MaxVal = FMath::Max(MaxVal, GS.Alt4TagFriendlyUnitCount);
	MaxVal = FMath::Max(MaxVal, GS.Alt5TagFriendlyUnitCount);
	MaxVal = FMath::Max(MaxVal, GS.Alt6TagFriendlyUnitCount);
	// Ctrl1..Ctrl6
	MaxVal = FMath::Max(MaxVal, GS.Ctrl1TagFriendlyUnitCount);
	MaxVal = FMath::Max(MaxVal, GS.Ctrl2TagFriendlyUnitCount);
	MaxVal = FMath::Max(MaxVal, GS.Ctrl3TagFriendlyUnitCount);
	MaxVal = FMath::Max(MaxVal, GS.Ctrl4TagFriendlyUnitCount);
	MaxVal = FMath::Max(MaxVal, GS.Ctrl5TagFriendlyUnitCount);
	MaxVal = FMath::Max(MaxVal, GS.Ctrl6TagFriendlyUnitCount);
	// CtrlQ/W/E/R
	MaxVal = FMath::Max(MaxVal, GS.CtrlQTagFriendlyUnitCount);
	MaxVal = FMath::Max(MaxVal, GS.CtrlWTagFriendlyUnitCount);
	MaxVal = FMath::Max(MaxVal, GS.CtrlETagFriendlyUnitCount);
	MaxVal = FMath::Max(MaxVal, GS.CtrlRTagFriendlyUnitCount);
	return MaxVal;
}

// "Ctrl5" for ERTSAIAction::Ctrl5 and so on - the suffix of the KeyTag a selection action maps to.
static FString SelectionActionToKeyTagSuffix(ERTSAIAction Action)
{
	switch (Action)
	{
	case ERTSAIAction::CtrlQ: return TEXT("CtrlQ");
	case ERTSAIAction::CtrlW: return TEXT("CtrlW");
	case ERTSAIAction::CtrlE: return TEXT("CtrlE");
	case ERTSAIAction::CtrlR: return TEXT("CtrlR");
	case ERTSAIAction::Ctrl1: return TEXT("Ctrl1");
	case ERTSAIAction::Ctrl2: return TEXT("Ctrl2");
	case ERTSAIAction::Ctrl3: return TEXT("Ctrl3");
	case ERTSAIAction::Ctrl4: return TEXT("Ctrl4");
	case ERTSAIAction::Ctrl5: return TEXT("Ctrl5");
	case ERTSAIAction::Ctrl6: return TEXT("Ctrl6");
	default: return FString();
	}
}

bool URTSRuleBasedDeciderComponent::TryGetAbilityCostForRule(const FRTSRuleRow& Row, FBuildingCost& OutCost) const
{
	const int32 AbilityIndex = static_cast<int32>(Row.AbilityAction) - static_cast<int32>(ERTSAIAction::Ability1);
	if (AbilityIndex < 0 || AbilityIndex > 5)
	{
		return false;
	}

	const FString TagSuffix = SelectionActionToKeyTagSuffix(Row.SelectionAction);
	if (TagSuffix.IsEmpty())
	{
		return false;
	}

	const FGameplayTag KeyTag = FGameplayTag::RequestGameplayTag(FName(*(TEXT("KeyTag.") + TagSuffix)), false);
	if (!KeyTag.IsValid())
	{
		return false;
	}

	UWorld* World = GetWorld();
	ARTSGameModeBase* GameMode = World ? Cast<ARTSGameModeBase>(World->GetAuthGameMode()) : nullptr;
	if (!GameMode)
	{
		return false;
	}

	const int32 TeamId = ResolveOwningTeamId();

	// The rule presses one key for a whole group, and every member resolves its own ability, so the
	// binding cost is the cheapest member - gating on the priciest one blocks the affordable ones.
	//
	// "Cheapest" used to mean PrimaryCost alone, and that was wrong: several Singularian units cost
	// NOTHING in Primary and pay in Epic/Legendary instead (SalvoDroid 0/150/100, EdgeDancer 0/125/75,
	// ShardInterceptor 0/150/50). With PrimaryCost 0 those always won the comparison and gated the
	// whole rule on Epic - a resource the team barely accumulates. Measured in the 16.08. match:
	// 'Units_A' failed 168 times on "Epic: 0.00 < Thr 150" while the Vector (100 Primary, no Epic) sat
	// on the very same key and was affordable the whole time. So: prefer an ability the team can
	// actually pay for, and fall back to the lowest TOTAL cost rather than the lowest Primary.
	AResourceGameMode* ResourceMode = Cast<AResourceGameMode>(GameMode);
	auto TotalCost = [](const FBuildingCost& C) -> int32
	{
		return C.PrimaryCost + C.SecondaryCost + C.TertiaryCost + C.RareCost + C.EpicCost + C.LegendaryCost;
	};

	bool bFound = false;
	bool bFoundAffordable = false;
	for (AActor* Actor : GameMode->AllUnits)
	{
		AUnitBase* Unit = Cast<AUnitBase>(Actor);
		if (!Unit || Unit->TeamId != TeamId) continue;
		if (!Unit->UnitTags.HasTagExact(KeyTag)) continue;

		// Follow the rule's own array. Reading DefaultAbilities unconditionally gave array-1 and -2
		// rules the cost of a completely different building: an Antimatter rule was gated on the Base's
		// price, passed, pressed - and the ability then failed silently on the real 550/350/300.
		const TArray<TSubclassOf<UGameplayAbilityBase>>* Arr = nullptr;
		switch (Row.AbilityArrayIndex)
		{
		case 1:  Arr = &Unit->SecondAbilities; break;
		case 2:  Arr = &Unit->ThirdAbilities;  break;
		case 3:  Arr = &Unit->FourthAbilities; break;
		default: Arr = &Unit->DefaultAbilities; break;
		}
		if (!Arr || !Arr->IsValidIndex(AbilityIndex)) continue;

		const TSubclassOf<UGameplayAbilityBase> AbilityClass = (*Arr)[AbilityIndex];
		if (!AbilityClass) continue;

		const UGameplayAbilityBase* CDO = AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
		if (!CDO) continue;

		const FBuildingCost& Cost = CDO->ConstructionCost;
		const bool bAffordable = ResourceMode && ResourceMode->CanAffordConstruction(Cost, TeamId);

		if (bAffordable)
		{
			// An affordable member always beats an unaffordable one, no matter how "cheap" the latter
			// looks on a single resource column.
			if (!bFoundAffordable || TotalCost(Cost) < TotalCost(OutCost))
			{
				OutCost = Cost;
				bFound = true;
				bFoundAffordable = true;
			}
		}
		else if (!bFoundAffordable && (!bFound || TotalCost(Cost) < TotalCost(OutCost)))
		{
			OutCost = Cost;
			bFound = true;
		}
	}


	return bFound;
}

bool URTSRuleBasedDeciderComponent::ConsumeDecisionSlot()
{
	const float Desired = (GRLDecisionsPerGameSecond >= 0.f)
		? GRLDecisionsPerGameSecond
		: DecisionsPerGameSecond;

	// 0 = disabled: every tick may decide, i.e. the behavior from before this change.
	if (Desired <= 0.f)
	{
		return true;
	}

	const UWorld* World = GetWorld();
	if (!World)
	{
		return true;
	}

	// GAME TIME, not real time: this way the lock works independent of time dilation, just
	// like the cooldowns of the individual rule rows further below.
	const float NowSeconds = World->GetTimeSeconds();
	const float SpacingDistance = 1.f / Desired;

	if (NowSeconds - LastDecisionGameTime < SpacingDistance)
	{
		++DecisionsBlocked;
		return false;
	}

	LastDecisionGameTime = NowSeconds;
	++DecisionsGranted;

	// The lock can only cap, not catch up. If the frame rate is not enough to serve the target
	// value, the action density STILL depends on the machine - then the
	// measurement is not comparable and must be told so. Once per match, not per tick.
	if (!bDecisionStarvationReported && NowSeconds > 60.f && DecisionsGranted > 30)
	{
		const float Reached = DecisionsGranted / FMath::Max(1.f, NowSeconds);
		if (Reached < Desired * 0.9f)
		{
			bDecisionStarvationReported = true;
			UE_LOG(LogRTSAI, Warning,
				TEXT("[Entscheidungstakt] Team %d erreicht nur %.2f Entscheidungen je Spielsekunde statt %.2f. ")
				TEXT("Die Bildrate reicht fuer den Sollwert nicht aus - diese Partie ist mit schnelleren ")
				TEXT("Laeufen NICHT vergleichbar. Sollwert senken oder Zeitdehnung verringern."),
				ResolveOwningTeamId(), Reached, Desired);
		}
	}

	return true;
}

bool URTSRuleBasedDeciderComponent::IsRuleOnCooldown(const FRTSRuleRow& Row, const FName& RowName) const
{
	if (Row.MinSecondsBetweenActivations <= 0.f) return false;

	const float* Last = LastRuleActivationTime.Find(RowName);
	if (!Last) return false;

	const UWorld* World = GetWorld();
	const float Now = World ? World->GetTimeSeconds() : 0.f;
	return (Now - *Last) < Row.MinSecondsBetweenActivations;
}

bool URTSRuleBasedDeciderComponent::IsAttackRuleOnCooldown(const FRTSAttackRuleRow& Row, const FName& RowName) const
{
	if (Row.MinSecondsBetweenActivations <= 0.f) return false;

	const float* Last = LastAttackRuleActivationTime.Find(RowName);
	if (!Last) return false;

	const UWorld* World = GetWorld();
	const float Now = World ? World->GetTimeSeconds() : 0.f;
	return (Now - *Last) < Row.MinSecondsBetweenActivations;
}

void URTSRuleBasedDeciderComponent::MarkAttackRuleFired(const FName& RowName) const
{
	const UWorld* World = GetWorld();
	LastAttackRuleActivationTime.Add(RowName, World ? World->GetTimeSeconds() : 0.f);
}

void URTSRuleBasedDeciderComponent::MarkRuleFired(const FName& RowName) const
{
	const UWorld* World = GetWorld();
	LastRuleActivationTime.Add(RowName, World ? World->GetTimeSeconds() : 0.f);

	// The ability array is NOT selected here on purpose: this is decision time, the press happens
	// later, and the next decision would overwrite the controller field before it is read. The index
	// travels inside the action JSON instead and is applied right before the press.
}

FString URTSRuleBasedDeciderComponent::EvaluateRuleRow(const FRTSRuleRow& Row, const FGameStateData& GS, UInferenceComponent* Inference) const
{
	// Team ALSO in the label: both factions write into the SAME log file, and the lines
	// below only named the rule name. When evaluating the baseline on 18.08. this misled me
	// three times - last I counted 202 load actions as an idle loop of the
	// Xeno although it was the Singularians'. A count without attribution is worthless, and the
	// label is the only place where all reports of this function can be reached at once.
	const FString RowLabel = FString::Printf(TEXT("T%d:%s"),
		ResolveOwningTeamId(),
		Row.RuleName.IsNone() ? TEXT("<Unnamed>") : *Row.RuleName.ToString());
	if (bDebug && !Row.bEnabled)
	{
		return TEXT("{}");
	}

	// Game time check
	if (UWorld* World = GetWorld())
	{
		float CurrentTime = World->GetTimeSeconds();
		if (CurrentTime < Row.GameTimeCap.Min || CurrentTime > Row.GameTimeCap.Max)
		{
			return TEXT("{}");
		}
	}

	AResourceGameState* RGState = GetWorld() ? GetWorld()->GetGameState<AResourceGameState>() : nullptr;

	auto CheckResource = [&](float Current, float Max, int32 Cost, EResourceType Type, const FString& Name) -> bool
	{
		if (Cost <= 0) return true;

		bool bIsSupply = false;
		if (RGState && RGState->IsSupplyLike.IsValidIndex(static_cast<int32>(Type)))
		{
			bIsSupply = RGState->IsSupplyLike[static_cast<int32>(Type)];
		}

		if (bIsSupply)
		{
			if (Current + (float)Cost > Max)
			{
				return false;
			}
		}
		else
		{
			if (Current < (float)Cost)
			{
				return false;
			}
		}
		return true;
	};

	// Resource thresholds. Prefer the real cost of the ability this rule presses over the table value -
	// see bDeriveThresholdsFromAbility for why the table cannot be trusted to stay in sync.
	FBuildingCost Thr = Row.ResourceThresholds;
	if (bDeriveThresholdsFromAbility)
	{
		FBuildingCost Derived;
		if (TryGetAbilityCostForRule(Row, Derived))
		{
			auto Scale = [this](int32 Value) -> int32
			{
				return Value > 0 ? FMath::CeilToInt(Value * DerivedThresholdMultiplier) : 0;
			};
			Thr.PrimaryCost   = Scale(Derived.PrimaryCost);
			Thr.SecondaryCost = Scale(Derived.SecondaryCost);
			Thr.TertiaryCost  = Scale(Derived.TertiaryCost);
			// Supply-like resources are compared against the remaining cap, so scaling would
			// reserve headroom that does not exist. Use the real cost.
			Thr.RareCost      = Derived.RareCost;
			Thr.EpicCost      = Derived.EpicCost;
			Thr.LegendaryCost = Derived.LegendaryCost;
		}
	}

	if (!CheckResource(GS.PrimaryResource, GS.MaxPrimaryResource, Thr.PrimaryCost, EResourceType::Primary, TEXT("Primary"))) return TEXT("{}");
	if (!CheckResource(GS.SecondaryResource, GS.MaxSecondaryResource, Thr.SecondaryCost, EResourceType::Secondary, TEXT("Secondary"))) return TEXT("{}");
	if (!CheckResource(GS.TertiaryResource, GS.MaxTertiaryResource, Thr.TertiaryCost, EResourceType::Tertiary, TEXT("Tertiary"))) return TEXT("{}");
	if (!CheckResource(GS.RareResource, GS.MaxRareResource, Thr.RareCost, EResourceType::Rare, TEXT("Rare"))) return TEXT("{}");
	if (!CheckResource(GS.EpicResource, GS.MaxEpicResource, Thr.EpicCost, EResourceType::Epic, TEXT("Epic"))) return TEXT("{}");
	if (!CheckResource(GS.LegendaryResource, GS.MaxLegendaryResource, Thr.LegendaryCost, EResourceType::Legendary, TEXT("Legendary"))) return TEXT("{}");

	// Stock floor on top of the cost (spending valve), see FRTSRuleRow::ResourceMinStock.
	if ((Row.ResourceMinStock.PrimaryCost > 0 && GS.PrimaryResource < (float)Row.ResourceMinStock.PrimaryCost)
		|| (Row.ResourceMinStock.SecondaryCost > 0 && GS.SecondaryResource < (float)Row.ResourceMinStock.SecondaryCost)
		|| (Row.ResourceMinStock.TertiaryCost > 0 && GS.TertiaryResource < (float)Row.ResourceMinStock.TertiaryCost))
	{
		return TEXT("{}");
	}

	// Upper bounds: the rule is only allowed while the resource is still SHORT. Supply-like resources are
	// judged by their remaining headroom, since "running out of energy" means the cap is close, not that
	// the stored amount is small.
	auto CheckResourceMax = [&](float Current, float Max, int32 Limit, EResourceType Type, const FString& Name) -> bool
	{
		if (Limit <= 0) return true;

		bool bIsSupply = false;
		if (RGState && RGState->IsSupplyLike.IsValidIndex(static_cast<int32>(Type)))
		{
			bIsSupply = RGState->IsSupplyLike[static_cast<int32>(Type)];
		}

		const float Value = bIsSupply ? (Max - Current) : Current;
		if (Value >= (float)Limit)
		{
			return false;
		}
		return true;
	};

	if (!CheckResourceMax(GS.PrimaryResource, GS.MaxPrimaryResource, Row.ResourceMaxThresholds.PrimaryCost, EResourceType::Primary, TEXT("Primary"))) return TEXT("{}");
	if (!CheckResourceMax(GS.SecondaryResource, GS.MaxSecondaryResource, Row.ResourceMaxThresholds.SecondaryCost, EResourceType::Secondary, TEXT("Secondary"))) return TEXT("{}");
	if (!CheckResourceMax(GS.TertiaryResource, GS.MaxTertiaryResource, Row.ResourceMaxThresholds.TertiaryCost, EResourceType::Tertiary, TEXT("Tertiary"))) return TEXT("{}");
	if (!CheckResourceMax(GS.RareResource, GS.MaxRareResource, Row.ResourceMaxThresholds.RareCost, EResourceType::Rare, TEXT("Rare"))) return TEXT("{}");
	if (!CheckResourceMax(GS.EpicResource, GS.MaxEpicResource, Row.ResourceMaxThresholds.EpicCost, EResourceType::Epic, TEXT("Epic"))) return TEXT("{}");
	if (!CheckResourceMax(GS.LegendaryResource, GS.MaxLegendaryResource, Row.ResourceMaxThresholds.LegendaryCost, EResourceType::Legendary, TEXT("Legendary"))) return TEXT("{}");

	// Caps
	// Counting by classification tag serves TWO different jobs, and they need opposite answers:
	// the rule's own cap must SEE construction sites (otherwise a short cooldown queues one too many),
	// while the build-order prerequisite must NOT (otherwise the successor overtakes its predecessor).
	auto CountByClassTag = [this](const FGameplayTag& Tag, bool bIncludePendingAreas) -> int32
	{
		int32 Count = 0;
		UWorld* W = GetWorld();
		if (!W) return Count;

		const int32 MyTeam = ResolveOwningTeamId();

		// Counted live from AllUnits because FGameStateData only carries KeyTag counts - and KeyTags are
		// useless for buildings (the control-group logic strips them).
		if (ARTSGameModeBase* GM = Cast<ARTSGameModeBase>(W->GetAuthGameMode()))
		{
			for (AActor* A : GM->AllUnits)
			{
				AUnitBase* U = Cast<AUnitBase>(A);
				if (U && U->TeamId == MyTeam && U->UnitTags.HasTagExact(Tag))
				{
					++Count;
				}
			}
		}

		// Finished buildings alone UNDERCOUNT for a cap: while a site is still under construction the
		// building actor does not exist yet - measured, 3 MatterForges at ClassTagMaxCount 2 after the
		// cooldown went 90 -> 40 s.
		if (bIncludePendingAreas)
		{
			for (TActorIterator<AWorkArea> ItArea(W); ItArea; ++ItArea)
			{
				AWorkArea* Area = *ItArea;
				if (!IsValid(Area) || Area->TeamId != MyTeam || !Area->BuildingClass) continue;

				const ABuildingBase* BuildingCDO = Area->BuildingClass->GetDefaultObject<ABuildingBase>();
				if (BuildingCDO && BuildingCDO->UnitTags.HasTagExact(Tag))
				{
					++Count;
				}
			}
		}
		return Count;
	};

	if (Row.ClassTagRequirement.IsValid())
	{
		const int32 Count = CountByClassTag(Row.ClassTagRequirement, true);
		if (Count < Row.ClassTagMinCount || Count >= Row.ClassTagMaxCount)
		{
			return TEXT("{}");
		}
	}

	// Build order: stay blocked until the predecessor actually STANDS.
	if (Row.RequiredClassTag.IsValid() && Row.RequiredClassTagMinCount > 0)
	{
		const int32 Have = CountByClassTag(Row.RequiredClassTag, false);
		if (Have < Row.RequiredClassTagMinCount)
		{
			return TEXT("{}");
		}
	}

	if (!(GS.MyUnitCount < Row.MaxFriendlyUnitCount)) { if (bDebug) {} return TEXT("{}"); }
	if (!(GS.MyUnitCount >= Row.MinFriendlyUnitCount)) { if (bDebug) {} return TEXT("{}"); }

	// Per-tag friendly unit caps
	if (Row.UnitCaps.Num() > 0)
	{
		bool bCapsPassed = (Row.UnitCapLogic == ERTSUnitCapLogic::AndLogic);

		for (const FRTSUnitCountCap& Cap : Row.UnitCaps)
		{
			const int32 Count = GetTagCount(GS, Cap.Tag);
			const bool bMatch = (Count >= Cap.MinCount && Count < Cap.MaxCount);

			if (Row.UnitCapLogic == ERTSUnitCapLogic::AndLogic)
			{
				if (!bMatch)
				{
					bCapsPassed = false;
					break;
				}
			}
			else // OrLogic
			{
				if (bMatch)
				{
					bCapsPassed = true;
					break;
				}
			}
		}

		if (!bCapsPassed)
		{
			if (Row.UnitCapLogic == ERTSUnitCapLogic::OrLogic)
			{
			}
			return TEXT("{}");
		}
	}


	// Build output
	TArray<int32> ActionIndices;
	if (Row.SelectionAction != ERTSAIAction::None)
	{
		ActionIndices.Add((int32)Row.SelectionAction);
	}
	if (Row.IntermediateAction != ERTSAIAction::None)
	{
		ActionIndices.Add((int32)Row.IntermediateAction);
	}
	if (Row.AbilityAction != ERTSAIAction::None)
	{
		ActionIndices.Add((int32)Row.AbilityAction);
	}

	return BuildCompositeActionJSON(ActionIndices, Inference, Row.AbilityArrayIndex, Row.bAimAtTransporter);
}

float URTSRuleBasedDeciderComponent::GetSupplyHeadroom() const
{
	const UWorld* World = GetWorld();
	if (!World)
	{
		return -1.f;
	}

	AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(World->GetAuthGameMode());
	const int32 TeamId = ResolveOwningTeamId();
	if (!ResourceGameMode || TeamId < 0)
	{
		return -1.f;
	}

	// The tightest of the supply-like resources decides: one of them being full is enough to block
	// production, so the smallest remaining headroom is the number that matters.
	static const EResourceType AllTypes[] = {
		EResourceType::Primary, EResourceType::Secondary, EResourceType::Tertiary,
		EResourceType::Rare, EResourceType::Epic, EResourceType::Legendary };

	float Tightest = -1.f;
	for (const EResourceType Type : AllTypes)
	{
		if (!ResourceGameMode->IsSupplyLikeResource(Type))
		{
			continue;
		}
		// Note the argument order differs between the two: GetMaxResource(Type, Team), GetResource(Team, Type).
		const float Headroom = ResourceGameMode->GetMaxResource(Type, TeamId) - ResourceGameMode->GetResource(TeamId, Type);
		if (Tightest < 0.f || Headroom < Tightest)
		{
			Tightest = Headroom;
		}
	}

	return Tightest;
}

FString URTSRuleBasedDeciderComponent::EvaluateRulesFromDataTable(const FGameStateData& GS, UInferenceComponent* Inference) const
{
	if (!RulesDataTable)
	{
		return TEXT("{}");
	}
	TArray<FName> RowNames = RulesDataTable->GetRowNames();
	if (RowNames.Num() == 0)
	{
		return TEXT("{}");
	}

	struct FMatchingRule
	{
		FName Name;
		float Frequency;
		FString Output;
		TArray<int32> Indices;
		int32 AbilityArray = 0;
	};
	TArray<FMatchingRule> MatchingRules;
	float TotalFrequency = 0.0f;

	for (const FName& Name : RowNames)
	{
		const FRTSRuleRow* Row = RulesDataTable->FindRow<FRTSRuleRow>(Name, TEXT("RTSRules"));
		if (!Row)
		{
			continue;
		}

		if (IsRuleOnCooldown(*Row, Name))
		{
			continue;
		}

		DeferredIndices.Reset();
		DeferredAbilityArray = 0;
		bDeferRecording = true;
		const FString Out = EvaluateRuleRow(*Row, GS, Inference);
		bDeferRecording = false;
		if (!Out.IsEmpty() && Out != TEXT("{}"))
		{
			float Freq = FMath::Max(0.0f, Row->Frequency);
			MatchingRules.Add({ Name, Freq, Out, DeferredIndices, FMath::Max(0, DeferredAbilityArray) });
			TotalFrequency += Freq;
		}
	}

	if (MatchingRules.Num() > 0)
	{
		// Supply before everything, including expansion: at the cap the team cannot train a single unit,
		// so it fields no army, so no attack rule can ever match and there is never a fight.
		if (ForceSupplyBelowHeadroom > 0 && SupplyRuleNames.Num() > 0)
		{
			const UWorld* SupplyWorld = GetWorld();
			const float Now = SupplyWorld ? SupplyWorld->GetTimeSeconds() : 0.f;
			const bool bIntervalElapsed = (Now - LastSupplyForceTimeSeconds) >= SupplyForceIntervalSeconds;

			if (bIntervalElapsed)
			{
				const float Headroom = GetSupplyHeadroom();
				if (Headroom >= 0.f && Headroom < (float)ForceSupplyBelowHeadroom)
				{
					for (const FMatchingRule& Match : MatchingRules)
					{
						if (SupplyRuleNames.Contains(Match.Name))
						{
							LastSupplyForceTimeSeconds = Now;
							MarkRuleFired(Match.Name);
							RecordDecisionForTraining(Match.Indices, Match.AbilityArray);
							return Match.Output;
						}
					}
				}
			}
		}

		// Expansion next, on its own clock. Everything else still goes through the draw below; this only
		// guarantees that when a base is due AND affordable, it is not out-voted by twenty cheap rules.
		if (ExpansionIntervalSeconds > 0.f && ExpansionRuleNames.Num() > 0)
		{
			const UWorld* World = GetWorld();
			const float Now = World ? World->GetTimeSeconds() : 0.f;
			if (Now - LastExpansionFireTimeSeconds >= ExpansionIntervalSeconds)
			{
				for (const FMatchingRule& Match : MatchingRules)
				{
					if (ExpansionRuleNames.Contains(Match.Name))
					{
						LastExpansionFireTimeSeconds = Now;
						MarkRuleFired(Match.Name);
						RecordDecisionForTraining(Match.Indices, Match.AbilityArray);
						return Match.Output;
					}
				}
			}
		}

		if (IsDeterministicRuleSelection())
		{
			const FMatchingRule* Best = &MatchingRules[0];
			for (const FMatchingRule& Match : MatchingRules)
			{
				// Strictly greater, so a tie keeps the earlier row. Without that tiebreak the "deterministic"
				// mode would still wobble between equally weighted rules and defeat its own purpose.
				if (Match.Frequency > Best->Frequency)
				{
					Best = &Match;
				}
			}

			MarkRuleFired(Best->Name);
			RecordDecisionForTraining(Best->Indices, Best->AbilityArray);
			return Best->Output;
		}

		if (TotalFrequency > 0.0f)
		{
			float RandomValue = FMath::FRandRange(0.0f, TotalFrequency);
			float CumulativeFrequency = 0.0f;
			for (const FMatchingRule& Match : MatchingRules)
			{
				CumulativeFrequency += Match.Frequency;
				if (RandomValue <= CumulativeFrequency)
				{
					MarkRuleFired(Match.Name);
					RecordDecisionForTraining(Match.Indices, Match.AbilityArray);
					return Match.Output;
				}
			}
		}
		
		// Fallback to first matching if total frequency is 0
		MarkRuleFired(MatchingRules[0].Name);
		RecordDecisionForTraining(MatchingRules[0].Indices, MatchingRules[0].AbilityArray);
		return MatchingRules[0].Output;
	}

	return TEXT("{}");
}
