// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Controller/PlayerController/ExtendedControllerBase.h"


#include "MassEntitySubsystem.h"
#include "MassExecutor.h"
#include "MassCommandBuffer.h"
#include "MassNavigationFragments.h"
#include "MassMovementFragments.h"
#include "Engine/World.h"        // Include for UWorld, GEngine
#include "Engine/Engine.h"       // Include for GEngine
#include "Engine/EngineTypes.h"   // For FHitResult in UFUNCTION params
#include "TimerManager.h"  // For FTimerHandle
#include "Widgets/UnitStatsTooltipWidget.h"

class USoundBase;
class AUnitBase;
class AMassUnitBase;
class AMinimapActor;

#include "CustomControllerBase.generated.h"

/** "You are under attack here" - drawn on the minimap (UMinimapWidget) for a few seconds. */
USTRUCT(BlueprintType)
struct FMinimapAttackAlert
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = RTSUnitTemplate)
	FVector Location = FVector::ZeroVector;

	/** World time (GetTimeSeconds) the alert was raised. */
	UPROPERTY(BlueprintReadOnly, Category = RTSUnitTemplate)
	double StartTime = 0.0;

	/** Counts up per controller - lets the minimap play the alarm once per new alert. */
	UPROPERTY(BlueprintReadOnly, Category = RTSUnitTemplate)
	int32 Id = 0;

	/** The spot was inside the player's view when the alert was raised. */
	UPROPERTY(BlueprintReadOnly, Category = RTSUnitTemplate)
	bool bOnScreen = false;
};

/**
 * 
 */


UCLASS()
class RTSUNITTEMPLATE_API ACustomControllerBase : public AExtendedControllerBase
{
	GENERATED_BODY()

public:
	/**
	 * Ctrl+left click / double click: selects the units of the clicked unit's kind that are currently on screen.
	 * Tag invalid = same Blueprint class as ClickedUnit (what the clicks use); a valid tag = every unit carrying it.
	 */
	void SelectVisibleUnitsWithTag(FGameplayTag Tag, AUnitBase* ClickedUnit);

	/** Two left clicks on the same unit within this time select all units of its Blueprint on screen (like Ctrl+click). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Selection", meta = (ClampMin = "0.05", ClampMax = "1.0"))
	float DoubleClickSeconds = 0.5f;

	/** The OS reported the last left press as a double click (its own time and distance tolerance). Set in
	 *  ACameraControllerBase::InputKey, read and cleared by the selection (Client_ContinueSelectionAfterAbility). */
	bool bLeftDoubleClickPending = false;

private:
	TWeakObjectPtr<AUnitBase> LastClickedUnit;
	double LastClickTime = -1.0;

public:

protected:
	// /** If true, the formation will be recalculated on the next move command, even if the selection hasn't changed. */
	// UPROPERTY(BlueprintReadWrite, Category = "RTS")
	bool bForceFormationRecalculation = true;
	// 
	// /** Stores the calculated offset for each unit from the formation's center point. This preserves the formation shape. */
	TMap<AUnitBase*, FVector> UnitFormationOffsets;
	// 
	// /** A snapshot of the last group of units for which a formation was calculated. Used to detect changes in selection. */
	TArray<TWeakObjectPtr<AUnitBase>> LastFormationUnits;

	// Retry state for deferred follow-target commands
	FTimerHandle FollowRetryTimerHandle;
	int32 FollowRetryRemaining = 0;
	TArray<TWeakObjectPtr<AUnitBase>> PendingFollowUnits;
	TWeakObjectPtr<AUnitBase> PendingFollowTarget;
	bool PendingFollowAttackT = false;

	FTimerHandle MainHUDRetryTimerHandle;
	int32 MainHUDRetryCount = 0;

	// Helpers for follow-target deferral
	bool IsFollowCommandReady(const TArray<AUnitBase*>& Units);
	void ScheduleFollowRetry(const TArray<AUnitBase*>& Units, AUnitBase* FollowTarget, bool AttackT, int32 MaxAttempts = 8, float DelaySeconds = 0.5f);
	void Retry_Server_SetUnitsFollowTarget();
	void ExecuteFollowCommand(const TArray<AUnitBase*>& Units, AUnitBase* FollowTarget, bool AttackT);
	void ApplyTransportTags(const TArray<AUnitBase*>& Units, AUnitBase* FollowTarget);

	// Handles follow command on right-click. Returns true if a follow action was issued (and should early return)
	bool TryHandleFollowOnRightClick(const FHitResult& HitPawn);

	/**
	 * Detaches the selected units from their waypoint before a march order is issued.
	 *
	 * IdleStateProcessor writes StoredLocation back to the waypoint on EVERY idle tick
	 * as soon as FMassPatrolFragment::TargetWaypointLocation is set - and the rule directly
	 * below it makes the unit walk back to StoredLocation. The march order does set
	 * StoredLocation correctly, but it is overwritten on the next tick: the unit therefore
	 * ALWAYS returned to its original position. Whoever is commanded by hand
	 * loses its waypoint.
	 */
	void ClearWaypointForManualOrder(const TArray<AUnitBase*>& Units);

	/**
	 * The actual work, WITHOUT an authority check - runs on server AND client.
	 *
	 * The commanding client predicts the movement locally and keeps its own copy of
	 * NextWaypoint and FMassPatrolFragment. If that copy is not cleared as well, its own
	 * IdleStateProcessor sends the unit back home even though the server is clean.
	 */
	void ClearWaypointForManualOrderInternal(const TArray<AUnitBase*>& Units);

	// Tries to cancel active abilities for selected units. Returns true if any ability was canceled.
	bool TryCancelActiveAbilities();

public:
	/**
	 * Carries the waypoint detach to the server - without this it has NO effect on the client.
	 *
	 * RunUnitsAndSetWaypointsMass runs on the commanding client (it even predicts the movement
	 * there locally) and forwards the march order via
	 * Server_Batch_CorrectSetUnitMoveTargets. ClearWaypointForManualOrder was called directly
	 * next to it and bails out on !HasAuthority(): the order reached the server, the
	 * waypoint detach did not. The server kept NextWaypoint and TargetWaypointLocation, and
	 * the next idle tick brought the unit back home again. On a listen server this goes
	 * unnoticed, because the local controller there IS the authority.
	 *
	 * Deliberately a separate RPC and not built into Server_Batch_CorrectSetUnitMoveTargets: that one
	 * is also called by the rule-based AI, attack-move and the transporter. Clearing the waypoint there
	 * would destroy the AI's patrol behaviour.
	 */
	UFUNCTION(Server, Reliable, Category = RTSUnitTemplate)
	void Server_ClearWaypointForManualOrder(const TArray<AUnitBase*>& Units);


	/**
	 * Multi_SetMyTeamUnits selects the whole army once controllers are gathered. Turn this off
	 * where a pre-selected army is wrong - a recorded battle, a cinematic, a spectator view.
	 *
	 * LUX-ANPASSUNG (17.08.2026): default now OFF - Silvan: "I want no unit at all to be
	 * selected at game start." The game therefore starts with an empty selection.
	 * Shooting is unaffected: if an ability is triggered without a selection,
	 * the existing fallback to CameraUnitWithTag kicks in
	 * (ExtendedControllerBase::ActivateAbilitiesByIndex, ~line 1164) and selects the own
	 * unit itself at that moment.
	 * Whoever needs the old pre-selection ticks the box on the controller Blueprint again.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bSelectOwnUnitsOnMatchStart = false;
	AUnitBase* GetUnitFromHitResult(const FHitResult& Hit) const;

	/**
	 * Unit under the mouse cursor, reported by UMassUnitHoverProcessor.
	 *
	 * The processor tests the mouse ray at 10 Hz purely GEOMETRICALLY against the capsule or box of every
	 * Mass unit (FMassAgentCharacteristicsFragment::GetRadiusInDirection) - without any collision.
	 * So it already knows what is under the cursor, including buildings whose
	 * visible ISM has no collision at all.
	 *
	 * That is why it writes the result here instead of the click gathering it again via
	 * traces: one assignment per tenth of a second versus up to three line traces per
	 * click - and above all without having to enable collision anywhere for it, which would be
	 * expensive in an RTS with hundreds of units.
	 */
	UPROPERTY(BlueprintReadOnly, Category = RTSUnitTemplate)
	TWeakObjectPtr<AUnitBase> HoveredUnit;

	/** Called by the hover processor. Nullptr clears the entry. */
	void SetHoveredUnit(AUnitBase* InUnit) { HoveredUnit = InUnit; }

	/** Popup with a unit's live stats, shown on a plain left click on a unit the player cannot select (an enemy). None = off. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TSubclassOf<class UUnitStatsTooltipWidget> UnitStatsPopupClass;

	/** Shows UnitStatsPopupClass for Unit next to the mouse; the popup closes on the next left click or when the unit dies. */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void ShowUnitStatsPopup(AUnitBase* Unit);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HideUnitStatsPopup();

	/**
	 * The same popup for something that is no live unit - a replay proxy: header texts from UnitClass's defaults,
	 * the given values, the 3D window from PreviewSource's meshes. Closes when PreviewSource is gone. Returns the
	 * popup so the caller can keep its values current (UpdateStatsSnapshot).
	 */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	UUnitStatsTooltipWidget* ShowUnitStatsPopupForSnapshot(TSubclassOf<AUnitBase> UnitClass, const FUnitStatsValues& Values, AActor* PreviewSource);

	/**
	 * Set by the replay while it plays over the live match. A left click then belongs to the replay (it selects
	 * its proxies and opens their card); the live click handling - selection, the enemy popup - stays out. The
	 * live units are hidden or gone, a click on them (an enemy kept by the fog) opened the wrong card.
	 */
	UPROPERTY(BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bReplayViewing = false;

	UPROPERTY(Transient)
	TObjectPtr<class UUnitStatsTooltipWidget> UnitStatsPopup;

	void PlaceUnitStatsPopupAtCursor();
	/** Enemies: always in the bottom-left corner, right of the TaggedUnitSelector. */
	void PlaceUnitStatsPopupBottomLeft();
	void SetUnitStatsPopupSlot(const FVector2D& Position, const FVector2D& Alignment);

public:
	/** The popup of an enemy unit stands bottom left (right of the TaggedUnitSelector) instead of at the cursor. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|UnitStats")
	bool bEnemyStatsPopupBottomLeft = true;

	/** Gap to the TaggedUnitSelector's right edge and to the bottom of the screen (viewport units). Without a
	 *  selector on screen X is the distance to the left edge. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|UnitStats")
	FVector2D EnemyStatsPopupMargin = FVector2D(12.f, 12.f);


	/** Raises a minimap attack alert, unless one was raised nearby lately (UnderAttackAlertRadius / Cooldown). */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|AttackAlert")
	void ReportUnderAttack(const FVector& Location);

	/** Alerts still showing (younger than UnderAttackAlertDuration). */
	const TArray<FMinimapAttackAlert>& GetMinimapAttackAlerts() const { return MinimapAttackAlerts; }

	/** Off = no attack alerts for this controller. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|AttackAlert")
	bool bEnableUnderAttackAlerts = true;

	/** How long an alert shows on the minimap (seconds). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|AttackAlert", meta = (ClampMin = "0.1"))
	float UnderAttackAlertDuration = 3.f;

	/** A fight within this distance of a recent alert raises no new one (uu). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|AttackAlert", meta = (ClampMin = "0"))
	float UnderAttackAlertRadius = 1500.f;

	/** Seconds until the same area may raise an alert again. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|AttackAlert", meta = (ClampMin = "0"))
	float UnderAttackAlertCooldown = 8.f;

protected:
	UPROPERTY(Transient)
	TArray<FMinimapAttackAlert> MinimapAttackAlerts;

	/** Recent alert spots and times, kept for UnderAttackAlertCooldown (longer than the drawing). */
	TArray<TPair<FVector, double>> RecentAttackAlerts;

	int32 NextAttackAlertId = 1;

public:

	/**
	 * Trace under the cursor that leads to a clickable unit - across all three channels
	 * on which something clickable exists in this project.
	 *
	 * A single ECC_Pawn trace is not enough: buildings set their capsule to
	 * ECC_Pawn = Ignore in ABuildingBase::BeginPlay (units should be able to walk through them),
	 * and AWorkArea blocks exclusively ECC_Visibility - on Pawn and WorldDynamic it is set
	 * to Overlap, and a line trace only returns BLOCKING hits. The Pawn trace therefore went
	 * through both and, in the top-down view, hit the landscape behind them.
	 *
	 * The fallback `if (!HitPawn.bBlockingHit)` that used to be here was therefore ineffective:
	 * the landscape IS a blocking hit. So the termination condition is no longer
	 * "something was hit" but "a unit was resolved".
	 *
	 * @param OutHit  On success the hit that yields a unit; otherwise unchanged the
	 *                ECC_Pawn trace, so that ground-targeted abilities keep their point.
	 * @return        true if OutHit leads to a unit.
	 */
	bool GetSelectableHitUnderCursor(FHitResult& OutHit) const;

	virtual void BeginPlay() override;

	/** Drives the formation drag line: samples the cursor and polls for the right-mouse release. */
	virtual void Tick(float DeltaSeconds) override;

	UFUNCTION(NetMulticast, Reliable)
	void Multi_SetMyTeamUnits(const TArray<AActor*>& AllUnits);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float VisibilityUpdateInterval = 0.05f;

	UFUNCTION(NetMulticast, Reliable)
	void Multi_SetCamLocation(FVector NewLocation);

	UFUNCTION(NetMulticast, Reliable)
	void Multi_HideEnemyWaypoints();

	UFUNCTION(NetMulticast, Reliable)
	void Multi_InitFogOfWar();

	/**
	 * Cheat: fog of war off on this machine only. The fog post process is disabled, the
	 * minimap revealed, and UUnitVisibilityProcessor shows every unit - including ones spawned later,
	 * because the processor reads the flag on every pass. Not replicated; a new level
	 * (new controller) starts with fog again.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "Cheat")
	bool bFogOfWarCheatDisabled = false;

	UFUNCTION(BlueprintCallable, Category = "Cheat")
	void SetFogOfWarCheatDisabled(bool bDisabled);

	
	UFUNCTION(Client, Reliable)
	void AgentInit();
	
	// Counter for the diagnostics in CorrectSetUnitMoveTarget: how often a move target was set outside
	// the navigation mesh. Not static - the counter should restart per controller and thus per
	// PIE session. Deliberately WITHOUT UPROPERTY and outside any macro line: directly after
	// a UFUNCTION() the header parser takes the variable for a function (Error C: "Found '='
	// when expecting '('").
	int32 TargetOutsideCounter = 0;

	UFUNCTION(Server, Reliable, BlueprintCallable,  Category = RTSUnitTemplate)
	void CorrectSetUnitMoveTarget(
		UObject* WorldContextObject,
		AUnitBase* Unit,
		const FVector& NewTargetLocation,
		float DesiredSpeed = 300.0f,
		float AcceptanceRadius = 50.0f,
		bool AttackT = false);

	// Assign or clear a follow target for a set of units on the server.
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void Server_SetUnitsFollowTarget(const TArray<AUnitBase*>& Units, AUnitBase* FollowTarget, bool AttackT = false);

	// Single source of truth for nav-validated batch move targets. Given the per-unit raw targets,
	// returns targets where any point on a dirty (UNavArea_Obstacle) or off-navmesh area has been
	// snapped to the nearest valid point via ValidateAndAdjustGridLocation (whole-grid shift first,
	// per-point snap as a fallback). Returns the input unchanged when every point is already valid.
	// Called on the commanding client (right-click move) BEFORE prediction + RPC, and on the server,
	// so server and all clients use identical destinations (fixes client units appearing stuck while
	// the server moved them, when a formation slot landed off-nav/dirty).
	TArray<FVector> AdjustBatchTargetsForNav(const TArray<AUnitBase*>& Units, const TArray<FVector>& InTargets);

	/**
	 * Upper limit per client prediction RPC. 0 = unlimited, one packet for the whole order.
	 *
	 * There used to be a fixed split at 200 units here. It needlessly broke a single
	 * move order into several packets; 510 units come to about 12 KB and fit
	 * comfortably into one RPC. Only set this if an order actually hits a bunch limit.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	int32 ClientPredictMaxPerRPC = 0;

	/**
	 * Applies a batch move order.
	 *
	 * @param bTargetsAlreadyValidated  The caller has already run AdjustBatchTargetsForNav.
	 *        Without this flag the navmesh check ran TWICE over all targets in the server path -
	 *        one projection per target, the most expensive single item of the order.
	 */
	void ExecuteBatchMove(UObject* WorldContextObject,
		const TArray<AUnitBase*>& Units,
		const TArray<FVector>& NewTargetLocations,
		const TArray<float>& DesiredSpeeds,
		const TArray<float>& AcceptanceRadii,
		bool AttackT,
		bool bResetHoldPosition,
		bool bResetFollowTarget,
		bool bTargetsAlreadyValidated = false);

	/**
	 * Frame rate measurement case: selects all own units and sends them roaming after a
	 * rest phase.
	 *
	 * PURPOSE: the question "why do we drop from 60 to 45 fps when moving" can only be
	 * answered if BOTH states are measured in the same run and the boundary between them is known
	 * exactly. Clicked by hand, that moment is neither exact nor repeatable.
	 *
	 * The command sets CSV markers ("Standing", "Moving"), so the recording can later be split
	 * exactly at the boundary, and it can be triggered via -ExecCmds right at
	 * package startup - i.e. without editor and without input.
	 *
	 * @param RuheSekunden   How long to stand still before the order.
	 * @param Entfernung     How far the units should walk (uu).
	 */
	UFUNCTION(Exec, BlueprintCallable, Category = "RTSUnitTemplate|Performance")
	void RTSPerfTest(float StandSeconds = 15.f, float MarchSeconds = 60.f, float Distance = 9000.f);

	/** Puts the camera at a fixed viewpoint above the selection. See the source. */
	UFUNCTION(Exec, BlueprintCallable, Category = "RTSUnitTemplate|Performance")
	void RTSPerfTestFixCamera();

	/** Height of the measurement camera above the group centre (uu). */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|Performance")
	float RTSPerfTestCameraHeight = 2500.f;

	/** Spring arm length of the measurement camera (uu). Determines how much is in frame. */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|Performance")
	float RTSPerfTestCameraDistance = 3500.f;

	/** Selects all units of the own team. For measurements only. */
	UFUNCTION(Exec, BlueprintCallable, Category = "RTSUnitTemplate|Performance")
	void RTSSelectAllOwn();

	/**
	 * Spawns additional units of the own team. FOR MEASUREMENTS ONLY.
	 *
	 * PURPOSE: the target is 600 units at 60 fps, but the measurement map provides 510.
	 * Extrapolating from 510 to 600 does not hold, because the cost items grow at different rates:
	 * the avoidance computation superlinearly (denser crowds = more neighbours per unit), the
	 * obstacle snapshot linearly, the selection indicators only with the VISIBLE units.
	 * Three slopes cannot be merged into one straight line - so we measure.
	 */
	UFUNCTION(Exec, BlueprintCallable, Category = "RTSUnitTemplate|Performance")
	void RTSPerfSpawn(int32 Count = 90, int32 Id = -1, float Spread = 3000.f);

	/**
	 * Triggers an ability of the selected or controlled unit - WITHOUT a key press.
	 *
	 * PURPOSE: the Soldier's grenade and potion abilities do not respond, and whether the
	 * key press arrives at all cannot be seen from outside. This command runs
	 * exactly the same path as a key (ActivateAbilitiesByIndex), just from the
	 * console - which separates the ability from the INPUT PATH. Without that all that is left is
	 * guessing, and there was enough of that today.
	 *
	 * @param Arrayindex   0=Default, 1=Second (grenades), 2=Third, 3=Fourth (potions).
	 * @param InputIdRaw   Value of EGASAbilityInputID; 0=AbilityOne (first entry), 1=AbilityTwo ...
	 */
	UFUNCTION(Exec, BlueprintCallable, Category = "RTSUnitTemplate|Diagnose")
	void RTSTestAbility(int32 Arrayindex = 1, int32 InputIdRaw = 0);

	/** Starts the self-test if rts.ability.autotest > 0. Called from BeginPlay. */
	void StartAbilitySelfTest();

protected:
	/**
	 * One tick of the measurement case. Calls itself again until all phases are done.
	 *
	 * WHY ORDERS ARE REISSUED: a single march order is not enough. The units arrive
	 * and stand again - the recording would then contain a mix of both states,
	 * which is exactly what this measurement is meant to separate. So a new order goes out every
	 * RTSPerfTestOrderInterval seconds, alternating between two directions.
	 *
	 * WHY THE SELECTION IS REDONE EVERY TIME: the HUD constantly rebuilds SelectedUnits
	 * (HandleSelectionRectangle empties the list while bSelectFriendly is set). In the first
	 * attempt the selection was empty after 20 s and the march order went nowhere - the run
	 * therefore only measured standing still.
	 */
	void RTSPerfTestTick();

	FTimerHandle RTSPerfTestTimer;
	float RTSPerfTestDistance = 8000.f;
	float RTSPerfTestOrderInterval = 6.f;
	float RTSPerfTestStandSeconds = 15.f;
	float RTSPerfTestMoveSeconds = 60.f;
	double RTSPerfTestStart = 0.0;
	int32 RTSPerfTestPhase = 0;
	int32 RTSPerfTestOrderCount = 0;
	/** True when RTSPerfTest started the CSV capture itself and therefore also ends it. */
	bool bRTSPerfTestOwnsCsvCapture = false;

public:
	/** Sends an order's prediction to all clients. See ClientPredictMaxPerRPC. */
	void NotifyClientsOfBatchMove(
		const TArray<AUnitBase*>& Units,
		const TArray<FVector>& UsedTargets,
		const TArray<float>& DesiredSpeeds,
		const TArray<float>& AcceptanceRadii,
		bool AttackT,
		bool bResetHoldPosition,
		bool bResetFollowTarget,
		bool bOriginatorPredictsLocally);

	// Batched version to reduce per-unit RPC spamming when issuing group move orders
	// Now multicast so that all clients receive the movement updates, but invoked by a server wrapper
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)

	void Batch_CorrectSetUnitMoveTargets(
		UObject* WorldContextObject,
		const TArray<AUnitBase*>& Units,
		const TArray<FVector>& NewTargetLocations,
		const TArray<float>& DesiredSpeeds,
		const TArray<float>& AcceptanceRadii,
		bool AttackT = false,
		bool bResetHoldPosition = true,
		bool bResetFollowTarget = true);

	// Server wrapper to validate and then trigger the multicast from the authority.
	// bOriginatorPredictsLocally: set true when the calling client already applied local prediction
	// (e.g. right-click move) -> the server skips the Client_Predict round-trip back to that originator
	// to avoid double-applying. Other callers leave it false and keep receiving the round-trip.
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void Server_Batch_CorrectSetUnitMoveTargets(
		UObject* WorldContextObject,
		const TArray<AUnitBase*>& Units,
		const TArray<FVector>& NewTargetLocations,
		const TArray<float>& DesiredSpeeds,
		const TArray<float>& AcceptanceRadii,
		bool AttackT = false,
		bool bResetHoldPosition = true,
		bool bResetFollowTarget = true,
		bool bOriginatorPredictsLocally = false);

	// Client-side prediction: apply Run tag and local MoveTarget updates on each client.
	// Units are referenced by replicated UnitIndex (not actor pointers): object refs in RPCs null
	// out when their NetGUID isn't mapped at receive time (common under combat relevance churn),
	// whereas an int32 always serializes and the client resolves it locally via the binding cache.
	UFUNCTION(Client, Reliable)
	void Client_Predict_Batch_CorrectSetUnitMoveTargets(
		UObject* WorldContextObject,
		const TArray<int32>& UnitIndices,
		const TArray<FVector>& NewTargetLocations,
		const TArray<float>& DesiredSpeeds,
		const TArray<float>& AcceptanceRadii,
		bool AttackT = false,
		bool bResetHoldPosition = true,
		bool bResetFollowTarget = true);

	// Applies one unit's local move prediction (Run tag, MoveTarget/Pred fragment, state-tag cleanup).
	// Shared by the Client_Predict RPC handler (other clients, resolved via cache) and by the commanding
	// client's immediate local prediction (valid local refs, no server round-trip). The caller is
	// responsible for flushing deferred Mass commands afterwards (so a batch flushes once).
	//
	// Returns the unit's entity when it now MARCHES to the target (so the caller can form a
	// formation group from it), an invalid handle when the unit was skipped or keeps fighting.
	FMassEntityHandle ApplyMovePredictionToUnit(
		FMassEntityManager& EntityManager,
		UWorld* World,
		AUnitBase* Unit,
		const FVector& NewTargetLocation,
		float DesiredSpeed,
		float AcceptanceRadius,
		bool AttackT,
		bool bResetHoldPosition,
		bool bResetFollowTarget);

	/**
	 * Forms a formation group (UUnitFormationSubsystem) from the units of one move order, or
	 * releases them from their old group when the order is too small / queued with Shift.
	 * Used on the server (ExecuteBatchMove) AND on clients (move prediction), so both sides run
	 * the same formation simulation and the reconciler only has to absorb small differences.
	 * @param bRespectShift  false for orders received from the server: the local Shift key says
	 *                       nothing about how ANOTHER player issued the order.
	 */
	void ApplyFormationGroup(FMassEntityManager& EntityManager, UWorld* World,
		const TArray<FMassEntityHandle>& Entities, const TArray<FVector>& Targets,
		int32 CommandCount, bool bRespectShift);

	// Batch initialization of units without formation logic, projecting each to its own position on NavMesh.
	void Batch_KickUnits(const TArray<AUnitBase*>& Units);

	// Apply owner ability-key toggle on client and refresh UI
	UFUNCTION(Client, Reliable)
	void Client_ApplyOwnerAbilityKeyToggle(AUnitBase* Unit, const FString& Key, bool bEnable);

	// Apply team-wide ability-key toggle on client and refresh UI
	UFUNCTION(Client, Reliable)
	void Client_ApplyTeamAbilityKeyToggle(int32 TeamId, const FString& Key, bool bEnable);

	UFUNCTION(Server, Reliable, BlueprintCallable,  Category = RTSUnitTemplate)
	void CorrectSetUnitMoveTargetForAbility(
		UObject* WorldContextObject,
		AUnitBase* Unit,
		const FVector& NewTargetLocation,
		float DesiredSpeed = 300.0f,
		float AcceptanceRadius = 50.0f,
		bool AttackT = false);

	UFUNCTION(Server, Reliable)
	void LoadUnitsMass(const TArray<AUnitBase*>& UnitsToLoad, AUnitBase* Transporter);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	virtual void RightClickPressedMass();


	/** Returns the world location of a unit, handling Actor vs. ISM-instance. */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	FVector GetUnitWorldLocation(const AUnitBase* Unit) const;
	
	/** Computes offsets for an N-unit formation centered at (0,0), world-axis aligned. */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	TArray<FVector> ComputeSlotOffsets(const TArray<AUnitBase*>& Units, float Spacing = -1.0f) const;

	/**
	 * Computes offsets for an N-unit formation centered at (0,0), for the currently selected
	 * GridFormationShape. Forward is the direction the group is heading in and orients the
	 * directional shapes (Circle/HalfCircle/Triangle); pass a zero vector or use a grid shape
	 * to get the historical world-axis-aligned layout.
	 *
	 * The returned array is indexed by SLOT, not by unit - RecalculateFormation matches units to
	 * slots afterwards. Units are expected to be sorted by descending capsule radius (as
	 * RecalculateFormation does), because the ring/row capacity math sizes each ring from the
	 * largest unit still unplaced.
	 *
	 * OutSlotCapacities, when supplied, receives the radius each slot was sized for, parallel to
	 * the returned offsets. BuildCostMatrix needs this: without it the solver is free to drop a
	 * large unit into a slot that was spaced for a small one, and they visually overlap.
	 */
	TArray<FVector> ComputeSlotOffsetsDirectional(const TArray<AUnitBase*>& Units, float Spacing, const FVector& Forward, TArray<float>* OutSlotCapacities = nullptr) const;

	/** Per slot of the last ComputeSlotOffsetsDirectional: true = air layer slot (bLayerFlyersAboveGround). Empty = one layer. */
	mutable TArray<bool> LastSlotIsAirLayer;

	/** Slot capacities of the row/column grid for Units (same math as BuildCostMatrix without explicit capacities). */
	TArray<float> ComputeGridSlotCapacities(const TArray<AUnitBase*>& Units) const;

	/** Average direction the group will travel in, from the selection's centroid towards TargetCenter. Falls back to +X. */
	FVector ComputeApproachDirection(const TArray<AUnitBase*>& Units, const FVector& TargetCenter) const;

	/**
	 * Builds an N×N cost matrix of squared distances from units to slots, with size-compatibility penalties.
	 * SlotCapacities is the per-slot radius allowance from ComputeSlotOffsetsDirectional. When it is
	 * empty the capacities are re-derived from the row/column grid, which is only meaningful for the
	 * grid-based shapes.
	 */
	TArray<TArray<float>> BuildCostMatrix(
		const TArray<AUnitBase*>& Units,
		const TArray<FVector>& SlotOffsets,
		const FVector& TargetCenter,
		const TArray<float>& SlotCapacities = TArray<float>()) const;
	

	/**
	 * From how many units on the assignment is solved greedily instead of optimally.
	 *
	 * PURPOSE: RTSAssignmentSolver::SolveHungarian solves the unit->formation slot assignment OPTIMALLY, but needs
	 * O(n^3) for it. With 510 units that is about 133 million steps - measured on
	 * 17.09.2026 on LevelSix: a right click cost 200-242 ms, of which 238 ms went into
	 * exactly this call. All other parts of the click together were at 2.6 ms.
	 *
	 * That also explains why it only showed with MANY units: half the count means an
	 * eighth of the time. At 255 units it is still about 25 ms, at 100 not even 2 ms.
	 *
	 * Below the threshold the optimal solution stays - it is cheap there and its
	 * advantage most visible. Above it RTSAssignmentSolver::SolveGreedy assigns: each unit gets
	 * the cheapest still-free slot. That is O(n^2), so about 260,000
	 * steps at 510 units instead of 133 million, and gives a very similar picture for a formation
	 * grid - the slots are presorted by radius anyway.
	 *
	 * 0 or less always forces the optimal solution (old behaviour).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	int32 FormationHungarianMaxUnits = 120;

	/** Determines if the formation needs to be recalculated. */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	bool ShouldRecalculateFormation() const;

	/** Invalidates the cached slot offsets so the next move order re-solves them (e.g. after a shape change). */
	virtual void ForceFormationRecalculation() override;
	
	/** Recalculates and stores unit formation offsets around TargetCenter. */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void RecalculateFormation(const FVector& TargetCenter, float Spacing = -1.0f);

	/** Validates and adjusts a target location and formation offsets to fit on the NavMesh. */
	bool ValidateAndAdjustGridLocation(const TArray<AUnitBase*>& Units, FVector& InOutLocation, TArray<FVector>& OutOffsets, float& OutSpacing);

	/** Returns true if the location is within any recently marked dirty area (obstacle). */

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SetHoldPositionOnSelectedUnits();

	UFUNCTION(Server, Reliable, BlueprintCallable,  Category = RTSUnitTemplate)
	void SetHoldPositionOnUnit(AUnitBase* Unit);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void RunUnitsAndSetWaypointsMass(FHitResult Hit);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void LeftClickPressedMass();

	// Server will process dragged abilities under cursor for selected units. If it does not early return,
	// it will notify the owning client to continue with selection logic.
	UFUNCTION(Server, Reliable)
	void Server_HandleAbilityUnderCursor(const TArray<AUnitBase*>& Units, const FHitResult& HitPawn, bool bWorkAreaIsSnapped, USoundBase* InDropWorkAreaFailedSound, bool bHasClientWorkAreaTransform, FTransform ClientWorkAreaTransform, int32 InAbilityIndex);

	// Owning client continues with selection under cursor when server indicates no early return.
	UFUNCTION(Client, Reliable)
	void Client_ContinueSelectionAfterAbility(const FHitResult& HitPawn, bool bFromCooldown = false, bool bResetFlagOnly = false);

	UFUNCTION(Server, Reliable, Blueprintable,  Category = RTSUnitTemplate)
	void LeftClickAttackMass(const TArray<AUnitBase*>& Units, const TArray<FVector>& Locations, bool AttackT, AActor* CursorHitActor = nullptr);

	UFUNCTION(Server, Reliable, Blueprintable,  Category = RTSUnitTemplate)
	void LeftClickAMoveUEPFMass(const TArray<AUnitBase*>& Units, const TArray<FVector>& Locations, bool AttackT);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void LeftClickReleasedMass();

	// ------------------------------------------------------------------------------------------
	// STICKY SELECTION AFTER ALT+TAB (01.10.2026).
	//
	// AltIsPressed/IsCtrlPressed/IsShiftPressed are own flags, not a query of the key. With
	// Alt+Tab the release of Alt never arrives - AltIsPressed stayed true, every left click ran
	// into the Alt branch (destroy build site, cancel abilities) instead of selecting, and
	// ActivateKeyboardAbilitiesOnMultipleUnits returned immediately. Since LockAlways you can
	// only leave the window via Alt+Tab, which is why it only showed up since then.
	// ------------------------------------------------------------------------------------------

	/** The engine calls this when the viewport loses focus (UGameViewportClient::LostFocus). */
	virtual void FlushPressedKeys() override;

	/** Resets all modifier flags and an open left click. Reason ends up in the diagnostics. */
	void ResetModifierKeyFlags(const TCHAR* Reason);

	/**
	 * Compares the flags with the real key state (Slate) and resets stale ones.
	 * Only call event-driven (click, key press) - no tick. Only for the local
	 * human player; the RL agent sets Alt/Ctrl itself and must not be corrected.
	 */
	// bRequireFocus=false for callers that just RECEIVED a key: the key itself proves the window has focus
	// (FApp::HasFocus lags behind after Alt+Tab, and the heal was skipped exactly then).
	void HealStaleModifierFlags(const TCHAR* Where, bool bRequireFocus = true);

	/** One line in Saved/SelectionDiag.csv with the whole selection state. Switch: rts.selection.diag */
	void WriteSelectionDiag(const TCHAR* Where, const TCHAR* Outcome);

	bool IsHumanLocalPlayer() const;

	// ------------------------------------------------------------------------------------------
	// Formation drag line: hold right mouse (move) or left mouse while attack-move is armed,
	// drag out a line, and on release the selection spreads evenly along it.
	//
	// All of this is client-local. Only the finished order crosses to the server, and it crosses
	// as final world locations through the existing batch RPCs - the server never learns that a
	// line was involved.
	// ------------------------------------------------------------------------------------------

	/** True while the player is holding the button down after a valid drag start. */
	UPROPERTY(BlueprintReadOnly, Category = "Formation Settings")
	bool bFormationLineDragActive = false;

	/**
	 * Height of the horizontal plane on which the formation line is dragged.
	 *
	 * Taken from the start point when the gesture begins. Without this fixed plane the
	 * line followed the terrain height under the cursor and shifted when dragging over hills.
	 */
	float FormationLinePlaneZ = 0.f;

	/**
	 * AttackToggled as captured at press time. HandleAttackMovePressed clears AttackToggled at the
	 * end of the press, so by release time the original intent is gone unless we cache it here.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "Formation Settings")
	bool bFormationLineDragIsAttackMove = false;

	/**
	 * Which button started the gesture, so the matching release finishes it. This is NOT fixed per
	 * feature: SwapAttackMove (toggled in the control widget) moves attack-move from the left
	 * button to the right one, and then BOTH the move drag and the attack-move drag live on the
	 * right button, told apart by AttackToggled.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "Formation Settings")
	bool bFormationLineDragFromRightMouse = false;

	/**
	 * The units captured when the drag started. The order is issued to THESE, not to the live
	 * SelectedUnits: a box-select begun mid-gesture (perfectly possible while the other button is
	 * held) rewrites SelectedUnits, and without the snapshot the line would be handed to whatever
	 * the player happened to box afterwards.
	 */
	TArray<TWeakObjectPtr<AUnitBase>> FormationLineDragUnits;

	/** Hard ceiling on the min-spacing widening, so a huge selection cannot fling units off the map. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Formation Settings", meta = (ClampMin = "100.0"))
	float FormationLineMaxLength = 20000.f;

	/**
	 * The raw cursor trail sampled during the drag. The formation follows this path, so the player
	 * can lay units out along a curve, not just a straight line. A straight drag simplifies back
	 * down to two points, so the straight case behaves exactly as before.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "Formation Settings")
	TArray<FVector> FormationLinePath;

	/** Minimum cursor travel before another path sample is recorded. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Formation Settings", meta = (ClampMin = "10.0"))
	float FormationPathSampleDistance = 75.f;

	/**
	 * Douglas-Peucker tolerance. Deviations smaller than this are flattened away, so a hand that
	 * wobbles while dragging "straight" still produces a straight line, while a deliberate curve
	 * keeps its shape. Set to 0 to follow the raw trail exactly.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Formation Settings", meta = (ClampMin = "0.0"))
	float FormationPathSimplifyTolerance = 130.f;

	/** Bound on stored samples, so a very long drag cannot grow without limit. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Formation Settings", meta = (ClampMin = "8", ClampMax = "2048"))
	int32 FormationPathMaxSamples = 512;

	UPROPERTY(BlueprintReadOnly, Category = "Formation Settings")
	FVector FormationLineStartWorld = FVector::ZeroVector;

	UPROPERTY(BlueprintReadOnly, Category = "Formation Settings")
	FVector FormationLineEndWorld = FVector::ZeroVector;

	/** Drag length in world units below which the gesture is treated as a plain click, not a line. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Formation Settings", meta = (ClampMin = "1.0"))
	float FormationLineDragThreshold = 150.f;

	/**
	 * Minimum time (seconds) the button must be held before the gesture can become a line.
	 * The world threshold above alone was far too sensitive: 150 uu are only a few pixels at RTS
	 * camera height, so a slightly shaky click already armed a line - and with
	 * bFormationLineEnforceMinSpacing that tiny line was widened up to FormationLineMaxLength
	 * (measured 07.10.2026: 200 m wide lines from plain clicks with 92 units).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Formation Settings", meta = (ClampMin = "0.0"))
	float FormationLineHoldTime = 0.25f;

	/** Minimum cursor travel ON SCREEN (pixels) before the gesture can become a line. Independent of camera height. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Formation Settings", meta = (ClampMin = "0.0"))
	float FormationLineDragThresholdPixels = 30.f;

	/** Latched once hold time AND pixel travel were both reached; a line can only be issued after that. */
	bool bFormationLineDragArmed = false;
	double FormationLineDragStartTime = 0.0;
	FVector2D FormationLineDragStartScreen = FVector2D::ZeroVector;

	/**
	 * When the drawn line is too short to hold the selection without the units interpenetrating,
	 * widen it symmetrically about its midpoint. Turn this off to honour the drawn endpoints
	 * exactly and let Mass avoidance sort out the crowding.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Formation Settings")
	bool bFormationLineEnforceMinSpacing = true;

	/** True when a drag is running AND long enough to count as a line. Drives the HUD preview. */
	UFUNCTION(BlueprintCallable, Category = "Formation Settings")
	bool IsFormationLineDragValid() const;

	/**
	 * Whether a formation drag may start right now: a real group is selected and no other
	 * mouse-driven mode (work-area placement, ability targeting, unit dragging, waypoint queueing,
	 * tab overlay) owns the gesture.
	 */
	UFUNCTION(BlueprintCallable, Category = "Formation Settings")
	bool CanStartFormationLineDrag() const;

	/** Latches the drag origin. Call only after CanStartFormationLineDrag(). */
	void BeginFormationLineDrag(const FVector& StartWorld, bool bAttackMove, bool bFromRightMouse);

	/** Called every frame from Tick while the button is held. */
	void UpdateFormationLineDrag(const FVector& CurrentWorld);

	/** Drops the gesture without issuing anything (menu opened, selection lost, controls blocked). */
	UFUNCTION(BlueprintCallable, Category = "Formation Settings")
	void CancelFormationLineDrag();

	/** Can this unit actually be sent to a line slot? Buildings, dead and immobile units cannot. */
	UFUNCTION(BlueprintCallable, Category = "Formation Settings")
	bool IsUnitEligibleForFormationLine(const AUnitBase* Unit) const;

	/**
	 * The polyline the order will ACTUALLY use for NumUnits: the sampled cursor trail, simplified,
	 * and extended along its end tangents when it is too short to hold them all without overlap
	 * (clamped to FormationLineMaxLength).
	 */
	void GetEffectiveFormationPath(int32 NumUnits, float MaxUnitRadius, TArray<FVector>& OutPath) const;

	/** Evenly spaced world points BY ARC LENGTH along Path. Returns exactly NumPoints entries. */
	static TArray<FVector> DistributeAlongPath(const TArray<FVector>& Path, int32 NumPoints);

	/**
	 * The single source of truth for both the HUD preview and the issued order: the eligible units
	 * in slot order, the polyline to draw, and one world slot per unit. Computing both from one
	 * place is what keeps the preview from promising something the release does not deliver.
	 */
	bool BuildFormationLineOrder(TArray<AUnitBase*>& OutUnits, TArray<FVector>& OutPath, TArray<FVector>& OutSlots) const;

	/**
	 * Evenly spaced world points along the current path, ordered start to end. Honours
	 * bFormationLineEnforceMinSpacing. Returns exactly Units.Num() entries, or empty on failure.
	 */
	UFUNCTION(BlueprintCallable, Category = "Formation Settings")
	TArray<FVector> ComputeFormationLinePoints(const TArray<AUnitBase*>& Units) const;

	/**
	 * Ends the gesture on release of bFromRightMouse's button. No-ops when the released button is
	 * not the one that started the drag. If the drag was long enough, distributes the selection
	 * along the line and returns true; otherwise clears the state and returns false, leaving the
	 * order that was already issued at press time in place.
	 */
	bool FinishFormationLineDrag(bool bFromRightMouse);

	// Minimap-specific commands
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void RightClickPressedMassMinimap(const FVector& GroundLocation);
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void LeftClickPressedMassMinimapAttack(const FVector& GroundLocation);
	// Updates the Fog Mask using visible units
	UFUNCTION()
	void UpdateFogMaskWithCircles(const TArray<FMassEntityHandle>& Entities);

	UFUNCTION()
	void UpdateMinimap(const TArray<FMassEntityHandle>& Entities);

	UFUNCTION(NetMulticast, Reliable)
	void Multi_SetupPlayerMiniMap();

	UFUNCTION(Client, Reliable)
	void Client_ReceiveCooldown(int32 AbilityIndex, float RemainingTime);

	UFUNCTION(Server, Reliable)
	void Server_RequestCooldown(AUnitBase* Unit, int32 AbilityIndex, UGameplayAbilityBase* Ability);

	/**
	 * Cooldown shown on an ability button when several selected units own that ability: the SHORTEST time
	 * left among them (0 as soon as one of them is ready), because pressing the button fires on the ready
	 * ones. Workers keep Server_RequestCooldown (their own unit only).
	 */
	UFUNCTION(Server, Reliable)
	void Server_RequestCooldownForUnits(const TArray<AUnitBase*>& Units, int32 AbilityIndex, TSubclassOf<UGameplayAbilityBase> AbilityClass);

	/**
	 * Grants an ability to ALL own units of an animal class (02.09.2026).
	 * The AbilityChooser previously worked only on the one selected unit. Points go
	 * only to units that have some - the rest is silently skipped, just as
	 * SpendAbilityPoints does individually.
	 */
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = "RTSUnitTemplate|Abilities")
	void Server_SpendAbilityPointsForTier(FGameplayTag TierTag, EGASAbilityInputID AbilityID, int32 AbilityIndex);

	/** Does at least one own unit of this animal class still have ability points? */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|Abilities")
	bool TierHasUnitsWithAbilityPoints(FGameplayTag TierTag) const;

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void RequestSetTeam(int32 NewTeamId);

	UFUNCTION(Server, Reliable)
	void Server_SetPendingTeam(int32 TeamId);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool SwapAttackMove = false;

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleAttackMovePressed();

	void ShowFriendlyHealthbars();

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float LastHealthBarPingTime = -100.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TArray<TSubclassOf<class UUserWidget>> MainHUDs;

	UPROPERTY(BlueprintReadOnly, Category = RTSUnitTemplate)
	class UUserWidget* MainHUDInstance;

	UFUNCTION(Client, Reliable)
	void Client_InitializeMainHUD();

	UFUNCTION(BlueprintCallable, Category = "Mass")
	void Batch_RemoveRotateToMouseTag();
	
	void Retry_InitializeMainHUD();

protected:
	UPROPERTY()
	AMinimapActor* CachedMinimapActor = nullptr;

	bool bStopMinimapSearch = false;
	float MinimapSearchEndTime = 0.0f;
	
	
	/** The extent used when projecting a point to the NavMesh to validate move commands. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|Navigation")
	FVector NavMeshProjectionExtent = FVector(50.f, 50.f, 250.f);

private:
	bool bDeselectOnNextClick = false;
	/** The last left click was sent to the server for an aimed ability: its answer must not open the enemy stats popup. */
	bool bClickWasForAbility = false;
};
