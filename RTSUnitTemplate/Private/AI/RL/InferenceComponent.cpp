// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "AI/RL/InferenceComponent.h"
#include "Core/RTSLog.h"
#include "NNE.h"
#include "NNEModelData.h"
#include "NNERuntimeCPU.h" // Important: Include the specific CPU runtime header
#include "NNETypes.h"
#include "NNERuntimeRunSync.h"     // <-- ADD THIS for FTensorBinding
#include "BehaviorTree/BlackboardComponent.h"
#include "BehaviorTree/BehaviorTreeComponent.h"
#include "AIController.h"
#include "AI/RLAgent.h"
#include "AI/BehaviorTree/RTSRuleBasedDeciderComponent.h"
#include "Controller/PlayerController/ControllerBase.h"
#include "Controller/PlayerController/ExtendedControllerBase.h"
#include "Characters/Unit/UnitBase.h"
#include "HAL/IConsoleManager.h"

// An ability press on a slot that none of the selected units occupies is a pure
// wasted move: the activation runs, but no construction site appears. Measured on
// 01.09.2026 in the 0-60 s window: key 1 97 % and key 5 61 % without a construction site, 209 of
// 522 presses wasted in total - while the rule-based AI sticks to the two matching keys
// and gets 0 % there. The network learned the marginal frequency of the keys,
// not the condition "which group is currently selected".
// 1 = mask such actions for the selection. Only affects the AI path.
// 2 = additionally mask unaffordable build actions.
// 3 = mask empty group selections (attempt 4, 02.09.2026).
// 4 = enforce the two-beat "select, fire" (attempt 5, 19.09.2026) - see IsActionPossible.
static int32 GRLActionMask = 4; // Default since 25.10.2026: two-beat select/fire for the network, see rts.rl.actions.per.decision
static FAutoConsoleVariableRef CVarRLActionMask(
    TEXT("rts.rl.action.mask"),
    GRLActionMask,
    TEXT("0 = aus. 1 = Slot ohne Bau-Faehigkeit ausblenden (Anlauf 2, gemessen wirkungslos). ")
    TEXT("2 = unbezahlbare Bau-Faehigkeiten ausblenden (Anlauf 3: Bauquote 53->100 %, Ergebnis unveraendert). ")
    TEXT("3 = leere Gruppenwahlen ausblenden (Anlauf 4, zielt auf die gemessene PPO-Drift). Nur KI-Pfad."),
    ECVF_Default);
#include "GameFramework/Pawn.h"
#include "GameModes/ResourceGameMode.h"
#include "EngineUtils.h"

// Bring the NNE namespace into scope to simplify type names
using namespace UE::NNE;

namespace
{
    /**
     * Softmax temperature for picking an action from the network's scores.
     * 0 = greedy argmax. A behaviour-cloned policy needs sampling: it was trained to reproduce a mixture of
     * actions per state, and argmax keeps only the single most likely one, which in practice means the
     * agent repeats its most common key and never performs the rarer, decisive ones.
     * 1.0 reproduces the learned distribution; lower is more decisive, higher more erratic.
     *
     * 0.4 is measured, not guessed. Four values, 36 clean matches each against the rule-based AI,
     * paired by seed (win rate / mean unit difference):
     *
     *     1.0 -> 19 % / -7.9      0.7 -> 44 % / -1.6
     *     0.4 -> 56 % / -0.1      0.15 -> 17 % / -4.3
     *
     * The optimum is interior and both ends are significantly worse (p = 0.002 and p = 0.0006);
     * 0.4 against 0.7 is not separable (p = 0.35), so treat 0.4 to 0.7 as a plateau rather than
     * a sharp peak. Both extremes hurt for different reasons: too much spread dilutes the choice,
     * too little collapses the policy onto its most common action - the failure described above.
     *
     * Measured on the clean matches only. In a parallel measurement run one instance runs roughly
     * 15x the frame rate of the others and therefore gets 15x the AI decisions, which the
     * rule-based side exploits far better than the network; those matches are not valid samples.
     */
    static float GRLSamplingTemperature = 0.4f;
    static FAutoConsoleVariableRef CVarRLSamplingTemperature(
        TEXT("rts.ai.rl.temperature"),
        GRLSamplingTemperature,
        TEXT("Softmax temperature for RL action selection. 0 = greedy argmax, 1 = as trained."),
        ECVF_Default);
}

float UInferenceComponent::GetSamplingTemperature()
{
    return GRLSamplingTemperature;
}

UInferenceComponent::UInferenceComponent()
{
    PrimaryComponentTick.bCanEverTick = false;
    QNetworkModelData = nullptr;
    InitializeActionSpace();
}

UInferenceComponent::~UInferenceComponent()
{
    // Smart pointers (TSharedPtr) will automatically clean up the model and instance
}

void UInferenceComponent::BeginPlay()
{
    Super::BeginPlay();

    // Only initialize the RL model when running in RL mode. In BT mode we skip this to avoid noise and unnecessary setup.
    // GetEffectiveBrainMode instead of BrainMode: otherwise the line reports "Behavior_Tree" although a
    // team override or the command line switch already points to the network - that cost a
    // debugging session during the self-play setup. The model is only built later anyway.
    if (GetEffectiveBrainMode() != EBrainMode::RL_Model)
    {
        return;
    }

    // The model itself is built lazily: the pawn is possessed after BeginPlay, so the team id needed to
    // pick a per-team model is not known yet.
}

namespace
{
    /**
     * Brain mode per team via command line - for the unattended self-play run
     * (16.08.2026). Format: "1:1,2:0" (TeamId:mode, 1 = trained network, 0 = rule-based AI).
     *
     * Why a CVar and not the existing rts.rl.brain command: -ExecCmds only runs AFTER
     * the map has loaded. By then the InferenceComponent has already skipped its model
     * ("Skipping RL model init (BrainMode is Behavior_Tree)") and some of the AI pawns
     * did not even exist yet when executing ("Team 1 - no AI"). Via -dpcvars=, on the other
     * hand, the value is fixed before any world initialization.
     */
    static FString GRLBrainOverrides;
    static FAutoConsoleVariableRef CVarRLBrainOverrides(
        TEXT("rts.rl.brain.teams"),
        GRLBrainOverrides,
        TEXT("Hirnmodus je Team, z.B. \"1:1,2:0\" (1 = trainiertes Netz, 0 = Regel-KI)."),
        ECVF_Default);

    /**
     * Sampling temperature per team - measured on 19./20.09.2026.
     *
     * The temperature belongs to the TEACHER, not to the game. The Xeno teacher plays a real
     * mixture; greedy made the agent collapse onto a single key there, so the global default
     * is 0.4. The Singularian teacher, however, plays almost deterministically: over
     * 290,454 decisions a group selection is followed by an ability 91.3 % of the time,
     * otherwise 0.0 %. Sampling destroys this policy instead of loosening it up.
     *
     * Measured against PPO 33, n = 36 each: temperature 0.4 gave alive -68.92 (SE 8.79),
     * temperature 0 gave -22.36 (SE 2.34) - a difference of +46.56 at t = 5.12, without
     * changing anything on the network.
     *
     * As long as a single number applies to both factions, every joint series measures one of
     * the two wrong. Format as for the brain mode: "1:0.4|2:0".
     */
    static FString GRLTemperatureOverrides;
    static FAutoConsoleVariableRef CVarRLTemperatureOverrides(
        TEXT("rts.ai.rl.temperature.teams"),
        GRLTemperatureOverrides,
        TEXT("Sampling-Temperatur je Team, z.B. \"1:0.4|2:0\". Leer = globaler Wert."),
        ECVF_Default);

    /** Returns true and the temperature if one is set for this team. */
    bool FindTemperatureOverride(int32 TeamId, float& OutTemperature)
    {
        if (GRLTemperatureOverrides.IsEmpty() || TeamId < 0)
        {
            return false;
        }
        FString Normalized = GRLTemperatureOverrides.Replace(TEXT("|"), TEXT(","));
        TArray<FString> Pairs;
        Normalized.ParseIntoArray(Pairs, TEXT(","), true);
        for (const FString& Pair : Pairs)
        {
            FString Left, Right;
            if (!Pair.Split(TEXT(":"), &Left, &Right))
            {
                continue;
            }
            if (FCString::Atoi(*Left.TrimStartAndEnd()) == TeamId)
            {
                OutTemperature = FCString::Atof(*Right.TrimStartAndEnd());
                return true;
            }
        }
        return false;
    }

    /** Returns true and the mode if an override is set for this team. */
    bool FindBrainOverride(int32 TeamId, EBrainMode& OutMode)
    {
        if (GRLBrainOverrides.IsEmpty() || TeamId < 0)
        {
            return false;
        }
        // Allow '|' as a separator too: -dpcvars= separates its own entries with commas,
        // so a comma INSIDE the value would never arrive here.
        FString Normalized = GRLBrainOverrides.Replace(TEXT("|"), TEXT(","));
        TArray<FString> Pairs;
        Normalized.ParseIntoArray(Pairs, TEXT(","), true);
        for (const FString& Pair : Pairs)
        {
            FString Left, Right;
            if (!Pair.Split(TEXT(":"), &Left, &Right))
            {
                continue;
            }
            if (FCString::Atoi(*Left.TrimStartAndEnd()) == TeamId)
            {
                OutMode = FCString::Atoi(*Right.TrimStartAndEnd()) != 0
                    ? EBrainMode::RL_Model : EBrainMode::Behavior_Tree;
                return true;
            }
        }
        return false;
    }
}

EBrainMode UInferenceComponent::GetEffectiveBrainMode() const
{
    const int32 TeamId = ResolveOwningTeamId();

    // DIAGNOSTIC (16.08.2026): print once per component what arrives here - without this you cannot
    // tell whether the override is empty or the team is still unknown.
    static TSet<const UInferenceComponent*> Reported;
    if (!Reported.Contains(this))
    {
        Reported.Add(this);
        UE_LOG(LogRTSAI, Warning, TEXT("[BrainDiag] TeamId=%d Override='%s' TeamMapNum=%d Default=%d"),
               TeamId, *GRLBrainOverrides, TeamBrainMode.Num(), (int32)BrainMode);
    }

    EBrainMode Override = EBrainMode::Behavior_Tree;
    if (FindBrainOverride(TeamId, Override))
    {
        return Override;
    }

    if (TeamId >= 0)
    {
        if (const EBrainMode* Found = TeamBrainMode.Find(TeamId))
        {
            return *Found;
        }
    }
    return BrainMode;
}

int32 UInferenceComponent::ResolveOwningTeamId() const
{
    if (const APawn* OwnerPawn = Cast<APawn>(GetOwner()))
    {
        if (const AController* C = OwnerPawn->GetController())
        {
            if (const AControllerBase* CB = Cast<AControllerBase>(C))
            {
                return CB->SelectableTeamId;
            }
        }
    }
    return -1;
}

void UInferenceComponent::EnsureModelInitialised()
{
    if (bModelInitialised)
    {
        return;
    }

    const int32 TeamId = ResolveOwningTeamId();
    if (TeamId < 0)
    {
        return; // Not possessed yet; try again on the next decision.
    }

    bModelInitialised = true;

    UNNEModelData* ModelData = QNetworkModelData;
    if (const TObjectPtr<UNNEModelData>* Found = TeamQNetworkModelData.Find(TeamId))
    {
        if (*Found)
        {
            ModelData = *Found;
        }
    }

    if (!ModelData)
    {
        UE_LOG(LogRTSAI, Error, TEXT("InferenceComponent: No ONNX model for team %d (neither a per-team entry nor QNetworkModelData)."), TeamId);
        return;
    }


    // Get the specific CPU runtime for ONNX
    TWeakInterfacePtr<INNERuntimeCPU> Runtime = GetRuntime<INNERuntimeCPU>(TEXT("NNERuntimeORTCpu"));
    if (!Runtime.IsValid())
    {
        UE_LOG(LogRTSAI, Error, TEXT("InferenceComponent: NNERuntimeORTCpu could not be found!"));
        return;
    }

    // Create a model compatible with the CPU
    RuntimeModel = Runtime->CreateModelCPU(ModelData);
    if (!RuntimeModel.IsValid())
    {
        UE_LOG(LogRTSAI, Error, TEXT("InferenceComponent: Failed to create a CPU Model from the provided asset."));
        return;
    }

    // From the model, create an instance that can be run
    ModelInstance = RuntimeModel->CreateModelInstanceCPU();
    if (!ModelInstance.IsValid())
    {
        UE_LOG(LogRTSAI, Error, TEXT("InferenceComponent: Failed to create a CPU Model Instance."));
        return;
    }

    // Define the shape of the input tensor: [batch_size, num_features]
    const FTensorShape InputShape = FTensorShape::Make({1, static_cast<uint32>(GetStateSize())});
    TArray<FTensorShape> InputShapes;
    InputShapes.Add(InputShape);

    // Set the input shapes for the model instance. This is a required one-time setup.
    if (ModelInstance->SetInputTensorShapes(InputShapes) != EResultStatus::Ok)
    {
        UE_LOG(LogRTSAI, Error, TEXT("InferenceComponent: Failed to set the input tensor shapes."));
        ModelInstance.Reset(); // Invalidate the instance if setup fails
        return;
    }

    ModelOutputCount = ActionSpace.Num();
    {
        // The output is [batch, actions]. Read the action count from the model's output DESCRIPTION: the
        // resolved output shapes stay empty until the first inference, and falling back to ActionSpace.Num()
        // then fed an older model's missing scores as 0 - measured 21.12.2026 with the 54-output zt7 after the
        // two command actions were added: it chose them ~150 times in one match.
        bool bResolved = false;
        const TConstArrayView<FTensorDesc> OutDescs = ModelInstance->GetOutputTensorDescs();
        if (OutDescs.Num() > 0)
        {
            const TConstArrayView<int32> Dims = OutDescs[0].GetShape().GetData();
            if (Dims.Num() > 0 && Dims.Last() > 0)
            {
                ModelOutputCount = FMath::Min<int32>(ActionSpace.Num(), Dims.Last());
                bResolved = true;
            }
        }
        const TConstArrayView<FTensorShape> OutShapes = ModelInstance->GetOutputTensorShapes();
        if (!bResolved && OutShapes.Num() > 0 && OutShapes[0].Volume() > 0)
        {
            // Models trained before the ability-array actions return fewer scores; size the buffer to the model.
            ModelOutputCount = FMath::Min<int32>(ActionSpace.Num(), static_cast<int32>(OutShapes[0].Volume()));
        }
    }

}

TArray<float> UInferenceComponent::ConvertStateToArray(const FGameStateData& GameStateData) const
{
    return StateToArray(GameStateData);
}

int32 UInferenceComponent::GetActionSpaceSize()
{
    // Built once on a throwaway instance so callers (recorder, trainer export, UI) cannot disagree with the
    // list in InitializeActionSpace.
    static const int32 CachedSize = []()
    {
        UInferenceComponent* Probe = NewObject<UInferenceComponent>(GetTransientPackage());
        Probe->InitializeActionSpace();
        return Probe->ActionSpace.Num();
    }();
    return CachedSize;
}

TArray<float> UInferenceComponent::StateToArray(const FGameStateData& GameStateData)
{
    TArray<float> StateArray;
    StateArray.Reserve(GetStateSize());

    // The order here MUST EXACTLY match the order used to train the model.
    StateArray.Add(static_cast<float>(GameStateData.MyUnitCount));
    StateArray.Add(static_cast<float>(GameStateData.EnemyUnitCount));
    StateArray.Add(GameStateData.MyTotalHealth);
    StateArray.Add(GameStateData.EnemyTotalHealth);
    StateArray.Add(GameStateData.MyTotalAttackDamage);
    StateArray.Add(GameStateData.EnemyTotalAttackDamage);
    
    // Situation POSITION-INDEPENDENT instead of raw world coordinates (20.09.2026).
    //
    // AgentPosition, AverageFriendlyPosition and AverageEnemyPosition were here as raw,
    // unnormalized world coordinates. But normalization only happens at export, from the
    // TRAINING DATA - on another map exactly these nine values therefore lie far outside
    // what was learned. Measured on 10.09.2026: up to 6.57 sigma, while the other 46 features
    // stayed below 2. On Level_6_Survive the network then collapsed to three actions
    // (1029 of 1067 decisions) and built 3 buildings where the rule-based AI built 33.
    //
    // The nine values below carry the same situational information, only free of translation and
    // rotation: measured in the frame "own centroid -> enemy centroid". This removes both
    // the offset between maps and the rotation - Level_AITest places the bases diagonally,
    // Helix_Basin side by side, so the own Y changed
    // sign.
    //
    // The COUNT stays nine. GetStateSize stays 55, the network shape and the Python part stay
    // untouched - but a network trained with the old values is thereby worthless and must be
    // retrained. Likewise the old recordings: their rows carry the old features.
    {
        const FVector OwnCenterValue = GameStateData.AverageFriendlyPosition;
        const FVector Opponent = GameStateData.AverageEnemyPosition;
        const FVector Agent = GameStateData.AgentPosition;

        FVector2D Front(Opponent.X - OwnCenterValue.X, Opponent.Y - OwnCenterValue.Y);
        const float BaseDistance = Front.Size();
        if (BaseDistance > KINDA_SMALL_NUMBER)
        {
            Front /= BaseDistance;
        }
        else
        {
            // If both centroids coincide, there is no axis. A fixed direction is then
            // as good as any and keeps the values finite.
            Front = FVector2D(1.f, 0.f);
        }
        const FVector2D RightSide(-Front.Y, Front.X);

        const FVector2D ToOwnCenter(Agent.X - OwnCenterValue.X, Agent.Y - OwnCenterValue.Y);
        const FVector2D ToEnemy(Agent.X - Opponent.X, Agent.Y - Opponent.Y);

        // The base distance ITSELF was here first and failed the map comparison with 3.53 sigma:
        // 20199 uu on Helix_Basin vs. 22695 uu on Level_AITest, with a spread of
        // only 707 uu within one map. A quantity that barely moves within a match but clearly
        // differs between maps is location-bound by construction. Replaced by the
        // lateral offset of the agent, relative to the base distance - dimensionless.
        StateArray.Add(BaseDistance > KINDA_SMALL_NUMBER
            ? FVector2D::DotProduct(ToOwnCenter, RightSide) / BaseDistance
            : 0.f);
        StateArray.Add(FVector2D::DotProduct(ToOwnCenter, Front));
        StateArray.Add(FVector2D::DotProduct(ToOwnCenter, RightSide));
        StateArray.Add(Agent.Z - OwnCenterValue.Z);
        StateArray.Add(FVector2D::DotProduct(ToEnemy, Front));
        StateArray.Add(FVector2D::DotProduct(ToEnemy, RightSide));
        StateArray.Add(Agent.Z - Opponent.Z);
        // Additionally size-independent: 0 = at the own centroid, 1 = at the enemy one.
        StateArray.Add(BaseDistance > KINDA_SMALL_NUMBER
            ? FVector2D::DotProduct(ToOwnCenter, Front) / BaseDistance
            : 0.f);
        // Likewise the raw height difference of the centroids: 5.58 sigma in the map comparison
        // (-8 uu vs. 222 uu). As a slope relative to the base distance the statement
        // "is the enemy higher or lower" is kept without dragging the map height along.
        StateArray.Add(BaseDistance > KINDA_SMALL_NUMBER
            ? (Opponent.Z - OwnCenterValue.Z) / BaseDistance
            : 0.f);
    }

    // Add resource counts
    StateArray.Add(GameStateData.PrimaryResource);
    StateArray.Add(GameStateData.SecondaryResource);
    StateArray.Add(GameStateData.TertiaryResource);
    StateArray.Add(GameStateData.RareResource);
    StateArray.Add(GameStateData.EpicResource);
    StateArray.Add(GameStateData.LegendaryResource);

    // Per-hotkey friendly unit counts. Without these the vector says how many units exist but not *what*
    // they are, and every build decision in this game turns on exactly that: "do I own a production
    // building yet", "how many workers", "how many hives". Behaviour cloning against the rule AI could not
    // get past chance level while these were missing - the network simply could not see what the rules read.
    StateArray.Add(static_cast<float>(GameStateData.Ctrl1TagFriendlyUnitCount));
    StateArray.Add(static_cast<float>(GameStateData.Ctrl2TagFriendlyUnitCount));
    StateArray.Add(static_cast<float>(GameStateData.Ctrl3TagFriendlyUnitCount));
    StateArray.Add(static_cast<float>(GameStateData.Ctrl4TagFriendlyUnitCount));
    StateArray.Add(static_cast<float>(GameStateData.Ctrl5TagFriendlyUnitCount));
    StateArray.Add(static_cast<float>(GameStateData.Ctrl6TagFriendlyUnitCount));
    StateArray.Add(static_cast<float>(GameStateData.CtrlQTagFriendlyUnitCount));
    StateArray.Add(static_cast<float>(GameStateData.CtrlWTagFriendlyUnitCount));
    StateArray.Add(static_cast<float>(GameStateData.CtrlETagFriendlyUnitCount));
    StateArray.Add(static_cast<float>(GameStateData.CtrlRTagFriendlyUnitCount));
    StateArray.Add(static_cast<float>(GameStateData.Alt1TagFriendlyUnitCount));
    StateArray.Add(static_cast<float>(GameStateData.Alt2TagFriendlyUnitCount));
    StateArray.Add(static_cast<float>(GameStateData.Alt3TagFriendlyUnitCount));
    StateArray.Add(static_cast<float>(GameStateData.Alt4TagFriendlyUnitCount));
    StateArray.Add(static_cast<float>(GameStateData.Alt5TagFriendlyUnitCount));
    StateArray.Add(static_cast<float>(GameStateData.Alt6TagFriendlyUnitCount));

    // What the agent just did. See FGameStateData::LastActionIndex - without it the two halves of a
    // select-then-use decision are indistinguishable and the data cannot be learned from.
    StateArray.Add(static_cast<float>(GameStateData.LastActionIndex));

    // Game time and build queue - see the reasoning at the fields in FGameStateData.
    // The teacher demonstrably reads both (GameTimeCap, CountByClassTag with bIncludePendingAreas),
    // both were missing from the vector. Unlike the reverted 60-value attempt these are not
    // plausible-sounding quantities but exactly the queries from EvaluateRuleRow.
    StateArray.Add(GameStateData.GameTimeSeconds);

    StateArray.Add(static_cast<float>(GameStateData.Alt1TagPendingBuildCount));
    StateArray.Add(static_cast<float>(GameStateData.Alt2TagPendingBuildCount));
    StateArray.Add(static_cast<float>(GameStateData.Alt3TagPendingBuildCount));
    StateArray.Add(static_cast<float>(GameStateData.Alt4TagPendingBuildCount));
    StateArray.Add(static_cast<float>(GameStateData.Alt5TagPendingBuildCount));
    StateArray.Add(static_cast<float>(GameStateData.Alt6TagPendingBuildCount));
    StateArray.Add(static_cast<float>(GameStateData.Ctrl1TagPendingBuildCount));
    StateArray.Add(static_cast<float>(GameStateData.Ctrl2TagPendingBuildCount));
    StateArray.Add(static_cast<float>(GameStateData.Ctrl3TagPendingBuildCount));
    StateArray.Add(static_cast<float>(GameStateData.Ctrl4TagPendingBuildCount));
    StateArray.Add(static_cast<float>(GameStateData.Ctrl5TagPendingBuildCount));
    StateArray.Add(static_cast<float>(GameStateData.Ctrl6TagPendingBuildCount));
    StateArray.Add(static_cast<float>(GameStateData.CtrlQTagPendingBuildCount));
    StateArray.Add(static_cast<float>(GameStateData.CtrlWTagPendingBuildCount));
    StateArray.Add(static_cast<float>(GameStateData.CtrlETagPendingBuildCount));
    StateArray.Add(static_cast<float>(GameStateData.CtrlRTagPendingBuildCount));

    // Eco buildings (finished + planned), appended at the END so the indices of everything above stay put.
    for (int32 EcoIdx = 0; EcoIdx < EcoStateSlots; ++EcoIdx)
    {
        StateArray.Add(GameStateData.EcoClassCounts.IsValidIndex(EcoIdx)
            ? static_cast<float>(GameStateData.EcoClassCounts[EcoIdx]) : 0.f);
    }

    check(StateArray.Num() == GetStateSize());
    return StateArray;
}

int32 UInferenceComponent::GetStateSize()
{
    // 21 original features + 16 per-hotkey friendly counts + the previous action. Changing this invalidates
    // every previously trained model, so bump it deliberately and retrain - a mismatch is not reported by
    // NNE, the network just reads garbage.
    //
    // 29.08.2026 (earlier that day): tentatively extended to 60 (resource caps +
    // enemy split per hotkey) and REVERTED again. The agreement with the teacher stayed
    // exactly the same (54.5 %), in game the median fell from 47.5 to 30.5 over 12 matches each.
    // The lesson: a bigger input does not help, it has to be the quantities that the
    // decider ACTUALLY queries.
    //
    // 29.08.2026 (night): 38 -> 55. Two of them are proven, not assumed:
    //   * Game time  - every rule row has a GameTimeCap [Min, Max] (EvaluateRuleRow).
    //   * 16 build queue counters - CountByClassTag counts with bIncludePendingAreas=true,
    //     i.e. also the already ordered areas. That is why the teacher does not build twice;
    //     without this number the network cannot see the difference at all.
    // The success criterion is first the agreement in training (costs no match): if it rises
    // above 54.5 %, the path holds. Only then measure against it in game.
    //
    // 24.10.2026: 65 -> 71 (six Xeno class counters, see EcoStateSlots).
    // 21.10.2026: 55 -> 65. Ten eco building counters (finished + planned) at the end, see
    // FGameStateData::EcoClassCounts. The new rule-based AI caps exactly these classes; the network could not
    // see them. The old network is therefore invalid (it was trained against the old rule-based AI anyway).
    return 55 + EcoStateSlots;
}

FString UInferenceComponent::GetActionAsJSON(int32 ActionIndex)
{
    if (!ActionSpace.IsValidIndex(ActionIndex))
    {
        return TEXT("{}"); // Return an empty JSON object on error
    }

    const FRLAction& SelectedAction = ActionSpace[ActionIndex];

    // Create a JSON object and populate it with data from the selected action
    TSharedPtr<FJsonObject> JsonObject = MakeShareable(new FJsonObject());
    JsonObject->SetStringField(TEXT("type"), SelectedAction.Type);
    JsonObject->SetNumberField(TEXT("input_value"), SelectedAction.InputValue);
    JsonObject->SetBoolField(TEXT("alt"), SelectedAction.bAlt);
    JsonObject->SetBoolField(TEXT("ctrl"), SelectedAction.bCtrl);
    JsonObject->SetStringField(TEXT("action"), SelectedAction.Action);
    JsonObject->SetNumberField(TEXT("camera_state"), SelectedAction.CameraState);
    if (SelectedAction.AbilityArray >= 0)
    {
        JsonObject->SetNumberField(TEXT("ability_array_index"), SelectedAction.AbilityArray);
    }

    // Serialize the JSON object to a string
    FString OutputString;
    TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&OutputString);
    FJsonSerializer::Serialize(JsonObject.ToSharedRef(), Writer);

    return OutputString;
}

void UInferenceComponent::ExecuteActionFromJSON(const FString& Json)
{
    if (Json.IsEmpty())
    {
        return;
    }

    ARLAgent* RLAgent = Cast<ARLAgent>(GetOwner());
    if (!RLAgent)
    {
        return;
    }

    // Helper lambda to process one object by serializing and forwarding to RLAgent
    auto ProcessObject = [this, RLAgent](const TSharedPtr<FJsonObject>& Obj)
    {
        if (!Obj.IsValid()) return;

        // Command actions (54/55) are orders, not key presses: the rule decider carries them out directly.
        FString CommandName;
        if (Obj->TryGetStringField(TEXT("action"), CommandName) && CommandName.StartsWith(TEXT("command_")))
        {
            if (URTSRuleBasedDeciderComponent* Decider = RLAgent->FindComponentByClass<URTSRuleBasedDeciderComponent>())
            {
                if (CommandName == TEXT("command_attack"))
                {
                    Decider->ExecuteNetworkAttackCommand(LastDecisionState);
                }
                else if (CommandName == TEXT("command_defend"))
                {
                    Decider->ExecuteNetworkDefendCommand();
                }
            }
            return;
        }

        // Serialize this object back to a compact JSON string
        FString OutJson;
        TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&OutJson);
        FJsonSerializer::Serialize(Obj.ToSharedRef(), Writer);

        // Forward to RLAgent for execution
        RLAgent->ReceiveRLAction(OutJson);
    };

    // Detect array vs object quickly
    if (Json.Len() == 0)
    {
        return;
    }
    const TCHAR FirstChar = Json[0];
    if (FirstChar == '[')
    {
        TArray<TSharedPtr<FJsonValue>> Arr;
        const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Json);
        if (!FJsonSerializer::Deserialize(Reader, Arr))
        {
            return;
        }
        for (const TSharedPtr<FJsonValue>& V : Arr)
        {
            ProcessObject(V.IsValid() ? V->AsObject() : nullptr);
        }
        return;
    }

    // Single object: we can forward directly without re-serializing, but we parse to validate
    TSharedPtr<FJsonObject> Obj;
    const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Json);
    if (!FJsonSerializer::Deserialize(Reader, Obj) || !Obj.IsValid())
    {
        return;
    }

    // Forward the validated object
    ProcessObject(Obj);
}

// ============================================================================
// ActionSpace index mapping (0..35)
// ----------------------------------------------------------------------------
// This maps each ActionIndex to the concrete action serialized by GetActionAsJSON.
// NOTE:
// - Valid indices are 0..35 (36 actions total). If you use an invalid index, GetActionAsJSON returns "{}" and logs an error.
// - The older comment that mentioned 0..31 was outdated; this is the authoritative list.
//
//  0:  switch_camera_state 18   (Ctrl+R)
//  1:  switch_camera_state 9    (Ctrl+Q)
//  2:  switch_camera_state 10   (Ctrl+E)
//  3:  switch_camera_state 1    (Ctrl+W)
//  4:  switch_camera_state 21   (Ctrl+1)
//  5:  switch_camera_state 22   (Ctrl+2)
//  6:  switch_camera_state 23   (Ctrl+3)
//  7:  switch_camera_state 24   (Ctrl+4)
//  8:  switch_camera_state 25   (Ctrl+5)
//  9:  switch_camera_state 26   (Ctrl+6)
// 10:  switch_camera_state_ability 21   (Use ability 1)
// 11:  switch_camera_state_ability 22   (Use ability 2)
// 12:  switch_camera_state_ability 23   (Use ability 3)
// 13:  switch_camera_state_ability 24   (Use ability 4)
// 14:  switch_camera_state_ability 25   (Use ability 5)
// 15:  switch_camera_state_ability 26   (Use ability 6)
// 16:  change_ability_index 13
// 17:  move_camera 1            (direction 1)
// 18:  move_camera 2            (direction 2)
// 19:  move_camera 3            (direction 3)
// 20:  move_camera 4            (direction 4)
// 21:  resource_management 1    (assign workers -> resource 1)
// 22:  resource_management 2
// 23:  resource_management 3
// 24:  resource_management 4
// 25:  resource_management 5
// 26:  resource_management 6
// 27:  left_click 1             (e.g., move)
// 28:  left_click 2             (e.g., attack)
// 29:  right_click 1
// 30:  switch_camera_state 21   (Alt+1)
// 31:  switch_camera_state 22   (Alt+2)
// 32:  switch_camera_state 23   (Alt+3)
// 33:  switch_camera_state 24   (Alt+4)
// 34:  switch_camera_state 25   (Alt+5)
// 35:  switch_camera_state 26   (Alt+6)
// ----------------------------------------------------------------------------
// Each action serializes to a JSON like:
// {
//   "type": "Control",
//   "input_value": 1.0,
//   "alt": false/true,
//   "ctrl": true/false,
//   "action": "<see above>",
//   "camera_state": <number above>
// }
// ============================================================================
void UInferenceComponent::InitializeActionSpace()
{
  ActionSpace = {
        // Ctrl + Q, W, E, R
        {"Control", 1.0f, false, true, "switch_camera_state", 18}, // R
        {"Control", 1.0f, false, true, "switch_camera_state", 9},  // Q
        {"Control", 1.0f, false, true, "switch_camera_state", 10}, // E
        {"Control", 1.0f, false, true, "switch_camera_state", 1},  // W

        // Ctrl + 1-6
        {"Control", 1.0f, false, true, "switch_camera_state", 21},
        {"Control", 1.0f, false, true, "switch_camera_state", 22},
        {"Control", 1.0f, false, true, "switch_camera_state", 23},
        {"Control", 1.0f, false, true, "switch_camera_state", 24},
        {"Control", 1.0f, false, true, "switch_camera_state", 25},
        {"Control", 1.0f, false, true, "switch_camera_state", 26},

        // No Modifier + Use Ability 1-6
        {"Control", 1.0f, false, false, "switch_camera_state_ability", 21},
        {"Control", 1.0f, false, false, "switch_camera_state_ability", 22},
        {"Control", 1.0f, false, false, "switch_camera_state_ability", 23},
        {"Control", 1.0f, false, false, "switch_camera_state_ability", 24},
        {"Control", 1.0f, false, false, "switch_camera_state_ability", 25},
        {"Control", 1.0f, false, false, "switch_camera_state_ability", 26},

        // Change Ability Index
        {"Control", 1.0f, false, false, "change_ability_index", 13},

        // No Modifier + Move Camera
        {"Control", 1.0f, false, false, "move_camera", 1},
        {"Control", 1.0f, false, false, "move_camera", 2},
        {"Control", 1.0f, false, false, "move_camera", 3},
        {"Control", 1.0f, false, false, "move_camera", 4},

        // Set workers to Resource
        {"Control", 1.0f, false, false, "resource_management", 1},
        {"Control", 1.0f, false, false, "resource_management", 2},
        {"Control", 1.0f, false, false, "resource_management", 3},
        {"Control", 1.0f, false, false, "resource_management", 4},
        {"Control", 1.0f, false, false, "resource_management", 5},
        {"Control", 1.0f, false, false, "resource_management", 6},

        // No Modifier + Left Click (Move and Attack)
        {"Control", 1.0f, false, false, "left_click", 1},
        {"Control", 1.0f, false, false, "left_click", 2},

        // No Modifier + Right Click
        {"Control", 1.0f, false, false, "right_click", 1},

        // Alt + 1-6
        {"Control", 1.0f, true,  false, "switch_camera_state", 21},
        {"Control", 1.0f, true,  false, "switch_camera_state", 22},
        {"Control", 1.0f, true,  false, "switch_camera_state", 23},
        {"Control", 1.0f, true,  false, "switch_camera_state", 24},
        {"Control", 1.0f, true,  false, "switch_camera_state", 25},
        {"Control", 1.0f, true,  false, "switch_camera_state", 26},

        // Ability 1-6 pressed in ability array 1, 2, 3 (index 36 + (Array-1)*6 + Slot).
        // The rule table builds most economy and tech buildings from arrays 1 and 3, and the
        // network had no way to ask for them: every ability press went to whatever array the
        // controller happened to hold (normally 0).
        {"Control", 1.0f, false, false, "switch_camera_state_ability", 21, 1},
        {"Control", 1.0f, false, false, "switch_camera_state_ability", 22, 1},
        {"Control", 1.0f, false, false, "switch_camera_state_ability", 23, 1},
        {"Control", 1.0f, false, false, "switch_camera_state_ability", 24, 1},
        {"Control", 1.0f, false, false, "switch_camera_state_ability", 25, 1},
        {"Control", 1.0f, false, false, "switch_camera_state_ability", 26, 1},
        {"Control", 1.0f, false, false, "switch_camera_state_ability", 21, 2},
        {"Control", 1.0f, false, false, "switch_camera_state_ability", 22, 2},
        {"Control", 1.0f, false, false, "switch_camera_state_ability", 23, 2},
        {"Control", 1.0f, false, false, "switch_camera_state_ability", 24, 2},
        {"Control", 1.0f, false, false, "switch_camera_state_ability", 25, 2},
        {"Control", 1.0f, false, false, "switch_camera_state_ability", 26, 2},
        {"Control", 1.0f, false, false, "switch_camera_state_ability", 21, 3},
        {"Control", 1.0f, false, false, "switch_camera_state_ability", 22, 3},
        {"Control", 1.0f, false, false, "switch_camera_state_ability", 23, 3},
        {"Control", 1.0f, false, false, "switch_camera_state_ability", 24, 3},
        {"Control", 1.0f, false, false, "switch_camera_state_ability", 25, 3},
        {"Control", 1.0f, false, false, "switch_camera_state_ability", 26, 3},

        // Command actions (21.12.2026), executed by the rule decider instead of simulated keys:
        // 54 = attack (the team's attack rules, now), 55 = defend / regroup at the base.
        // Models trained before have 54 outputs and simply never pick them (ModelOutputCount).
        {"Control", 1.0f, false, false, "command_attack", 0},
        {"Control", 1.0f, false, false, "command_defend", 0}
    };
}

int32 UInferenceComponent::ChooseAction(const TArray<float>& GameState)
{
    // --- Basic Checks ---
    if (!ModelInstance.IsValid())
    {
        return 0;
    }

    if (GameState.Num() != GetStateSize())
    {
        return 0;
    }

    // --- Prepare Input Tensor ---
    // The input tensor shape is [1, GetStateSize()] (batch_size = 1)
    FTensorShape InputShape = FTensorShape::Make({1, static_cast<uint32>(GetStateSize())});
    
    TArray<FTensorBindingCPU> InputBindings;
    InputBindings.Emplace();
    InputBindings[0].Data = const_cast<float*>(GameState.GetData());
    InputBindings[0].SizeInBytes = GameState.Num() * sizeof(float); // Provide pointer and size in bytes

    // --- Prepare Output Tensor ---
    TArray<float> QValues;
    QValues.SetNumZeroed(ModelOutputCount > 0 ? ModelOutputCount : ActionSpace.Num()); // The size of your ACTION_SPACE

    TArray<FTensorBindingCPU> OutputBindings;
    OutputBindings.Emplace();
    OutputBindings[0].Data = QValues.GetData();
    OutputBindings[0].SizeInBytes = QValues.Num() * sizeof(float); // Provide pointer and size in bytes

    
    // --- Run Inference ---
    if (ModelInstance->RunSync(InputBindings, OutputBindings) != EResultStatus::Ok)
    {
        UE_LOG(LogRTSAI, Error, TEXT("InferenceComponent: Model execution failed!"));
        return 0;
    }
    
    // --- Process Output (Argmax) ---
    // The QValues array has now been filled by the model
    int32 BestActionIndex = 0;
    float MaxQValue = -FLT_MAX; // Use the smallest possible float for correct comparison

    if (QValues.Num() > 0)
    {
        MaxQValue = QValues[0];
        for (int32 i = 1; i < QValues.Num(); ++i)
        {
            if (QValues[i] > MaxQValue)
            {
                MaxQValue = QValues[i];
                BestActionIndex = i;
            }
        }
    }
   
    
    return BestActionIndex;
}


bool UInferenceComponent::IsActionPossible(int32 ActionIndex) const
{
    const ARLAgent* AgentForGroup = Cast<ARLAgent>(GetOwner());
    AExtendedControllerBase* PCForGroup = AgentForGroup
        ? Cast<AExtendedControllerBase>(AgentForGroup->GetController()) : nullptr;

    // Attempt 5 (19.09.2026): enforce the teacher's two-beat.
    //
    // Measured over 290,454 rule decisions of the Singularians: if the previous action was a
    // group selection, an ability follows 91.3 % of the time and another group selection 0.0 %.
    // If it was not, an ability follows 0.0 % of the time. So the teacher strictly alternates -
    // select, fire, select, fire.
    //
    // The imitated network falls out of this rhythm: it selects a group only 0.8 % of the time
    // (teacher 15.1 %) and thus practically never reaches the state "group selected".
    // Its 13.4 % ability presses consequently all land in the branch in which the teacher
    // NEVER uses abilities. No way leads back out of that branch, and exactly that is why
    // more epochs, wider networks and entropy bonus had no effect: it is not a capacity
    // but a feedback problem.
    //
    // Only the two cases the teacher plays at EXACTLY 0.0 % are blocked.
    // The 91.3 % stay unforced - the mask removes the impossible, it prescribes
    // nothing. At match start LastChosenActionIndex is -1, so "no group selected" applies: the
    // network has to select first before it may fire. That is the intended entry into the rhythm.
    if (GRLActionMask == 4)
    {
        const bool bPreviousWasGroupSelection = (LastChosenActionIndex >= 0 && LastChosenActionIndex <= 9);
        const bool bIsGroupSelection = (ActionIndex >= 0 && ActionIndex <= 9);
        const bool bIsAbility = (ActionIndex >= 10 && ActionIndex <= 15) || (ActionIndex >= 36 && ActionIndex <= 53);

        if (bPreviousWasGroupSelection && bIsGroupSelection)
        {
            return false;
        }
        if (!bPreviousWasGroupSelection && bIsAbility)
        {
            return false;
        }
        return true;
    }

    // Attempt 4 (02.09.2026): mask empty group selections.
    //
    // Measured over 12 matches each: BC picks an empty group 8.9 % of the time, PPO with
    // KL leash 52.8 %. So PPO drifts into actions that cost nothing and therefore get
    // no counter-pressure from the reward either - exactly the assumption from the plan, now
    // with numbers. The KL leash does not stop it (KL 0.0095 and still -40.3).
    // Actions 0-9 are the group selections, order as in InitializeActionSpace.
    if (GRLActionMask == 3)
    {
        if (ActionIndex < 0 || ActionIndex > 9 || !PCForGroup)
        {
            return true;
        }
        static const int32 KeyCodes[10] = { 18, 9, 10, 1, 21, 22, 23, 24, 25, 26 };
        const int32 Code = KeyCodes[ActionIndex];
        FGameplayTag GroupTag;
        switch (Code)
        {
        case 18: GroupTag = PCForGroup->KeyTagCtrlR; break;
        case  9: GroupTag = PCForGroup->KeyTagCtrlQ; break;
        case 10: GroupTag = PCForGroup->KeyTagCtrlE; break;
        case  1: GroupTag = PCForGroup->KeyTagCtrlW; break;
        case 21: GroupTag = PCForGroup->KeyTagCtrl1; break;
        case 22: GroupTag = PCForGroup->KeyTagCtrl2; break;
        case 23: GroupTag = PCForGroup->KeyTagCtrl3; break;
        case 24: GroupTag = PCForGroup->KeyTagCtrl4; break;
        case 25: GroupTag = PCForGroup->KeyTagCtrl5; break;
        default: GroupTag = PCForGroup->KeyTagCtrl6; break;
        }
        if (!GroupTag.IsValid() || !GetWorld())
        {
            return true; // decide nothing without a tag
        }
        // Same condition as AExtendedControllerBase::SelectUnitsWithTag - otherwise the mask
        // counts something different from what the selection finds later. A first attempt with
        // TActorIterator and HasTag blocked almost EVERY group selection (1 instead of ~700).
        if (!PCForGroup->RTSGameMode || PCForGroup->RTSGameMode->AllUnits.Num() == 0)
        {
            return true; // decide nothing without a unit list
        }
        const FGameplayTagContainer Container(GroupTag);
        for (AActor* A : PCForGroup->RTSGameMode->AllUnits)
        {
            const AUnitBase* U = Cast<AUnitBase>(A);
            if (U && U->CanBeSelected && U->GetUnitState() != UnitData::Dead
                && U->TeamId == PCForGroup->SelectableTeamId
                && U->UnitTags.HasAnyExact(Container))
            {
                return true; // group is occupied
            }
        }
        return false; // Wasted move
    }

    // Only the six ability presses (actions 10-15) need checking here; everything else
    // stays untouched.
    if (ActionIndex < 10 || ActionIndex > 15)
    {
        return true;
    }

    const ARLAgent* Agent = Cast<ARLAgent>(GetOwner());
    if (!Agent)
    {
        return true;
    }
    AExtendedControllerBase* PC = Cast<AExtendedControllerBase>(Agent->GetController());
    if (!PC || PC->SelectedUnits.Num() == 0)
    {
        // Without a selection the press hits nothing anyway - but that is a different case that
        // the reselection handles. Do not intervene here as well.
        return true;
    }

    const EGASAbilityInputID InputID = static_cast<EGASAbilityInputID>(
        static_cast<int32>(EGASAbilityInputID::AbilityOne) + (ActionIndex - 10));

    // The first attempt (20:42) had NO effect: the slot is not empty at all for combat units,
    // it just holds burrow/unburrow instead of a building. The funnel stayed line for line the same.
    // So the mask now only applies where the measured loss occurs: with a
    // selection led by a worker - because only then does the building site drop run.
    // The build marker is the ability's ConstructionCost; burrow/unburrow and upgrades
    // cost nothing there.
    const AUnitBase* First = PC->SelectedUnits.IsValidIndex(0) ? PC->SelectedUnits[0] : nullptr;
    if (!IsValid(First) || !First->IsWorker)
    {
        return true; // no worker path - do not intervene
    }

    for (AUnitBase* Selected : PC->SelectedUnits)
    {
        if (!IsValid(Selected) || !Selected->IsWorker)
        {
            continue;
        }
        TArray<TSubclassOf<UGameplayAbilityBase>> Array =
            PC->GetAbilityArrayForUnit(Selected, PC->AbilityArrayIndex);
        const TSubclassOf<UGameplayAbility> FoundResult = Selected->GetAbilityForInputID(InputID, Array);
        if (!FoundResult)
        {
            continue;
        }
        const UGameplayAbilityBase* CDO = FoundResult->GetDefaultObject<UGameplayAbilityBase>();
        if (!CDO)
        {
            return true; // when in doubt, allow
        }
        const FBuildingCost& K = CDO->ConstructionCost;
        const bool bCostsSomething = (K.PrimaryCost > 0 || K.SecondaryCost > 0 || K.TertiaryCost > 0
            || K.RareCost > 0 || K.EpicCost > 0 || K.LegendaryCost > 0);

        if (GRLActionMask == 2)
        {
            // Attempt 3 (02.09.2026), derived from measurement instead of guessed.
            //
            // Measured over 12 matches in the 0-60 s window: in ALL 125 drops a
            // GA_BuildBuilding_* was active - the assumption of attempts 1 and 2 that the slot holds no
            // building at all was wrong. The build rate depends monotonically on the cost:
            //   LarvalPod 50 -> 92 %,  SynapseCluser 75 -> 92 %,  CarapacePod 50+25 -> 75 %,
            //   TresherRoot 100 -> 58 %, SomaticPool 150 -> 37 %, BroodHive 400 -> 0 (0/12).
            // So Geist=0 is an affordability problem. The rule-based AI reached 41 of 41 in the same
            // window.
            if (!bCostsSomething)
            {
                return true; // not a building - do not intervene
            }
            const AResourceGameMode* RGM =
                GetWorld() ? GetWorld()->GetAuthGameMode<AResourceGameMode>() : nullptr;
            if (!RGM)
            {
                return true; // decide nothing without a GameMode
            }
            if (RGM->CanAffordConstruction(K, PC->SelectableTeamId))
            {
                return true;
            }
            continue; // unaffordable - keep searching, maybe another unit can
        }

        if (bCostsSomething)
        {
            return true; // actually builds something
        }
    }
    return false;
}

int32 UInferenceComponent::SelectActionFromScores(const TArray<float>& Scores)
{
    if (Scores.Num() == 0)
    {
        return 0;
    }

    // Team override before the global value - see FindTemperatureOverride.
    float Temperature = GetSamplingTemperature();
    float ProTeam = 0.f;
    if (FindTemperatureOverride(ResolveOwningTeamId(), ProTeam))
    {
        Temperature = ProTeam;
    }

    if (Temperature <= 0.f)
    {
        // Greedy. Correct for a value network, wrong for a cloned policy: the teacher plays a mixture, and
        // always taking its most likely key collapses the agent onto that key. Measured on the Xeno model,
        // greedy emitted "select workers" 13650 times and "use ability 1" 39 times where the teacher used
        // them 15385 and 3387 times - an agent that selects endlessly and never builds.
        int32 Best = INDEX_NONE;
        for (int32 i = 0; i < Scores.Num(); ++i)
        {
            if (GRLActionMask != 0 && !IsActionPossible(i))
            {
                continue;
            }
            if (Best == INDEX_NONE || Scores[i] > Scores[Best])
            {
                Best = i;
            }
        }
        if (Best == INDEX_NONE)
        {
            // Masking everything would be worse than no mask at all.
            Best = 0;
            for (int32 i = 1; i < Scores.Num(); ++i)
            {
                if (Scores[i] > Scores[Best]) { Best = i; }
            }
        }
        return Best;
    }

    // Sample from the softmax so the action mix matches what the network was taught. Subtract the max
    // before exponentiating - the raw scores are unbounded logits and would overflow.
    float MaxScore = Scores[0];
    for (int32 i = 1; i < Scores.Num(); ++i)
    {
        MaxScore = FMath::Max(MaxScore, Scores[i]);
    }

    TArray<float> Weights;
    Weights.SetNumUninitialized(Scores.Num());
    float Total = 0.f;
    for (int32 i = 0; i < Scores.Num(); ++i)
    {
        Weights[i] = FMath::Exp((Scores[i] - MaxScore) / Temperature);
        if (GRLActionMask != 0 && !IsActionPossible(i))
        {
            Weights[i] = 0.f;
        }
        Total += Weights[i];
    }

    if (Total <= 0.f || !FMath::IsFinite(Total))
    {
        // The mask removed everything: keep sampling unmasked instead of forcing action 0.
        Total = 0.f;
        for (int32 i = 0; i < Scores.Num(); ++i)
        {
            Weights[i] = FMath::Exp((Scores[i] - MaxScore) / Temperature);
            Total += Weights[i];
        }
        if (Total <= 0.f || !FMath::IsFinite(Total))
        {
            return 0;
        }
    }

    float Roll = FMath::FRandRange(0.f, Total);
    for (int32 i = 0; i < Weights.Num(); ++i)
    {
        Roll -= Weights[i];
        if (Roll <= 0.f)
        {
            return i;
        }
    }
    return Weights.Num() - 1;
}

FString UInferenceComponent::GetActionFromRLModel(const FGameStateData& GameState)
{
    // Feed back what this agent did last step. The training data is recorded the same way, and without it
    // the model cannot tell "nothing selected yet" from "workers selected, now press the ability".
    FGameStateData StateWithHistory = GameState;
    StateWithHistory.LastActionIndex = LastChosenActionIndex;
    // Command 54 (attack) needs the tag counts of this decision.
    LastDecisionState = GameState;

    // Convert the input struct to the flat TArray<float> the model needs
    const TArray<float> GameStateArray = ConvertStateToArray(StateWithHistory);

    // --- Basic Checks ---
    if (!ModelInstance.IsValid())
    {
        return TEXT("{}");
    }

    // This check is still useful to ensure the conversion function is correct
    if (GameStateArray.Num() != GetStateSize())
    {
        UE_LOG(LogRTSAI, Error, TEXT("InferenceComponent: Converted GameState size is incorrect. Expected %d, got %d."), GetStateSize(), GameStateArray.Num());
        return TEXT("{}");
    }

    // --- Prepare Input & Output Tensors ---
    TArray<UE::NNE::FTensorBindingCPU> InputBindings;
    InputBindings.Emplace();
    // Use the converted GameStateArray here
    InputBindings[0].Data = const_cast<float*>(GameStateArray.GetData()); 
    InputBindings[0].SizeInBytes = GameStateArray.Num() * sizeof(float);

    TArray<float> QValues;
    QValues.SetNumZeroed(ModelOutputCount > 0 ? ModelOutputCount : ActionSpace.Num());

    TArray<UE::NNE::FTensorBindingCPU> OutputBindings;
    OutputBindings.Emplace();
    OutputBindings[0].Data = QValues.GetData();
    OutputBindings[0].SizeInBytes = QValues.Num() * sizeof(float);

    // --- Run Inference ---
    if (ModelInstance->RunSync(InputBindings, OutputBindings) != UE::NNE::EResultStatus::Ok)
    {
        UE_LOG(LogRTSAI, Error, TEXT("InferenceComponent: Model execution failed!"));
        return TEXT("{}");
    }
    
    const int32 BestActionIndex = SelectActionFromScores(QValues);

    LastChosenActionIndex = BestActionIndex;

    // DIAGNOSTIC (stays until called off): see ActionCounter in the header.
    if (ActionCounter.Num() < ActionSpace.Num())
    {
        ActionCounter.SetNumZeroed(ActionSpace.Num());
    }
    if (ActionCounter.IsValidIndex(BestActionIndex))
    {
        ++ActionCounter[BestActionIndex];
        ++ActionsSinceReport;
    }
    if (const UWorld* WorldPtr = GetWorld())
    {
        const double NowSeconds = WorldPtr->GetTimeSeconds();
        if (ActionsSinceReport > 0 && (NowSeconds - LastActionReport) >= 60.0)
        {
            LastActionReport = NowSeconds;
            ReportsActionDistribution();
        }
    }

    // --- Return the chosen action as a JSON string ---
    return GetActionAsJSON(BestActionIndex);
}

void UInferenceComponent::ReportsActionDistribution()
{
    // Only the occupied entries, descending - one line per minute of game time is enough to see
    // how the network spreads its decisions.
    TArray<TPair<int32, int32>> Sorted;
    for (int32 i = 0; i < ActionCounter.Num(); ++i)
    {
        if (ActionCounter[i] > 0)
        {
            Sorted.Add(TPair<int32, int32>(i, ActionCounter[i]));
        }
    }
    Sorted.Sort([](const TPair<int32, int32>& A, const TPair<int32, int32>& B)
    {
        return A.Value > B.Value;
    });

    FString TableRow;
    for (int32 i = 0; i < Sorted.Num() && i < 10; ++i)
    {
        const int32 Index = Sorted[i].Key;
        FString Name = TEXT("?");
        if (ActionSpace.IsValidIndex(Index))
        {
            Name = FString::Printf(TEXT("%s%d"), *ActionSpace[Index].Action, ActionSpace[Index].CameraState);
        }
        TableRow += FString::Printf(TEXT("%d:%s=%d "), Index, *Name, Sorted[i].Value);
    }

    UE_LOG(LogRTSAI, Warning, TEXT("[NetzAktion] Team=%d seit letztem Bericht=%d, haeufigste: %s"),
        ResolveOwningTeamId(), ActionsSinceReport, *TableRow);

    ActionsSinceReport = 0;
}

FString UInferenceComponent::ChooseJsonAction(const FGameStateData& GameState)
{
    const EBrainMode ActiveMode = GetEffectiveBrainMode();

    if (ActiveMode == EBrainMode::RL_Model)
    {
        // Cheap no-op once resolved; covers possession not being complete on the first decisions.
        EnsureModelInitialised();

        // --- 1. Use the RL Brain ---
        return GetActionFromRLModel(GameState);
    }
    
    if (ActiveMode == EBrainMode::Behavior_Tree)
    {
        if (!BlackboardComp || !BehaviorTreeComp)
        {
            return TEXT("{}");
        }

        // --- 2. Use the BT Brain ---
        // A. Update the Blackboard with the latest game state
        UpdateBlackboard(GameState);

        // B. Clear the old action from the Blackboard
        BlackboardComp->SetValueAsString(TEXT("SelectedActionJSON"), TEXT(""));

        // C. Tick the Behavior Tree (using 0.1f from ARLAgent's timer)
        BehaviorTreeComp->TickComponent(0.1f, ELevelTick::LEVELTICK_All, nullptr);

        // D. Get the action chosen by the BT task
        const FString ChosenAction = BlackboardComp->GetValueAsString(TEXT("SelectedActionJSON"));

        if (!ChosenAction.IsEmpty())
        {
            return ChosenAction;
        }

        // Failsafe: if BT doesn't pick an action, do nothing
        return TEXT("{}"); 
    }

    return TEXT("{}");
}

void UInferenceComponent::InitializeBehaviorTree(AController* OwnerController)
{
    if (BrainMode != EBrainMode::Behavior_Tree)
    {
        return;
    }
    if (!StrategyBehaviorTree)
    {
        return;
    }
    if (!OwnerController)
    {
        return;
    }

    // Preferred: if the owner is an AIController, use the standard helpers. They will create
    // UBlackboardComponent and UBehaviorTreeComponent for you and wire everything correctly.
    if (AAIController* AI = Cast<AAIController>(OwnerController))
    {
        UBlackboardComponent* OutBB = nullptr;
        if (AI->UseBlackboard(StrategyBehaviorTree->BlackboardAsset, OutBB))
        {
            BlackboardComp = OutBB;

            const bool bStarted = AI->RunBehaviorTree(StrategyBehaviorTree);
            if (!bStarted)
            {
                UE_LOG(LogRTSAI, Error, TEXT("InferenceComponent: RunBehaviorTree failed for '%s'"), *StrategyBehaviorTree->GetName());
            }

            BehaviorTreeComp = Cast<UBehaviorTreeComponent>(AI->GetBrainComponent());
            return;
        }
        else
        {
            UE_LOG(LogRTSAI, Error, TEXT("InferenceComponent: UseBlackboard failed. Check BT's Blackboard asset on '%s'."), *StrategyBehaviorTree->GetName());
        }
    }

    // Fallback (non-AIController owner): create and register components manually.
    // Note: This path is less common; prefer owning the BT via an AAIController.
    if (bRequireAIControllerForBT)
    {
        return;
    }

    BlackboardComp = NewObject<UBlackboardComponent>(OwnerController, TEXT("BlackboardComp"));
    if (BlackboardComp)
    {
        BlackboardComp->RegisterComponent();
        BlackboardComp->InitializeBlackboard(*StrategyBehaviorTree->BlackboardAsset);
    }

    BehaviorTreeComp = NewObject<UBehaviorTreeComponent>(OwnerController, TEXT("BehaviorTreeComp"));
    if (BehaviorTreeComp)
    {
        BehaviorTreeComp->RegisterComponent();
        BehaviorTreeComp->StartTree(*StrategyBehaviorTree);
    }

}

void UInferenceComponent::UpdateBlackboard(const FGameStateData& GameState)
{
    if (!BlackboardComp) return;

    // Map all your GameState data to Blackboard keys.
    // The BT will use these keys to make decisions.
    BlackboardComp->SetValueAsInt(TEXT("MyUnitCount"), GameState.MyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("EnemyUnitCount"), GameState.EnemyUnitCount);
    BlackboardComp->SetValueAsFloat(TEXT("MyTotalHealth"), GameState.MyTotalHealth);
    BlackboardComp->SetValueAsFloat(TEXT("EnemyTotalHealth"), GameState.EnemyTotalHealth);
    
    BlackboardComp->SetValueAsFloat(TEXT("PrimaryResource"), GameState.PrimaryResource);
    BlackboardComp->SetValueAsFloat(TEXT("SecondaryResource"), GameState.SecondaryResource);
    BlackboardComp->SetValueAsFloat(TEXT("TertiaryResource"), GameState.TertiaryResource);
    BlackboardComp->SetValueAsFloat(TEXT("RareResource"), GameState.RareResource);
    BlackboardComp->SetValueAsFloat(TEXT("EpicResource"), GameState.EpicResource);
    BlackboardComp->SetValueAsFloat(TEXT("LegendaryResource"), GameState.LegendaryResource);

    BlackboardComp->SetValueAsVector(TEXT("AgentPosition"), GameState.AgentPosition);
    BlackboardComp->SetValueAsVector(TEXT("AverageFriendlyPosition"), GameState.AverageFriendlyPosition);
    BlackboardComp->SetValueAsVector(TEXT("AverageEnemyPosition"), GameState.AverageEnemyPosition);

    // Per-tag counts: Alt1..Alt6
    BlackboardComp->SetValueAsInt(TEXT("Alt1TagFriendlyUnitCount"), GameState.Alt1TagFriendlyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("Alt1TagEnemyUnitCount"), GameState.Alt1TagEnemyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("Alt2TagFriendlyUnitCount"), GameState.Alt2TagFriendlyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("Alt2TagEnemyUnitCount"), GameState.Alt2TagEnemyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("Alt3TagFriendlyUnitCount"), GameState.Alt3TagFriendlyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("Alt3TagEnemyUnitCount"), GameState.Alt3TagEnemyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("Alt4TagFriendlyUnitCount"), GameState.Alt4TagFriendlyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("Alt4TagEnemyUnitCount"), GameState.Alt4TagEnemyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("Alt5TagFriendlyUnitCount"), GameState.Alt5TagFriendlyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("Alt5TagEnemyUnitCount"), GameState.Alt5TagEnemyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("Alt6TagFriendlyUnitCount"), GameState.Alt6TagFriendlyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("Alt6TagEnemyUnitCount"), GameState.Alt6TagEnemyUnitCount);

    // Ctrl1..Ctrl6
    BlackboardComp->SetValueAsInt(TEXT("Ctrl1TagFriendlyUnitCount"), GameState.Ctrl1TagFriendlyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("Ctrl1TagEnemyUnitCount"), GameState.Ctrl1TagEnemyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("Ctrl2TagFriendlyUnitCount"), GameState.Ctrl2TagFriendlyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("Ctrl2TagEnemyUnitCount"), GameState.Ctrl2TagEnemyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("Ctrl3TagFriendlyUnitCount"), GameState.Ctrl3TagFriendlyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("Ctrl3TagEnemyUnitCount"), GameState.Ctrl3TagEnemyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("Ctrl4TagFriendlyUnitCount"), GameState.Ctrl4TagFriendlyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("Ctrl4TagEnemyUnitCount"), GameState.Ctrl4TagEnemyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("Ctrl5TagFriendlyUnitCount"), GameState.Ctrl5TagFriendlyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("Ctrl5TagEnemyUnitCount"), GameState.Ctrl5TagEnemyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("Ctrl6TagFriendlyUnitCount"), GameState.Ctrl6TagFriendlyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("Ctrl6TagEnemyUnitCount"), GameState.Ctrl6TagEnemyUnitCount);

    // Ctrl Q/W/E/R
    BlackboardComp->SetValueAsInt(TEXT("CtrlQTagFriendlyUnitCount"), GameState.CtrlQTagFriendlyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("CtrlQTagEnemyUnitCount"), GameState.CtrlQTagEnemyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("CtrlWTagFriendlyUnitCount"), GameState.CtrlWTagFriendlyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("CtrlWTagEnemyUnitCount"), GameState.CtrlWTagEnemyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("CtrlETagFriendlyUnitCount"), GameState.CtrlETagFriendlyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("CtrlETagEnemyUnitCount"), GameState.CtrlETagEnemyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("CtrlRTagFriendlyUnitCount"), GameState.CtrlRTagFriendlyUnitCount);
    BlackboardComp->SetValueAsInt(TEXT("CtrlRTagEnemyUnitCount"), GameState.CtrlRTagEnemyUnitCount);

    // NOTE: You should add GameTime to your FGameStateData struct and update it here
    // BlackboardComp->SetValueAsFloat(TEXT("GameTime"), GameState.GameTime);
}



void UInferenceComponent::PushBlackboardFromGameState(const FGameStateData& GameState)
{
    // External entry point to push Blackboard values without ticking the BT.
    // Useful for controller-driven BT where we only want to mirror state.
    if (BrainMode != EBrainMode::Behavior_Tree)
    {
        return;
    }

    if (!BlackboardComp)
    {
        return;
    }

    UpdateBlackboard(GameState);
}
