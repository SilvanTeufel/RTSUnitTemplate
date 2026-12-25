// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Animations/UnitAnimationProcessor.h"
#include "Core/RTSLog.h"
#include "MassCommonFragments.h"
#include "MassActorSubsystem.h"
#include "MassExecutionContext.h"
#include "Mass/UnitMassTag.h"
#include "Mass/MassUnitVisualFragments.h"
#include "Characters/Unit/UnitBase.h"
#include "Animations/UnitBaseAnimInstance.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Characters/Unit/MassUnitBase.h"
#include "MassMovementFragments.h"   // FMassVelocityFragment - diagnostic: wanted vs. actual speed
#include "Controller/PlayerController/ControllerBase.h"  // Player selection for [StandDiag]
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"

// All ISM animation custom data lives in indices 1..12 (see the *CustomDataIndex members in
// UnitAnimationProcessor.h), so every animated ISM needs at least this many custom-data floats.
// The ISM is pre-sized ONCE at creation (UUnitVisualManager::GetOrCreateISM /
// UUnitVisualManager::AssignUnitVisual / the AMassUnitBase constructor) and is NEVER resized here:
// on a pooled/shared ISM, SetNumCustomDataFloats reallocates and zero-fills the custom data of
// EVERY instance, which would wipe other units' animation state mid-play.
// NOTE: the three creation sites size to 14 floats — indices 1..12 animation + index 13 corpse-dissolve
// (UUnitVisualManager::SetUnitDissolve). This constant is only the animation MINIMUM (the guard below is
// >=), so it stays 13; if you change any *CustomDataIndex value, update this constant and those sites.
static constexpr int32 RequiredCustomDataFloats = 13;

// Must match the TimeMultiplier in Mat_Master_Skin_VAT: the material uses it to
// convert frames into seconds. If the number is changed there, it has to be updated here.
static constexpr float VATFrameRate = 30.0f;

// Returns the row matching State; if none exists, falls back to the Idle row; nullptr if neither is
// present. This guarantees an entity entering a state with no table row still receives valid custom
// data instead of keeping stale/zero values (which freezes the vertex animation).
static const FISMAnimationData* FindISMRowForStateOrIdle(UDataTable* Table, TEnumAsByte<UnitData::EState> State,
    bool* bOutIdleFallback = nullptr)
{
    if (bOutIdleFallback)
    {
        *bOutIdleFallback = false;
    }
    if (!Table)
    {
        return nullptr;
    }

    const FISMAnimationData* ExactMatch = nullptr;
    const FISMAnimationData* IdleMatch = nullptr;
    for (const TPair<FName, uint8*>& It : Table->GetRowMap())
    {
        if (const FISMAnimationData* Row = reinterpret_cast<const FISMAnimationData*>(It.Value))
        {
            // Step rows (Left/Right/Backward) are only chosen through RTSResolveISMRow.
            if (Row->MoveDirection != EISMAnimDirection::Forward)
            {
                continue;
            }
            if (Row->AnimState == State)
            {
                ExactMatch = Row;
                break;
            }
            if (Row->AnimState == UnitData::Idle)
            {
                IdleMatch = Row;
            }
        }
    }

    if (!ExactMatch && IdleMatch && bOutIdleFallback)
    {
        // Falling back to Idle is the reason why a unit is suddenly standing in the idle
        // pose again although it is dead or doing something else: there is no row for its
        // state, so the idle row applies. Without this message you only see the
        // result and have to guess the cause.
        *bOutIdleFallback = true;
    }

    return ExactMatch ? ExactMatch : IdleMatch;
}

// Row for State played in Direction: the step row (MoveDirection == Direction) if the table has one,
// otherwise the ordinary row of the state. A pushed unit without side-step clips shows its run clip.
static const FISMAnimationData* RTSResolveISMRow(UDataTable* Table, TEnumAsByte<UnitData::EState> State, uint8 Direction,
    bool* bOutIdleFallback = nullptr)
{
    if (Table && Direction != static_cast<uint8>(EISMAnimDirection::Forward))
    {
        for (const TPair<FName, uint8*>& It : Table->GetRowMap())
        {
            const FISMAnimationData* Row = reinterpret_cast<const FISMAnimationData*>(It.Value);
            if (Row && Row->AnimState == State && static_cast<uint8>(Row->MoveDirection) == Direction)
            {
                if (bOutIdleFallback)
                {
                    *bOutIdleFallback = false;
                }
                return Row;
            }
        }
    }
    return FindISMRowForStateOrIdle(Table, State, bOutIdleFallback);
}

// Skeletal counterpart of FindISMRowForStateOrIdle above: exact row, else the Idle row, else nullptr.
// The skeletal path used to inline a plain search loop and write NOTHING when no row matched, while
// still latching LastProcessedState to the new state. The blend points therefore kept the PREVIOUS
// state's values and were never retried, so the unit went on playing the old animation - a unit that
// left Run for a state with no row (Rooted and ContinousAttack have no row in either shipped
// DT_UnitAnimData) kept running on the spot. The ISM path has carried this fallback and the comment
// explaining why since it was written; the skeletal path was simply missed.
static const FUnitAnimData* FindAnimRowForStateOrIdle(UDataTable* Table, TEnumAsByte<UnitData::EState> State, bool& bOutUsedFallback)
{
    bOutUsedFallback = false;
    if (!Table)
    {
        return nullptr;
    }

    const FUnitAnimData* ExactMatch = nullptr;
    const FUnitAnimData* IdleMatch = nullptr;
    for (const TPair<FName, uint8*>& It : Table->GetRowMap())
    {
        if (const FUnitAnimData* Row = reinterpret_cast<const FUnitAnimData*>(It.Value))
        {
            if (Row->AnimState == State)
            {
                ExactMatch = Row;
                break;
            }
            if (Row->AnimState == UnitData::Idle)
            {
                IdleMatch = Row;
            }
        }
    }

    bOutUsedFallback = (ExactMatch == nullptr && IdleMatch != nullptr);
    return ExactMatch ? ExactMatch : IdleMatch;
}

// Diagnostics only for the currently SELECTED unit.
//
// Twenty units stand together at the waypoint; in the log they can only be told apart by
// name, and it does not show which of them the user actually SEES walking.
// With this switch he selects the affected unit in game, and only that one writes -
// but with all intermediate values of the standstill watchdog.
static TAutoConsoleVariable<int32> CVarRTS_StatusDiagSelectionOnly(
    TEXT("RTS.StandDiagNurAuswahl"), 1,
    TEXT("[StandDiag] nur fuer die im Spiel ausgewaehlte Einheit schreiben. 0 = alle Einheiten."),
    ECVF_Default);

static TAutoConsoleVariable<int32> CVarRTS_StandDiag(
    TEXT("RTS.StandDiag"), 0,
    TEXT("[StandDiag] ueberhaupt schreiben. 0 = aus (Vorgabe seit 18.09.2026 - die Diagnose der ")
    TEXT("Laufanimationsarbeit lief seitdem dauerhaft mit). 1 schaltet sie wieder ein."),
    ECVF_Default);

static TAutoConsoleVariable<int32> CVarRTS_AnimStopResetsGlide(
    TEXT("RTS.AnimStopResetsGlide"), 1,
    TEXT("1 = entering Idle from a movement state clears the 'visibly moving' memory of the stand watch, ")
    TEXT("so the idle pose follows a stop (Hold Position) at once. 0 = old behaviour."),
    ECVF_Default);

static TAutoConsoleVariable<int32> CVarRTS_HoldAnimDiag(
    TEXT("RTS.HoldAnimDiag"), 0,
    TEXT("[HoldAnimDiag] for the selected unit: logs every change of real state, shown state and hold flag."),
    ECVF_Default);

static TAutoConsoleVariable<int32> CVarRTS_AnimSpeedCoupling(
    TEXT("RTS.AnimSpeedCoupling"), 1,
    TEXT("1 = vertex-animated locomotion clips with NoSlideSpeed > 0 play at ground speed / (NoSlideSpeed * mesh scale) ")
    TEXT("(feet do not slide). 0 = the fixed PlayRate of the table row."),
    ECVF_Default);

static TAutoConsoleVariable<float> CVarRTS_AnimSpeedCouplingMin(
    TEXT("RTS.AnimSpeedCouplingMin"), 0.35f,
    TEXT("Lowest play rate of a speed-coupled clip (a unit creeping in its run state)."),
    ECVF_Default);

static TAutoConsoleVariable<float> CVarRTS_AnimSpeedCouplingMax(
    TEXT("RTS.AnimSpeedCouplingMax"), 8.0f,
    TEXT("Highest play rate of a speed-coupled clip."),
    ECVF_Default);

static TAutoConsoleVariable<float> CVarRTS_AnimSpeedCouplingMaxHz(
    TEXT("RTS.AnimSpeedCouplingMaxHz"), 4.5f,
    TEXT("Highest step frequency (clip cycles per second) of a speed-coupled clip. Many creature walk cycles take tiny ")
    TEXT("steps - sliding-free they would need 15-30x speed and flicker. 0 = no limit."),
    ECVF_Default);

static TAutoConsoleVariable<float> CVarRTS_AnimSpeedCouplingStep(
    TEXT("RTS.AnimSpeedCouplingStep"), 0.06f,
    TEXT("Relative change of the coupled play rate before the instance data is rewritten (fewer render updates)."),
    ECVF_Default);

static TAutoConsoleVariable<int32> CVarRTS_PushStep(
    TEXT("RTS.PushStep"), 1,
    TEXT("1 = a standing unit (Idle, PatrolIdle, Pause, Attack) that is pushed shows its locomotion clip - the ")
    TEXT("Left/Right/Backward step row of its table when pushed that way. 0 = it slides in its standing pose."),
    ECVF_Default);

static TAutoConsoleVariable<int32> CVarRTS_PushStepDiag(
    TEXT("RTS.PushStepDiag"), 0,
    TEXT("[PushStep] for the selected unit (or all with 2): start/end of a push step, net speed and direction."),
    ECVF_Default);

static TAutoConsoleVariable<int32> CVarRTS_AnimSpeedDiag(
    TEXT("RTS.AnimSpeedDiag"), 0,
    TEXT("[AnimSpeed] for the selected unit: speed, mesh scale and coupled play rate whenever the rate is rewritten."),
    ECVF_Default);

// Play rate of a speed-coupled clip, or the row's fixed rate.
static float RTSCoupledPlayRate(const FISMAnimationData& Row, float GroundSpeed, float MeshScale)
{
    if (Row.NoSlideSpeed <= KINDA_SMALL_NUMBER || GroundSpeed < 0.f || CVarRTS_AnimSpeedCoupling.GetValueOnAnyThread() == 0)
    {
        return Row.PlayRate;
    }
    const float Reference = Row.NoSlideSpeed * FMath::Max(MeshScale, 0.01f);
    float MaxRate = CVarRTS_AnimSpeedCouplingMax.GetValueOnAnyThread();
    const float MaxHz = CVarRTS_AnimSpeedCouplingMaxHz.GetValueOnAnyThread();
    const float Frames = Row.EndFrame - Row.StartFrame;
    if (MaxHz > 0.f && Frames > 1.f)
    {
        // One cycle lasts Frames / (fps * rate) seconds.
        MaxRate = FMath::Min(MaxRate, MaxHz * Frames / VATFrameRate);
    }
    const float MinRate = FMath::Min(CVarRTS_AnimSpeedCouplingMin.GetValueOnAnyThread(), MaxRate);
    return FMath::Clamp(GroundSpeed / Reference, MinRate, MaxRate);
}

// Visual size of the unit's mesh: the Blueprint offset of its ISM times the actor scale. Not the instance
// transform - fog of war hides instances by scaling them to zero.
static float RTSVisualMeshScale(const FMassUnitVisualFragment& Visual, const AActor* Actor)
{
    const float OffsetScale = Visual.VisualInstances.Num() > 0
        ? Visual.VisualInstances[0].BaseOffset.GetScale3D().GetAbsMax() : 1.f;
    const float ActorScale = Actor ? Actor->GetActorScale3D().GetAbsMax() : 1.f;
    return FMath::Max(OffsetScale * ActorScale, 0.01f);
}

static bool IsMovementStateForStopReset(uint8 State)
{
    return State == UnitData::Run
        || State == UnitData::Chase
        || State == UnitData::Patrol
        || State == UnitData::PatrolRandom
        || State == UnitData::GoToBase
        || State == UnitData::GoToBuild
        || State == UnitData::GoToResourceExtraction;
}

bool RTSDiagIsSelected(const AActor* ActorRef)
{
    if (!ActorRef) { return false; }
    const UWorld* WorldPtr = ActorRef->GetWorld();
    if (!WorldPtr) { return false; }
    for (FConstPlayerControllerIterator It = WorldPtr->GetPlayerControllerIterator(); It; ++It)
    {
        const AControllerBase* Control = Cast<AControllerBase>(It->Get());
        if (Control && Control->SelectedUnits.Contains(ActorRef))
        {
            return true;
        }
    }
    return false;
}


UUnitAnimationProcessor::UUnitAnimationProcessor()
{
    bRequiresGameThreadExecution = true;
    ExecutionOrder.ExecuteAfter.Add(UE::Mass::ProcessorGroupNames::Representation);
    ExecutionFlags = (int32)EProcessorExecutionFlags::All;
}

void UUnitAnimationProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
    EntityQuery.Initialize(EntityManager);
    EntityQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadWrite);
    EntityQuery.AddRequirement<FMassAIStateFragment>(EMassFragmentAccess::ReadOnly);
    EntityQuery.AddRequirement<FMassUnitVisualFragment>(EMassFragmentAccess::ReadOnly);
    EntityQuery.AddRequirement<FMassCombatStatsFragment>(EMassFragmentAccess::ReadOnly);
    EntityQuery.AddRequirement<FUnitAnimationFragment>(EMassFragmentAccess::ReadWrite);

    // Diagnostic only, therefore Optional: a missing fragment must never filter an entity out of
    // the animation update itself.
    EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
    EntityQuery.AddRequirement<FMassVelocityFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
    // Only for start-up: a new move command resets the standstill measurement.
    EntityQuery.AddRequirement<FMassClientPredictionFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);

    // Gate on the dedicated StopAnimation tag (mirrors StopMovement except for CanAnimate opt-ins),
    // NOT StopMovement itself — this is what lets a stationary building with CanAnimate=true animate.
    EntityQuery.AddTagRequirement<FMassStateStopAnimationTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateFrozenTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassIsEffectAreaTag>(EMassFragmentPresence::None);

    EntityQuery.RegisterWithProcessor(*this);
}

void UUnitAnimationProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
    const float CurrentWorldTime = Context.GetWorld()->GetTimeSeconds();

    EntityQuery.ForEachEntityChunk(Context, [this, &EntityManager, &Context, CurrentWorldTime](FMassExecutionContext& ChunkContext)
    {
        const TArrayView<FMassActorFragment> ActorList = ChunkContext.GetMutableFragmentView<FMassActorFragment>();
        const TConstArrayView<FMassAIStateFragment> StateList = ChunkContext.GetFragmentView<FMassAIStateFragment>();
        const TConstArrayView<FMassUnitVisualFragment> VisualList = ChunkContext.GetFragmentView<FMassUnitVisualFragment>();
        const TConstArrayView<FMassCombatStatsFragment> StatsList = ChunkContext.GetFragmentView<FMassCombatStatsFragment>();
        const TArrayView<FUnitAnimationFragment> AnimList = ChunkContext.GetMutableFragmentView<FUnitAnimationFragment>();
        const FTransformFragment* TransformList = ChunkContext.GetFragmentView<FTransformFragment>().GetData();
        const FMassVelocityFragment* VelocityList = ChunkContext.GetFragmentView<FMassVelocityFragment>().GetData();
        const FMassClientPredictionFragment* PredictionList = ChunkContext.GetFragmentView<FMassClientPredictionFragment>().GetData();
        const float ChunkDeltaTime = ChunkContext.GetDeltaTimeSeconds();

        for (int32 i = 0; i < ChunkContext.GetNumEntities(); ++i)
        {
            const FMassUnitVisualFragment& VisualFrag = VisualList[i];
            FUnitAnimationFragment& AnimFrag = AnimList[i];
            const FMassCombatStatsFragment& Stats = StatsList[i];

            // Must live outside the UnitBase block: the blend of the blend points
            // further below is in a different scope and needs the result.
            bool bStandsStill = false;
            // Detected only via the net distance - the old per-frame measure would have taken this
            // unit for walking. Counted further below.
            bool bNetOnly = false;

            if (AUnitBase* UnitBase = Cast<AUnitBase>(ActorList[i].GetMutable()))
            {
                UpdateUnitAnimationTarget(UnitBase, VisualFrag, AnimFrag, Stats, TransformList, VelocityList, PredictionList,
                	ChunkDeltaTime, CurrentWorldTime, ChunkContext, i, bStandsStill, bNetOnly);
            }

            // 2. Interpolate Current Values
            const float DeltaTime = Context.GetDeltaTimeSeconds();

            if (DoesEntityHaveTag(EntityManager, ChunkContext.GetEntity(i), FMassStateContinuousAttackTag::StaticStruct()))
            {
                const FMassAIStateFragment& StateFrag = StateList[i];
                float Duration = Stats.ContinuousAttackDuration;
                if (Duration > 0.f)
                {
                    float SpeedMultiplier = 1.0f;
                    float StartDelayMultiplier = 1.0f;
                    float CycleRatio = 0.8f;

                    if (AUnitBase* UnitBase = Cast<AUnitBase>(ActorList[i].GetMutable()))
                    {
                        if (UUnitBaseAnimInstance* AnimInst = Cast<UUnitBaseAnimInstance>(UnitBase->GetMesh()->GetAnimInstance()))
                        {
                            SpeedMultiplier = AnimInst->ContinuousAttackSpeedMultiplier;
                            StartDelayMultiplier = AnimInst->ContinuousAttackStartDelayMultiplier;
                            CycleRatio = AnimInst->ContinuousAttackCycleRatio;
                        }
                    }

                    AnimFrag.PlayRate = (1.0f / (Duration * CycleRatio)) * SpeedMultiplier;
                    
                    float StartDelay = Duration * StartDelayMultiplier;

                    if (StateFrag.StateTimerClient < StartDelay)
                    {
                        AnimFrag.AnimationPosition = 0.f;
                    }
                    else
                    {
                        float CycleTime = FMath::Fmod(StateFrag.StateTimerClient - StartDelay, Duration);
                        if (CycleTime < Duration * CycleRatio)
                        {
                            AnimFrag.AnimationPosition = FMath::Clamp(CycleTime / (Duration * CycleRatio), 0.f, 1.f);
                        }
                        else
                        {
                            AnimFrag.AnimationPosition = 1.f;
                        }
                    }
                }
            }
            else
            {
                AnimFrag.PlayRate = 1.0f;
                AnimFrag.AnimationPosition = 0.f;
            }

            // If the unit stands, there is NO blending; the value is set immediately.
            //
            // Measured on 14.09.2026 on the client:
            //   [AnimUebergabe] V3 Aktor=7 Anzeige=7 Tempo=0.0 | Ziel=(25.0,75.0) Jetzt=(50.1,75.0)
            //   [AnimUebergabe] V7 Aktor=7 Anzeige=7 Tempo=0.0 | Ziel=(25.0,75.0) Jetzt=(50.4,75.0)
            //
            // In BS_Vector (25,75) is Idle_NonCombat and (75,75) is Jog_Fwd. The value 50
            // is therefore exactly the middle - HALF a running pose. That is exactly what "walking in
            // place" looks like, and it is no error in the target values but the way there.
            //
            // At TransitionRate 5 (PatrolIdle/PatrolRandom) the blend needs noticeable
            // time, and it only snaps within Resolution. For a switch from
            // walking to standing that is the wrong choice: a standing unit should look standing
            // on the spot and not wander through half a running pose first. In the
            // other direction (standing -> walking) the blend is kept.
            if (bStandsStill)
            {
                AnimFrag.CurrentBlendPoint_1 = AnimFrag.TargetBlendPoint_1;
                AnimFrag.CurrentBlendPoint_2 = AnimFrag.TargetBlendPoint_2;
            }
            else
            {
                AnimFrag.CurrentBlendPoint_1 = FMath::FInterpTo(AnimFrag.CurrentBlendPoint_1, AnimFrag.TargetBlendPoint_1, DeltaTime, AnimFrag.TransitionRate_1);
                AnimFrag.CurrentBlendPoint_2 = FMath::FInterpTo(AnimFrag.CurrentBlendPoint_2, AnimFrag.TargetBlendPoint_2, DeltaTime, AnimFrag.TransitionRate_2);
            }

            if (FMath::Abs(AnimFrag.CurrentBlendPoint_1 - AnimFrag.TargetBlendPoint_1) <= AnimFrag.Resolution_1)
            {
                AnimFrag.CurrentBlendPoint_1 = AnimFrag.TargetBlendPoint_1;
            }
            if (FMath::Abs(AnimFrag.CurrentBlendPoint_2 - AnimFrag.TargetBlendPoint_2) <= AnimFrag.Resolution_2)
            {
                AnimFrag.CurrentBlendPoint_2 = AnimFrag.TargetBlendPoint_2;
            }

            if (AnimFrag.BlendAlpha < 1.0f)
            {
                AnimFrag.BlendAlpha = FMath::Clamp(AnimFrag.BlendAlpha + (DeltaTime * AnimFrag.TransitionRate_1), 0.0f, 1.0f);

                int32 InstanceIndex = INDEX_NONE;
                UInstancedStaticMeshComponent* TargetISM = nullptr;

                if (VisualFrag.VisualInstances.Num() > 0)
                {
                    InstanceIndex = VisualFrag.VisualInstances[0].InstanceIndex;
                    TargetISM = VisualFrag.VisualInstances[0].TargetISM.Get();
                }

                if (InstanceIndex == INDEX_NONE)
                {
                    if (AMassUnitBase* MassUnit = Cast<AMassUnitBase>(ActorList[i].GetMutable()))
                    {
                        InstanceIndex = MassUnit->InstanceIndex;
                        TargetISM = MassUnit->ISMComponent;
                    }
                }

                if (TargetISM && InstanceIndex != INDEX_NONE)
                {
                    TargetISM->SetCustomDataValue(InstanceIndex, BlendAlphaCustomDataIndex, AnimFrag.BlendAlpha, true);
                }
            }
        }
    });

}

// Execute step (22.12.2026, moved out unchanged): per unit with an actor - pick the wanted animation state / blend
// target from unit state, movement, prediction and replication. Writes bStandsStill / bNetOnly for the blend below.
void UUnitAnimationProcessor::UpdateUnitAnimationTarget(AUnitBase* UnitBase, const FMassUnitVisualFragment& VisualFrag, FUnitAnimationFragment& AnimFrag, const FMassCombatStatsFragment& Stats,
	const FTransformFragment* TransformList, const FMassVelocityFragment* VelocityList, const FMassClientPredictionFragment* PredictionList,
	float ChunkDeltaTime, float CurrentWorldTime, FMassExecutionContext& ChunkContext, int32 i, bool& bStandsStill, bool& bNetOnly)
{
    const TEnumAsByte<UnitData::EState> RealState = UnitBase->GetUnitState();

    // ---- Standing still while a movement state is active ------------------------
    //
    // Run/Chase/PatrolRandom and the GoTo states stay active while a unit does not
    // move: the path search is running, the destination is reached, or the way is
    // blocked. The animation then showed running on the spot.
    //
    // Deliberately decided HERE and not in UUnitBaseAnimInstance, where the same
    // correction already existed: that one only ever ran for units the local camera
    // could see (IsOnViewport) and it only rewrote CharAnimState - the blend points,
    // which is what the ISM and vertex-animation path actually plays, kept the
    // movement row. Doing it at the source covers every representation.
    //
    // Only movement states are listed. Standing still is the correct picture for
    // Attack, Pause, Build, ResourceExtraction, Casting and Idle, so those keep their
    // own row and are never touched.
    //
    // Measured from the ACTUAL displacement, not from the velocity fragment: the
    // fragment carries what the movement WANTS, which is exactly the value in doubt.
    const bool bMovementState =
            RealState == UnitData::Run
         || RealState == UnitData::Chase
         || RealState == UnitData::Patrol
         || RealState == UnitData::PatrolRandom
         || RealState == UnitData::GoToBase
         || RealState == UnitData::GoToBuild
         || RealState == UnitData::GoToResourceExtraction;

    bool bStandingStill = false;
    bool bGlides = false;
    bool bPushStep = false;
    uint8 ShownDirection = static_cast<uint8>(EISMAnimDirection::Forward);
    float MeasuredSpeed = -1.f;
    float CoupledGroundSpeed = -1.f;
    FAnimStandWatch* DiagWatch = nullptr;
    {
         const FMassEntityHandle Entity = ChunkContext.GetEntity(i);

         // The watchdog runs for EVERY state, not only for movement states.
         //
         // Before, it was cleared on every non-movement state - and exactly that
         // let the affected units slip through: at the waypoint they oscillate
         // between PatrolRandom and PatrolIdle, and PatrolIdle is not in the
         // list. Every switch cleared the watchdog, on the next
         // PatrolRandom frame bHasLocation was false again, and SecondsStanding started
         // from the beginning. If the unit oscillates faster than AnimStandMinSeconds (0.5 s),
         // the threshold is NEVER reached and the run animation stays.
         //
         // So measurement always happens; evaluation only in the movement state. That
         // costs nothing and keeps the accumulated standing time valid across a
         // state change.
         if (!TransformList)
         {
             AnimStandWatches.Remove(Entity);
         }
         else
         {
             const FVector Location = TransformList[i].GetTransform().GetLocation();
             FAnimStandWatch& Watch = AnimStandWatches.FindOrAdd(Entity);

             // ---- Start-up ----------------------------------------------------
             //
             // bWindowStill latches after half a second of standing and only
             // releases after 60 uu of distance or at the end of a window with enough
             // progress. A unit sent off after standing for a while
             // first accelerates - that cost 0.5 to 1.2 s of idle pose while walking.
             // A fresh command proves that it should walk: restart the measurement.
             //
             // Deliberately NOT on every switch into a movement state: at the waypoint
             // units oscillate between PatrolRandom and PatrolIdle (see below),
             // there the standing time has to survive the switch. Only
             // a new command or leaving real Idle resets it.
             const bool bOffIdle = Watch.LastState == UnitData::Idle;
             const float CommandTime = PredictionList ? PredictionList[i].CommandPredictTime : -1000.f;
             const bool bNewCommand = CommandTime > Watch.LastCommandTime + KINDA_SMALL_NUMBER;
             if (Watch.bHasLocation && bMovementState && (bOffIdle || bNewCommand))
             {
                 Watch.SecondsStanding = 0.f;
                 Watch.bWindowStill = false;
                 Watch.WindowStart = TransformList[i].GetTransform().GetLocation();
                 Watch.WindowTime = 0.f;
                 Watch.WindowDesiredSum = 0.f;
             }
             // ---- Stop out of a movement state ------------------------------
             //
             // The mirror image of the start above. A unit that was running carries
             // bVisibleWhileTraveling and a measuring window full of running distance
             // into Idle. Hold Position (or any stop) then showed the run cycle until
             // that window ran out and AnimGlideOutSeconds had passed WITHOUT a single
             // frame of displacement - the client's reconcile nudges reset that clock,
             // so the idle pose came late. Entering Idle from a movement state starts
             // the measurement fresh: a unit that really keeps sliding is caught again
             // after AnimIdleBreakoutDistance or one window.
             // PatrolIdle is deliberately not included: at a waypoint units swing
             // between PatrolRandom and PatrolIdle and must keep their accumulated state.
             if (Watch.bHasLocation
                 && CVarRTS_AnimStopResetsGlide.GetValueOnGameThread() != 0
                 && RealState == UnitData::Idle
                 && Watch.LastState != static_cast<uint8>(UnitData::Idle)
                 && IsMovementStateForStopReset(Watch.LastState))
             {
                 Watch.bVisibleWhileTraveling = false;
                 Watch.SecondsWithoutDisplacement = 0.f;
                 Watch.WindowStart = Location;
                 Watch.WindowTime = 0.f;
                 Watch.WindowDesiredSum = 0.f;
             }
             Watch.LastState = static_cast<uint8>(RealState);
             Watch.LastCommandTime = CommandTime;
             DiagWatch = &Watch;

             if (!Watch.bHasLocation)
             {
                 Watch.LastLocation = Location;
                 Watch.WindowStart = Location;
                 Watch.StepWindowStart = Location;
                 Watch.bHasLocation = true;
             }
             else
             {
                 const float Moved = FVector::Dist2D(Watch.LastLocation, Location);
                 MeasuredSpeed = ChunkDeltaTime > KINDA_SMALL_NUMBER
                     ? Moved / ChunkDeltaTime : 0.f;
                 Watch.LastLocation = Location;

                 // Smoothed ground speed for speed-coupled clips. A single reconcile snap
                 // reports several times the real speed, so a sample may at most double it.
                 {
                     const float Sample = FMath::Min(MeasuredSpeed, FMath::Max(Watch.SmoothedSpeed * 2.f, 300.f));
                     const float Alpha = 1.f - FMath::Exp(-ChunkDeltaTime / 0.25f);
                     Watch.SmoothedSpeed = FMath::Lerp(Watch.SmoothedSpeed, Sample, Alpha);
                 }
                 CoupledGroundSpeed = Watch.SmoothedSpeed;

                 // Entering takes AnimStandMinSeconds, leaving takes a single moving
                 // frame. Asymmetric on purpose: a unit that starts walking has to look
                 // like it immediately, while a single blocked frame must not flip the
                 // animation.
                 // STANDING is whoever stands according to EITHER of the two measures.
                 //
                 // The measured displacement alone is not enough. At the waypoint
                 // the units crowd each other, push each other and constantly
                 // exceed 5 uu/s - SecondsStanding was reset all the time,
                 // bStandsStill never true, and the blend points stopped halfway.
                 // Measured on 15.09.2026 on seven Vectors:
                 //   Aktor=7 Anzeige=7 Tempo=0.0 Ziel=25 Jetzt=56.2
                 // The velocity fragment says 0, the unit is only being pushed.
                 //
                 // The two measures cover OPPOSITE failure directions:
                 //   Displacement   catches "fragment wants to walk, unit stands" -
                 //                  which is why it was chosen originally.
                 //   Fragment       catches "fragment stands, unit is being pushed" -
                 //                  being pushed is not locomotion.
                 // Whoever stands according to either one, stands. Hence the minimum.
                 const float FragmentTempo = VelocityList
                     ? VelocityList[i].Value.Size2D() : MeasuredSpeed;
                 const float EffectiveSpeed = FMath::Min(MeasuredSpeed, FragmentTempo);

                 if (EffectiveSpeed <= AnimStandSpeedThreshold)
                 {
                     Watch.SecondsStanding += ChunkDeltaTime;
                 }
                 else
                 {
                     Watch.SecondsStanding = 0.f;
                 }

                 // ---- Net distance over a time window ------------------------------
                 //
                 // Both measures above look at ONE frame. At the waypoint that is not enough:
                 // the client extrapolates forward for eight frames and is thrown back in one
                 // frame by the next server state (measured 16.09.2026 on
                 // a selected Vector: 8 x ~250 uu/s forward, then one frame
                 // with 1700 uu/s backwards). Each single frame reports full
                 // walking speed - but the unit does not get anywhere.
                 //
                 // The server is right: the unit is blocked there. The diagnostic
                 // [Blockiert] names it in the same log ("1 von 9 laufwilligen Einheiten
                 // kommen nicht vom Fleck"). Only the client keeps believing it walks.
                 //
                 // Hence the distance over AnimStandMinSeconds instead of the
                 // per-frame velocity. A real walker covers about 125 uu in 0.5 s,
                 // the jittering one gets below 5.
                 Watch.WindowTime += ChunkDeltaTime;
                 Watch.WindowDesiredSum += FragmentTempo * ChunkDeltaTime;
                 const float WindowDistance = FVector::Dist2D(Watch.WindowStart, Location);

                 if (WindowDistance >= AnimIdleBreakoutDistance)
                 {
                     // Really started walking - do not wait until the window ends, otherwise
                     // a starting unit stands in the standstill pose for half a
                     // second.
                     Watch.bWindowStill = false;
                     Watch.WindowNetSpeed = Watch.WindowTime > KINDA_SMALL_NUMBER
                         ? WindowDistance / Watch.WindowTime : 0.f;
                     Watch.WindowDesiredSpeed = Watch.WindowTime > KINDA_SMALL_NUMBER
                         ? Watch.WindowDesiredSum / Watch.WindowTime : 0.f;
                     Watch.bVisibleWhileTraveling = Watch.WindowNetSpeed >= AnimGlideSpeed;
                     Watch.WindowStart = Location;
                     Watch.WindowTime = 0.f;
                     Watch.WindowDesiredSum = 0.f;
                 }
                 else if (Watch.WindowTime >= AnimStandMinSeconds)
                 {
                     Watch.WindowNetSpeed = WindowDistance / Watch.WindowTime;
                     Watch.WindowDesiredSpeed = Watch.WindowDesiredSum / Watch.WindowTime;

                     // TWO conditions, and the second one is decisive.
                     //
                     // The first catches the unit that really stands. It is not enough:
                     // measured on 16.09.2026 the Vector crawled forward at a net 14 to 37 uu/s
                     // while it wanted 300. In absolute terms that is not a
                     // standstill - relative to the run animation showing 300
                     // it very much is. That is exactly what running in place looks like:
                     // a crawl under a full running pose.
                     //
                     // Hence the fraction. A real walker reaches almost 100 percent of the desired
                     // speed over a half-second window, the Vector got
                     // to 5 to 12.
                     const bool bAbsolutStill =
                         (Watch.WindowNetSpeed <= AnimStandSpeedThreshold);
                     const bool bNoProgress =
                         (Watch.WindowDesiredSpeed > AnimStandSpeedThreshold)
                         && (Watch.WindowNetSpeed
                             < AnimStatusProgressShare * Watch.WindowDesiredSpeed);

                     Watch.bWindowStill = bAbsolutStill || bNoProgress;
                     Watch.bVisibleWhileTraveling = Watch.WindowNetSpeed >= AnimGlideSpeed;
                     Watch.WindowStart = Location;
                     Watch.WindowTime = 0.f;
                     Watch.WindowDesiredSum = 0.f;
                 }

                 // Evaluate only in the movement state - in a standstill state the
                 // standing display is correct anyway, there is nothing to
                 // correct there.
                 // Whoever stands by EITHER of the two ways, stands. The measures cover
                 // different failure patterns: SecondsStanding catches the really
                 // frozen unit immediately, the net window the jittering one where
                 // every single frame reports full speed.
                 // Visibly moving = net above AnimGlideSpeed in the last window and
                 // not standing right now. Ends after AnimGlideOutSeconds without
                 // displacement.
                 if (MeasuredSpeed <= AnimStandSpeedThreshold)
                 {
                     Watch.SecondsWithoutDisplacement += ChunkDeltaTime;
                 }
                 else
                 {
                     Watch.SecondsWithoutDisplacement = 0.f;
                 }
                 if (Watch.SecondsWithoutDisplacement >= AnimGlideOutSeconds)
                 {
                     Watch.bVisibleWhileTraveling = false;
                 }

                 // SecondsStanding counts by the MINIMUM of displacement and fragment.
                 // On the client, however, the fragment is at zero even when the
                 // unit is pulled by the server position - it then kept walking in the
                 // standstill pose after 0.5 s (reported 04.11.2026, "sliding"). Whoever makes
                 // visible net progress is not standing. Jitter in place is still
                 // caught: it never reaches AnimGlideSpeed net (bWindowStill).
                 const bool bMeasuredStill =
                     (Watch.SecondsStanding >= AnimStandMinSeconds && !Watch.bVisibleWhileTraveling)
                     || Watch.bWindowStill;
                 bNetOnly = Watch.bWindowStill
                     && (Watch.SecondsStanding < AnimStandMinSeconds);

                 // The DISPLAY is only pulled to Idle in the movement state - in a
                 // standstill state the standing display is correct anyway.
                 bStandingStill = bMovementState && bMeasuredStill;

                 // [StandDiag] - every intermediate value of the watchdog for ONE unit.
                 //
                 // So far the log only showed the result (target and current of the
                 // blend points). Why the snap did not happen was never in it.
                 // This line lists all quantities the decision is made from
                 // and by default only runs for the SELECTED unit - at the
                 // waypoint twenty of them crowd together, and which one the user sees
                 // walking cannot be told from names alone.
                 //
                 // Switches: RTS.StandDiag 0 turns it off, RTS.StandDiagNurAuswahl 0
                 // writes for all units.
                 if (CVarRTS_StandDiag.GetValueOnGameThread() != 0
                     && (CVarRTS_StatusDiagSelectionOnly.GetValueOnGameThread() == 0
                         || RTSDiagIsSelected(UnitBase)))
                 {
                     const UWorld* DiagnosticWorld = UnitBase->GetWorld();
                     const TCHAR* Side = (DiagnosticWorld && DiagnosticWorld->GetNetMode() == NM_Client)
                         ? TEXT("CLIENT") : TEXT("SERVER");
                 }

                 // The SNAPPING of the blend points, however, does NOT depend on the state.
                 //
                 // Measured on 14.09.2026, after CL 456 had been too narrow:
                 //   [AnimUebergabe] V0 Aktor=7 Anzeige=7 Tempo=0.0 | Jetzt=(54.1,75.0)
                 //   [AnimUebergabe] V4 Aktor=7 Anzeige=7 Tempo=0.0 | Jetzt=(42.3,75.0)
                 // Aktor=7 is PatrolIdle, and PatrolIdle is not in bMovementState.
                 // So bStandingStill stayed false there, the snap did not apply,
                 // and the value kept creeping through the middle between Idle (25) and
                 // Jog_Fwd (75) - i.e. through half a running pose.
                 //
                 // Whoever STANDS should look standing immediately. From which state
                 // does not matter.
                 bStandsStill = bMeasuredStill;

                 // ---- Gliding in the standstill state -----------------------------
                 //
                 // The reverse of the case above: state Idle, but the unit moves
                 // visibly - it glides without a run animation. Only the real
                 // displacement is measured (the fragment is often zero in Idle
                 // while the unit is pulled by the server or an old march target).
                 // Ends as soon as the unit really stands.
                 const bool bStandstillState =
                     RealState == UnitData::Idle || RealState == UnitData::PatrolIdle;
                 // A unit on Hold Position does not walk anywhere by itself. Whatever still moves it
                 // there is a correction (the client pulled onto the server position: measured up to
                 // 4 s after the hold) or a push - showing the run cycle for that was the "idle starts
                 // late after Hold" of 21.11.2026.
                 const bool bHoldKeepsIdlePose = UnitBase->bHoldPosition
                     && CVarRTS_AnimStopResetsGlide.GetValueOnGameThread() != 0;
                 if (bAnimStandFix && bStandstillState && Watch.bVisibleWhileTraveling && !bHoldKeepsIdlePose)
                 {
                     bGlides = true;
                     bStandsStill = false;
                 }

                 // ---- Push step -------------------------------------------------------
                 //
                 // The separation pass shoves standing units (Pause and Attack hold their
                 // ground but still yield to each other, PatrolIdle is pushed like a runner),
                 // usually by 20-60 uu/s - far below AnimGlideSpeed. They slid across the
                 // ground in their standing pose. Now: net displacement over a short window
                 // above PushStepMinSpeed shows the locomotion clip, and the direction of the
                 // shove relative to the body picks the Left/Right/Backward step row.
                 const bool bAttacking = RealState == UnitData::Attack;
                 const bool bPushStepState = bStandstillState || RealState == UnitData::Pause || bAttacking;
                 if (CVarRTS_PushStep.GetValueOnGameThread() != 0 && bAnimStandFix && bPushStepState && !bHoldKeepsIdlePose)
                 {
                     Watch.StepWindowTime += ChunkDeltaTime;
                     if (Watch.StepWindowTime >= PushStepWindowSeconds)
                     {
                         FVector Disp = Location - Watch.StepWindowStart;
                         Disp.Z = 0.f;
                         const float NetSpeed = Disp.Size2D() / Watch.StepWindowTime;
                         const float MinSpeed = bAttacking ? PushStepMinSpeedAttacking : PushStepMinSpeed;
                         if (NetSpeed >= MinSpeed)
                         {
                             if (!Watch.bPushStepping)
                             {
                                 Watch.PushStepShownSeconds = 0.f;
                             }
                             Watch.bPushStepping = true;
                             Watch.PushStepStillSeconds = 0.f;
                             Watch.StepDisplacement = Disp;
                         }
                         Watch.StepWindowStart = Location;
                         Watch.StepWindowTime = 0.f;
                     }
                     if (Watch.bPushStepping)
                     {
                         Watch.PushStepShownSeconds += ChunkDeltaTime;
                         Watch.PushStepStillSeconds = (MeasuredSpeed <= AnimStandSpeedThreshold)
                             ? Watch.PushStepStillSeconds + ChunkDeltaTime : 0.f;
                         if (Watch.PushStepStillSeconds >= PushStepOffSeconds
                             && Watch.PushStepShownSeconds >= PushStepMinShowSeconds)
                         {
                             Watch.bPushStepping = false;
                         }
                     }
                     bPushStep = Watch.bPushStepping;
                 }
                 else
                 {
                     Watch.bPushStepping = false;
                     Watch.StepWindowStart = Location;
                     Watch.StepWindowTime = 0.f;
                 }

                 // Direction of the shove (or glide) seen from the body. Hysteresis of 10
                 // degrees so a push along a sector border does not flip the clip.
                 if (bPushStep || bGlides)
                 {
                     const FVector Shove = bPushStep ? Watch.StepDisplacement : (Location - Watch.WindowStart);
                     if (Shove.SizeSquared2D() > 1.f)
                     {
                         const FVector Local = TransformList[i].GetTransform().GetRotation().UnrotateVector(Shove);
                         const float Angle = FMath::RadiansToDegrees(FMath::Atan2(Local.Y, Local.X)); // + = right
                         const float AbsAngle = FMath::Abs(Angle);
                         auto SectorOf = [this](float A, float Abs, float Bias, uint8 Current) -> uint8
                         {
                             const float Fwd = PushStepForwardHalfAngle;
                             const float Bwd = 180.f - PushStepForwardHalfAngle;
                             const uint8 F = static_cast<uint8>(EISMAnimDirection::Forward);
                             const uint8 B = static_cast<uint8>(EISMAnimDirection::Backward);
                             const uint8 S = static_cast<uint8>(A >= 0.f ? EISMAnimDirection::Right : EISMAnimDirection::Left);
                             // Keep the current sector while the angle is within Bias of it.
                             if (Current == F && Abs <= Fwd + Bias) return F;
                             if (Current == B && Abs >= Bwd - Bias) return B;
                             if (Current == S && Abs > Fwd - Bias && Abs < Bwd + Bias) return S;
                             return Abs <= Fwd ? F : (Abs >= Bwd ? B : S);
                         };
                         Watch.StepDirection = SectorOf(Angle, AbsAngle, 10.f, Watch.StepDirection);
                     }
                     ShownDirection = Watch.StepDirection;
                 }

                 if ((bPushStep || Watch.DiagLastStepDir != 0xFF)
                     && CVarRTS_PushStepDiag.GetValueOnGameThread() != 0
                     && (CVarRTS_PushStepDiag.GetValueOnGameThread() == 2 || RTSDiagIsSelected(UnitBase)))
                 {
                     const uint8 DiagDir = bPushStep ? ShownDirection : 0xFF;
                     if (DiagDir != Watch.DiagLastStepDir)
                     {
                         const UWorld* DiagWorld = UnitBase->GetWorld();
                         Watch.DiagLastStepDir = DiagDir;
                     }
                 }
             }
         }
    }

    const TEnumAsByte<UnitData::EState> CurrentState =
         (bGlides || bPushStep) ? TEnumAsByte<UnitData::EState>(UnitData::Run)
         : (bAnimStandFix && bStandingStill) ? TEnumAsByte<UnitData::EState>(UnitData::Idle) : RealState;

    // [HoldAnimDiag] One line per change of the real state, the shown state or the
    // hold flag, for the selected unit only: when does the idle pose follow a stop?
    if (DiagWatch && CVarRTS_HoldAnimDiag.GetValueOnGameThread() != 0 && RTSDiagIsSelected(UnitBase))
    {
         const uint8 Real = static_cast<uint8>(RealState.GetValue());
         const uint8 Shown = static_cast<uint8>(CurrentState.GetValue());
         const bool bHold = UnitBase->bHoldPosition;
         if (Real != DiagWatch->DiagLastReal || Shown != DiagWatch->DiagLastShown || bHold != DiagWatch->bDiagLastHold)
         {
             const UWorld* DiagWorld = UnitBase->GetWorld();
             DiagWatch->DiagLastReal = Real;
             DiagWatch->DiagLastShown = Shown;
             DiagWatch->bDiagLastHold = bHold;
         }
    }

    // ---- end standing-still handling --------------------------------------------

    // If the instance moves to a DIFFERENT ISM (the UUnitVisualManager takes it from the
    // unit's own component to a pooled one), there are still zeros there. The material
    // then reads frames 0..0 and the unit stands still until a state change happens to
    // write again - exactly the still image right after spawning. So request the switch again
    // as soon as component or instance index have changed.
    if (!VisualFrag.bUseSkeletalMovement && AnimFrag.ISMAnimationDataTable
         && AnimFrag.LastWrittenInstanceIndex != INDEX_NONE
         && VisualFrag.VisualInstances.Num() > 0)
    {
         UInstancedStaticMeshComponent* CurrentTarget = VisualFrag.VisualInstances[0].TargetISM.Get();
         const int32 CurrentIndex = VisualFrag.VisualInstances[0].InstanceIndex;

         if (CurrentTarget && CurrentIndex != INDEX_NONE
             && (AnimFrag.LastWrittenISM.Get() != CurrentTarget
                 || AnimFrag.LastWrittenInstanceIndex != CurrentIndex))
         {

             AnimFrag.LastProcessedState = UnitData::None;
         }
    }

    // 1. Check for State Change and Update Targets
    if (AnimFrag.LastProcessedState != CurrentState || AnimFrag.LastProcessedDirection != ShownDirection)
    {
         // Only latch LastProcessedState once the change has actually been applied. The
         // skeletal and no-table paths always apply; the ISM path may defer (and retry next
         // frame) if its target instance isn't ready, so it never latches a state whose
         // custom data was never written.
         bool bCommitted = true;

         if (VisualFrag.bUseSkeletalMovement)
         {
             if (UUnitBaseAnimInstance* AnimInst = Cast<UUnitBaseAnimInstance>(UnitBase->GetMesh()->GetAnimInstance()))
             {
                 // Exact row -> Idle fallback. Never leave the blend points on the previous
                 // state's values (see FindAnimRowForStateOrIdle).
                 bool bUsedIdleFallback = false;
                 if (const FUnitAnimData* RowData = FindAnimRowForStateOrIdle(AnimInst->AnimDataTable, CurrentState, bUsedIdleFallback))
                 {
                     AnimFrag.TargetBlendPoint_1 = RowData->BlendPoint_1;
                     AnimFrag.TargetBlendPoint_2 = RowData->BlendPoint_2;
                     AnimFrag.TransitionRate_1 = RowData->TransitionRate_1;
                     AnimFrag.TransitionRate_2 = RowData->TransitionRate_2;
                     AnimFrag.Resolution_1 = RowData->Resolution_1;
                     AnimFrag.Resolution_2 = RowData->Resolution_2;
                     AnimFrag.Sound = RowData->Sound;

                 }
             }
         }
         else if (AnimFrag.ISMAnimationDataTable)
         {
             // Resolve the target instance first; we only commit the state change once we
             // can actually write to it.
             int32 InstanceIndex = INDEX_NONE;
             UInstancedStaticMeshComponent* TargetISM = nullptr;

             // 1. Attempt: Via VisualFragment
             if (VisualFrag.VisualInstances.Num() > 0)
             {
                 InstanceIndex = VisualFrag.VisualInstances[0].InstanceIndex;
                 TargetISM = VisualFrag.VisualInstances[0].TargetISM.Get();
             }

             // 2. Attempt: Fallback to UnitBase
             if (InstanceIndex == INDEX_NONE)
             {
                 if (AMassUnitBase* MassUnit = Cast<AMassUnitBase>(UnitBase))
                 {
                     InstanceIndex = MassUnit->InstanceIndex;
                     TargetISM = MassUnit->ISMComponent;
                 }
             }

             // The ISM is pre-sized to RequiredCustomDataFloats at creation. We must NOT call
             // SetNumCustomDataFloats here: on a pooled/shared ISM it reallocates and zero-fills
             // EVERY instance's custom data, wiping other units' animation state mid-play. If the
             // target is missing or (defensively) still undersized, defer and retry next frame
             // instead of latching a state whose data never got written.
             if (TargetISM && InstanceIndex != INDEX_NONE && TargetISM->NumCustomDataFloats >= RequiredCustomDataFloats)
             {
                 // Exact row -> Idle fallback -> safe static pose (never leaves stale/zero data).
                 bool bIdleRetreat = false;
                 const FISMAnimationData* RowData = RTSResolveISMRow(
                     AnimFrag.ISMAnimationDataTable, CurrentState, ShownDirection, &bIdleRetreat);

                 // Several states share the same clip: Run/Chase/Patrol all use
                 // the run frames, Idle/Pause/PatrolIdle the idle frames. When a unit switches
                 // between such states, playback must NOT restart.
                 // Otherwise the running state moves into the Prev slot, the Current slot starts over
                 // with a fresh start time, and the material blends two phase-shifted
                 // copies of the SAME animation against each other - visible as a stutter with a reset.
                 // Same clip value and same frame range means: only the state name has
                 // changed, so just update the state.
                 // Compute the playback speed of the ATTACK CLIP from the attack duration.
                 //
                 // The attack state lasts AttackDuration seconds, then the
                 // AttackStateProcessor switches to Pause. The clip from the table therefore almost never
                 // matches: if it is shorter, PlayOnce holds the last frame and the unit
                 // stands still (63 % of the attack duration for MonsterFly, 77 % for SiegeColossus);
                 // if it is longer, it is cut off mid-motion. The matching speed can be computed directly
                 // from frame count and duration - and it
                 // stays correct when the attack duration is changed later.
                 //
                 // Only for ISM/Vertex and only for the attack: idle and walk loop without
                 // a fixed duration, and the death clip is explicitly meant to hold its last frame.
                 // The skeletal path already does the same for ContinuousAttack further below.
                 float EffectivePlayRate = RowData
                     ? RTSCoupledPlayRate(*RowData, CoupledGroundSpeed, RTSVisualMeshScale(VisualFrag, UnitBase))
                     : 1.0f;
                 if (RowData && AnimFrag.ClipDurationOverride > KINDA_SMALL_NUMBER)
                 {
                     // Mode clip with a fixed length (siege deploy = cast time of the ability).
                     const float Frames = RowData->EndFrame - RowData->StartFrame;
                     if (Frames > KINDA_SMALL_NUMBER)
                     {
                         EffectivePlayRate = Frames / (VATFrameRate * AnimFrag.ClipDurationOverride);
                     }
                 }
                 else if (RowData
                     && Stats.bPlayRateRunTimeCalculation
                     && CurrentState == UnitData::Attack
                     && Stats.AttackDuration > KINDA_SMALL_NUMBER)
                 {
                     const float Frames = RowData->EndFrame - RowData->StartFrame;
                     if (Frames > KINDA_SMALL_NUMBER)
                     {
                         EffectivePlayRate = Frames / (VATFrameRate * Stats.AttackDuration);
                     }
                 }

                 const bool bSameClip =
                     RowData
                     && AnimFrag.LastProcessedState != UnitData::None
                     && FMath::IsNearlyEqual(RowData->StateCustomDataValue, AnimFrag.TargetStateCustomDataValue)
                     && FMath::IsNearlyEqual(RowData->StartFrame, AnimFrag.CurrentStartFrame)
                     && FMath::IsNearlyEqual(RowData->EndFrame, AnimFrag.CurrentEndFrame)
                     && (RowData->NoSlideSpeed > KINDA_SMALL_NUMBER   // coupled: the rate follows below
                         || FMath::IsNearlyEqual(EffectivePlayRate, AnimFrag.CurrentPlayRate));

                 if (bSameClip)
                 {
                     // Only update the transition rate. Start time, Prev slot and BlendAlpha
                     // stay untouched so the running animation continues undisturbed.
                     AnimFrag.TransitionRate_1 = RowData->TransitionRate;
                 }
                 else
                 {
                     AnimFrag.PrevTargetStateCustomDataValue = AnimFrag.TargetStateCustomDataValue;
                     AnimFrag.PrevStartTime = AnimFrag.CurrentStartTime;
                     AnimFrag.PrevStartFrame = AnimFrag.CurrentStartFrame;
                     AnimFrag.PrevEndFrame = AnimFrag.CurrentEndFrame;
                     AnimFrag.PrevPlayRate = AnimFrag.CurrentPlayRate;

                     if (RowData)
                     {
                         AnimFrag.TargetStateCustomDataValue = RowData->StateCustomDataValue;
                         AnimFrag.TransitionRate_1 = RowData->TransitionRate;
                         AnimFrag.CurrentStartFrame = RowData->StartFrame;
                         AnimFrag.CurrentEndFrame = RowData->EndFrame;
                         AnimFrag.CurrentPlayRate = EffectivePlayRate;
                     }
                     else
                     {
                         // No matching row and no Idle row: write an explicit, non-degenerate static
                         // pose so the unit stays visible/animated instead of freezing on zero data.
                         AnimFrag.TargetStateCustomDataValue = 0.0f;
                         AnimFrag.TransitionRate_1 = 0.5f;
                         AnimFrag.CurrentStartFrame = 0.0f;
                         AnimFrag.CurrentEndFrame = 1.0f;
                         AnimFrag.CurrentPlayRate = 1.0f;
                     }
                     AnimFrag.CurrentStartTime = CurrentWorldTime;
                     AnimFrag.BlendAlpha = 0.0f;

                     // On the VERY FIRST write there is no history: the Prev values
                     // would be 0 and BlendAlpha 0, so the material would show 100% the
                     // Prev slot with frames 0..0 - a still image. Without a previous animation there is
                     // nothing to blend, so fade the current clip in fully right away.
                     if (AnimFrag.LastProcessedState == UnitData::None)
                     {
                         AnimFrag.PrevTargetStateCustomDataValue = AnimFrag.TargetStateCustomDataValue;
                         AnimFrag.PrevStartTime = AnimFrag.CurrentStartTime;
                         AnimFrag.PrevStartFrame = AnimFrag.CurrentStartFrame;
                         AnimFrag.PrevEndFrame = AnimFrag.CurrentEndFrame;
                         AnimFrag.PrevPlayRate = AnimFrag.CurrentPlayRate;
                         AnimFrag.BlendAlpha = 1.0f;
                     }

                     TargetISM->SetCustomDataValue(InstanceIndex, StateCustomDataIndex, AnimFrag.TargetStateCustomDataValue, true);
                     TargetISM->SetCustomDataValue(InstanceIndex, TransitionRateCustomDataIndex, AnimFrag.TransitionRate_1, true);
                     TargetISM->SetCustomDataValue(InstanceIndex, StartTimeCustomDataIndex, AnimFrag.CurrentStartTime, true);
                     TargetISM->SetCustomDataValue(InstanceIndex, StartFrameCustomDataIndex, AnimFrag.CurrentStartFrame, true);
                     TargetISM->SetCustomDataValue(InstanceIndex, EndFrameCustomDataIndex, AnimFrag.CurrentEndFrame, true);

                     TargetISM->SetCustomDataValue(InstanceIndex, PrevStateCustomDataIndex, AnimFrag.PrevTargetStateCustomDataValue, true);
                     TargetISM->SetCustomDataValue(InstanceIndex, PrevStartTimeCustomDataIndex, AnimFrag.PrevStartTime, true);
                     TargetISM->SetCustomDataValue(InstanceIndex, PrevStartFrameCustomDataIndex, AnimFrag.PrevStartFrame, true);
                     TargetISM->SetCustomDataValue(InstanceIndex, PrevEndFrameCustomDataIndex, AnimFrag.PrevEndFrame, true);

                     TargetISM->SetCustomDataValue(InstanceIndex, BlendAlphaCustomDataIndex, AnimFrag.BlendAlpha, true);

                     TargetISM->SetCustomDataValue(InstanceIndex, PlayRateCustomDataIndex, AnimFrag.CurrentPlayRate, true);
                     TargetISM->SetCustomDataValue(InstanceIndex, PrevPlayRateCustomDataIndex, AnimFrag.PrevPlayRate, true);

                     AnimFrag.LastWrittenISM = TargetISM;
                     AnimFrag.LastWrittenInstanceIndex = InstanceIndex;
                 }

                 // Exactly ONCE per unit: the transition from "never written" to the
                 // first real state. If this line is missing although the unit is in the
                 // game, instance data was never written - the unit then stands on
                 // frame 0 instead of showing its animation.
             }
             else
             {
                 // Target ISM not ready/undersized -> retry next frame (do not latch).
                 bCommitted = false;
             }
         }
         else
         {
             // The animation table is only attached to the fragment after Mass registration
             // (UMassActorBindingComponent::InitializeMassEntityStatsFromOwner). If this
             // processor ticks before that - on spawn and for units placed in the level the normal case -
             // NEITHER branch applies. Without the following, the switch would still count as
             // done: the very first state (usually Idle) would be swallowed, the instance data
             // would stay 0 and the unit would stand on frame 0 until it happened to change
             // state. So fetch the table here and leave the switch pending.
             if (AMassUnitBase* MassUnit = Cast<AMassUnitBase>(UnitBase))
             {
                 AnimFrag.ISMAnimationDataTable = MassUnit->ISMAnimationDataTable;
             }

             // Only defer if there is anything to write at all - a unit
             // with no table at all would otherwise run into this block every tick.
             bCommitted = (AnimFrag.ISMAnimationDataTable == nullptr);

         }

         if (bCommitted)
         {
             AnimFrag.LastProcessedState = CurrentState;
             AnimFrag.LastProcessedDirection = ShownDirection;
         }
    }

    // 1b. Speed-coupled locomotion clip: the play rate follows the ground speed.
    //
    // The material plays frame = (Time - StartTime) * PlayRate * fps. Changing only the rate
    // would jump the pose, so StartTime is moved such that the current frame stays where
    // it is: (T - S_new) * R_new == (T - S_old) * R_old. Rewritten only when the rate changed
    // by more than RTS.AnimSpeedCouplingStep - instance data updates are not free.
    else if (!VisualFrag.bUseSkeletalMovement && AnimFrag.ISMAnimationDataTable
         && CoupledGroundSpeed >= 0.f && CVarRTS_AnimSpeedCoupling.GetValueOnGameThread() != 0
         && VisualFrag.VisualInstances.Num() > 0)
    {
         const FISMAnimationData* Row = RTSResolveISMRow(AnimFrag.ISMAnimationDataTable, CurrentState, ShownDirection);
         UInstancedStaticMeshComponent* TargetISM = VisualFrag.VisualInstances[0].TargetISM.Get();
         const int32 InstanceIndex = VisualFrag.VisualInstances[0].InstanceIndex;
         if (Row && Row->NoSlideSpeed > KINDA_SMALL_NUMBER
             && FMath::IsNearlyEqual(Row->StartFrame, AnimFrag.CurrentStartFrame)
             && FMath::IsNearlyEqual(Row->EndFrame, AnimFrag.CurrentEndFrame)
             && TargetISM && InstanceIndex != INDEX_NONE
             && TargetISM->NumCustomDataFloats >= RequiredCustomDataFloats
             && AnimFrag.CurrentPlayRate > KINDA_SMALL_NUMBER)
         {
             const float MeshScale = RTSVisualMeshScale(VisualFrag, UnitBase);
             const float NewRate = RTSCoupledPlayRate(*Row, CoupledGroundSpeed, MeshScale);
             const float OldRate = AnimFrag.CurrentPlayRate;
             if (FMath::Abs(NewRate - OldRate) > OldRate * CVarRTS_AnimSpeedCouplingStep.GetValueOnGameThread())
             {
                 const float Elapsed = CurrentWorldTime - AnimFrag.CurrentStartTime;
                 AnimFrag.CurrentStartTime = CurrentWorldTime - Elapsed * OldRate / NewRate;
                 AnimFrag.CurrentPlayRate = NewRate;
                 TargetISM->SetCustomDataValue(InstanceIndex, StartTimeCustomDataIndex, AnimFrag.CurrentStartTime, true);
                 TargetISM->SetCustomDataValue(InstanceIndex, PlayRateCustomDataIndex, AnimFrag.CurrentPlayRate, true);

                 if (CVarRTS_AnimSpeedDiag.GetValueOnGameThread() != 0 && RTSDiagIsSelected(UnitBase))
                 {
                 }
             }
         }
    }

            
}

