// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "MassEntityQuery.h"
#include "MassEntityTypes.h"
#include "Core/UnitData.h"
#include "Engine/DataTable.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "UnitAnimationProcessor.generated.h"

/**
 * Direction a locomotion clip moves the unit, seen from the unit itself.
 * Forward is every ordinary row. Left/Right/Backward rows are only played while a standing unit is
 * pushed (separation, crowd) in that direction - a side step instead of sliding.
 */
UENUM(BlueprintType)
enum class EISMAnimDirection : uint8
{
    Forward,
    Left,
    Right,
    Backward
};

USTRUCT(BlueprintType)
struct FISMAnimationData : public FTableRowBase
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Animations")
    TEnumAsByte<UnitData::EState> AnimState = UnitData::None;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Animations")
    float StateCustomDataValue = 0.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Animations")
    float TransitionRate = 0.5f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Animations")
    float StartFrame = 0.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Animations")
    float EndFrame = 0.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Animations")
    float PlayRate = 1.0f;

    /**
     * Ground speed (uu/s of the VAT mesh at scale 1) at which this clip, played at rate 1, shows no
     * foot sliding - measured from the feet of the source walk animation during ground contact.
     * > 0: while the unit shows this clip, the play rate follows its real ground speed:
     *      speed / (NoSlideSpeed * mesh scale). PlayRate is then ignored for this clip.
     * 0:   fixed PlayRate (idle, attacks, clips without feet).
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Animations", meta = (ClampMin = "0.0"))
    float NoSlideSpeed = 0.0f;

    /**
     * Forward: an ordinary row, looked up by AnimState.
     * Left/Right/Backward: a step clip for the Run state, shown while a STANDING unit (Idle, PatrolIdle,
     * Pause, Attack) is pushed that way. Without such a row the pushed unit shows the Run row.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Animations")
    EISMAnimDirection MoveDirection = EISMAnimDirection::Forward;
};

USTRUCT()
struct RTSUNITTEMPLATE_API FUnitAnimationFragment : public FMassFragment
{
    GENERATED_BODY()

    UPROPERTY(Transient)
    float TargetBlendPoint_1 = 0.f;
    
    UPROPERTY(Transient)
    float TargetBlendPoint_2 = 0.f;
    
    UPROPERTY(Transient)
    float CurrentBlendPoint_1 = 0.f;
    
    UPROPERTY(Transient)
    float CurrentBlendPoint_2 = 0.f;
    
    UPROPERTY(Transient)
    float TransitionRate_1 = 0.5f;
    
    UPROPERTY(Transient)
    float TransitionRate_2 = 0.5f;
    
    UPROPERTY(Transient)
    float Resolution_1 = 0.f;
    
    UPROPERTY(Transient)
    float Resolution_2 = 0.f;

    UPROPERTY(Transient)
    class USoundBase* Sound = nullptr;

    UPROPERTY(Transient)
    TEnumAsByte<UnitData::EState> LastProcessedState = UnitData::None;

    /** EISMAnimDirection of the clip written together with LastProcessedState. */
    UPROPERTY(Transient)
    uint8 LastProcessedDirection = 0;

    /**
     * Where the instance data was last written to.
     *
     * A unit first gets its instance on its OWN ISMComponent and is later moved by
     * UUnitVisualManager to a pooled ISM. The first write then lands on the
     * old component, on the new one there are still zeros - i.e. frames 0..0 and thus a still image,
     * until a state change happens to write again. That is why we remember the target and write
     * again as soon as it has changed.
     */
    UPROPERTY(Transient)
    TWeakObjectPtr<UInstancedStaticMeshComponent> LastWrittenISM = nullptr;

    UPROPERTY(Transient)
    int32 LastWrittenInstanceIndex = INDEX_NONE;

	UPROPERTY(Transient)
	float PlayRate = 1.0f;

	UPROPERTY(Transient)
	float AnimationPosition = 0.0f;

    UPROPERTY(Transient)
    float TargetStateCustomDataValue = 0.0f;

    UPROPERTY(Transient)
    float PrevTargetStateCustomDataValue = 0.0f;

    UPROPERTY(Transient)
    float PrevStartTime = 0.0f;

    UPROPERTY(Transient)
    float PrevStartFrame = 0.0f;

    UPROPERTY(Transient)
    float PrevEndFrame = 0.0f;

    UPROPERTY(Transient)
    float CurrentStartTime = 0.0f;

    UPROPERTY(Transient)
    float CurrentStartFrame = 0.0f;

    UPROPERTY(Transient)
    float CurrentEndFrame = 0.0f;

    UPROPERTY(Transient)
    float BlendAlpha = 1.0f;

    UPROPERTY(Transient)
    float CurrentPlayRate = 1.0f;

    UPROPERTY(Transient)
    float PrevPlayRate = 1.0f;

    UPROPERTY(Transient)
    class UDataTable* ISMAnimationDataTable = nullptr;

    /** > 0: every clip of the current table plays in exactly this many seconds (AMassUnitBase::MulticastSetISMAnimationTable). */
    UPROPERTY(Transient)
    float ClipDurationOverride = 0.f;
};

/**
 * Is the actor in the local player's selection?
 *
 * Only for diagnostics. At the waypoint twenty units crowd together; which of them the user
 * SEES running cannot be told from the name in the log. He selects it in game, and only
 * that one then writes.
 */
RTSUNITTEMPLATE_API bool RTSDiagIsSelected(const AActor* ActorRef);

UCLASS()
class RTSUNITTEMPLATE_API UUnitAnimationProcessor : public UMassProcessor
{
    GENERATED_BODY()

public:
    UUnitAnimationProcessor();

protected:
    virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
    virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

    /** Execute step (22.12.2026, moved out unchanged): wanted animation state / blend target of one unit. */
    void UpdateUnitAnimationTarget(class AUnitBase* UnitBase, const struct FMassUnitVisualFragment& VisualFrag, FUnitAnimationFragment& AnimFrag, const struct FMassCombatStatsFragment& Stats,
        const struct FTransformFragment* TransformList, const struct FMassVelocityFragment* VelocityList, const struct FMassClientPredictionFragment* PredictionList,
        float ChunkDeltaTime, float CurrentWorldTime, FMassExecutionContext& ChunkContext, int32 i, bool& bStandsStill, bool& bNetOnly);

protected:
    UPROPERTY(EditAnywhere, Category = "Mass|Visual")
    int32 StateCustomDataIndex = 1;

    UPROPERTY(EditAnywhere, Category = "Mass|Visual")
    int32 TransitionRateCustomDataIndex = 2;

    UPROPERTY(EditAnywhere, Category = "Mass|Visual")
    int32 StartTimeCustomDataIndex = 3;

    UPROPERTY(EditAnywhere, Category = "Mass|Visual")
    int32 StartFrameCustomDataIndex = 4;

    UPROPERTY(EditAnywhere, Category = "Mass|Visual")
    int32 EndFrameCustomDataIndex = 5;

    UPROPERTY(EditAnywhere, Category = "Mass|Visual")
    int32 PrevStateCustomDataIndex = 6;

    UPROPERTY(EditAnywhere, Category = "Mass|Visual")
    int32 PrevStartTimeCustomDataIndex = 7;

    UPROPERTY(EditAnywhere, Category = "Mass|Visual")
    int32 PrevStartFrameCustomDataIndex = 8;

    UPROPERTY(EditAnywhere, Category = "Mass|Visual")
    int32 PrevEndFrameCustomDataIndex = 9;

    UPROPERTY(EditAnywhere, Category = "Mass|Visual")
    int32 BlendAlphaCustomDataIndex = 10;

    UPROPERTY(EditAnywhere, Category = "Mass|Visual")
    int32 PlayRateCustomDataIndex = 11;

    UPROPERTY(EditAnywhere, Category = "Mass|Visual")
    int32 PrevPlayRateCustomDataIndex = 12;

    FMassEntityQuery EntityQuery;

    /**
     * Diagnostic only: is a unit playing a movement animation while it does not move?
     *
     * Measures the ACTUAL displacement per entity, not the velocity fragment - the fragment holds
     * what the movement wants, which is exactly the value in doubt here.
     */
    struct FAnimStandWatch
    {
        FVector  LastLocation = FVector::ZeroVector;
        float    SecondsStanding = 0.f;
        bool     bHasLocation = false;

        // NET WINDOW: where the unit stood at the start of the current window.
        //
        // The measure per single frame is no good at the waypoint. Measured on 16.09.2026 on a
        // selected Vector on the client, over eighty consecutive frames:
        //   Displacement=241  Fragment=257  authoritative=241   (x8)
        //   Displacement=1710 Fragment=245  authoritative=245   <- snap-back
        // For eight frames the unit runs forward at ~250 uu/s (about 33 uu), then the next
        // server state throws it back in ONE frame. Net it stays put -
        // but every single frame reports full run speed, and both measures (displacement
        // AND velocity fragment) report it simultaneously. Taking the minimum of the two
        // therefore did not help.
        //
        // Only the distance over a TIME WINDOW separates "running" from "wriggling on the spot".
        FVector  WindowStart = FVector::ZeroVector;
        float    WindowTime = 0.f;
        float    WindowNetSpeed = 0.f;
        // Sum of the DESIRED speed over the window, to form the mean from it.
        // The comparison net versus desired is the actual measure - see
        // AnimStatusProgressShare.
        float    WindowDesiredSum = 0.f;
        float    WindowDesiredSpeed = 0.f;
        bool     bWindowStill = false;

        // STARTING OFF: state and command time of the last frame. If the unit changes from a
        // standstill state into a movement state or a new run command arrives, the measurement
        // restarts. Otherwise the latched bWindowStill from the standing before lingered, and
        // the unit started off in the idle pose for 0.5 to 1.2 s (reported 19.10.2026).
        uint8    LastState = 0xFF;
        float    LastCommandTime = -1000.f;

        // GLIDING: unit in a standstill state (Idle/PatrolIdle) that nevertheless visibly
        // moves. See AnimGlideSpeed.
        float    SecondsWithoutDisplacement = 0.f;
        bool     bVisibleWhileTraveling = false;

        // [HoldAnimDiag] last logged values, so the diagnostic only writes on a change.
        uint8    DiagLastReal = 0xFF;
        uint8    DiagLastShown = 0xFF;
        bool     bDiagLastHold = false;

        // Speed-coupled locomotion clips (FISMAnimationData::NoSlideSpeed): ground speed smoothed
        // over ~0.25 s. Per-frame speed jumps on the client (reconcile snaps), so one frame is no measure.
        float    SmoothedSpeed = 0.f;
        float    LastCoupledRateLog = -1.f;

        // PUSH STEP: a standing unit that is shoved (separation, crowd) shows steps instead of sliding.
        // Net displacement over a short window, so a reconcile wobble on the client does not count.
        FVector  StepWindowStart = FVector::ZeroVector;
        float    StepWindowTime = 0.f;
        FVector  StepDisplacement = FVector::ZeroVector;
        bool     bPushStepping = false;
        float    PushStepShownSeconds = 0.f;
        float    PushStepStillSeconds = 0.f;
        uint8    StepDirection = 0;      // EISMAnimDirection
        uint8    DiagLastStepDir = 0xFF;
    };
    TMap<FMassEntityHandle, FAnimStandWatch> AnimStandWatches;




    /**
     * Show a unit that does not move as standing, even while its state says it is walking.
     *
     * Applies to movement states only - standing is the correct picture for Attack, Pause, Build,
     * ResourceExtraction and Casting, and those are never touched. Only the animation row is
     * swapped; the unit's own state stays exactly as it was.
     */
    UPROPERTY(EditAnywhere, Category = "Animations")
    bool bAnimStandFix = true;


    /** Below this measured ground speed a unit counts as standing (uu/s). */
    UPROPERTY(EditAnywhere, Category = "Mass|Diagnostics")
    float AnimStandSpeedThreshold = 5.f;

    /** How long it has to stand before it counts - a single blocked frame is not the problem. */
    UPROPERTY(EditAnywhere, Category = "Mass|Diagnostics")
    float AnimStandMinSeconds = 0.5f;

    /**
     * From this distance from the window start the unit counts as running again immediately, without
     * waiting for the window.
     *
     * Otherwise a unit that has just really started running stays stuck in the standstill pose for up to
     * AnimStandMinSeconds. The value must be above the measured wriggle width: on 16.09.2026 the
     * Vector never got further than about 33 uu from the spot before the snap-back came.
     * 60 uu is above that and is reached by a real runner (about 250 uu/s) after 0.24 s.
     */
    float AnimIdleBreakoutDistance = 60.f;


    /**
     * Share of the DESIRED speed a unit actually has to cover over the window
     * to count as running.
     *
     * A fixed threshold in uu/s cannot catch the bug. Measured on 16.09.2026 on
     * a selected Vector on the client, three windows in a row:
     *   net=13.87   net=36.58   net=21.40      with a desired speed of about 300 uu/s
     * So the unit does NOT stand still - it creeps forward at 5 to 12 percent of its run speed
     * while the animation shows the full run. In absolute terms
     * 37 uu/s is above any sensible standstill threshold; relative to the desired 300 it
     * is not.
     *
     * A real runner reaches nearly 100 percent over a half-second window, even in
     * a curve well over half.
     *
     * 15 instead of 25 percent (04.11.2026): when starting off and when running slowly (braking at the target,
     * crowding) a really running unit temporarily fell below 25 percent and showed the
     * standstill pose. 15 is still above the measured 5 to 12 percent of the wriggling.
     */
    float AnimStatusProgressShare = 0.15f;

    /**
     * Counterpart to the standstill detection: a unit in state Idle or PatrolIdle that
     * moves net at least this fast over a window shows the run animation.
     *
     * Reported 04.11.2026: "units slide" - movement without run animation, especially when
     * starting off and on slow movement. Measured on the EdgeDancer: state Idle, but the unit
     * still glided to the target for seconds (the server had switched to Idle but left the
     * march target in place). That cause is fixed in RunStateProcessor; this
     * catches every further source without having to know each one.
     *
     * High enough that bumping in a crowd (brief, few uu) does not count as running.
     */
    float AnimGlideSpeed = 70.f;

    /** This long without measurable displacement, and the gliding run animation ends again. */
    float AnimGlideOutSeconds = 0.15f;

    /**
     * Push step: a unit in Idle, PatrolIdle or Pause that is shoved at least this fast (net over
     * PushStepWindowSeconds) shows its locomotion clip - the side-step row when it is shoved sideways.
     * Far below AnimGlideSpeed: a separation push moves a unit 20-60 uu/s.
     */
    UPROPERTY(EditAnywhere, Category = "Animations|PushStep")
    float PushStepMinSpeed = 25.f;

    /** Same for a unit in Attack: higher, so the attack clip is only interrupted by a real shove. */
    UPROPERTY(EditAnywhere, Category = "Animations|PushStep")
    float PushStepMinSpeedAttacking = 60.f;

    UPROPERTY(EditAnywhere, Category = "Animations|PushStep")
    float PushStepWindowSeconds = 0.2f;

    /** A started step is shown at least this long (one visible step instead of a twitch). */
    UPROPERTY(EditAnywhere, Category = "Animations|PushStep")
    float PushStepMinShowSeconds = 0.4f;

    /** Ends after this long without displacement. */
    UPROPERTY(EditAnywhere, Category = "Animations|PushStep")
    float PushStepOffSeconds = 0.2f;

    /** Half width of the forward/backward sectors in degrees; the rest is left/right. */
    UPROPERTY(EditAnywhere, Category = "Animations|PushStep")
    float PushStepForwardHalfAngle = 50.f;
};
