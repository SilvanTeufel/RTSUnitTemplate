// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "AI/BehaviorTree/RTSRuleBasedDeciderComponent.h"
#include "Core/RTSLog.h"

namespace RTSRuleDeciderVars
{
	/**
	 * 1 = also record wander decisions (previous behaviour).
	 * 0 = only decisions of the rule table.
	 *
	 * The wander path rolls dice (FMath::RandRange) and makes up half of all decisions.
	 * Whether omitting it raises the agreement can be measured in training - without having to
	 * spend a single match.
	 */
	/**
	 * 0 = the wander path is not even attempted.
	 *
	 * For narrowing down: workers are measured to be pulled out of their work into the
	 * run state ~500 times per match. It is demonstrably not the attack orders (75 orders,
	 * davonArbeiter=0 in all). The wander path is half of all AI decisions and
	 * sends a control group somewhere - if it contains workers, it is the source.
	 * If the number collapses with this switch, it is proven.
	 */
	int32 GRTSWanderPath = 1;
	static FAutoConsoleVariableRef CVarRTSWanderPath(
		TEXT("rts.ai.wander"),
		GRTSWanderPath,
		TEXT("Wander-Pfad der Regel-KI. 0 = aus (nur zur Eingrenzung, die KI verliert damit ihren Rueckfall)."),
		ECVF_Default);

	int32 GRLRecordWander = 1;
	static FAutoConsoleVariableRef CVarRLRecordWander(
		TEXT("rts.rl.record.wander"),
		GRLRecordWander,
		TEXT("Wander-Entscheidungen (reiner Zufall) mit aufzeichnen. 0 = nur Regeltabelle."),
		ECVF_Default);
}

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

namespace RTSRuleDeciderVars
{
	/**
	 * 1 = always take the highest-frequency matching rule instead of sampling among the matches.
	 *
	 * This exists for recording RL training data. A network emits one action per state, so it can never
	 * reproduce a teacher that rolls dice - behaviour cloning against the sampling AI measured a hard
	 * ceiling of ~34% agreement, with half of all recorded states mapping to more than one action. With
	 * deterministic selection the same state always yields the same action and that ceiling disappears.
	 *
	 * Off during normal play on purpose: it makes the AI open identically every match.
	 */
	int32 GRTSRulesDeterministic = 0;
	static FAutoConsoleVariableRef CVarRTSRulesDeterministic(
		TEXT("rts.ai.rules.deterministic"),
		GRTSRulesDeterministic,
		TEXT("1 = rule AI always picks its highest-frequency matching rule (use while recording RL data)."),
		ECVF_Default);

	/**
	 * Reflex layer for the network brain (21.12.2026). 1 = a network-driven AI team gets the same automatic base
	 * defence (EvaluateDefence) as the rule AI. Before, the network path never reached this component, so only the
	 * rule AI defended its base - one of the largest differences between the two brains. AI path only.
	 */
	int32 GRLNetDefence = 1;
	static FAutoConsoleVariableRef CVarRLNetDefence(
		TEXT("rts.rl.net.defence"),
		GRLNetDefence,
		TEXT("1 = network-driven AI teams run the rule AI's automatic base defence too. 0 = off (as before 21.12.2026)."),
		ECVF_Default);

	/**
	 * Command actions (21.12.2026). 1 = the rule AI records a fired attack as the single command action 54
	 * ("attack") instead of the group/left-click key pairs, so a network can learn the command from teacher data.
	 * Recording only - the attack itself is unchanged.
	 */
	int32 GRLCommands = 1;
	static FAutoConsoleVariableRef CVarRLCommands(
		TEXT("rts.rl.commands"),
		GRLCommands,
		TEXT("1 = record fired rule attacks as command action 54 (training data only). 0 = key pairs as before."),
		ECVF_Default);


	/** Fighters further than this from every own building are pulled back by the defend command. */
}
#include "NavigationSystem.h"
#include "Characters/Unit/UnitBase.h"
#include "Controller/PlayerController/ControllerBase.h"
#include "AI/BehaviorTree/RTSBTController.h"
#include "RTSRuleBasedDeciderComponent_Vars.h"

URTSRuleBasedDeciderComponent::URTSRuleBasedDeciderComponent()
{
	PrimaryComponentTick.bCanEverTick = false;

	// Default random wander choices = move_camera 1..4 (indices 17..20)
	RandomWanderActions = { ERTSAIAction::MoveDirection1, ERTSAIAction::MoveDirection2, ERTSAIAction::MoveDirection3, ERTSAIAction::MoveDirection4 };
}

int32 URTSRuleBasedDeciderComponent::ResolveOwningTeamId() const
{
	if (const APawn* OwnerPawn = Cast<APawn>(GetOwner()))
	{
		if (const ARTSBTController* BTC = Cast<ARTSBTController>(OwnerPawn->GetController()))
		{
			return BTC->OrchestratorTeamId;
		}
		if (const AControllerBase* CB = Cast<AControllerBase>(OwnerPawn->GetController()))
		{
			return CB->SelectableTeamId;
		}
	}
	return -1;
}

void URTSRuleBasedDeciderComponent::ApplyTeamTableOverrides()
{
	if (bTeamTablesApplied) return;

	if (TeamRulesDataTables.Num() == 0 && TeamAttackRulesDataTables.Num() == 0)
	{
		bTeamTablesApplied = true;
		return;
	}

	const int32 MyTeamId = ResolveOwningTeamId();
	if (MyTeamId < 0) return; // Not possessed yet - retry on the next evaluation.

	if (UDataTable* const* Found = TeamRulesDataTables.Find(MyTeamId))
	{
		if (*Found) RulesDataTable = *Found;
	}
	if (UDataTable* const* Found = TeamAttackRulesDataTables.Find(MyTeamId))
	{
		if (*Found) AttackRulesDataTable = *Found;
	}
	bTeamTablesApplied = true;

	// Unlock whatever this AI is expected to be able to build. A player earns these through progression;
	// the agent has no such path, so without this its rules keep firing against permanently locked abilities.
	for (const FString& Key : ForceEnabledAbilityKeys)
	{
		if (!Key.IsEmpty())
		{
			UGameplayAbilityBase::SetAbilitiesForceEnabledForTeamByKey_Static(Key, MyTeamId, true);
		}
	}

}

void URTSRuleBasedDeciderComponent::BeginPlay()
{
	Super::BeginPlay();

	// The pawn is possessed after this component's BeginPlay, so the team id is only readable one tick later.
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().SetTimerForNextTick(this, &URTSRuleBasedDeciderComponent::InitializeRuleTables);
	}
}

void URTSRuleBasedDeciderComponent::InitializeRuleTables()
{
	ApplyTeamTableOverrides();

	if (bUseAttackDataTableRules && AttackRulesDataTable)
	{
		bool bAnyRowHasClasses = false;
		TArray<FName> RowNames = AttackRulesDataTable->GetRowNames();
		for (const FName& Name : RowNames)
		{
			const FRTSAttackRuleRow* Row = AttackRulesDataTable->FindRow<FRTSAttackRuleRow>(Name, TEXT("RTSAttackRules"));
			if (Row && Row->AttackPositionSourceClasses.Num() > 0)
			{
				bAnyRowHasClasses = true;
				break;
			}
		}

		if (bAnyRowHasClasses)
		{
			GetWorld()->GetTimerManager().SetTimer(AttackPositionRefreshTimerHandle, this, &URTSRuleBasedDeciderComponent::PopulateAttackPositions, AttackPositionUpdateDelay, false);
		}
	}
}


UInferenceComponent* URTSRuleBasedDeciderComponent::GetInferenceComponent() const
{
	APawn* OwnerPawn = Cast<APawn>(GetOwner());
	if (!OwnerPawn)
	{
		return nullptr;
	}
	return OwnerPawn->FindComponentByClass<UInferenceComponent>();
}
#include "RTSRuleBasedDeciderComponent_Internal.h"

namespace RTSRuleDeciderVars
{
	/**
	 * Overrides DecisionsPerGameSecond globally. Negative = use the component's value.
	 *
	 * For measurement series: the AI's action density can be adjusted without touching every
	 * Blueprint - and without leaving a difference between two measurements that
	 * is not visible on the command line.
	 */
	float GRLDecisionsPerGameSecond = -1.f;
	static FAutoConsoleVariableRef CVarDecisionTick(
		TEXT("rts.ai.decision.hz"),
		GRLDecisionsPerGameSecond,
		TEXT("Entscheidungen der KI je Spielsekunde. <0 = Wert der Komponente, 0 = kein Riegel."),
		ECVF_Default);
}
