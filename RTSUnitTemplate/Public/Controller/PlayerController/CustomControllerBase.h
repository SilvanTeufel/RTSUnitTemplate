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
	 * Loest die ausgewaehlten Einheiten von ihrem Wegpunkt, bevor ein Marschbefehl ergeht.
	 *
	 * IdleStateProcessor schreibt StoredLocation in JEDEM Idle-Takt auf den Wegpunkt zurueck,
	 * sobald FMassPatrolFragment::TargetWaypointLocation gesetzt ist - und die Regel direkt
	 * darunter laesst die Einheit zu StoredLocation zurueck laufen. Der Marschbefehl setzt
	 * StoredLocation zwar korrekt, wird aber im naechsten Takt ueberschrieben: die Einheit
	 * kehrte deshalb IMMER an ihre Ursprungsposition zurueck. Wer von Hand befehligt wird,
	 * verliert seinen Wegpunkt.
	 */
	void ClearWaypointForManualOrder(const TArray<AUnitBase*>& Units);

	/**
	 * Die eigentliche Arbeit, OHNE Berechtigungspruefung - laeuft auf Server UND Client.
	 *
	 * Der befehlende Client sagt die Bewegung lokal voraus und haelt dabei seine eigene Kopie von
	 * NextWaypoint und FMassPatrolFragment. Wird die nicht mitgeloescht, schickt sein eigener
	 * IdleStateProcessor die Einheit wieder nach Hause, obwohl der Server sauber ist.
	 */
	void ClearWaypointForManualOrderInternal(const TArray<AUnitBase*>& Units);

	// Tries to cancel active abilities for selected units. Returns true if any ability was canceled.
	bool TryCancelActiveAbilities();

public:
	/**
	 * Traegt das Loesen vom Wegpunkt auf den Server - ohne das wirkt es beim Client NICHT.
	 *
	 * RunUnitsAndSetWaypointsMass laeuft auf dem befehlenden Client (es sagt die Bewegung dort
	 * sogar lokal voraus) und schickt den Marschbefehl ueber
	 * Server_Batch_CorrectSetUnitMoveTargets weiter. ClearWaypointForManualOrder wurde daneben
	 * direkt gerufen und steigt bei !HasAuthority() aus: der Befehl kam beim Server an, das
	 * Loesen vom Wegpunkt nicht. Der Server behielt NextWaypoint und TargetWaypointLocation, und
	 * der naechste Idle-Takt holte die Einheit wieder nach Hause. Beim Listen-Server faellt das
	 * nicht auf, weil der lokale Controller dort die Autoritaet IST.
	 *
	 * Bewusst ein eigener RPC und nicht in Server_Batch_CorrectSetUnitMoveTargets eingebaut: den
	 * rufen auch die Regel-KI, die Angriffsbewegung und der Transporter. Dort den Wegpunkt zu
	 * loeschen wuerde das Patrouillenverhalten der KI zerstoeren.
	 */
	UFUNCTION(Server, Reliable, Category = RTSUnitTemplate)
	void Server_ClearWaypointForManualOrder(const TArray<AUnitBase*>& Units);


	/**
	 * Multi_SetMyTeamUnits selects the whole army once controllers are gathered. Turn this off
	 * where a pre-selected army is wrong - a recorded battle, a cinematic, a spectator view.
	 *
	 * LUX-ANPASSUNG (17.08.2026): Vorgabe jetzt AUS - Silvan: "Ich will dass beim Spielstart
	 * garkeine Einheit selektiert ist." Das Spiel beginnt damit mit leerer Auswahl.
	 * Das Schiessen bleibt davon unberuehrt: wird eine Faehigkeit ohne Auswahl ausgeloest,
	 * greift der vorhandene Rueckfall auf CameraUnitWithTag
	 * (ExtendedControllerBase::ActivateAbilitiesByIndex, ~Z. 1164) und selektiert die eigene
	 * Einheit in dem Moment selbst.
	 * Wer die alte Vorauswahl braucht, setzt den Haken am Controller-Blueprint wieder.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bSelectOwnUnitsOnMatchStart = false;
	AUnitBase* GetUnitFromHitResult(const FHitResult& Hit) const;

	/**
	 * Einheit unter dem Mauszeiger, gemeldet von UMassUnitHoverProcessor.
	 *
	 * Der Processor prueft den Mausstrahl mit 10 Hz rein GEOMETRISCH gegen Kapsel bzw. Box jeder
	 * Mass-Einheit (FMassAgentCharacteristicsFragment::GetRadiusInDirection) - ohne jede Kollision.
	 * Er weiss damit laengst, was unter dem Zeiger liegt, und zwar auch bei Gebaeuden, deren
	 * sichtbare ISM gar keine Kollision hat.
	 *
	 * Deshalb schreibt er das Ergebnis hierher, statt dass der Klick es sich noch einmal ueber
	 * Spuren zusammensucht: eine Zuweisung je Zehntelsekunde gegen bis zu drei Linienspuren je
	 * Klick - und vor allem ohne dafuer irgendwo Kollision einschalten zu muessen, was in einem
	 * RTS mit hunderten Einheiten teuer waere.
	 */
	UPROPERTY(BlueprintReadOnly, Category = RTSUnitTemplate)
	TWeakObjectPtr<AUnitBase> HoveredUnit;

	/** Vom Hover-Processor gerufen. Nullptr loescht den Eintrag. */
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
	 * Spur unter dem Cursor, die auf eine anklickbare Einheit fuehrt - ueber alle drei Kanaele,
	 * auf denen im Projekt etwas Anklickbares liegt.
	 *
	 * Eine einzelne ECC_Pawn-Spur reicht nicht: Gebaeude setzen ihre Kapsel in
	 * ABuildingBase::BeginPlay auf ECC_Pawn = Ignore (Einheiten sollen durch sie hindurchlaufen),
	 * und AWorkArea blockt ausschliesslich ECC_Visibility - auf Pawn und WorldDynamic steht sie
	 * auf Overlap, und eine Linienspur liefert nur BLOCKIERENDE Treffer. Die Pawn-Spur ging
	 * deshalb durch beide hindurch und traf in der Draufsicht das Landscape dahinter.
	 *
	 * Der frueher hier stehende Rueckfall `if (!HitPawn.bBlockingHit)` war dadurch wirkungslos:
	 * das Landscape IST ein blockierender Treffer. Abbruchbedingung ist deshalb nicht mehr
	 * "irgendetwas getroffen", sondern "eine Einheit aufgeloest".
	 *
	 * @param OutHit  Bei Erfolg der Treffer, der eine Einheit ergibt; sonst unveraendert die
	 *                ECC_Pawn-Spur, damit bodenzielende Faehigkeiten ihren Punkt behalten.
	 * @return        true, wenn OutHit auf eine Einheit fuehrt.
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
	 * Cheat: Fog of War nur auf diesem Rechner aus. Der Fog-PostProcess wird abgeschaltet, die
	 * Minimap aufgedeckt, und UUnitVisibilityProcessor zeigt jede Einheit - auch spaeter gespawnte,
	 * weil der Processor die Flagge bei jedem Durchlauf liest. Nicht repliziert; ein neues Level
	 * (neuer Controller) beginnt wieder mit Nebel.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "Cheat")
	bool bFogOfWarCheatDisabled = false;

	UFUNCTION(BlueprintCallable, Category = "Cheat")
	void SetFogOfWarCheatDisabled(bool bDisabled);

	
	UFUNCTION(Client, Reliable)
	void AgentInit();
	
	// Zaehler fuer die Diagnose in CorrectSetUnitMoveTarget: wie oft ein Bewegungsziel ausserhalb des
	// Navigationsnetzes gesetzt wurde. Kein static - der Zaehler soll pro Controller und damit pro
	// PIE-Sitzung neu beginnen. Bewusst OHNE UPROPERTY und ausserhalb jeder Makro-Zeile: direkt hinter
	// einem UFUNCTION() haelt der Header-Parser die Variable fuer eine Funktion (Error C: "Found '='
	// when expecting '('").
	int32 ZielAusserhalbZaehler = 0;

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
	 * Obergrenze je Client-Vorhersage-RPC. 0 = unbegrenzt, ein Paket fuer den ganzen Befehl.
	 *
	 * Frueher stand hier eine feste Teilung bei 200 Einheiten. Sie zerlegte einen einzigen
	 * Bewegungsbefehl ohne Not in mehrere Pakete; 510 Einheiten ergeben rund 12 KB und passen
	 * bequem in eine RPC. Nur setzen, wenn ein Befehl tatsaechlich an eine Bunch-Grenze stoesst.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	int32 ClientPredictMaxPerRPC = 0;

	/**
	 * Setzt einen Batch-Bewegungsbefehl um.
	 *
	 * @param bTargetsAlreadyValidated  Der Aufrufer hat AdjustBatchTargetsForNav schon laufen
	 *        lassen. Ohne dieses Kennzeichen lief die Navmesh-Pruefung im Serverpfad ZWEIMAL ueber
	 *        alle Ziele - je Ziel eine Projektion, der teuerste Einzelposten des Befehls.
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
	 * Messfall fuer die Bildrate: waehlt alle eigenen Einheiten und schickt sie nach einer
	 * Ruhephase auf Wanderschaft.
	 *
	 * WOFUER: die Frage "warum fallen wir beim Bewegen von 60 auf 45 fps" laesst sich nur
	 * beantworten, wenn man BEIDE Zustaende im selben Lauf misst und die Grenze dazwischen genau
	 * kennt. Von Hand geklickt ist dieser Zeitpunkt weder exakt noch wiederholbar.
	 *
	 * Der Befehl setzt CSV-Marken ("Standing", "Moving"), sodass sich die Aufzeichnung
	 * hinterher exakt an der Grenze teilen laesst, und laesst sich ueber -ExecCmds direkt beim
	 * Start des Pakets ausloesen - also ohne Editor und ohne Eingabe.
	 *
	 * @param RuheSekunden   Wie lange vor dem Befehl stillgestanden wird.
	 * @param Entfernung     Wie weit die Einheiten laufen sollen (uu).
	 */
	UFUNCTION(Exec, BlueprintCallable, Category = "RTSUnitTemplate|Performance")
	void RTSPerfTest(float StandSeconds = 15.f, float MarchSeconds = 60.f, float Distance = 9000.f);

	/** Setzt die Kamera auf einen festen Standpunkt ueber der Auswahl. Siehe die Quelle. */
	UFUNCTION(Exec, BlueprintCallable, Category = "RTSUnitTemplate|Performance")
	void RTSPerfTestFixCamera();

	/** Hoehe der Messkamera ueber dem Gruppenmittelpunkt (uu). */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|Performance")
	float RTSPerfTestCameraHeight = 2500.f;

	/** Federarmlaenge der Messkamera (uu). Bestimmt, wieviel im Bild ist. */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|Performance")
	float RTSPerfTestCameraDistance = 3500.f;

	/** Waehlt alle Einheiten des eigenen Teams. Nur fuer Messungen. */
	UFUNCTION(Exec, BlueprintCallable, Category = "RTSUnitTemplate|Performance")
	void RTSSelectAllOwn();

	/**
	 * Spawnt zusaetzliche Einheiten des eigenen Teams. NUR FUER MESSUNGEN.
	 *
	 * WOFUER: die Vorgabe lautet 600 Einheiten bei 60 fps, die Messkarte stellt aber 510.
	 * Eine Hochrechnung von 510 auf 600 traegt nicht, weil die Posten verschieden steil wachsen:
	 * die Ausweichrechnung ueberproportional (dichtere Pulks = mehr Nachbarn je Einheit), der
	 * Hindernis-Schnappschuss linear, die Auswahlindikatoren nur mit den SICHTBAREN Einheiten.
	 * Drei Steigungen lassen sich nicht zu einer Geraden zusammenfassen - also wird gemessen.
	 */
	UFUNCTION(Exec, BlueprintCallable, Category = "RTSUnitTemplate|Performance")
	void RTSPerfSpawn(int32 Count = 90, int32 Id = -1, float Spread = 3000.f);

	/**
	 * Loest eine Faehigkeit der ausgewaehlten bzw. gesteuerten Einheit aus - OHNE Tastendruck.
	 *
	 * WOFUER: die Granaten- und Trankfaehigkeiten des Soldiers reagieren nicht, und ob der
	 * Tastendruck ueberhaupt ankommt, laesst sich von aussen nicht sehen. Mit diesem Befehl
	 * laeuft genau derselbe Weg wie bei einer Taste (ActivateAbilitiesByIndex), nur eben aus
	 * der Konsole - damit ist die Faehigkeit vom EINGABEWEG trennbar. Ohne das bleibt nur
	 * Raten, und davon war heute genug.
	 *
	 * @param Arrayindex   0=Default, 1=Second (Granaten), 2=Third, 3=Fourth (Traenke).
	 * @param InputIdRoh   Wert von EGASAbilityInputID; 0=AbilityOne (erster Eintrag), 1=AbilityTwo ...
	 */
	UFUNCTION(Exec, BlueprintCallable, Category = "RTSUnitTemplate|Diagnose")
	void RTSTestAbility(int32 Arrayindex = 1, int32 InputIdRoh = 0);

	/** Startet den Selbsttest, wenn rts.ability.autotest > 0 ist. Aus BeginPlay gerufen. */
	void StarteFaehigkeitsSelbsttest();

protected:
	/**
	 * Ein Takt des Messfalls. Ruft sich selbst wieder auf, bis alle Phasen durch sind.
	 *
	 * WARUM NACHBEFOHLEN WIRD: ein einziger Marschbefehl reicht nicht. Die Einheiten kommen an
	 * und stehen wieder - die Aufzeichnung enthielte dann eine Mischung aus beiden Zustaenden,
	 * und genau die will diese Messung ja trennen. Deshalb geht alle RTSPerfTestOrderInterval
	 * Sekunden ein neuer Befehl raus, abwechselnd in zwei Richtungen.
	 *
	 * WARUM JEDES MAL NEU GEWAEHLT WIRD: das HUD baut SelectedUnits laufend neu auf
	 * (HandleSelectionRectangle leert die Liste, solange bSelectFriendly gesetzt ist). Im ersten
	 * Anlauf war die Auswahl nach 20 s leer und der Marschbefehl lief ins Leere - der Lauf
	 * mass dadurch nur Stillstand.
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
	/** Schickt die Vorhersage eines Befehls an alle Clients. Siehe ClientPredictMaxPerRPC. */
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
	
	/** Solves the assignment problem (Hungarian) on the given cost matrix. */
	TArray<int32> SolveHungarian(const TArray<TArray<float>>& Matrix) const;

	/**
	 * Ab wievielen Einheiten die Assignment gierig statt optimal geloest wird.
	 *
	 * WOFUER: SolveHungarian loest die Assignment Einheit->Formationsplatz OPTIMAL, braucht dafuer
	 * aber O(n^3). Bei 510 Einheiten sind das rund 133 Millionen Schritte - gemessen am
	 * 17.09.2026 auf LevelSix: ein Rechtsklick kostete 200-242 ms, und davon entfielen 238 ms auf
	 * genau diesen Aufruf. Alle uebrigen Teile des Klicks zusammen lagen bei 2,6 ms.
	 *
	 * Das erklaert auch, warum es nur bei VIELEN Einheiten auffiel: halbe Anzahl heisst ein
	 * Achtel der Zeit. Bei 255 Einheiten sind es noch rund 25 ms, bei 100 keine 2 ms mehr.
	 *
	 * Unterhalb der Schwelle bleibt es bei der optimalen Loesung - dort ist sie billig und ihr
	 * Vorteil am ehesten sichtbar. Darueber ordnet SolveAssignmentGreedy zu: jede Einheit bekommt
	 * den billigsten noch freien Platz. Das ist O(n^2), also bei 510 Einheiten rund 260.000
	 * Schritte statt 133 Millionen, und liefert bei einem Formationsgitter ein sehr aehnliches
	 * Bild - die Plaetze sind ohnehin nach Radius vorsortiert.
	 *
	 * 0 oder kleiner erzwingt immer die optimale Loesung (altes Verhalten).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	int32 FormationHungarianMaxUnits = 120;

	/** Gierige Assignment: jede Einheit nimmt den billigsten freien Platz. Siehe FormationHungarianMaxUnits. */
	TArray<int32> SolveAssignmentGreedy(const TArray<TArray<float>>& Matrix) const;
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
	// KLEMMENDE AUSWAHL NACH ALT+TAB (01.10.2026).
	//
	// AltIsPressed/IsCtrlPressed/IsShiftPressed sind eigene Flags, keine Abfrage der Taste. Bei
	// Alt+Tab kommt das Loslassen von Alt nie an - AltIsPressed blieb true, jeder Linksklick lief
	// in den Alt-Zweig (Bauplatz zerstoeren, Abilities abbrechen) statt auszuwaehlen, und
	// ActivateKeyboardAbilitiesOnMultipleUnits kehrte sofort zurueck. Seit LockAlways kommt man
	// nur noch per Alt+Tab aus dem Fenster, deshalb trat es erst seitdem auf.
	// ------------------------------------------------------------------------------------------

	/** Engine ruft das bei Fokusverlust des Viewports (UGameViewportClient::LostFocus). */
	virtual void FlushPressedKeys() override;

	/** Setzt alle Modifikator-Flags und einen offenen Linksklick zurueck. Reason landet in der Diagnose. */
	void ResetModifierKeyFlags(const TCHAR* Reason);

	/**
	 * Vergleicht die Flags mit der echten Tastenlage (Slate) und setzt veraltete zurueck.
	 * Nur ereignisgetrieben aufrufen (Klick, Tastendruck) - kein Tick. Nur fuer den lokalen
	 * menschlichen Spieler; der RL-Agent setzt Alt/Ctrl selbst und darf nicht korrigiert werden.
	 */
	// bRequireFocus=false for callers that just RECEIVED a key: the key itself proves the window has focus
	// (FApp::HasFocus lags behind after Alt+Tab, and the heal was skipped exactly then).
	void HealStaleModifierFlags(const TCHAR* Where, bool bRequireFocus = true);

	/** Eine Zeile Saved/SelectionDiag.csv mit dem ganzen Auswahlzustand. Schalter: rts.selection.diag */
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
	 * Hoehe der waagerechten Ebene, auf der die Formationslinie gezogen wird.
	 *
	 * Wird beim Beginn der Geste aus dem Startpunkt uebernommen. Ohne diese feste Ebene folgte die
	 * Linie der Gelaendehoehe unter dem Zeiger und verschob sich beim Ziehen ueber Huegel.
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
	 * Vergibt eine Faehigkeit an ALLE eigenen Einheiten einer Tierklasse (02.09.2026).
	 * Der AbilityChooser arbeitete bisher nur auf der einen ausgewaehlten Einheit. Punkte gehen
	 * nur an Einheiten, die welche haben - der Rest wird stillschweigend uebergangen, genau wie
	 * SpendAbilityPoints es einzeln auch tut.
	 */
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = "RTSUnitTemplate|Abilities")
	void Server_SpendAbilityPointsForTier(FGameplayTag TierTag, EGASAbilityInputID AbilityID, int32 AbilityIndex);

	/** Hat mindestens eine eigene Einheit dieser Tierklasse noch Faehigkeitspunkte? */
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
};
