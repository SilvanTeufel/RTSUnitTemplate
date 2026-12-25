// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "AI/BehaviorTree/BTT_ChooseAction_RuleBased.h"
#include "Core/RTSLog.h"

#include "AIController.h"
#include "BehaviorTree/BehaviorTreeComponent.h"
#include "BehaviorTree/BlackboardComponent.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/Controller.h"
#include "AI/BehaviorTree/RTSRuleBasedDeciderComponent.h"
#include "AI/BehaviorTree/RTSAITeamRegistry.h"
#include "AI/RLAgent.h"

namespace
{
    /**
     * DAgger mix. Fraction 0..1 of decisions in a model match that are made by the RULE AI
     * and recorded.
     *
     * Why at all: cloned behavior hits the teacher's action distribution well on average
     * (measured: largest action 19.6 % vs 21.9 %) but assigns it to the wrong state
     * (agreement 39.6 %). This leads the network into situations the teacher never visits, and there
     * it has never seen an example. DAgger exists exactly against that: states from the play of the
     * STUDENT, answers from the TEACHER.
     *
     * Just asking the teacher "on the side" is not possible here - ChooseJsonActionRuleBased evaluates the
     * defense, sets cooldowns and executes rule rows. Hence the beta mix from
     * the original work: the teacher sometimes really decides, with all its side effects.
     *
     * 0 = off (pure model play, as before). Only meant for data collection, not for measurements:
     * a match with beta > 0 measures a mix of both, not the strength of the network.
     */
    /**
     * How many actions the network may execute per decision.
     *
     * The reason is measured, not guessed: the rule AI builds per decision a
     * COMPOSITE action from several indices ("select control group, then press
     * key") and executes it completely. The network delivers exactly one index per query.
     * The behavior tree asks both equally often - the result was 2730 actions per match
     * for the teacher vs 529 for the network, i.e. factor 5.2. The performance gap is of the same
     * order: the network does not act worse, it acts less often.
     *
     * 1 = one move per decision.
     *
     * Default 2 (25.10.2026): one rule move is "select group, press ability". With clean
     * teacher labels (only the fired rule row, see RecordDecisionForTraining) and the two-step mask
     * (rts.rl.action.mask=4) the network delivers both halves in ONE decision: Helix_Basin 51 % -> 64/66 %
     * (n=30/25), rule 66 %. Only affects the AI path (BTT), not the player.
     */
    static int32 GRLActionsPerDecision = 2;
    static FAutoConsoleVariableRef CVarRLActionsPerDecision(
        TEXT("rts.rl.actions.per.decision"),
        GRLActionsPerDecision,
        TEXT("Wie viele Aktionen das Netz je Entscheidung ausfuehrt (1 = wie bisher)."),
        ECVF_Default);

    static float GRLDaggerBeta = 0.f;
    static FAutoConsoleVariableRef CVarRLDaggerBeta(
        TEXT("rts.rl.dagger.beta"),
        GRLDaggerBeta,
        TEXT("DAgger-Mischung: Anteil der Zuege, die in einer Modellpartie die Regel-KI uebernimmt (0..1)."),
        ECVF_Default);
}
#include "AI/RL/InferenceComponent.h"
#include "AI/RL/RLRecorderSubsystem.h" // for FGameStateData

UBTT_ChooseAction_RuleBased::UBTT_ChooseAction_RuleBased()
{
	NodeName = TEXT("Choose Action (Rule-Based)");
	BlackboardKey.AddStringFilter(this, GET_MEMBER_NAME_CHECKED(UBTT_ChooseAction_RuleBased, BlackboardKey));
}

EBTNodeResult::Type UBTT_ChooseAction_RuleBased::ExecuteTask(UBehaviorTreeComponent& OwnerComp, uint8* NodeMemory)
{
    UBlackboardComponent* BB = OwnerComp.GetBlackboardComponent();
    if (!BB)
    {
        return EBTNodeResult::Failed;
    }

    // Prefer AAIController if available, but don't require it. Fallback to AvatarActor (Pawn).
    AAIController* Controller = OwnerComp.GetAIOwner();
    APawn* Pawn = nullptr;
    if (Controller)
    {
        Pawn = Controller->GetPawn();
        if (!Pawn)
        {
        }
        else
        {
        }
    }

    if (!Pawn)
    {
        // Fallback: inspect the owner of the behavior tree component
        AActor* OwnerActor = OwnerComp.GetOwner();
        if (OwnerActor)
        {
            // If Owner is any Controller (AI or Player), ask it for its Pawn
            if (AController* AnyController = Cast<AController>(OwnerActor))
            {
                Pawn = AnyController->GetPawn();
                if (Pawn)
                {
                }
                else
                {
                }
            }
            else
            {
                // In some manual setups the owner itself might be a Pawn
                Pawn = Cast<APawn>(OwnerActor);
                if (Pawn)
                {
                }
            }
        }
        else
        {
        }
    }

    if (!Pawn && BB && !AgentPawnKey.IsNone())
    {
        if (UObject* Obj = BB->GetValueAsObject(AgentPawnKey))
        {
            Pawn = Cast<APawn>(Obj);
            if (Pawn)
            {
            }
        }
    }

    if (!Pawn)
    {
        return EBTNodeResult::Failed;
    }

    URTSRuleBasedDeciderComponent* Decider = Pawn->FindComponentByClass<URTSRuleBasedDeciderComponent>();
    if (!Decider)
    {
        if (bDebug) UE_LOG(LogRTSAI, Error, TEXT("BTT_ChooseAction_RuleBased: Pawn %s has no URTSRuleBasedDeciderComponent."), *Pawn->GetName());
        return EBTNodeResult::Failed;
    }

    // DECISION CADENCE. The behavior tree runs once per frame, so without this
    // latch a decision is made every frame - the AI's action density therefore depends on the frame rate
    // and that on the machine. Measured: two concurrent instances of the same match at 7 and
    // 105 fps, i.e. factor 15 in the number of decisions. Since the rule AI makes better use of
    // extra decisions than the network, the whole balance of power shifted with
    // the frame rate (even at 1.2 decisions per game second, crushing at 17).
    //
    // The latch deliberately sits BEFORE the state collection: a blocked tick should cost nothing.
    // And it sits BEFORE the network/rule AI branch, so it acts equally on BOTH brains - otherwise
    // any comparison between them would be skewed again.
    // This task runs only for AI agents, so it is the one place that may mark a team as AI-driven
    // (AI-only behaviour such as the focus-fire micro asks FRTSAITeamRegistry; a human's team is never marked).
    FRTSAITeamRegistry::MarkTeamAsAI(Pawn->GetWorld(), Decider->ResolveOwningTeamId());

    if (!Decider->ConsumeDecisionSlot())
    {
        // Succeeded, not Failed: the tree should continue normally, just without a new decision.
        return EBTNodeResult::Succeeded;
    }

    FGameStateData GS;

    // The state is assembled field by field from the blackboard right here. The blackboard
    // only carries the keys listed further below, though - game time, attack strength and the
    // 16 build queue counters are NOT included. StateToArray still writes them into the
    // vector, so they always arrived as 0 there: 20 of 55 inputs were dead.
    if (ARLAgent* Agent = Cast<ARLAgent>(Pawn))
    {
        const FGameStateData Fresh = Agent->GatherGameState(Decider->ResolveOwningTeamId());

        GS.GameTimeSeconds        = Fresh.GameTimeSeconds;
        GS.MyTotalAttackDamage    = Fresh.MyTotalAttackDamage;
        GS.EnemyTotalAttackDamage = Fresh.EnemyTotalAttackDamage;

        GS.Alt1TagPendingBuildCount  = Fresh.Alt1TagPendingBuildCount;
        GS.Alt2TagPendingBuildCount  = Fresh.Alt2TagPendingBuildCount;
        GS.Alt3TagPendingBuildCount  = Fresh.Alt3TagPendingBuildCount;
        GS.Alt4TagPendingBuildCount  = Fresh.Alt4TagPendingBuildCount;
        GS.Alt5TagPendingBuildCount  = Fresh.Alt5TagPendingBuildCount;
        GS.Alt6TagPendingBuildCount  = Fresh.Alt6TagPendingBuildCount;
        GS.Ctrl1TagPendingBuildCount = Fresh.Ctrl1TagPendingBuildCount;
        GS.Ctrl2TagPendingBuildCount = Fresh.Ctrl2TagPendingBuildCount;
        GS.Ctrl3TagPendingBuildCount = Fresh.Ctrl3TagPendingBuildCount;
        GS.Ctrl4TagPendingBuildCount = Fresh.Ctrl4TagPendingBuildCount;
        GS.Ctrl5TagPendingBuildCount = Fresh.Ctrl5TagPendingBuildCount;
        GS.Ctrl6TagPendingBuildCount = Fresh.Ctrl6TagPendingBuildCount;
        GS.CtrlQTagPendingBuildCount = Fresh.CtrlQTagPendingBuildCount;
        GS.CtrlWTagPendingBuildCount = Fresh.CtrlWTagPendingBuildCount;
        GS.CtrlETagPendingBuildCount = Fresh.CtrlETagPendingBuildCount;
        GS.CtrlRTagPendingBuildCount = Fresh.CtrlRTagPendingBuildCount;
        GS.EcoClassCounts            = Fresh.EcoClassCounts;
    }

    auto SafeGetBBFloat = [&](FName KeyName) -> float
    {
        if (KeyName.IsNone()) return 0.0f;
        float Val = BB->GetValueAsFloat(KeyName);
        if (Val == 0.0f)
        {
            // Try reading as Int in case the user defined it as Int in Blackboard
            Val = (float)BB->GetValueAsInt(KeyName);
        }
        return Val;
    };

    auto SafeGetBBInt = [&](FName KeyName) -> int32
    {
        if (KeyName.IsNone()) return 0;
        return BB->GetValueAsInt(KeyName);
    };

    GS.MyUnitCount = SafeGetBBInt(MyUnitCountKey);
    GS.EnemyUnitCount = SafeGetBBInt(EnemyUnitCountKey);
    GS.PrimaryResource = SafeGetBBFloat(PrimaryResourceKey);
    GS.SecondaryResource = SafeGetBBFloat(SecondaryResourceKey);
    GS.TertiaryResource = SafeGetBBFloat(TertiaryResourceKey);
    GS.RareResource = SafeGetBBFloat(RareResourceKey);
    GS.EpicResource = SafeGetBBFloat(EpicResourceKey);
    GS.LegendaryResource = SafeGetBBFloat(LegendaryResourceKey);

    GS.MaxPrimaryResource = SafeGetBBFloat(MaxPrimaryResourceKey);
    GS.MaxSecondaryResource = SafeGetBBFloat(MaxSecondaryResourceKey);
    GS.MaxTertiaryResource = SafeGetBBFloat(MaxTertiaryResourceKey);
    GS.MaxRareResource = SafeGetBBFloat(MaxRareResourceKey);
    GS.MaxEpicResource = SafeGetBBFloat(MaxEpicResourceKey);
    GS.MaxLegendaryResource = SafeGetBBFloat(MaxLegendaryResourceKey);

    GS.AgentPosition = BB->GetValueAsVector(AgentPositionKey);
    GS.AverageEnemyPosition = BB->GetValueAsVector(AverageEnemyPositionKey);
    GS.AverageFriendlyPosition = BB->GetValueAsVector(TEXT("AverageFriendlyPosition"));

    // Additional totals
    GS.MyTotalHealth = SafeGetBBFloat(TEXT("MyTotalHealth"));
    GS.EnemyTotalHealth = SafeGetBBFloat(TEXT("EnemyTotalHealth"));

    // Populate friendly tag counts
    GS.Alt1TagFriendlyUnitCount = SafeGetBBInt(TEXT("Alt1TagFriendlyUnitCount"));
    GS.Alt2TagFriendlyUnitCount = SafeGetBBInt(TEXT("Alt2TagFriendlyUnitCount"));
    GS.Alt3TagFriendlyUnitCount = SafeGetBBInt(TEXT("Alt3TagFriendlyUnitCount"));
    GS.Alt4TagFriendlyUnitCount = SafeGetBBInt(TEXT("Alt4TagFriendlyUnitCount"));
    GS.Alt5TagFriendlyUnitCount = SafeGetBBInt(TEXT("Alt5TagFriendlyUnitCount"));
    GS.Alt6TagFriendlyUnitCount = SafeGetBBInt(TEXT("Alt6TagFriendlyUnitCount"));

    GS.Ctrl1TagFriendlyUnitCount = SafeGetBBInt(TEXT("Ctrl1TagFriendlyUnitCount"));
    GS.Ctrl2TagFriendlyUnitCount = SafeGetBBInt(TEXT("Ctrl2TagFriendlyUnitCount"));
    GS.Ctrl3TagFriendlyUnitCount = SafeGetBBInt(TEXT("Ctrl3TagFriendlyUnitCount"));
    GS.Ctrl4TagFriendlyUnitCount = SafeGetBBInt(TEXT("Ctrl4TagFriendlyUnitCount"));
    GS.Ctrl5TagFriendlyUnitCount = SafeGetBBInt(TEXT("Ctrl5TagFriendlyUnitCount"));
    GS.Ctrl6TagFriendlyUnitCount = SafeGetBBInt(TEXT("Ctrl6TagFriendlyUnitCount"));

    GS.CtrlQTagFriendlyUnitCount = SafeGetBBInt(TEXT("CtrlQTagFriendlyUnitCount"));
    GS.CtrlWTagFriendlyUnitCount = SafeGetBBInt(TEXT("CtrlWTagFriendlyUnitCount"));
    GS.CtrlETagFriendlyUnitCount = SafeGetBBInt(TEXT("CtrlETagFriendlyUnitCount"));
    GS.CtrlRTagFriendlyUnitCount = SafeGetBBInt(TEXT("CtrlRTagFriendlyUnitCount"));

    // Populate enemy tag counts
    GS.Alt1TagEnemyUnitCount = SafeGetBBInt(TEXT("Alt1TagEnemyUnitCount"));
    GS.Alt2TagEnemyUnitCount = SafeGetBBInt(TEXT("Alt2TagEnemyUnitCount"));
    GS.Alt3TagEnemyUnitCount = SafeGetBBInt(TEXT("Alt3TagEnemyUnitCount"));
    GS.Alt4TagEnemyUnitCount = SafeGetBBInt(TEXT("Alt4TagEnemyUnitCount"));
    GS.Alt5TagEnemyUnitCount = SafeGetBBInt(TEXT("Alt5TagEnemyUnitCount"));
    GS.Alt6TagEnemyUnitCount = SafeGetBBInt(TEXT("Alt6TagEnemyUnitCount"));

    GS.Ctrl1TagEnemyUnitCount = SafeGetBBInt(TEXT("Ctrl1TagEnemyUnitCount"));
    GS.Ctrl2TagEnemyUnitCount = SafeGetBBInt(TEXT("Ctrl2TagEnemyUnitCount"));
    GS.Ctrl3TagEnemyUnitCount = SafeGetBBInt(TEXT("Ctrl3TagEnemyUnitCount"));
    GS.Ctrl4TagEnemyUnitCount = SafeGetBBInt(TEXT("Ctrl4TagEnemyUnitCount"));
    GS.Ctrl5TagEnemyUnitCount = SafeGetBBInt(TEXT("Ctrl5TagEnemyUnitCount"));
    GS.Ctrl6TagEnemyUnitCount = SafeGetBBInt(TEXT("Ctrl6TagEnemyUnitCount"));

    GS.CtrlQTagEnemyUnitCount = SafeGetBBInt(TEXT("CtrlQTagEnemyUnitCount"));
    GS.CtrlWTagEnemyUnitCount = SafeGetBBInt(TEXT("CtrlWTagEnemyUnitCount"));
    GS.CtrlETagEnemyUnitCount = SafeGetBBInt(TEXT("CtrlETagEnemyUnitCount"));
    GS.CtrlRTagEnemyUnitCount = SafeGetBBInt(TEXT("CtrlRTagEnemyUnitCount"));

    // Detailed Blackboard snapshot logs (multi-line)
    if (bDebug)
    {
        UE_LOG(LogRTSAI, Log, TEXT("  Tags Friendly -> Alt=[%d,%d,%d,%d,%d,%d] Ctrl=[%d,%d,%d,%d,%d,%d] Keys[QWER]=[%d,%d,%d,%d]"),
            GS.Alt1TagFriendlyUnitCount, GS.Alt2TagFriendlyUnitCount, GS.Alt3TagFriendlyUnitCount, GS.Alt4TagFriendlyUnitCount, GS.Alt5TagFriendlyUnitCount, GS.Alt6TagFriendlyUnitCount,
            GS.Ctrl1TagFriendlyUnitCount, GS.Ctrl2TagFriendlyUnitCount, GS.Ctrl3TagFriendlyUnitCount, GS.Ctrl4TagFriendlyUnitCount, GS.Ctrl5TagFriendlyUnitCount, GS.Ctrl6TagFriendlyUnitCount,
            GS.CtrlQTagFriendlyUnitCount, GS.CtrlWTagFriendlyUnitCount, GS.CtrlETagFriendlyUnitCount, GS.CtrlRTagFriendlyUnitCount);
        UE_LOG(LogRTSAI, Log, TEXT("  Tags Enemy    -> Alt=[%d,%d,%d,%d,%d,%d] Ctrl=[%d,%d,%d,%d,%d,%d] Keys[QWER]=[%d,%d,%d,%d]"),
            GS.Alt1TagEnemyUnitCount, GS.Alt2TagEnemyUnitCount, GS.Alt3TagEnemyUnitCount, GS.Alt4TagEnemyUnitCount, GS.Alt5TagEnemyUnitCount, GS.Alt6TagEnemyUnitCount,
            GS.Ctrl1TagEnemyUnitCount, GS.Ctrl2TagEnemyUnitCount, GS.Ctrl3TagEnemyUnitCount, GS.Ctrl4TagEnemyUnitCount, GS.Ctrl5TagEnemyUnitCount, GS.Ctrl6TagEnemyUnitCount,
            GS.CtrlQTagEnemyUnitCount, GS.CtrlWTagEnemyUnitCount, GS.CtrlETagEnemyUnitCount, GS.CtrlRTagEnemyUnitCount);
    }

    // Which brain decides is a per-team setting on the InferenceComponent. This task is the only place the
    // decision is actually made - the RLAgent's own ChooseJsonAction path only runs with the shared-memory
    // bridge enabled - so a trained network would never be consulted if this went straight to the rules.
    FString Json;
    UInferenceComponent* BrainComponent = Pawn->FindComponentByClass<UInferenceComponent>();
    const bool bNetworkBrainInCharge = BrainComponent
        && BrainComponent->GetEffectiveBrainMode() == EBrainMode::RL_Model;
    // DAgger: in a beta fraction of the moves the teacher takes over, so its answers land on the
    // states that the NETWORK brought the match into.
    const bool bTeacherTakesOver = bNetworkBrainInCharge
        && GRLDaggerBeta > 0.f
        && FMath::FRand() < GRLDaggerBeta;
    if (bNetworkBrainInCharge)
    {
        // Reflex layer (rts.rl.net.defence): the rule AI defends its base automatically on every decision;
        // the network path never reached that code. Same defence, same interval.
        Decider->TickDefenceForNetworkBrain();
    }
    if (bNetworkBrainInCharge && !bTeacherTakesOver)
    {
        // Record the state the network REALLY saw. ChooseJsonAction internally sets
        // LastActionIndex to the previous action; the passed-in GS remains
        // untouched by it. Without this line every model recording had -1 (measured: 1268 of
        // 1268 rows), while rule recordings had 20 different values - PPO would have
        // computed on states that never existed like that.
        // Several moves per decision (see rts.rl.actions.per.decision). The state is
        // NOT re-collected in between - the teacher likewise works through its composite action
        // on a single state.
        const int32 MovesPerDecision = FMath::Max(1, GRLActionsPerDecision);
        URLRecorderSubsystem* Recorder = URLRecorderSubsystem::Get(Pawn);

        for (int32 Move = 0; Move < MovesPerDecision; ++Move)
        {
        const int32 PreviousAction = BrainComponent->GetLastChosenActionIndex();

        const FString MoveJson = BrainComponent->ChooseJsonAction(GS);

        // Self-play recording (16.08.2026): the recording hook so far sat ONLY in the rule decider
        // (BuildCompositeActionJSON). As soon as both teams use the network, a
        // match therefore produced not a single training row - measured: "samples":0. Here is the
        // counterpart for the model path.
        if (Recorder)
        {
            const int32 ActionIndex = BrainComponent->GetLastChosenActionIndex();
            if (ActionIndex >= 0)
            {
                FGameStateData GSRecording = GS;
                GSRecording.LastActionIndex = PreviousAction;
                Recorder->RecordSampleFromGameState(Decider->ResolveOwningTeamId(), GSRecording, ActionIndex,
                                                   ERLSampleSource::Model);
            }
        }

        if (Move + 1 < MovesPerDecision)
        {
            // Execute intermediate moves immediately; the last one runs below on the normal path,
            // so that blackboard writes and return value stay unchanged.
            if (!MoveJson.IsEmpty())
            {
                BrainComponent->ExecuteActionFromJSON(MoveJson);
            }
        }
        else
        {
            Json = MoveJson;
        }
        }
    }
    else
    {
        Json = Decider->ChooseJsonActionRuleBased(GS);

        // If the teacher took over for the network, the network must learn what was played.
        // Otherwise the next move has a stale LastActionIndex in the state vector - and exactly
        // that feature carries the coupling "select first, then press the ability".
        if (bTeacherTakesOver)
        {
            const int32 PlayedAction = Decider->GetLastRecordedActionIndex();
            if (PlayedAction >= 0)
            {
                BrainComponent->SetLastChosenActionIndex(PlayedAction);
            }
        }
    }

    if (Json.IsEmpty())
    {
        return EBTNodeResult::Failed;
    }

    // Immediate execution path
    if (bExecuteActionImmediately)
    {
        if (UInferenceComponent* Inference = Pawn->FindComponentByClass<UInferenceComponent>())
        {
            Inference->ExecuteActionFromJSON(Json);
        }
        else
        {
        }

        if (bAlsoWriteToBB)
        {
            BB->SetValueAsString(GetSelectedBlackboardKey(), Json);
        }
        return EBTNodeResult::Succeeded;
    }

    // Default: write to BB and let a controller consume it
    BB->SetValueAsString(GetSelectedBlackboardKey(), Json);
    return EBTNodeResult::Succeeded;
}
