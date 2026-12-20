// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include <initializer_list>
#include "MassExecutionContext.h"
#include "CoreMinimal.h"
#include "MassEntityTypes.h"
#include "MassCommonFragments.h"
#include "MassEntityManager.h"
#include "MassMovementFragments.h"
#include "MassNavigationFragments.h"
#include "MassNavigationTypes.h"
#include "NavigationSystem.h"
#include "MassCommandBuffer.h"
#include "Core/UnitData.h"
#include "Core/WorkerData.h"
#include "Mass/ExternalSubsystemTraits.h"
#include "MassVisibilityInterface.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "NiagaraComponent.h"
#include "Actors/Projectile.h"
#include "UnitMassTag.generated.h"

class UNiagaraComponent;


USTRUCT()
struct FUnitMassTag : public FMassTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FEffectAreaTag : public FMassTag
{
	GENERATED_BODY()
};

// Position + movement are handled by built-in fragments like FMassMovementFragment, so no need to add here.
// --- Kern-Zustnde ---
USTRUCT() struct FMassStateContinuousAttackTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateIdleTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateChaseTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateAttackTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStatePauseTag : public FMassTag { GENERATED_BODY() }; // Fr Pause nach Angriff
USTRUCT() struct FMassStatePauseKickAppliedTag : public FMassTag { GENERATED_BODY() }; // NEU: Nur lokal auf dem Client
USTRUCT() struct FMassStateDeadTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateRunTag : public FMassTag { GENERATED_BODY() }; // Generischer Bewegungs-Tag (fr Run/Patrol)
// LUX-ANPASSUNG (17.08.2026): Einheit wird gerade direkt gesteuert (WASD, CameraUnitMouseFollow=false).
// Gemessen auf dem Client: bei Direktsteuerung wandert das Laufziel mit der Einheit mit, deshalb galt der
// Pfad staendig als ueberholt - alle ~40 ms startete eine neue Pfadsuche, und der Bewegungsprozessor setzt
// die Lenkgeschwindigkeit waehrend einer laufenden Suche auf NULL ("Steer=0 Pfadsuche=1" im Protokoll).
// Das war die gemeldete Traegheit beim Loslaufen. Traegt eine Einheit diesen Tag, wird direkt gelenkt.
USTRUCT() struct FMassDirectControlTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateDetectTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateStopMovementTag : public FMassTag { GENERATED_BODY() };
// Animation gate: mirrors StopMovement, but skipped for actors that opt in via AUnitBase::CanAnimate.
// UUnitAnimationProcessor excludes THIS tag (not StopMovement), so a stationary building (StopMovement)
// with CanAnimate=true animates while movement/avoidance stay locked. Toggled in UnitActorToFragmentSyncProcessor.
USTRUCT() struct FMassStateStopAnimationTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateStopSeparationTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateNeedsInitialKickTag : public FMassTag { GENERATED_BODY() };

USTRUCT() struct FMassStateFrozenTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateDisableObstacleTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateDisableNavManipulationTag : public FMassTag { GENERATED_BODY() };
// New tag to freeze only horizontal (X/Y) movement while allowing Z updates (e.g., landing)
USTRUCT() struct FMassStateStopXYMovementTag : public FMassTag { GENERATED_BODY() };

// --- Worker-Zustnde ---
USTRUCT() struct FMassStateGoToBaseTag : public FMassTag { GENERATED_BODY() }; // Fr Pause nach Angriff
USTRUCT() struct FMassStateGoToBuildTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateGoToResourceExtractionTag : public FMassTag { GENERATED_BODY() }; // Generischer Bewegungs-Tag (fr Run/Patrol)
USTRUCT() struct FMassStateBuildTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateResourceExtractionTag : public FMassTag { GENERATED_BODY() };
// Repair-specific worker states
USTRUCT() struct FMassStateGoToRepairTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateRepairTag : public FMassTag { GENERATED_BODY() };


// --- Patrouillen-Zustnde ---
USTRUCT() struct FMassStatePatrolTag : public FMassTag { GENERATED_BODY() }; // Direkt zum WP
USTRUCT() struct FMassStatePatrolRandomTag : public FMassTag { GENERATED_BODY() }; // Zufllig um WP
USTRUCT() struct FMassStatePatrolIdleTag : public FMassTag { GENERATED_BODY() }; // Idle bei Zufalls-Patrouille

// Diese Einheit soll nicht herumstehen. Gesetzt beim Binden aus
// AUnitBase::bPreventIdling, das wiederum aus FUnitSpawnParameter::bPreventIdling
// kommt - also pro Spawn-Zeile schaltbar, ab Werk aus. UPreventIdlingProcessor
// laeuft ausschliesslich ueber dieses Tag; ohne Tag existiert das Verhalten nicht.
USTRUCT() struct FMassPreventIdlingTag : public FMassTag { GENERATED_BODY() };

// --- Andere Zustnde ---
USTRUCT() struct FMassStateEvasionTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateRootedTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateCastingTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateIsAttackedTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassUseSkeletalMovementTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassTransportTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassTransportProcessorActiveTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassSoftAvoidanceTag : public FMassTag { GENERATED_BODY() };

// --- Hilfs-Tags ---
USTRUCT() struct FMassHasTargetTag : public FMassTag { GENERATED_BODY() }; // Wenn bHasValidTarget true ist
USTRUCT() struct FMassReachedDestinationTag : public FMassTag { GENERATED_BODY() }; // Von Movement gesetzt
//USTRUCT() struct FNeedsActorBindingInitTag : public FMassTag { GENERATED_BODY() }; // For PostInitProcessor
USTRUCT() struct FMassStateChargingTag : public FMassTag { GENERATED_BODY() }; 

USTRUCT() struct FMassStopGameplayEffectTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStopUnitDetectionTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassDisableAvoidanceTag : public FMassTag { GENERATED_BODY() };

USTRUCT() struct FMassIsEffectAreaTag : public FMassTag { GENERATED_BODY() };

// Tag to enable the custom chase rotation processor
USTRUCT()
struct FMassHoverTag : public FMassTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FMassUnitYawFollowTag : public FMassTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FMassRotateToMouseTag : public FMassTag
{
	GENERATED_BODY()
};

// ================================================================================================
// LUX-ANPASSUNG (16.08.2026) — "Zielen heisst stillstehen" abloesbar machen.
// FMassRotateToMouseTag wird an 21 Stellen als Bewegungssperre benutzt
// (EMassFragmentPresence::None). Dadurch war Schiessen waehrend des Laufens unmoeglich:
// die Einheit war beim Zielen aus Bewegung UND Actor-Transform-Sync ausgeschlossen.
//
// Dieser Tag trennt beides. Er wird ueberall dort mitgesetzt, wo FMassRotateToMouseTag
// gesetzt wird - AUSSER bei der direkt gesteuerten CameraUnit mit einer Waffe, die
// bCanFireWhileMoving meldet. Die drei Bewegungs-/Sync-Prozessoren sperren jetzt auf
// diesen Tag statt auf FMassRotateToMouseTag; fuer alle anderen Einheiten aendert sich
// dadurch nichts, weil sie beide Tags tragen.
// Die uebrigen 15 Ausschluesse (Zustandsmaschine) bleiben bewusst unangetastet.
// ================================================================================================
USTRUCT()
struct FMassStopWhileAimingTag : public FMassTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FMassRotateToMouseFragment : public FMassFragment
{
	GENERATED_BODY()
};

USTRUCT()
struct FRunAnimationTag : public FMassTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FRunAnimationFragment : public FMassFragment
{
	GENERATED_BODY()
    
	UPROPERTY()
	float Duration = 1.0f;

	UPROPERTY()
	TEnumAsByte<UnitData::EState> AnimationState = UnitData::Attack;
};

// Fragment to store the smoothing parameters
USTRUCT()
struct FMassUnitYawFollowFragment : public FMassFragment
{
	GENERATED_BODY()

	float Duration = 0.25f;
	float EaseExp = 1.0f;
	float OffsetDegrees = 0.0f;
};

// Client-side prediction fragment to carry desired speed and acceptance radius without touching authoritative MoveTarget
USTRUCT()
struct FMassClientPredictionFragment : public FMassFragment
{
	GENERATED_BODY()

	// Predicted desired speed to use on client while FMassClientPredictedMoveTag is present
	UPROPERTY()
	float PredDesiredSpeed = 0.f;

	// Predicted acceptance radius for steering/path arrival checks
	UPROPERTY()
	float PredAcceptanceRadius = 50.f;

	// Whether the values above are initialized for this prediction
	UPROPERTY()
	bool bHasData = false;

	// WOHER diese Vorhersage stammt - reine Diagnose.
	//
	// Es gibt zwanzig Stellen, die bHasData scharfstellen. Welche davon eine bestimmte Einheit
	// festhaelt, laesst sich am Ergebnis nicht ablesen, und Raten hat am 14.09.2026 mehrfach in
	// die falsche Richtung gefuehrt. Die Nummer wird an jeder Schreibstelle gesetzt und von
	// [PatrolDiag] ausgegeben; die Zuordnung steht in der Legende dort.
	UPROPERTY()
	uint8 PredSource = 0;

	UPROPERTY()
	FVector Location = FVector::ZeroVector;


	// World time (seconds) when the player last issued a client-predicted MOVE command for this unit.
	// Used as a bounded grace window so a freshly predicted Run can beat stale replicated worker bits
	// without permanently suppressing a *later* genuine server worker command. <0 = none.
	UPROPERTY()
	float CommandPredictTime = -1000.f;

	// Consecutive reconcile ticks the server unit has appeared blocked/settled (authoritative position
	// barely advancing despite DesiredSpeed>0). Used by ClientReplicationProcessor to require SUSTAINED
	// blocking before treating a unit as arrived — so a brief slowdown while turning a sharp corner is
	// not mistaken for a clump block (which would re-anchor the target + damp -> a corner stall).
	UPROPERTY()
	int32 ServerBlockedStreak = 0;

	/**
	 * Wieviele Reconcile-Takte in Folge sich die AUTORITATIVE Position gar nicht bewegt hat.
	 *
	 * Bewusst OHNE den Frischedaten-Schutz gezaehlt, anders als ServerBlockedStreak. Der Schutz
	 * verlangt eine Serverbewegung ueber 1 cm, damit ein Takt ueberhaupt zaehlt - eine auf dem
	 * Server stehende Einheit bewegt sich aber exakt 0,00 und sperrt sich damit selbst aus.
	 * Genau diese Einheit soll hier erfasst werden.
	 *
	 * Die Mehrdeutigkeit (keine Daten angekommen gegen Server steht wirklich) ist fuer den
	 * einzigen Verbraucher - die Abstandsbremse im Client-Mover - unerheblich: laeuft der Client
	 * sichtbar vor einer Position her, die sich seit einer halben Sekunde nicht geruehrt hat, ist
	 * Weiterlaufen in BEIDEN Lesarten falsch.
	 */
	int32 AuthStillStreak = 0;

	/**
	 * Der Halt bei stehendem Server ist EINGERASTET.
	 *
	 * NACHTRAG 16.09.2026, dritter Anlauf am selben Fehler. v2 hat den Abstand von 130 auf 25
	 * gedrueckt - und dort pendelte er wieder, diesmal um die Toleranz von 25:
	 *   Abstand=25.5 ... 25.0 ... 25.8 ... 25.0
	 * Die Ursache ist dieselbe wie bei v1, nur eine Ebene tiefer: der Halt PRUEFTE den Abstand,
	 * den er selbst beeinflusst. Ueber der Toleranz haelt er, der Reconciler zieht darunter, er
	 * gibt frei, der Mover schiebt wieder darueber.
	 *
	 * Das erklaert auch das Vor-und-Zurueck-Drehen: die Einheit richtet sich nach ihrer
	 * Fahrtrichtung, und die kehrt sich bei jedem Zyklus um.
	 *
	 * Deshalb wird der Halt jetzt eingerastet. ANSCHALTEN darf weiter den Abstand pruefen - das
	 * passiert einmal. AUSSCHALTEN haengt ausschliesslich daran, ob sich die autoritative Position
	 * wieder RUEHRT (AuthStillStreak == 0), also an einer Groesse, die der Halt nicht beeinflusst.
	 * Ein Regelkreis kann nur schwingen, wenn seine Ausschaltbedingung von seiner eigenen Wirkung
	 * abhaengt - genau das ist hier jetzt nicht mehr der Fall.
	 */
	bool bAuthStillHalt = false;

	// Eased 0..1 weight for context-aware reconciliation softening (#2b): rises toward 1 while the unit
	// is in a tight/dense spot (FMassSoftAvoidanceTag present), falls toward 0 otherwise. Smoothly faded
	// (FInterpTo) so the per-tick toggling of the tag does not cause Kp flicker.
	UPROPERTY()
	float CornerSoftenWeight = 0.f;
};

USTRUCT()
struct FMassChargeTimerFragment : public FMassFragment
{
	GENERATED_BODY()

	// Time when the charge effect should end (using game time seconds)
	UPROPERTY()
	float ChargeEndTime = 0.f;

	// The speed the unit should revert to after the charge
	UPROPERTY()
	float OriginalDesiredSpeed = 0.f; // Or just float if you don't use FMassFactor for speed

	// Flag to indicate if the original speed was set (optional, for robustness)
	UPROPERTY()
	bool bOriginalSpeedSet = false;
};

USTRUCT()
struct FMassTransportFragment : public FMassFragment
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Transport")
	float InstantLoadRange = 300.f;

	UPROPERTY(EditAnywhere, Category = "Transport")
	int32 TransportId = 0;

	UPROPERTY(EditAnywhere, Category = "Transport")
	float DeactivationTimer = 0.f;
};

USTRUCT()
struct FMassMovementOverrideFragment : public FMassFragment
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Movement")
	bool bOverrideMaxSpeed = false;

	UPROPERTY(EditAnywhere, Category = "Movement")
	float OverriddenMaxSpeed = 0.f;

	// You could add bOverrideAcceleration, OverriddenAcceleration, etc.
};


USTRUCT()
struct FMassGameplayEffectFragment : public FMassFragment
{
	GENERATED_BODY()
	
	UPROPERTY(EditAnywhere, Category = "Ability")
	TSubclassOf<UGameplayEffect> FriendlyEffect;

	UPROPERTY(EditAnywhere, Category = "Ability")
	TSubclassOf<UGameplayEffect> EnemyEffect;

	UPROPERTY(EditAnywhere, Category = "Ability")
	float EffectRadius = 0.f;

	/** False: units with FMassAgentCharacteristicsFragment::bIsFlying get neither effect (UAreaDecalComponent::bAffectFlyingUnits). */
	UPROPERTY(EditAnywhere, Category = "Ability")
	bool bAffectFlyingUnits = true;
};

USTRUCT()
struct FMassBeaconFragment : public FMassFragment
{
	GENERATED_BODY()
	
	UPROPERTY()
	float BeaconRange = 0.f;
};

USTRUCT()
struct FMassGameplayEffectTargetFragment : public FMassFragment
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Ability")
	bool FriendlyEffectApplied = false;

	UPROPERTY(EditAnywhere, Category = "Ability")
	bool EnemyEffectApplied = false;
	
	UPROPERTY(EditAnywhere, Category = "Ability")
	float LastFriendlyEffectTime = 0.f;

	UPROPERTY(EditAnywhere, Category = "Ability")
	float LastEnemyEffectTime = 0.f;
	
	UPROPERTY(EditAnywhere, Category = "Ability")
	float FriendlyEffectCoolDown = 20.f;
	
	UPROPERTY(EditAnywhere, Category = "Ability")
	float EnemyEffectCoolDown = 20.f;
};

USTRUCT()
struct FMassWorkerStatsFragment : public FMassFragment
{
	GENERATED_BODY()

	/** Time in seconds it takes this worker to extract one 'unit' of resource. */
	UPROPERTY(EditAnywhere, Category = "Worker")
	float ResourceExtractionTime = 2.0f;

	/**
	 * Abstand zum Reparaturziel, ZUSAETZLICH zu den beiden Kapselradien.
	 *
	 * Wird aus AWorkingUnitBase::RepairDistance gefuellt. Entscheidend ist, dass Anmarsch UND
	 * Reparatur denselben Wert benutzen: vorher rechnete der Anmarsch mit FollowRadius und die
	 * Reparatur mit RepairDistance. War FollowRadius klein, musste der Arbeiter unrealistisch
	 * nah heran, um ueberhaupt in den Reparaturzustand zu wechseln - und kam dort wegen
	 * Ausweichen und Kollision oft nie an. Genau das war "faengt manchmal nicht an zu
	 * reparieren".
	 */
	UPROPERTY(VisibleAnywhere, Category = "Worker|State", Transient)
	float RepairDistance = 100.f;

	// Target info for GoToBuild state, populated externally (e.g., by signal handler)
	UPROPERTY(VisibleAnywhere, Category="Worker|State", Transient)
	FVector BuildAreaPosition = FVector::ZeroVector;

	UPROPERTY(VisibleAnywhere, Category="Worker|State", Transient)
	float BuildAreaArrivalDistance = 300.f;

	UPROPERTY(VisibleAnywhere, Category = "Worker|State", Transient)
	float BuildAreaRadius = 0.f;

	UPROPERTY(VisibleAnywhere, Category="Worker|State", Transient)
	FVector BasePosition = FVector::ZeroVector; // Populated by external logic

	UPROPERTY(VisibleAnywhere, Category="Worker|State", Transient)
	bool BaseAvailable = false;

	UPROPERTY(VisibleAnywhere, Category="Worker|State", Transient)
	float BaseArrivalDistance = 300.f;

	UPROPERTY(VisibleAnywhere, Category="Worker|State", Transient)
	bool BuildingAreaAvailable = false;
	
	UPROPERTY(VisibleAnywhere, Category="Worker|State", Transient)
	bool BuildingAvailable = false;
	
	UPROPERTY(VisibleAnywhere, Category="Worker|State", Transient)
	float BuildTime = 5.f;
	
	UPROPERTY(VisibleAnywhere, Category="Worker|State", Transient)
	FVector ResourcePosition = FVector::ZeroVector;

	UPROPERTY(VisibleAnywhere, Category="Worker|State", Transient)
	bool ResourceAvailable = false;

	UPROPERTY(VisibleAnywhere, Category="Worker|State", Transient)
	float ResourceArrivalDistance = 300.f;

	UPROPERTY(VisibleAnywhere, Category = "Worker|State", Transient)
	float ResourceRadius = 0.f;

	UPROPERTY(VisibleAnywhere, Category="Worker|State", Transient)
	bool UpdateMovement = true;

	UPROPERTY(VisibleAnywhere, Category="Worker|State", Transient)
	bool AutoMining = true;

	/**
	 * Repair slot picked by UGoToRepairStateProcessor: a point on the navmesh next to the building, within repair
	 * reach, not taken by another repairing worker and as close to this worker's own approach as possible. Kept while
	 * it stays valid, so the worker walks to one fixed point instead of a ring point that turns with it (04.12.2026).
	 */
	FVector RepairSlot = FVector::ZeroVector;

	/** The friendly entity RepairSlot belongs to (unset = no slot). */
	FMassEntityHandle RepairSlotTarget;

	/** World time the worker first was in repair reach without being at its slot (< 0 = not in reach). */
	float RepairInReachSince = -1.f;
};

USTRUCT()
struct FMassCarriedResourceFragment : public FMassFragment {
    GENERATED_BODY()
    
    int32 InstanceIndex = INDEX_NONE;
    TWeakObjectPtr<UInstancedStaticMeshComponent> TargetISM;
    bool bIsCarrying = false;
    EResourceType ResourceType = EResourceType::Primary;
    FVector SocketOffset = FVector::ZeroVector;
    FVector ResourceScale = FVector(1.0f);
    FRotator ResourceRotation = FRotator::ZeroRotator;
    bool bWasVisible = false;

    float MinedAmount = 0.f;
};

USTRUCT()
struct FUnitStateFragment : public FMassFragment
{
	GENERATED_BODY()
	// Could store target entity handle here if attacking/following
	UPROPERTY()
	FMassEntityHandle TargetEntity;
	
};

struct FMassSightSignalPayload
{
	FMassEntityHandle TargetEntity;
	FMassEntityHandle DetectorEntity;
	FName            SignalName;

	// Constructor when you have both
	FMassSightSignalPayload(FMassEntityHandle InTarget, FMassEntityHandle InSource, FName InSignal)
		: TargetEntity(InTarget)
		, DetectorEntity(InSource)
		, SignalName(InSignal)
	{}
};

struct FMassSignalPayload
{
	FMassEntityHandle TargetEntity;
	FName SignalName; // Use FName for the signal identifier

	// Constructor using FName
	FMassSignalPayload(FMassEntityHandle InEntity, FName InSignalName)
		: TargetEntity(InEntity), SignalName(InSignalName)
	{}
};

struct FActorTransformUpdatePayload
{
	TWeakObjectPtr<AActor> ActorPtr;
	FTransform NewTransform;
	int32 InstanceIndex = INDEX_NONE;
	bool bUseSkeletal = true;

	FActorTransformUpdatePayload(AActor* InActor, const FTransform& InTransform, bool bInUseSkeletal, int32 InInstanceIndex = INDEX_NONE)
		: ActorPtr(InActor), NewTransform(InTransform), InstanceIndex(InInstanceIndex), bUseSkeletal(bInUseSkeletal)
	{}
};
//----------------------------------------------------------------------//
//  AI State Fragment
//----------------------------------------------------------------------//
USTRUCT(BlueprintType)
struct FMassAIStateFragment : public FMassFragment
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	FEffectAreaInfo LastAreaInfo;
	
    /** Timer, der fr Aktionen innerhalb des aktuellen Zustands verwendet wird (z.B. Attack-Cooldown, Pause-Dauer, Zeit im Idle-Zustand). Wird bei Zustandswechsel zurckgesetzt. */
    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    float StateTimer = 0.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float StateTimerClient= 0.f;
	
    // Stores the delta time used by the state processor tick; used by SyncCastTime adjustments
    float DeltaTime = 0.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	bool HasAttacked = false;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	FName PlaceholderSignal = NAME_None;
	
	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	FVector StoredLocation = FVector::ZeroVector;

	/**
	 * Fortschrittswaechter fuer Laufbefehle auf UNERREICHBARE Ziele.
	 * Beide Idle-Ausgaenge im RunStateProcessor verlangen Naehe zum Ziel; steht eine Einheit
	 * weit entfernt fest, greift keiner davon und der RunTag bleibt fuer immer haengen
	 * (Laufanimation spielt, Einheit bewegt sich nie wieder). NoProgressTimer misst, wie lange
	 * sich die Einheit nicht mehr messbar von LastProgressLocation entfernt hat.
	 */
	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float NoProgressTimer = 0.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	FVector LastProgressLocation = FVector::ZeroVector;

	/**
	 * Reine DIAGNOSE, getrennt von NoProgressTimer oben (das gehoert Run und Chase).
	 * UMainStateProcessor laeuft ueber ALLE lebenden Einheiten und misst hier, wie lange sich
	 * eine Einheit nicht mehr bewegt hat - unabhaengig vom Zustand. Damit laesst sich endlich
	 * beantworten, in WELCHEM Zustand die gemeldeten "laufen auf der Stelle"-Einheiten stecken,
	 * statt es zu raten: Patrol und PatrolRandom haben naemlich gar keinen Fortschrittswaechter.
	 */
	/**
	 * Kleinste bisher erreichte Distanz zum Verfolgungsziel. Grundlage des Chase-Waechters.
	 * Der alte Waechter mass die ROHE VERSCHIEBUNG der Einheit - und eine Einheit, die vor dem
	 * Gegner hin- und herzappelt, verschiebt sich jeden Takt um mehr als die Schwelle und setzt
	 * den Timer damit staendig zurueck. Er konnte also gar nicht ausloesen. Fortschritt heisst
	 * NAEHER AM ZIEL, nicht "irgendwie bewegt".
	 */
	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float BestTargetDistance = TNumericLimits<float>::Max();

	/**
	 * Das Ziel, auf das sich BestTargetDistance bezieht.
	 *
	 * Ohne diesen Bezug misst der Waechter Aepfel gegen Birnen: bekommt eine Einheit einen NEUEN
	 * Laufbefehl, ohne dass das Run-Signal erneut faellt, gilt die Bestdistanz zum ALTEN Ziel
	 * weiter. Die Distanz zum neuen Ziel ist dann natuerlich groesser, unterbietet die alte
	 * Bestmarke nie - und der Waechter meldet Stillstand, obwohl die Einheit voll unterwegs ist.
	 * Gemessen am 2026-08-14: Meldungen mit Versatz 1300-2900 (die Einheit war weit gelaufen)
	 * und sogar eine bei DistZiel 21, also direkt am Ziel. Verschiebt sich das Ziel um mehr als
	 * die uebliche Toleranz, wird die Bestmarke neu gesetzt statt Stillstand zu melden.
	 */
	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	FVector BestTargetRefDestination = FVector::ZeroVector;

	/**
	 * Eigene Felder fuer den Arbeiter-Weg zur Ressource. Bewusst GETRENNT von BestTargetDistance
	 * (Run/Chase) und von StallDiagTimer (UMainStateProcessor) - drei Messer im selben Feld haben
	 * schon einmal zu Falschmeldungen gefuehrt.
	 */
	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float ResStallTimer = 0.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	FVector ResStallLocation = FVector::ZeroVector;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	bool bResStallReported = false;

	/**
	 * Die Ressourcenposition, die dem Arbeiter zuletzt als Bewegungsziel BEFOHLEN wurde.
	 *
	 * Gegen dieses Feld wird geprueft, NICHT gegen MoveTarget.Center. Center ist kein stabiler
	 * Speicher des Befehls: der Server klemmt es in UnitMovementProcessor.cpp:726 selbst auf das
	 * Ende des gefundenen Pfades (`TargetFrag->Center = PathEndLoc`), sobald der Pfad mehr als
	 * 10 Einheiten vor dem Ziel endet - und genau das ist bei einem Ressourcenknoten der
	 * Normalfall, weil er Kollision hat und der Pfad davor endet.
	 *
	 * Wer gegen Center prueft, misst deshalb den Abstand zum ERREICHBAREN Punkt und setzt das
	 * Ziel jeden Takt neu; UpdateMoveTarget ruft CreateNewAction, die Bewegung startet endlos neu
	 * und der Arbeiter laeuft auf der Stelle. Gemessen am 2026-08-14: [ResourceRetarget] feuerte
	 * fuer dieselben Ressourcenpositionen in JEDEM Frame (173, 174, ...).
	 */
	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	FVector LastCommandedResourcePosition = FVector::ZeroVector;

	/**
	 * Eigener Zaehler fuer den Casting-Zustand (Nutzerpunkt 8: BroodHive haengt im Casting).
	 *
	 * Bewusst GETRENNT von StateTimer: genau der ist ja verdaechtig. Waechst dieser Zaehler,
	 * waehrend StateTimer stehenbleibt, setzt jemand StateTimer zurueck. Wachsen beide ueber
	 * CastTime hinaus, feuert EndCast wirkungslos. Ist CastTime schlicht riesig, sieht man das
	 * ebenfalls sofort.
	 */
	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float CastDiagTimer = 0.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float CastDiagLastStateTimer = -1.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	bool bCastDiagReported = false;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float StallDiagTimer = 0.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	FVector StallDiagLocation = FVector::ZeroVector;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	bool bStallDiagReported = false;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	bool SwitchingState = false;

	/**
	 * Wie lange SwitchingState schon gesetzt ist. Grundlage fuer den Watchdog in
	 * RTSUnitUtils::TickSwitchingStateWatchdog.
	 *
	 * SwitchingState heisst "Wechsel unterwegs" und wird erst geloescht, wenn der
	 * Signal-Handler den Wechsel wirklich ausfuehrt. Geht das Signal verloren oder
	 * steigt der Handler vorher aus, bleibt das Flag stehen - und weil jeder Ausgang
	 * aus Pause, Attack und Chase auf !SwitchingState prueft, ist die Einheit dann
	 * dauerhaft eingefroren. Gemessen am 2026-08-10: durchgehend 7 bis 9 Einheiten
	 * gleichzeitig, ueber Minuten, mit laengst abgelaufener Abklingzeit.
	 */
	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float SwitchingStateTime = 0.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	bool SwitchingStateClient = false;
	
	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float BirthTime = TNumericLimits<float>::Max();

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float DeathTime = TNumericLimits<float>::Max();
	/** How many overlaps this target has *per team* (any overlap). */

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	bool CanMove = true;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	bool IsInitialized = true;
	
    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    bool CanAttack = true;

    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    bool HoldPosition = false;

    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    float ExtendedLoseSightTimer = 0.f;

    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    bool bHasExtendedLoseSight = false;

    /**
     * Extra DETECTION range (cm) granted for ExtendedLoseSightTimer seconds after this unit was hit
     * while it had no target of its own, so it can turn around and find an attacker that stands
     * outside its normal SightRadius. See ApplyAttackedDetectionBonus at the bottom of this file.
     *
     * DELIBERATELY a separate field instead of scaling FMassCombatStatsFragment::SightRadius /
     * LoseSightRadius: those two are re-synced from the actor every PrePhysics tick by
     * UUnitActorToFragmentSyncProcessor::SyncCombatStats (which is what broke the previous
     * implementation), and SightRadius additionally drives fog-of-war reveal, enemy-unit reveal and
     * the minimap radius. Only UDetectionProcessor adds this bonus, so the boost stays invisible to
     * the player's vision.
     */
    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    float DetectionBonusRadius = 0.f;

    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    uint8 ProjectileFireCounter = 0;

    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    float LastProjectileSpread = 0.f;

    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    int32 LastProjectileCount = 1;

    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    bool LastIsBouncingNext = false;

    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    bool LastIsBouncingBack = false;

    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    float LastZOffset = 0.f;

    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    bool LastDisableAutoZOffset = false;

    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    float LastTwinProjectileDistance = 0.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	TSubclassOf<class AProjectile> LastProjectileClass;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float LastProjectileSpeed = 0.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float LastHomingInitialAngle = 0.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float LastHomingRotationSpeed = 0.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float LastHomingMaxSpiralRadius = 0.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float LastHomingInterpSpeed = 2.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	bool LastbFollowTarget = false;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	uint32 LastTargetNetID = 0;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	FVector LastProjectileTargetLocation = FVector::ZeroVector;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	FVector LastProjectileScale = FVector::OneVector;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	TSubclassOf<class UGameplayEffect> LastProjectileEffect;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	TSubclassOf<class UGameplayEffect> LastProjectileEffect2;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	TSubclassOf<class UGameplayEffect> LastProjectileEffect3;

    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    float LastProjectileDamage = 0.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	FVector LastProjectileSpawnOffset = FVector::ZeroVector;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	int32 LastProjectileMaxPiercedTargets = 1;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	uint8 SyncIdleCount = 0;

};

template<>
struct TMassFragmentTraits<FMassAIStateFragment>
{
	static constexpr bool AuthorAcceptsItsNotTriviallyCopyable = true;
};


USTRUCT()
struct FMassAllianceFragment : public FMassFragment
{
	GENERATED_BODY()
	UPROPERTY(Transient)
	int64 AlliedTeamsMask = 0;
};

USTRUCT()
struct FMassSightFragment : public FMassFragment
{
	GENERATED_BODY()
	
	UPROPERTY(VisibleAnywhere, Transient, Category = RTSUnitTemplate)
	TMap<int32, int32> TeamOverlapsPerTeam;

	/** How many overlaps this target has *per team* from detectors that can see invisibles. */
	UPROPERTY(VisibleAnywhere, Transient, Category = RTSUnitTemplate)
	TMap<int32, int32> DetectorOverlapsPerTeam;

	UPROPERTY(VisibleAnywhere, Transient, Category = RTSUnitTemplate)
	TMap<int32, int32> AttackerTeamOverlapsPerTeam;
	
	UPROPERTY(VisibleAnywhere, Transient, Category = RTSUnitTemplate)
	TMap<int32, int32> ConsistentDetectorOverlapsPerTeam;

	UPROPERTY(VisibleAnywhere, Transient, Category = RTSUnitTemplate)
	TMap<int32, int32> ConsistentTeamOverlapsPerTeam;

	UPROPERTY(VisibleAnywhere, Transient, Category = RTSUnitTemplate)
	TMap<int32, int32> ConsistentAttackerTeamOverlapsPerTeam;
	
};

USTRUCT()
struct FMassVisibilityFragment : public FMassFragment
{
	GENERATED_BODY()

	UPROPERTY(Transient)
	bool bIsMyTeam = false;

	UPROPERTY(Transient)
	bool bIsOnViewport = false;

	UPROPERTY(Transient)
	bool bIsVisibleEnemy = false;

	UPROPERTY()
	float VisibilityOffset = 150.f;

	UPROPERTY()
	bool bAffectedByFogOfWar = true;

	UPROPERTY()
	float LastHealthChangeTime = -100.f;

	UPROPERTY()
	float LastLevelUpTime = -100.f;

	UPROPERTY()
	float LastHealth = -1.f;

	UPROPERTY()
	float LastShield = -1.f;

	UPROPERTY()
	float LastVisibleTime = -100.f;

	// Per-unit health widget telemetry
	UPROPERTY(VisibleAnywhere, Transient, Category = RTSUnitTemplate)
	float HealthWidgetLastOpenToggleTime = -100.f;

	UPROPERTY(VisibleAnywhere, Transient, Category = RTSUnitTemplate)
	float HealthWidgetOpenAccumulated = 0.f;

	UPROPERTY(VisibleAnywhere, Transient, Category = RTSUnitTemplate)
	float HealthWidgetCurrentOpenTime = 0.f;

	UPROPERTY()
	bool bHealthWidgetWasOpen = false;

	// Optimization flags to avoid redundant calls to Actor
	bool bLastIsMyTeam = false;
	bool bLastIsOnViewport = false;
	bool bLastIsVisibleEnemy = false;
	bool bLastIsInvisible = false;

	bool bLastOpenHealthWidget = false;
	bool bLastShowLevelOnly = false;
};

//----------------------------------------------------------------------//
//  AI Target Fragment
//----------------------------------------------------------------------//
USTRUCT()
struct FMassAITargetFragment : public FMassFragment
{
    GENERATED_BODY()

    /** Das aktuelle Ziel-Entity. Kann ungltig sein (TargetEntity.IsSet() == false). */
    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    FMassEntityHandle TargetEntity;

    /** Die letzte bekannte Position des Ziels. Ntzlich, wenn das Ziel aus der Sichtweite gert. */
    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    FVector LastKnownLocation = FVector::ZeroVector;

    /** Gibt an, ob aktuell ein gltiges Ziel verfolgt/angevisiert wird. Wird von einem TargetAcquisitionProcessor gesetzt. */
    UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
    bool bHasValidTarget = false;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	bool bRotateTowardsAbility = false;
	
	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	bool IsFocusedOnTarget = false;

	/** The set of entities this detector currently believes it can see. */
	TSet<FMassEntityHandle> PreviouslySeen;

	/** The set well build fresh each tick. */
	TSet<FMassEntityHandle> CurrentlySeen;
	
	UPROPERTY(VisibleAnywhere, Category = "AI|Ability", Transient)
	FVector AbilityTargetLocation = FVector::ZeroVector;

	/**
	 * The unit an ability was aimed at (the mouse hit's actor), unset for ground targets. While the caster casts,
	 * the server moves AbilityTargetLocation along with it (UCastingStateProcessor), so a charging unit keeps turning
	 * towards a moving target (12.12.2026: ZeroFrame railgun); clients get the location through the replication.
	 */
	UPROPERTY(VisibleAnywhere, Category = "AI|Ability", Transient)
	FMassEntityHandle AbilityTargetEntity;


	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	FMassEntityHandle FriendlyTargetEntity;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	FVector LastKnownFriendlyLocation = FVector::ZeroVector;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float FollowRadius = 200.f;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float FollowOffset = 0.f;

	/**
	 * Folgen MIT Angriffsbefehl (Server_SetUnitsFollowTarget mit AttackT = true).
	 *
	 * WARUM (10.11.2026): Beschwoerungen (GA_Summon_Parent_AH) folgen ihrem Beschwoerer mit AttackT = true -
	 * das Flag wurde aber nirgends ausgewertet. Folgende Einheiten jagen keine Gegner (Idle/Run/Chase steigen bei
	 * aktivem FriendlyTargetEntity aus), also liefen die kleinen Kraken des KrakenBoss nur hinter dem Boss her und
	 * griffen nie an. Mit dem Flag verfolgen sie Gegner, solange sie innerhalb FollowEngageLeash vom Anfuehrer
	 * bleiben; danach kehren sie zu ihm zurueck. Seit 07.12.2026 kaempft auch der normale Folgen-Befehl (Flag false),
	 * nur an der kuerzeren Leine PassiveFollowEngageLeash.
	 */
	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	bool bFollowEngagesEnemies = false;

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float FollowEngageLeash = 2500.f;

	/**
	 * Leash of the normal follow command (bFollowEngagesEnemies false): followers fight enemies while they stay
	 * within this distance of the leader (at least FollowRadius + 600), then return to their follow slot.
	 *
	 * WHY (07.12.2026): passive followers went Idle -> Pause (enemy in range) and Pause/Attack threw them straight
	 * back to Idle because they were "too far from their follow slot" (the slot turns with the leader). Every
	 * switch reset the attack cooldown, so they flickered between states and never shot.
	 */
	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	float PassiveFollowEngageLeash = 1200.f;

	/**
	 * Hysteresis of the follow leash (per machine, not replicated): set when the follower got further than the
	 * leash from the leader, cleared only when it is back within FollowLeashReturnFraction of it. Written by
	 * RTSUnitUtils::FollowerMayEngage from the entity's own processing.
	 */
	mutable bool bFollowLeashBroken = false;
};

//----------------------------------------------------------------------//
//  Combat Stats / Attributes Fragment
//----------------------------------------------------------------------//
USTRUCT()
struct FMassCombatStatsFragment : public FMassFragment
{
    GENERATED_BODY()

    // --- Kernattribute ---
    UPROPERTY(EditAnywhere, Category = "Stats")
    float Health = 100.f;

    UPROPERTY(EditAnywhere, Category = "Stats")
    float MaxHealth = 100.f;

    UPROPERTY(EditAnywhere, Category = "Stats")
    float AttackRange = 150.f;

    UPROPERTY(EditAnywhere, Category = "Stats")
    float AttackDamage = 10.f;

    /** Angriffe pro Sekunde. Wird genutzt, um Cooldown/Pausendauer zu berechnen. */
    UPROPERTY(EditAnywhere, Category = "Stats")
    float AttackDuration = 0.7f;

    /** Spiegelt AUnitBase::PlayRateRunTimeCalculation - siehe dort. */
    UPROPERTY(EditAnywhere, Category = "Stats")
    bool bPlayRateRunTimeCalculation = true;

    /** Spiegelt AUnitBase::SpawnProjectileAtPercentage - siehe dort. */
    UPROPERTY(EditAnywhere, Category = "Stats")
    float SpawnProjectileAtPercentage = 0.f;

	UPROPERTY(EditAnywhere, Category = "Stats")
	float ContinuousAttackDuration = 1.0f;

	UPROPERTY(EditAnywhere, Category = "Stats")
	float IsAttackedDuration = 0.5f;

	UPROPERTY(EditAnywhere, Category = "Stats")
	float CastTime = 2.f;

	UPROPERTY(EditAnywhere, Category = "Stats")
	bool IsInitialized = true;
	
    UPROPERTY(EditAnywhere, Category = "Stats")
    bool bIsInitializedOnClient = false;

    UPROPERTY(EditAnywhere, Category = "Stats")
    float RunSpeed = 600.f;

	UPROPERTY(EditAnywhere, Category = "Stats")
	float RotationSpeed = 360.0f;
	
    UPROPERTY(EditAnywhere, Category = "Stats")
    int32 TeamId = 0;

	UPROPERTY(EditAnywhere, Category = "Stats")
	int32 SquadId = 0;
    // --- Zustzliche Attribute (Beispiele basierend auf deinem Code) ---
    UPROPERTY(EditAnywhere, Category = "Stats")
    float Armor = 0.f;

    UPROPERTY(EditAnywhere, Category = "Stats")
    float MagicResistance = 0.f;

    UPROPERTY(EditAnywhere, Category = "Stats")
    float Shield = 0.f; // Aktueller Schildwert

    UPROPERTY(EditAnywhere, Category = "Stats")
    float MaxShield = 0.f; // Maximaler Schildwert

    /** Sichtweite fr die Zielerfassung. */
    UPROPERTY(EditAnywhere, Category = "Stats")
    float SightRadius = 2000.f;

    /** Distanz, ab der ein Ziel verloren wird. */
    UPROPERTY(EditAnywhere, Category = "Stats")
    float LoseSightRadius = 2500.f;

	UPROPERTY(EditAnywhere, Category = "Stats")
	float LoseSightRadiusFaktor = 2.f;
	
	UPROPERTY(EditAnywhere, Category = "Stats")
	float LoseSightRadiusFaktorTimer = 2.f;
	
    /** Dauer der Pause zwischen Angriffen (knnte auch aus AttackSpeed berechnet werden). */
    UPROPERTY(EditAnywhere, Category = "Stats")
    float PauseDuration = 0.5f;

     /** Flag, ob die Einheit Projektile verwendet. */
   UPROPERTY(EditAnywhere, Category = "Stats")
    bool bUseProjectile = false;

	/** Direct-fire ranged unit: only shoots with a free line to the target (URTSLineOfSightSubsystem). */
	UPROPERTY(EditAnywhere, Category = "Stats")
	bool bRequiresLineOfSight = false;

	UPROPERTY(EditAnywhere, Category = "Stats")
	bool bCanMoveWhileAttacking = false;
	
	UPROPERTY(EditAnywhere, Category = "Stats")
	bool bRotatesToMovementIfMoveWhileAttacking = false;
	
	UPROPERTY(EditAnywhere, Category = "Stats")
	float MinRange = 0.f;
};

/**
 * "I got hit by someone I cannot see" - temporarily widens the VICTIM's detection range.
 *
 * Applied when a unit takes a hit while it has no target of its own, so it can acquire the attacker
 * even when the attacker outranges its SightRadius. Does nothing if the victim is already fighting
 * (bHasValidTarget), which is the "wenn sie selbst noch nicht angreift" rule.
 *
 * The bonus lifts the effective detection radius to SightRadius * LoseSightRadiusFaktor and lasts
 * LoseSightRadiusFaktorTimer seconds (both are per-unit properties on UMassActorBindingComponent).
 * UMainStateProcessor::HandleLoseSightExtension counts it down and clears it.
 *
 * Detection ONLY: UDetectionProcessor adds DetectionBonusRadius to its radii, while
 * UUnitSightProcessor, the fog-of-war circle and the minimap keep using the unmodified SightRadius.
 * Re-triggering while already active refreshes the timer and keeps the larger of the two bonuses.
 */
inline void ApplyAttackedDetectionBonus(FMassAIStateFragment& VictimState,
                                        const FMassAITargetFragment& VictimTarget,
                                        const FMassCombatStatsFragment& VictimStats)
{
	// Already hunting something -> no NEW bonus. A running one is refreshed, though: it is what let the unit see
	// the shooter in the first place. Left to run out while the unit walks up to a tower that outranges its sight
	// (a Walltower behind an EnergyWall), the unit lost the tower again at LoseSightRadius, walked back to where it
	// came from, got shot, saw the tower ... - the back and forth in front of walls.
	if (VictimTarget.bHasValidTarget && !VictimState.bHasExtendedLoseSight)
	{
		return;
	}

	const float Factor = FMath::Max(1.f, VictimStats.LoseSightRadiusFaktor);
	const float Bonus = VictimStats.SightRadius * (Factor - 1.f);

	VictimState.DetectionBonusRadius = FMath::Max(VictimState.DetectionBonusRadius, Bonus);
	VictimState.ExtendedLoseSightTimer = FMath::Max(0.f, VictimStats.LoseSightRadiusFaktorTimer);
	VictimState.bHasExtendedLoseSight = true;
}


//----------------------------------------------------------------------//
//  Agent Characteristics Fragment
//----------------------------------------------------------------------//
USTRUCT()
struct FMassAgentCharacteristicsFragment : public FMassFragment
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere, Category = "Characteristics")
    bool bIsFlying = false;

	/** ABuildingBase::bKeepSpawnHeight: no ground following, the spawn height stays. */
	UPROPERTY(EditAnywhere, Category = "Characteristics")
	bool bKeepSpawnHeight = false;

	/** The owner is an ABuildingBase. Separation leaves buildings out (the navmesh keeps units off them). */
	UPROPERTY(VisibleAnywhere, Category = "Characteristics")
	bool bIsBuilding = false;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float FlyHeight = 500.f;

	/** Air units only: height offset (uu) the separation pass wants so overlapping flyers pass above / below
	 *  each other (UUnitSeparationProcessor::bAirHeightAvoidance). 0 = nobody overlaps. */
	UPROPERTY(Transient)
	float AirAvoidOffsetTarget = 0.f;

	/** The offset actually flown now, eased towards AirAvoidOffsetTarget every frame by the transform sync. */
	UPROPERTY(Transient)
	float AirAvoidOffset = 0.f;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float LastGroundLocation = 0.f;

	// ================================================================================================
	// LUX-ANPASSUNG (28.08.2026) - Rettung, wenn eine Einheit durch die Map faellt.
	// Muss beim Uebernehmen ins Original-Template mitwandern. Siehe REAPPLY_AFTER_PLUGIN_SWAP.md.
	//
	// LastGroundLocation allein reicht als Rettungsanker nicht: es ist nur eine HOEHE. Wer seitlich
	// durch eine Luecke rutscht, wird damit an derselben XY-Stelle wieder hochgezogen - also genau
	// dorthin, wo das Loch ist. Deshalb die vollstaendige letzte sichere Position.
	// ================================================================================================

	/** Letzte Position, an der die Einheit nachweislich auf Boden stand (inkl. Kapsel-Offset). */
	UPROPERTY(Transient)
	FVector LastSafeLocation = FVector::ZeroVector;

	/** Erst true, wenn LastSafeLocation einmal echt gesetzt wurde (sonst waere (0,0,0) ein Ziel). */
	UPROPERTY(Transient)
	bool bHasSafeLocation = false;

	/** Wie lange die Einheit ununterbrochen ohne Boden unter sich ist (Sekunden). */
	UPROPERTY(Transient)
	float TimeWithoutGround = 0.f;
	// ===================== ENDE LUX-ANPASSUNG =======================================================

    UPROPERTY(EditAnywhere, Category = "Characteristics")
    bool bCanOnlyAttackFlying = true;

    UPROPERTY(EditAnywhere, Category = "Characteristics")
    bool bCanOnlyAttackGround = true;
	
    UPROPERTY(EditAnywhere, Category = "Characteristics")
    bool bIsInvisible = false;

    /**
     * Nimmt keinen Schaden. Vorgabe AUS - fuer alle Einheiten.
     *
     * Gedacht fuer Faehigkeiten, die eine Einheit zeitweise unangreifbar machen. Der Wert wird vom
     * Actor gespiegelt (UUnitActorToFragmentSyncProcessor), damit auch Mass-Prozessoren ihn sehen,
     * ohne den Actor anfassen zu muessen.
     */
    UPROPERTY(EditAnywhere, Category = "Characteristics")
    bool bIsInvulnerable = false;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	bool bCanBeInvisible = false;
	
    UPROPERTY(EditAnywhere, Category = "Characteristics")
    bool bCanDetectInvisible = false;

    /** UMassActorBindingComponent::bResistPush: separation pushes others away from this unit, never this unit. */
    bool bResistPush = false;

    /** UMassActorBindingComponent::PushWeight: > 0 = fixed weight, 0 = from the footprint (see GetPushWeight). */
    float PushWeight = 0.f;

    /**
     * How heavy this unit is for separation and avoidance (12.12.2026: tanks were shoved aside by soldiers).
     * Only the ratio between two units matters. Automatic: the footprint area relative to a 40 uu soldier, so a tank
     * with 150 uu radius weighs ~14. bResistPush = practically infinite.
     */
    float GetPushWeight() const
    {
        if (bResistPush)
        {
            return 1.e6f;
        }
        return GetFootprintWeight();
    }

    /**
     * GetPushWeight without bResistPush (20.12.2026): used where a resist-push unit acts by its real size, e.g. an
     * idle EdgeDancer stepping aside for an allied mover (bResistPush is about holding ground in a fight).
     */
    float GetFootprintWeight() const
    {
        if (PushWeight > 0.f)
        {
            return PushWeight;
        }
        const float Area = (bUseBoxComponent && BoxExtent.X > 0.f && BoxExtent.Y > 0.f)
            ? 4.f * BoxExtent.X * BoxExtent.Y
            : PI * FMath::Square(CapsuleRadius);
        return FMath::Max(Area / (PI * 40.f * 40.f), 0.1f);
    }

	UPROPERTY(VisibleAnywhere, Category = "AI", Transient)
	bool CanManipulateNavMesh = true;
	
	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float DespawnTime = 5.f;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float HideActorTime = 3.f;

	// Time (seconds since death) at which a dead ISM unit/building swaps its pooled visual to a random
	// ruin mesh. Clamped into (HideActorTime, DespawnTime) at bind (hide first, reveal before despawn).
	// 0 = disabled. Copied from UMassActorBindingComponent (non-zero only when bSpawnRuinOnDeath + a valid
	// window + RuinMeshArray set).
	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float SwitchToRuinMeshTime = 0.f;

	// Set true once the ruin swap has been applied (or permanently skipped) for this entity. Gates the
	// LEVEL-triggered SwitchToRuin signal so it keeps re-firing until the swap succeeds — this lets a
	// client that hasn't yet received the replicated UnitIndex (the deterministic seed) retry instead of
	// missing the ruin forever — then stops. Also the single idempotency guard for the swap handler.
	UPROPERTY(Transient)
	bool bRuinApplied = false;

	// --- Optional corpse dissolve (see UMassActorBindingComponent). ---
	// Seconds since death at which the dissolve starts. Copied from the component.
	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float DissolveStartTime = 0.f;

	// Seconds over which the dissolve ramps 0->1. Copied as 0 by MassActorBindingComponent unless a
	// DissolveMaterial is set AND its duration > 0, so the death processor treats DissolveDuration > 0
	// as the single "dissolve enabled" test (no material ref needed on the fragment).
	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float DissolveDuration = 0.f;

	// Set true once the DissolveMaterial has been applied (SKM dynamic-material created / ISM pool swapped)
	// for this entity — the one-shot apply guard. The fade amount keeps updating each tick regardless.
	UPROPERTY(Transient)
	bool bDissolveApplied = false;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	bool RotatesToMovement = true;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	bool RotatesToEnemy = true;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float RotationSpeed = 15.f;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float LastActorSyncTime = 0.f;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	FTransform PositionedTransform;

	// Dirty-Flag — set by ActorTransformSyncProcessor when PositionedTransform changes,
	// read and reset by PlacementProcessor to skip redundant UpdateInstanceTransform calls
	UPROPERTY(Transient)
	bool bTransformDirty = true;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float CapsuleHeight = 88.f;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float CapsuleRadius = 60.f;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	bool bUseBoxComponent = false;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	FVector BoxExtent = FVector::ZeroVector;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	FVector Scale = FVector::OneVector;

	// HUD-ONLY selection-indicator footprint override (X/Y half extents in the unit's local
	// frame). When both components are > 0, DrawAllSelectedUnitsIndicators draws these instead
	// of CapsuleRadius/BoxExtent. Seeded for construction sites from the finished building's
	// footprint (AConstructionUnit::SeedIndicatorFootprint) at Mass binding. Deliberately NOT
	// used by gameplay reach/hover (GetRadiusInDirection, hover picking, healthbars) — those
	// keep the unit's own collision so approach/repair distances stay unchanged.
	UPROPERTY(EditAnywhere, Category = "Characteristics")
	FVector2D IndicatorFootprintOverride = FVector2D::ZeroVector;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	float VerticalDeathRotationMultiplier = 0.f;

	UPROPERTY(EditAnywhere, Category = "Characteristics")
	bool GroundAlignment = true;
    // UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Characteristics")
    // bool bIsOnPlattform = false; // Dein Plattform-Flag

	/**
	 * Oberkante der SICHTBAREN Einheit, relativ zur Aktormitte. 0 = nicht erfasst.
	 *
	 * Weder die Kapsel noch die Box beschreiben, was auf dem Schirm steht: die Kapsel ist auf die
	 * Bewegung ausgelegt, die Box auf den Grundriss. Der Hover brauchte aber genau das Sichtbare -
	 * ein Maximum aus beiden trifft es nur zufaellig und faellt je nach Einheit zu hoch oder zu
	 * niedrig aus. Einmalig bei der Bindung aus den Meshbounds erfasst.
	 */
	UPROPERTY()
	float VisualTopOffset = 0.f;

	/**
	 * Unterkante der SICHTBAREN Einheit, relativ zur Aktormitte. Gegenstueck zu VisualTopOffset,
	 * also normalerweise NEGATIV. 0 = nicht erfasst.
	 *
	 * Bisher wurde die Unterkante der Trefferkapsel aus der Kapselhalbhoehe gebildet. Nutzerangabe
	 * vom 24.09.2026: die ISM ist mitunter groesser als die Kapsel. Dann steht die Trefferkapsel
	 * unten zu hoch, und zwar genau um die Differenz - unabhaengig davon, ob die Oberkante stimmt.
	 */
	UPROPERTY()
	float VisualBottomOffset = 0.f;

	/**
	 * Aktorskalierung in Z zum Zeitpunkt der Erfassung von VisualTopOffset/VisualBottomOffset.
	 *
	 * Die beiden Offsets stehen in WELTeinheiten und tragen damit die Skalierung des Erfassungs-
	 * zeitpunkts bereits in sich. Nutzerangabe vom 24.09.2026: ISMs werden auch skaliert - aendert
	 * sich die Skalierung danach, sind beide Werte falsch. Mit diesem Bezugswert laesst sich auf
	 * die aktuelle Skalierung umrechnen, statt die Offsets neu zu erfassen.
	 */
	UPROPERTY()
	float VisualCaptureScaleZ = 0.f;

	// ------------------------------------------------------------------------------------------
	// HOVER-FORMEN (01.10.2026)
	//
	// Nutzervorgabe: der Hover trifft, wenn der Mausstrahl EINE von drei Formen trifft - die
	// echte Kapsel, die echte BoxCollision-Box oder die Mesh-Box. Jede Form wird NUR aus ihren
	// eigenen Massen geprueft. Der fruehere Mix (Radius aus der Box ueber GetRadiusInDirection,
	// Hoehe aus VisualTop/BottomOffset, Unterkante min(VisualBottom, -CapsuleHeight)) blies die
	// Trefferflaeche beim DataCenter weit ueber das Bild hinaus auf.
	//
	// Alle Lagen stehen im AKTORRAHMEN (Aktordrehung herausgerechnet, Skalierung NICHT), also in
	// Welteinheiten der Erfassungsskalierung HoverCaptureScale. Erfasst einmalig in
	// UMassActorBindingComponent::InitializeMassEntityStatsFromOwner; der Hover rechnet ueber das
	// Verhaeltnis aktuelle Skalierung / HoverCaptureScale auf die aktuelle Pose um.
	// ------------------------------------------------------------------------------------------

	/** true = die Hover-Formen unten sind erfasst. false = der Hover nimmt nur CapsuleRadius/CapsuleHeight. */
	UPROPERTY()
	bool bHoverShapesCaptured = false;

	/**
	 * true = the shapes are anchored on LastGroundLocation + CapsuleHeight instead of the transform
	 * fragment's Z (stationary units, i.e. buildings). See RTSUnitGeometry::GetAnchor.
	 */
	UPROPERTY()
	bool bHoverGroundAnchored = false;

	/** Height a ground-anchored building is lifted by (AMassUnitBase::MulticastMoveUnitLinear, the raised reactor). */
	UPROPERTY()
	float HoverLiftZ = 0.f;

	/** Echte Kapsel: Radius und Halbhoehe der CollisionCylinder, OHNE AdditionalCapsuleRadius. */
	UPROPERTY()
	float HoverCapsuleRadius = 0.f;

	UPROPERTY()
	float HoverCapsuleHalfHeight = 0.f;

	/** Kapselmitte im Aktorrahmen (bei ACharacter die Wurzel, also praktisch 0). */
	UPROPERTY()
	FVector3f HoverCapsuleCenter = FVector3f::ZeroVector;

	/** Echte BoxCollision-Box (Tag BoxCollision): Mitte und Drehung im Aktorrahmen, skalierte Halbausdehnung in Boxachsen. */
	UPROPERTY()
	bool bHoverHasBox = false;

	UPROPERTY()
	FVector3f HoverBoxCenter = FVector3f::ZeroVector;

	UPROPERTY()
	FVector3f HoverBoxExtent = FVector3f::ZeroVector;

	UPROPERTY()
	FQuat4f HoverBoxRotation = FQuat4f::Identity;

	/** Mesh-Box aus AConstructionUnit::ComputeVisualBounds im Aktorrahmen: Mitte und Halbausdehnung. */
	UPROPERTY()
	bool bHoverHasMesh = false;

	UPROPERTY()
	FVector3f HoverMeshCenter = FVector3f::ZeroVector;

	UPROPERTY()
	FVector3f HoverMeshExtent = FVector3f::ZeroVector;

	/** Aktorskalierung bei der Erfassung der Hover-Formen. */
	UPROPERTY()
	FVector3f HoverCaptureScale = FVector3f::OneVector;

	/**
	 * Grobtest: senkrechter Zylinder um die Entitaetsachse, der alle drei Formen umschliesst
	 * (waagerechte Reichweite, Unter-/Oberkante relativ zur Entitaetsmitte). Nur Vorfilter - ein
	 * Treffer hier entscheidet NICHTS, erst die drei genauen Tests.
	 */
	UPROPERTY()
	float HoverBroadRadius = 0.f;

	UPROPERTY()
	float HoverBroadBottom = 0.f;

	UPROPERTY()
	float HoverBroadTop = 0.f;

	float GetRadiusInDirection(const FVector& WorldDirection, const FRotator& WorldRotation) const
	{
		if (!bUseBoxComponent) return CapsuleRadius;
        
		FVector LocalDir = WorldRotation.UnrotateVector(WorldDirection);
		LocalDir.Z = 0.f;
		if (LocalDir.IsNearlyZero()) return 0.f;
		LocalDir.Normalize();
        
		return 1.0f / FMath::Max(FMath::Abs(LocalDir.X) / BoxExtent.X, FMath::Abs(LocalDir.Y) / BoxExtent.Y);
	}
};


USTRUCT()
struct FMassHoverFragment : public FMassFragment
{
	GENERATED_BODY()

	UPROPERTY(Transient)
	int32 HoveredInstanceIndex = INDEX_NONE;

	UPROPERTY(Transient)
	TWeakObjectPtr<UInstancedStaticMeshComponent> HoveredISM;

	UPROPERTY(Transient)
	TWeakObjectPtr<USkeletalMeshComponent> HoveredMesh;

	UPROPERTY(Transient)
	bool bIsHovered = false;

	UPROPERTY(Transient)
	uint64 LastStartSignalFrame = 0;

	UPROPERTY(Transient)
	uint64 LastEndSignalFrame = 0;
};


//----------------------------------------------------------------------//
//  Patrol Fragment
//----------------------------------------------------------------------//
USTRUCT()
struct FMassPatrolFragment : public FMassFragment
{
    GENERATED_BODY()

    /** Index des aktuellen Wegpunkts in einer (hier nicht definierten) Wegpunktliste oder INDEX_NONE, wenn keine Patrouille aktiv/konfiguriert ist. */
    UPROPERTY(VisibleAnywhere, Category = "AI|Patrol", Transient)
    int32 CurrentWaypointIndex = INDEX_NONE;

    /** Die Zielposition des aktuellen Wegpunkts (wird vom Patrol-Logik-Prozessor gesetzt). */
    UPROPERTY(VisibleAnywhere, Category = "AI|Patrol", Transient)
    FVector TargetWaypointLocation = FVector::ZeroVector;

    /** Soll die Patrouille loopen? */
    UPROPERTY(EditAnywhere, Category = "AI|Patrol")
    bool bLoopPatrol = true;

    /** Soll zufllig im Radius um den Wegpunkt patrouilliert werden? (ersetzt PatrolCloseToWaypoint) */
    UPROPERTY(EditAnywhere, Category = "AI|Patrol")
    bool bPatrolRandomAroundWaypoint = false;

	UPROPERTY(EditAnywhere, Category = "AI|Patrol")
	bool bSetUnitsBackToPatrol = false;

	UPROPERTY(EditAnywhere, Category = "AI|Patrol")
	float SetUnitsBackToPatrolTime = 3.f;
    /** Radius fr zufllige Patrouille um den Wegpunkt. */
    UPROPERTY(EditAnywhere, Category = "AI|Patrol", meta=(EditCondition="bPatrolRandomAroundWaypoint"))
    float RandomPatrolRadius = 500.f;

	UPROPERTY(EditAnywhere, Category = "AI|Patrol", meta=(EditCondition="bPatrolRandomAroundWaypoint"))
	float IdleChance = 70.f;
	
    /** Minimale/Maximale Idle-Zeit bei zuflliger Patrouille. */
    UPROPERTY(EditAnywhere, Category = "AI|Patrol", meta=(EditCondition="bPatrolRandomAroundWaypoint"))
    float RandomPatrolMinIdleTime = 2.0f;
	
    UPROPERTY(EditAnywhere, Category = "AI|Patrol", meta=(EditCondition="bPatrolRandomAroundWaypoint"))
    float RandomPatrolMaxIdleTime = 5.0f;

	
    // Hier knnte auch eine Referenz auf eine FMassEntityHandle Liste mit Waypoint-Entities stehen
    // oder eine TArray<FVector> mit Positionen, je nachdem wie du Waypoints verwaltest.
};

//----------------------------------------------------------------------//
//  Unit Path Fragment (queued waypoints)
//----------------------------------------------------------------------//
USTRUCT()
struct FMassUnitPathFragment : public FMassFragment
{
    GENERATED_BODY()

    // Queued waypoints in world space
    UPROPERTY(VisibleAnywhere, Category = "AI|Path", Transient)
    TArray<FVector> Waypoints;

    // Index of the current waypoint we are moving towards
    UPROPERTY(VisibleAnywhere, Category = "AI|Path", Transient)
    int32 CurrentIndex = 0;

    // Acceptance radius for considering a waypoint reached (in cm)
    UPROPERTY(EditAnywhere, Category = "AI|Path")
    float AcceptanceRadius = 100.f;

    // Path behavior while waypoints pending
    UPROPERTY(VisibleAnywhere, Category = "AI|Path", Transient)
    bool bIgnoreEnemiesDuringPath = false;   // Shift + RightClick

    UPROPERTY(VisibleAnywhere, Category = "AI|Path", Transient)
    bool bAttackMoveDuringPath = false;      // Shift + AttackMove

    UPROPERTY(VisibleAnywhere, Category = "AI|Path", Transient)
    bool bAttackToggled = false;

    // Fallback for stuck units
    UPROPERTY(VisibleAnywhere, Category = "AI|Path", Transient)
    float StuckTimer = 0.f;

    UPROPERTY(VisibleAnywhere, Category = "AI|Path", Transient)
    FVector LastLocation = FVector::ZeroVector;
};


inline void UpdateMoveTarget(FMassMoveTargetFragment& MoveTarget, const FVector& TargetLocation, float Speed, UWorld* World)
{
	if (!World)
	{
		// Log the error and exit
		//UE_LOG(LogTemp, Error, TEXT("UChaseStateProcessor::UpdateMoveTarget: World is null! Cannot update MoveTarget."));
		return;
	}

	ensureMsgf(World->GetNetMode() != NM_Client, TEXT("UpdateMoveTarget should only be called on the authority (File: %s, Line: %d)"), TEXT(__FILE__), __LINE__);

	// DIAGNOSE (19.08.): Wer setzt ein Marschziel ausserhalb des Navigationsnetzes?
	//
	// Diese Funktion ist der Trichter - alle Zustandsprozessoren erteilen ihre Marschbefehle hier.
	// Statt an vierzehn Schreibstellen von StoredLocation zu raten (drei Versuche, drei Korrekturen),
	// meldet sich der Aufrufer hier selbst. Gemessen: Einheiten im Zustand Run marschieren auf Punkte
	// bei (2956..4328, -13710..-14960), 1700-2900 ausserhalb des NavMeshBoundsVolume; jede Pfadanfrage
	// dorthin scheitert und wird bis zum Spielende wiederholt.
	//
	// Nur die ersten drei Faelle je Welt, sonst laeuft das Log zu. Der Zaehler haengt an der Welt
	// (GetTimeSeconds-freier Weltzustand waere aufwaendiger; ein static waere ueber PIE-Sitzungen
	// kumulativ und damit wertlos - siehe die Falle in static-vs-world-time-latch).
	{
		static thread_local const UWorld* LetzteWelt = nullptr;
		static thread_local int32 GemeldetInWelt = 0;
		if (LetzteWelt != World)
		{
			LetzteWelt = World;
			GemeldetInWelt = 0;
		}
		if (GemeldetInWelt < 3)
		{
			if (UNavigationSystemV1* DiagNav = UNavigationSystemV1::GetCurrent(World))
			{
				FNavLocation DiagProj;
				if (!DiagNav->ProjectPointToNavigation(TargetLocation, DiagProj, FVector(500.f, 500.f, 1000.f)))
				{
					++GemeldetInWelt;
					UE_LOG(LogTemp, Warning,
						TEXT("[MarschAusserhalb] UpdateMoveTarget auf (%.0f, %.0f, %.0f) - nicht auf dem Navigationsnetz (Fall %d)"),
						TargetLocation.X, TargetLocation.Y, TargetLocation.Z, GemeldetInWelt);
					FDebug::DumpStackTraceToLog(TEXT("[MarschAusserhalb] Aufrufer:"), ELogVerbosity::Warning);
				}
			}
		}
	}
    
	// --- Modify the Fragment ---
	MoveTarget.CreateNewAction(EMassMovementAction::Move, *World); // Wichtig: Aktion neu erstellen!
	
	// FIX: Calculate direction BEFORE updating the Center
	FVector Direction = (TargetLocation - MoveTarget.Center);
	if (!Direction.IsNearlyZero())
	{
		MoveTarget.Forward = Direction.GetSafeNormal();
	}

	MoveTarget.Center = TargetLocation;
	MoveTarget.DesiredSpeed.Set(Speed);
	MoveTarget.IntentAtGoal = EMassMovementAction::Stand; // Anhalten, wenn Ziel erreicht (oder was immer gewünscht ist)
	//MoveTarget.SlackRadius = 50.f; // Standard-Akzeptanzradius für Bewegung (ggf. anpassen)
}


inline void StopMovement(FMassMoveTargetFragment& MoveTarget, UWorld* World)
{
	// Sicherheitscheck fr World Pointer
	if (!World)
	{
		return;
	}

	ensureMsgf(World->GetNetMode() != NM_Client, TEXT("StopMovement should only be called on the authority"));

	// Modifiziere das bergebene Fragment direkt
	MoveTarget.CreateNewAction(EMassMovementAction::Stand, *World); // Wichtig: Aktion neu erstellen!
	MoveTarget.DesiredSpeed.Set(0.f);
	// Andere Felder wie Center, SlackRadius etc. bleiben unverndert, sind aber fr Stand egal.
}

// CLIENT-ONLY worker movement prediction (mirrors the proven Chase/Run prediction pattern).
// Workers are server-AI-driven: on the client the destination is known ONLY through the
// *replicated* FMassMoveTargetFragment (Center/DesiredSpeed), never through
// FMassWorkerStatsFragment (which is NOT replicated). For Base/Build/Resource the replicated
// Center is the node center, while the server halts `ArrivalDistance` short of it
// (ArrivalDistanceMultiplier * MovementAcceptanceRadius). We therefore predict a stop point
// that far short of Center so the client anticipates the server's stop instead of running all
// the way to the node and snapping back when the stop replicates.
//
// This writes ONLY the prediction fragment. It never touches the authoritative MoveTarget and
// never authors a state tag on the client (client-side worker tag authoring is what caused the
// documented per-cycle GetUnitState flip / broken animation, so it is deliberately avoided).
inline void PredictWorkerStop(
	FMassClientPredictionFragment& Pred,
	const FVector& CurrentLocation,
	const FVector& TargetCenter,
	float ReplicatedSpeed,
	float ArrivalDistance,
	float AcceptanceRadius = 50.f)
{
	FVector ToCenter = TargetCenter - CurrentLocation;
	ToCenter.Z = 0.f;
	const float Dist2D = ToCenter.Size2D();
	const float Arrival = FMath::Max(0.f, ArrivalDistance);

	if (ReplicatedSpeed > KINDA_SMALL_NUMBER && Dist2D > Arrival + KINDA_SMALL_NUMBER)
	{
		// Aim at the point ArrivalDistance short of the node center. Anchored to the replicated
		// Center, so it stays a stable world point as we approach (no run-away with local motion).
		const FVector Dir = ToCenter / Dist2D;
		Pred.Location = TargetCenter - Dir * Arrival;
		Pred.PredDesiredSpeed = ReplicatedSpeed;
	}
	else
	{
		// Inside the arrival band, or the server has already stopped moving: hold locally so the
		// local mover does not creep toward the node ahead of the next replication.
		Pred.Location = CurrentLocation;
		Pred.PredDesiredSpeed = 0.f;
	}
	Pred.PredAcceptanceRadius = FMath::Max(1.f, AcceptanceRadius);
	Pred.bHasData = true;
	Pred.PredSource = 1; // [PredDiag]
}

/**
 * A unit's "home" while it belongs to a waypoint: a fixed point scattered inside
 * Radius around the waypoint, unique per entity.
 *
 * Every return-to-post path in the state machine targets FMassAIStateFragment::StoredLocation.
 * Storing the bare waypoint made all units pile up on the exact same spot, and computing a
 * fresh random point each time made client and server disagree about where the unit belongs,
 * which showed up as jitter. This is derived from the entity index only, so it is stable over
 * time AND identical on both sides. Golden-angle distribution with a sqrt radius, so points
 * spread evenly over the disc instead of bunching in the middle (same idea as
 * CalculateChaseOffset in ChaseStateProcessor).
 */
inline FVector GetPatrolHomeLocation(const FMassEntityHandle& Entity, const FVector& WaypointLocation, float Radius, UWorld* World = nullptr)
{
	if (!Entity.IsSet() || Radius <= KINDA_SMALL_NUMBER)
	{
		return WaypointLocation;
	}

	const float Index = static_cast<float>(Entity.Index);
	const float AngleRad = FMath::DegreesToRadians(FMath::Fmod(Index * 137.50776405f, 360.0f));
	const float R = Radius * FMath::Sqrt(FMath::Frac(Index * 0.61803398875f));

	const FVector Gestreut = WaypointLocation + FVector(R * FMath::Cos(AngleRad), R * FMath::Sin(AngleRad), 0.0f);

	// Auf das Navigationsnetz ziehen, wenn eine Welt bekannt ist.
	//
	// Der gestreute Punkt war reine Rechnung: liegt der Wegpunkt nah am Kartenrand, landet der
	// Heimatpunkt AUSSERHALB des NavMeshBoundsVolume. Jeder Rueckweg zum Posten zielt dann auf einen
	// Punkt, zu dem es keinen Pfad gibt - die Suche scheitert (gueltiges Pfadobjekt, null Punkte) und
	// wird jeden Takt wiederholt, bis das Spiel endet. Gemessen am 19.08.: in 6 von 9 Stichproben war
	// der abgelehnte Zielpunkt EXAKT dieser Heimatpunkt, bei beiden Fraktionen.
	//
	// Die Projektion ist deterministisch, die Zusage aus dem Kommentar oben bleibt also erhalten:
	// stabil ueber die Zeit UND auf Client und Server identisch. Schlaegt sie fehl, bleibt es beim
	// gestreuten Punkt - dann ist nichts gewonnen, aber auch nichts verloren.
	if (World)
	{
		if (UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(World))
		{
			FNavLocation Projiziert;
			if (NavSys->ProjectPointToNavigation(Gestreut, Projiziert, FVector(Radius, Radius, 1000.f)))
			{
				return Projiziert.Location;
			}
		}
	}

	return Gestreut;
}

inline void SetNewRandomPatrolTarget(FMassPatrolFragment& PatrolFrag, FMassMoveTargetFragment& MoveTarget, FMassAIStateFragment* StateFragPtr, UNavigationSystemV1* NavSys, UWorld* World, float Speed, const FMassEntityHandle& Entity = FMassEntityHandle())
{
	FVector BaseWaypointLocation = PatrolFrag.TargetWaypointLocation; // Muss korrekt gesetzt sein!
	if (BaseWaypointLocation == FVector::ZeroVector)
	{
		// Fallback oder Fehlerbehandlung, wenn keine Basisposition bekannt ist
		MoveTarget.CreateNewAction(EMassMovementAction::Stand, *World); // Anhalten
		MoveTarget.DesiredSpeed.Set(0.f);
		return;
	}

	FNavLocation RandomPoint;
	bool bSuccess = false;
	int Attempts = 0;
	constexpr int MaxAttempts = 5;

	while (!bSuccess && Attempts < MaxAttempts)
	{
		// Finde zuflligen Punkt im Radius um den Basis-Wegpunkt
		bSuccess = NavSys->GetRandomReachablePointInRadius(BaseWaypointLocation, PatrolFrag.RandomPatrolRadius, RandomPoint);
		Attempts++;
	}

	if (bSuccess)
	{
		StateFragPtr->StoredLocation = RandomPoint.Location;
		UpdateMoveTarget(MoveTarget, RandomPoint.Location, Speed, World);
	}
	else
	{
		// The navmesh query can fail for a perfectly good waypoint - a small
		// RandomPatrolRadius, a waypoint sitting slightly off the navmesh, or a flying
		// unit above it are enough. Doing nothing here left the unit with NO move target
		// and StoredLocation still on its spawn point, so it never travelled and every
		// return-to-post path dragged it back to where it started. Fall back to the unit's
		// own home slot so a failing navmesh does not pile everyone onto the waypoint.
		const FVector Fallback = GetPatrolHomeLocation(Entity, BaseWaypointLocation, PatrolFrag.RandomPatrolRadius);
		StateFragPtr->StoredLocation = Fallback;
		UpdateMoveTarget(MoveTarget, Fallback, Speed, World);
	}
}

/**
 * Tag-Abfrage fuer einen ganzen Chunk, einmal statt einmal je Einheit.
 *
 * WOFUER: DoesEntityHaveTag macht JE AUFRUF eine Gueltigkeitspruefung, eine Archetyp-Suche und
 * eine Kompositions-Abfrage. In UActorTransformSyncProcessor stand es 27-mal, ausgefuehrt je
 * Einheit - bei 510 Einheiten ueber 5000 Suchen pro Bild. Gemessen am 17.09.2026 auf LevelSix:
 * dieser Prozessor kostete 4,25 ms von 16,57 ms Spiel-Thread und war der groesste Einzelposten.
 *
 * WARUM DAS ZULAESSIG IST: Tags sind in Mass Bestandteil des Archetyps. Ein Tag hinzuzufuegen
 * oder zu entfernen verschiebt die Entitaet in einen ANDEREN Archetyp. Innerhalb eines Chunks
 * teilen sich deshalb alle Entitaeten dieselben Tags - einmal ermitteln genuegt.
 *
 * Die Komposition wird als Kopie gehalten, weil GetArchetypeComposition sie als Wert liefert.
 * Eine Kopie je Chunk statt einer Suche je Einheit und Tag.
 */
struct FChunkTagLookup
{
	FChunkTagLookup(const FMassEntityManager& EntityManager, const FMassExecutionContext& Context)
	{
		if (Context.GetNumEntities() <= 0)
		{
			return;
		}
		const FMassArchetypeHandle ArchetypeHandle = EntityManager.GetArchetypeForEntity(Context.GetEntity(0));
		if (!ArchetypeHandle.IsValid())
		{
			return;
		}
		Composition = EntityManager.GetArchetypeComposition(ArchetypeHandle);
		bValid = true;
	}

	bool Has(const UScriptStruct* TagType) const
	{
		return bValid && Composition.Contains(TagType);
	}

private:
	FMassArchetypeCompositionDescriptor Composition;
	bool bValid = false;
};

inline bool DoesEntityHaveTag(const FMassEntityManager& EntityManager, FMassEntityHandle Entity, const UScriptStruct* TagType);

/**
 * Prueft die Chunk-Annahme gegen die Wahrheit je Entitaet und meldet jede Abweichung.
 *
 * WOFUER: FChunkTagLookup beruht darauf, dass alle Entitaeten eines Chunks denselben Archetyp
 * und damit dieselben Tags tragen. Das ist die Mass-Lehrbuchlage - aber Tags werden in diesem
 * Projekt an ueber 100 Stellen EINZELN vergeben (EM.Defer().AddTag<T>(Entity)), und der Archetyp
 * entsteht je Einheit in UMassActorBindingComponent::BuildArchetypeAndSharedValues. Eine
 * Annahme, die an so vielen Stellen brechen koennte, gehoert belegt und nicht geglaubt.
 *
 * Eine falsche Antwort waere hier teuer: die geprueften Tags steuern Drehung, Totenbehandlung
 * und Zielausrichtung. Deshalb pruefen statt vertrauen.
 */
inline void VerifyChunkTags(const FMassEntityManager& EntityManager, const FMassExecutionContext& Context,
	const struct FChunkTagLookup& Lookup, std::initializer_list<const UScriptStruct*> TagTypes);

inline bool DoesEntityHaveTag(const FMassEntityManager& EntityManager, FMassEntityHandle Entity, const UScriptStruct* TagType)
{
	if (!EntityManager.IsEntityValid(Entity)) // Optional: Check entity validity first
	{
		return false;
	}

	// 1. Get the entity's archetype handle
	const FMassArchetypeHandle ArchetypeHandle = EntityManager.GetArchetypeForEntity(Entity);

	if (!ArchetypeHandle.IsValid())
	{
		return false; // Should not happen for a valid, built entity, but good practice
	}

	// 2. Get the composition descriptor for the archetype
	const FMassArchetypeCompositionDescriptor& Composition = EntityManager.GetArchetypeComposition(ArchetypeHandle);

	// 3. Check if the tag is present in the composition
	return Composition.Contains(TagType);
}


template<typename FragmentType>
bool DoesEntityHaveFragment(
   const FMassEntityManager& EntityManager,
   FMassEntityHandle         Entity)
{
	if (!EntityManager.IsEntityValid(Entity))
	{
		return false;
	}

	const FMassArchetypeHandle ArchetypeHandle =
	   EntityManager.GetArchetypeForEntity(Entity); // Note: Consider if GetArchetypeForEntity (safer) is more appropriate if Entity might not be fully initialized.
	if (!ArchetypeHandle.IsValid())
	{
		return false;
	}

	const FMassArchetypeCompositionDescriptor& Composition =
	   EntityManager.GetArchetypeComposition(ArchetypeHandle);

	// Get the UScriptStruct pointer for the FragmentType
	const UScriptStruct* FragmentStruct = FragmentType::StaticStruct();

	// Ensure the struct pointer is valid before dereferencing
	if (FragmentStruct)
	{
		return Composition.Contains(FragmentStruct);
	}

	// If StaticStruct() somehow returned nullptr, the fragment isn't valid or found.
	return false;
}

template<typename FragmentType>
const FragmentType* TryGetFragmentDataPtr(const FMassEntityManager& EntityManager, FMassEntityHandle Entity)
{
	if (!EntityManager.IsEntityValid(Entity))
	{
		return nullptr;
	}

	const FMassArchetypeHandle ArchetypeHandle = EntityManager.GetArchetypeForEntity(Entity);
	if (!ArchetypeHandle.IsValid())
	{
		return nullptr;
	}

	const FMassArchetypeCompositionDescriptor& Composition = EntityManager.GetArchetypeComposition(ArchetypeHandle);
	const UScriptStruct* FragmentStruct = FragmentType::StaticStruct();

	if (!FragmentStruct || !Composition.Contains(FragmentStruct))
	{
		return nullptr;
	}

	return EntityManager.GetFragmentDataPtr<FragmentType>(Entity);
}

template<typename FragmentType>
FragmentType* TryGetFragmentDataPtrMutable(FMassEntityManager& EntityManager, FMassEntityHandle Entity)
{
	if (!EntityManager.IsEntityValid(Entity))
	{
		return nullptr;
	}

	const FMassArchetypeHandle ArchetypeHandle = EntityManager.GetArchetypeForEntity(Entity);
	if (!ArchetypeHandle.IsValid())
	{
		return nullptr;
	}

	const FMassArchetypeCompositionDescriptor& Composition = EntityManager.GetArchetypeComposition(ArchetypeHandle);
	const UScriptStruct* FragmentStruct = FragmentType::StaticStruct();

	if (!FragmentStruct || !Composition.Contains(FragmentStruct))
	{
		return nullptr;
	}

	return EntityManager.GetFragmentDataPtr<FragmentType>(Entity);
}

/** Tags for Projectiles */
USTRUCT(BlueprintType)
struct FMassProjectileTag : public FMassTag
{
	GENERATED_BODY()
};

USTRUCT(BlueprintType)
struct FMassProjectileActiveTag : public FMassTag
{
	GENERATED_BODY()
};

/** Fragment for Projectile Data */
USTRUCT(BlueprintType)
struct FMassProjectileFragment : public FMassFragment
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mass")
	FEffectAreaInfo AreaInfo;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FVector TargetLocation = FVector::ZeroVector;

	UPROPERTY(Transient)
	FMassEntityHandle TargetEntity;

	UPROPERTY(Transient)
	FMassEntityHandle ShooterEntity;

	/** Stored world context for CDO-based calls */
	UPROPERTY(Transient)
	TWeakObjectPtr<UObject> WorldContext;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TSubclassOf<class AProjectile> ProjectileClass;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float Speed = 1000.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float Damage = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float CollisionRadius = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float LifeTime = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float MaxLifeTime = 2.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float ArcHeight = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float ArcHeightDistanceFactor = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FVector ArcStartLocation = FVector::ZeroVector;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float ArcTravelTime = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bEnableLandscapeHit = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bHasLandscapeImpact = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FVector LandscapeImpactLocation = FVector::ZeroVector;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bFollowTarget = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bIsHoming = false;

	// Homing params
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FVector HomingOffset = FVector::ZeroVector;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float HomingInterpSpeed = 2.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float HomingInitialAngle = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float HomingRotationSpeed = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float HomingMaxSpiralRadius = 0.f;

	// Rotation
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FRotator RotationOffset = FRotator::ZeroRotator;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FVector RotationSpeed = FVector::ZeroVector;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bDisableAnyRotation = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bRotateMesh = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool IsHealing = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	int32 TeamId = 1;

	// Bouncing
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bIsBouncing = false;
    
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	int32 PiercedTargets = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	int32 MaxPiercedTargets = 1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TSubclassOf<class UGameplayEffect> ProjectileEffect;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TSubclassOf<class UGameplayEffect> ProjectileEffect2;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TSubclassOf<class UGameplayEffect> ProjectileEffect3;

	UPROPERTY(Transient)
	bool bIsPredicted = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bCanBeRepelledByEnergyWall = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bHasWallImpact = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FVector WallImpactLocation = FVector::ZeroVector;

	UPROPERTY(Transient)
	TWeakObjectPtr<AActor> WallActor;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FVector ProjectileScale = FVector::OneVector;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bContinueAfterTarget = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bHasHitTarget = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float TotalDistance = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FVector FlightDirection = FVector::ZeroVector;

    FMassEntityHandle HitEntities[16];

    uint8 HitCount = 0;
};

/** Fragment for Projectile Visualization */
USTRUCT(BlueprintType)
struct FMassProjectileVisualFragment : public FMassFragment
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	int32 InstanceIndex = INDEX_NONE;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TWeakObjectPtr<UInstancedStaticMeshComponent> ISMComponent;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TSubclassOf<class AProjectile> ProjectileClass;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FTransform VisualRelativeTransform = FTransform::Identity;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TWeakObjectPtr<UNiagaraComponent> Niagara_A;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FTransform Niagara_A_RelativeTransform = FTransform::Identity;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TWeakObjectPtr<UNiagaraComponent> Niagara_B;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FTransform Niagara_B_RelativeTransform = FTransform::Identity;
};

USTRUCT()
struct FMassEffectAreaActiveTag : public FMassTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FEffectAreaVisualFragment : public FMassFragment
{
	GENERATED_BODY()
	int32 InstanceIndex = INDEX_NONE;
	TWeakObjectPtr<UInstancedStaticMeshComponent> ISMComponent;
	FTransform VisualRelativeTransform = FTransform::Identity;
	FTransform BaseRelativeTransform = FTransform::Identity;
	FQuat LastAppliedRotationOffset = FQuat::Identity;
	TWeakObjectPtr<UNiagaraComponent> Niagara_A;
	FTransform Niagara_A_RelativeTransform = FTransform::Identity;
	FTransform Niagara_A_BaseRelativeTransform = FTransform::Identity;
	float BaseMeshRadius = 100.f;
};

USTRUCT()
struct FEffectAreaImpactFragment : public FMassFragment
{
	GENERATED_BODY()
	// Scaling properties
	float StartRadius = 0.f;
	float EndRadius = 0.f;
	float TimeToEndRadius = 0.f;
	float CurrentRadius = 0.f;
	float ElapsedTime = 0.f;
	bool bScaleMesh = true;

	/** Diagnose: die Groessenmeldung wurde fuer diese Flaeche schon abgesetzt. */
	UPROPERTY()
	bool bGroesseGemeldet = false;
	bool bIsRadiusScaling = true;
	float BaseRadius = 100.f;

	// Max |deltaZ| between area and unit for an impact to count. The radius test is horizontal (2D), so
	// this is what keeps flying units out: a ground unit sits at LastGroundLocation + CapsuleHeight (88)
	// while an area sits at + its own CapsuleHeight (50), i.e. deltaZ ~38 even when standing on it; a flyer
	// sits at + FlyHeight (500), i.e. deltaZ ~450. Copied from AEffectArea::ImpactVerticalTolerance.
	float VerticalTolerance = 150.f;

	float MaxLifeTime = 0.f;        // 0.f = Unendlich
	bool bPulsate = false;          // Wechselt zwischen Start/EndRadius
	bool bDestroyOnImpact = false;  // Zerstrung bei erstem Treffer
	bool bScaleOnImpact = false;    // Skaliert auf EndRadius vor Zerstrung
    
	// Status fr Processor
	bool bIsScalingAfterImpact = false;
	float ImpactScalingElapsedTime = 0.f;
	float RadiusAtImpactStart = 0.f;      // lerp from this to EndRadius
	bool bImpactScaleTriggered = false;   // guard to trigger only once per area
	bool bImpactVFXTriggered = false; // Replikations-Hilfe fr Clients
	bool bSpawnEffectsTriggered = false;
	float StartScaleTime = 0.f;
	FQuat VisualRotationOffset = FQuat::Identity;
        
	// Destruction pipeline (hide -> destroy)
	bool  bPendingDestruction = false;      // set when destruction begins
	bool  bClientDestructionStarted = false; // Trigger for OnEffectAreaDestructionStarted on client
	float PostImpactTimer = 0.f;        // accumulates once pending
	float HideActorTime = 0.f;   // copied from actor
	float DespawnTime = 0.5f;  // copied from actor
	float EarlySpawnTime = 1.0f; // copied from actor
	// Random spawn offset (radius range in cm) copied from actor
	float SpawnRandomOffsetMin = 0.f;
	float SpawnRandomOffsetMax = 0.f;

	bool bHasHiddenVisual = false;          // ensure hide-once
	bool bHasSpawnedOnDestruction = false;  // ensure spawn-once

	// Nur fuer die [BrutSpawn]-Diagnose: sorgt dafuer, dass die Zeile je Flaeche einmal kommt.
	bool bBrutDiagnoseGemeldet = false;

	// Impact properties (cached to avoid frequent Actor access)
	int32 TeamId = 0;
	bool IsHealing = false;
	float BaseDamage = 0.f;
	
	UPROPERTY()
	TSubclassOf<UGameplayEffect> AreaEffectOne;
	UPROPERTY()
	TSubclassOf<UGameplayEffect> AreaEffectTwo;
	UPROPERTY()
	TSubclassOf<UGameplayEffect> AreaEffectThree;

	// Hit tracking (to prevent re-triggering on the same unit)
	static constexpr int32 MaxHitCount = 32;
	FMassEntityHandle HitEntities[MaxHitCount];
	int32 HitCount = 0;

	bool bIsInitializedOnClient = false; // Neu: Verhindert mehrfaches Synchronisieren von statischen Daten
};

USTRUCT()
struct FMassEffectAreaImpactTag : public FMassTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FMassEffectAreaDuplicateTag : public FMassTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FMassEffectAreaLoadingTag : public FMassTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FEffectAreaDuplicateFragment : public FMassFragment
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Duplication")
	float DuplicationRadius = 0.f;

	UPROPERTY(EditAnywhere, Category = "Duplication")
	float DuplicationTime = 0.f;

	UPROPERTY(EditAnywhere, Category = "Duplication")
	float DuplicationTimer = 0.f;

	UPROPERTY(EditAnywhere, Category = "Duplication")
	float RandomAngleRange = 360.f;

	UPROPERTY(EditAnywhere, Category = "Duplication")
	TSubclassOf<class AEffectArea> EffectAreaClass = nullptr;

	UPROPERTY(Transient)
	TWeakObjectPtr<class AEffectArea> SpawnedChild = nullptr;

	UPROPERTY(Transient)
	float ChildMassWaitTimer = 0.f;

	UPROPERTY(EditAnywhere, Category = "Duplication")
	int32 TeamId = 0;

	UPROPERTY(EditAnywhere, Category = "Duplication")
	FVector LastDirection = FVector::ZeroVector;

	UPROPERTY(EditAnywhere, Category = "Duplication")
	int32 MaxDuplicationCount = 0;

	UPROPERTY(EditAnywhere, Category = "Duplication")
	int32 DuplicationId = 0;

	UPROPERTY(Transient)
	FVector PendingSpawnLocation = FVector::ZeroVector;
};

template<>
struct TMassFragmentTraits<FEffectAreaImpactFragment>
{
	static constexpr bool AuthorAcceptsItsNotTriviallyCopyable = true;
};

template<>
struct TMassFragmentTraits<FEffectAreaDuplicateFragment>
{
	static constexpr bool AuthorAcceptsItsNotTriviallyCopyable = true;
};

inline bool IsFullyValidTarget(FMassEntityManager& EM, FMassEntityHandle H)
{
	return H.IsSet()
		&& EM.IsEntityValid(H)
		&& DoesEntityHaveFragment<FTransformFragment>(EM,H)
		&& DoesEntityHaveFragment<FMassCombatStatsFragment>(EM,H)
		&& DoesEntityHaveFragment<FMassAgentCharacteristicsFragment>(EM,H);
}

// ---- Replication of key state tags: bit mapping helpers ----
namespace UnitTagBits
{
	// Core states (bit positions)
	static constexpr uint32 Dead                = 1u << 0;
	static constexpr uint32 Rooted              = 1u << 1;
	static constexpr uint32 Casting             = 1u << 2;
	static constexpr uint32 Charging            = 1u << 3;
	static constexpr uint32 IsAttacked          = 1u << 4;
	static constexpr uint32 Idle                = 1u << 5; // Moved from 28, replaces unused Attack
	static constexpr uint32 ContinuousAttack    = 1u << 6;
	// Worker
	static constexpr uint32 Build               = 1u << 7;
	static constexpr uint32 ResourceExtraction  = 1u << 8;
	static constexpr uint32 GoToResource        = 1u << 9;
	static constexpr uint32 GoToBuild           = 1u << 10;
	static constexpr uint32 GoToBase            = 1u << 11;
	// Patrol / Run
	static constexpr uint32 PatrolIdle          = 1u << 12;
	static constexpr uint32 PatrolRandom        = 1u << 13;
	static constexpr uint32 Patrol              = 1u << 14;
	static constexpr uint32 YawFollow           = 1u << 15; // Nutzt den freien Slot von 'Run'
	// Other
	static constexpr uint32 Pause               = 1u << 16;
	static constexpr uint32 Evasion             = 1u << 17;
	static constexpr uint32 Detect              = 1u << 18; // Nutzt den freien Slot von 'Idle'
	// Always replicated control bits
	static constexpr uint32 StopMovement        = 1u << 19;
	static constexpr uint32 DisableObstacle     = 1u << 20;
	// Worker repair states
	static constexpr uint32 GoToRepair          = 1u << 21;
	static constexpr uint32 Repair              = 1u << 22;
	// Control: stop only horizontal motion while allowing vertical updates
	static constexpr uint32 StopXYMovement      = 1u << 23;
	// Startup freeze state
	static constexpr uint32 Frozen              = 1u << 24;
	static constexpr uint32 SoftAvoidance       = 1u << 25;
	static constexpr uint32 RotateToMouse       = 1u << 26;
	static constexpr uint32 RunAnimation        = 1u << 27;
}


inline uint32 BuildReplicatedTagBits(const FMassEntityManager& EntityManager, FMassEntityHandle Entity)
{
	uint32 Bits = 0u;
	auto H = [&EntityManager, &Entity](const UScriptStruct* S){ return DoesEntityHaveTag(EntityManager, Entity, S); };
	if (H(FMassStateDeadTag::StaticStruct()))                 Bits |= UnitTagBits::Dead;
	if (H(FMassStateRootedTag::StaticStruct()))               Bits |= UnitTagBits::Rooted;
	if (H(FMassStateCastingTag::StaticStruct()))              Bits |= UnitTagBits::Casting;
	if (H(FMassStateChargingTag::StaticStruct()))             Bits |= UnitTagBits::Charging;
	if (H(FMassStateIsAttackedTag::StaticStruct()))           Bits |= UnitTagBits::IsAttacked;
	if (H(FMassStateBuildTag::StaticStruct()))                Bits |= UnitTagBits::Build;
	if (H(FMassStateResourceExtractionTag::StaticStruct()))   Bits |= UnitTagBits::ResourceExtraction;
	if (H(FMassStateGoToResourceExtractionTag::StaticStruct())) Bits |= UnitTagBits::GoToResource;
	if (H(FMassStateGoToBuildTag::StaticStruct()))            Bits |= UnitTagBits::GoToBuild;
	if (H(FMassStateGoToBaseTag::StaticStruct()))             Bits |= UnitTagBits::GoToBase;
	// Repair flow
	if (H(FMassStateGoToRepairTag::StaticStruct()))           Bits |= UnitTagBits::GoToRepair;
	if (H(FMassStateRepairTag::StaticStruct()))               Bits |= UnitTagBits::Repair;
	if (H(FMassStatePatrolIdleTag::StaticStruct()))           Bits |= UnitTagBits::PatrolIdle;
	if (H(FMassStatePatrolRandomTag::StaticStruct()))         Bits |= UnitTagBits::PatrolRandom;
	if (H(FMassStatePatrolTag::StaticStruct()))               Bits |= UnitTagBits::Patrol;
	if (H(FMassStatePauseTag::StaticStruct()))                Bits |= UnitTagBits::Pause;
	if (H(FMassStateEvasionTag::StaticStruct()))              Bits |= UnitTagBits::Evasion;
	// Always replicated control bits
	if (H(FMassStateStopMovementTag::StaticStruct()))         Bits |= UnitTagBits::StopMovement;
	if (H(FMassStateFrozenTag::StaticStruct()))               Bits |= UnitTagBits::Frozen;
	if (H(FMassStateDisableObstacleTag::StaticStruct()))      Bits |= UnitTagBits::DisableObstacle;
	if (H(FMassStateStopXYMovementTag::StaticStruct()))       Bits |= UnitTagBits::StopXYMovement;
	if (H(FMassSoftAvoidanceTag::StaticStruct()))             Bits |= UnitTagBits::SoftAvoidance;
	if (H(FMassRotateToMouseTag::StaticStruct()))             Bits |= UnitTagBits::RotateToMouse;
	if (H(FRunAnimationTag::StaticStruct()))                  Bits |= UnitTagBits::RunAnimation;
	if (H(FMassUnitYawFollowTag::StaticStruct()))             Bits |= UnitTagBits::YawFollow;
	if (H(FMassStateDetectTag::StaticStruct()))               Bits |= UnitTagBits::Detect;
	if (H(FMassStateIdleTag::StaticStruct()))                 Bits |= UnitTagBits::Idle;
	if (H(FMassStateContinuousAttackTag::StaticStruct()))     Bits |= UnitTagBits::ContinuousAttack;
	return Bits;
}

// ReplicatedDesiredSpeed is the server's authoritative move speed for this entity (0 when the move
// slot is absent). It is only consulted by the zero-state-tag backstop at the end of this function.
// Defaulted so the signature stays source-compatible.
inline void ApplyReplicatedTagBits(FMassEntityManager& EntityManager, FMassEntityHandle Entity, uint32 Bits, float ReplicatedDesiredSpeed = 0.f)
{
	// If client-side prediction is active, skip syncing certain tags (start with Idle)
	bool bPredicting = false;
	float CommandPredictTime = -1000.f;
	if (const FMassClientPredictionFragment* Pred = EntityManager.GetFragmentDataPtr<FMassClientPredictionFragment>(Entity))
	{
		bPredicting = Pred->bHasData;
		CommandPredictTime = Pred->CommandPredictTime;
	}

	// Fresh player MOVE command vs. stale replicated worker bits.
	// When the player right-clicks a busy worker, the client predicts Run locally (worker tags
	// removed, Run added) but the bubble keeps replicating the OLD worker state for ~0.5s (2Hz)
	// until the server processes the order. Without this guard the worker-tag SetTags below would
	// re-add the stale job tag AND the WorkerMask block would strip the predicted Run every apply,
	// so the worker snaps back to its job and the move appears ignored (needs repeating).
	//
	// Suppress that re-stamp only while ALL of: prediction active (Pred.bHasData), the client already
	// holds the predicted Run tag, AND we are inside a short grace window since the command was issued.
	// Normal worker travel holds a worker tag (not Run) here, so it is unaffected. The time window is a
	// hard backstop so a LATER genuine server worker order (e.g. move-then-mine, which does not go
	// through client move-prediction) is not suppressed indefinitely if bHasData never converges.
	bool bSuppressWorkerStomp = false;
	if (bPredicting && DoesEntityHaveTag(EntityManager, Entity, FMassStateRunTag::StaticStruct()))
	{
		constexpr float CommandPredictGraceWindow = 0.6f; // ~ one 2Hz replication interval + headroom
		const UWorld* PredWorld = EntityManager.GetWorld();
		const float Now = PredWorld ? PredWorld->GetTimeSeconds() : 0.f;
		bSuppressWorkerStomp = (CommandPredictTime >= 0.f) && ((Now - CommandPredictTime) < CommandPredictGraceWindow);
	}

	// Defer commands to safely modify tags on the client
	auto SetTag = [&EntityManager, &Entity, &Bits](uint32 Mask, auto TagStructType)
	{
		using T = decltype(TagStructType);
		const bool bShouldHave = (Bits & Mask) != 0;
		const bool bHasNow = DoesEntityHaveTag(EntityManager, Entity, T::StaticStruct());
		if (bShouldHave && !bHasNow) { EntityManager.Defer().AddTag<T>(Entity); }
		if (!bShouldHave && bHasNow) { EntityManager.Defer().RemoveTag<T>(Entity); }
	};

	auto SetTagPredictive = [&EntityManager, &Entity, &Bits, bPredicting](uint32 Mask, auto TagStructType)
	{
		using T = decltype(TagStructType);
		const bool bShouldHave = (Bits & Mask) != 0;
		const bool bHasNow = DoesEntityHaveTag(EntityManager, Entity, T::StaticStruct());
		if (bShouldHave && !bHasNow) { EntityManager.Defer().AddTag<T>(Entity); }
		if (!bShouldHave && bHasNow && !bPredicting) { EntityManager.Defer().RemoveTag<T>(Entity); }
	};

	// Always replicate/control these tags regardless of death state
	SetTag(UnitTagBits::StopMovement,        FMassStateStopMovementTag());
	SetTag(UnitTagBits::Frozen,              FMassStateFrozenTag());
	SetTag(UnitTagBits::DisableObstacle,     FMassStateDisableObstacleTag());
	SetTag(UnitTagBits::StopXYMovement,      FMassStateStopXYMovementTag());
	SetTag(UnitTagBits::SoftAvoidance,       FMassSoftAvoidanceTag());
	SetTag(UnitTagBits::RotateToMouse,       FMassRotateToMouseTag());
	
	const bool bShouldHaveContinuousAttack = (Bits & UnitTagBits::ContinuousAttack) != 0;
	const bool bClientHasContinuousAttack = DoesEntityHaveTag(EntityManager, Entity, FMassStateContinuousAttackTag::StaticStruct());
	if (bShouldHaveContinuousAttack && !bClientHasContinuousAttack)
	{
		if (FMassAIStateFragment* StateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity))
		{
			StateFrag->StateTimerClient = 0.f;
		}
	}
	SetTag(UnitTagBits::ContinuousAttack,    FMassStateContinuousAttackTag());
	// HINWEIS zu einem Rueckbau vom 14.09.2026:
	//
	// Hier stand kurz ein Block, der zum RunAnimation-Tag auch das FRunAnimationFragment angelegt
	// hat - in der Annahme, der Client bekaeme nur den Tag. Das war falsch: das Fragment wird
	// rund dreissig Zeilen weiter unten in DERSELBEN Funktion bereits angelegt und geraeumt. Der
	// Block war also ein Duplikat und hat nichts geheilt, sondern nur doppelte Defer-Befehle
	// erzeugt. Nicht erneut hinzufuegen.
	SetTag(UnitTagBits::RunAnimation,        FRunAnimationTag());
	SetTag(UnitTagBits::YawFollow,           FMassUnitYawFollowTag());
	SetTag(UnitTagBits::Detect,              FMassStateDetectTag());
	{
		const bool bShouldHave = (Bits & UnitTagBits::RotateToMouse) != 0;
		const bool bHasFrag = DoesEntityHaveFragment<FMassRotateToMouseFragment>(EntityManager, Entity);
		if (bShouldHave && !bHasFrag) 
		{ 
			EntityManager.Defer().AddFragment<FMassRotateToMouseFragment>(Entity); 
		}
		else if (!bShouldHave && bHasFrag) 
		{ 
			EntityManager.Defer().RemoveFragment<FMassRotateToMouseFragment>(Entity); 
		}
	}
	{
		const bool bShouldHave = (Bits & UnitTagBits::RunAnimation) != 0;
		const bool bHasFrag = DoesEntityHaveFragment<FRunAnimationFragment>(EntityManager, Entity);
		if (bShouldHave && !bHasFrag) 
		{ 
			EntityManager.Defer().AddFragment<FRunAnimationFragment>(Entity); 
		}
		else if (!bShouldHave && bHasFrag) 
		{ 
			EntityManager.Defer().RemoveFragment<FRunAnimationFragment>(Entity); 
		}
	}

	// If the client already has Dead tag AND Health <= 0 on client, skip replication of other state tags
	const bool bClientHasDead = DoesEntityHaveTag(EntityManager, Entity, FMassStateDeadTag::StaticStruct());
	bool bHealthNonPositive = false;
	if (const FMassCombatStatsFragment* CS = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(Entity))
	{
		bHealthNonPositive = (CS->Health <= 0.f);
	}
	if (!(bClientHasDead && bHealthNonPositive))
	{
		// Special handling for Dead tag to reset timer on first arrival on client
		const bool bShouldHaveDead = (Bits & UnitTagBits::Dead) != 0;
		if (bShouldHaveDead && !bClientHasDead)
		{
			if (FMassAIStateFragment* StateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity))
			{
				StateFrag->StateTimer = 0.f;
			}
		}

		SetTag(UnitTagBits::Dead,                FMassStateDeadTag());
		SetTag(UnitTagBits::Rooted,              FMassStateRootedTag());
		SetTag(UnitTagBits::Casting,             FMassStateCastingTag());
		SetTag(UnitTagBits::Charging,            FMassStateChargingTag());
		SetTag(UnitTagBits::IsAttacked,          FMassStateIsAttackedTag());
		// Worker job tags + the conflicting-tag strip are suppressed while the player's freshly
		// predicted Run must win over stale replicated worker bits (see bSuppressWorkerStomp above).
		if (!bSuppressWorkerStomp)
		{
			SetTag(UnitTagBits::Build,               FMassStateBuildTag());
			SetTag(UnitTagBits::ResourceExtraction,  FMassStateResourceExtractionTag());
			SetTag(UnitTagBits::GoToResource,        FMassStateGoToResourceExtractionTag());
			SetTag(UnitTagBits::GoToBuild,           FMassStateGoToBuildTag());
			SetTag(UnitTagBits::GoToBase,            FMassStateGoToBaseTag());
			// Repair flow
			SetTag(UnitTagBits::GoToRepair,         FMassStateGoToRepairTag());
			SetTag(UnitTagBits::Repair,             FMassStateRepairTag());

			// Remove conflicting tags if any worker tag is synced
			const uint32 WorkerMask = UnitTagBits::Build | UnitTagBits::ResourceExtraction |
									 UnitTagBits::GoToResource | UnitTagBits::GoToBuild |
									 UnitTagBits::GoToBase | UnitTagBits::GoToRepair |
									 UnitTagBits::Repair | UnitTagBits::Casting;

			if ((Bits & WorkerMask) != 0)
			{
				EntityManager.Defer().RemoveTag<FMassStateIdleTag>(Entity);
				EntityManager.Defer().RemoveTag<FMassStatePauseTag>(Entity);
				EntityManager.Defer().RemoveTag<FMassStateAttackTag>(Entity);
				EntityManager.Defer().RemoveTag<FMassStateRunTag>(Entity);
				EntityManager.Defer().RemoveTag<FMassStateChaseTag>(Entity);
			}
		}
		SetTag(UnitTagBits::PatrolIdle,          FMassStatePatrolIdleTag());
		SetTag(UnitTagBits::PatrolRandom,        FMassStatePatrolRandomTag());
		SetTag(UnitTagBits::Patrol,              FMassStatePatrolTag());
		SetTag(UnitTagBits::Evasion,             FMassStateEvasionTag());

		// ---- Zero-state-tag backstop (client) --------------------------------------------
		// Chase/Run/Attack (and plain Pause) have NO bit in UnitTagBits (bit budget exhausted;
		// bits 28-31 are Slot_*). So when the server enters one of those, every SetTag above only
		// REMOVES the prior state tag and none adds a replacement -> the client entity ends up with
		// ZERO FMassState* tags -> invisible to every state processor + frozen animation (this is the
		// reported freeze). Decide purely from Bits (order-independent, cannot be defeated by a
		// not-yet-flushed removal): if the server reports NONE of the bit-backed state tags, the unit
		// is in an un-replicated locomotion/combat state -> guarantee a neutral, pipeline-visible Idle.
		// A replicated FRunAnimationTag still wins in ComputeState, preserving the real moving anim.
		// NOTE: UnitTagBits::Pause is deliberately NOT in this mask: it carries a bit but has no SetTag
		// above (no FMassStatePauseTag is applied by replication), so treat Pause like Chase/Attack and
		// let the unit read Idle instead of churning Idle on/off every frame.
		static constexpr uint32 ReplicatedStateMask =
			UnitTagBits::Dead | UnitTagBits::Rooted | UnitTagBits::Casting | UnitTagBits::Charging |
			UnitTagBits::IsAttacked | UnitTagBits::Idle | UnitTagBits::ContinuousAttack |
			UnitTagBits::Build | UnitTagBits::ResourceExtraction | UnitTagBits::GoToResource |
			UnitTagBits::GoToBuild | UnitTagBits::GoToBase | UnitTagBits::GoToRepair | UnitTagBits::Repair |
			UnitTagBits::PatrolIdle | UnitTagBits::PatrolRandom | UnitTagBits::Patrol |
			UnitTagBits::Evasion;

		if ((Bits & ReplicatedStateMask) == 0)
		{
			// Respect a client-injected, bit-less state (move-order Run at CustomControllerBase.cpp,
			// local Chase/Attack), a locally entered Pause, and any Idle we already parked; else add a
			// neutral state so the entity re-enters the state-processor pipeline instead of being frozen.
			// Pause MUST be listed: Idle+Pause matches NEITHER UIdleStateProcessor (excludes Pause) NOR
			// UPauseStateProcessor (excludes Idle), and UZeroStateTagRecoveryProcessor excludes both ->
			// permanent freeze. Every other Pause producer strips Idle first, so this was the only source.
			const bool bAlreadyStable =
				DoesEntityHaveTag(EntityManager, Entity, FMassStateRunTag::StaticStruct())   ||
				DoesEntityHaveTag(EntityManager, Entity, FMassStateChaseTag::StaticStruct())  ||
				DoesEntityHaveTag(EntityManager, Entity, FMassStateAttackTag::StaticStruct()) ||
				DoesEntityHaveTag(EntityManager, Entity, FMassStatePauseTag::StaticStruct())  ||
				DoesEntityHaveTag(EntityManager, Entity, FMassStateIdleTag::StaticStruct());
			// Idle -> Run, sobald der Server faehrt.
			//
			// Run hat kein Bit. Stand die Einheit auf dem Client schon in Idle, galt sie oben als
			// "stabil" und blieb Idle, waehrend der Server sie laufen liess - sie glitt dann in der
			// Idle-Pose ueber die Karte (gemessen 04.11.2026, Listen Server + Client: EdgeDancer
			// auf dem Server Run mit 230 uu/s, auf dem Client durchgehend Idle). Betrifft jede
			// Einheit, die der Server ohne Vorhersage des Clients losschickt: KI, Einheiten anderer
			// Spieler, Ruecklauf aus Idle. Dieselbe Entscheidung wie unten fuer die tagfreie
			// Einheit - nach dem REPLIZIERTEN Tempo, nicht nach der lokalen Geschwindigkeit.
			constexpr float ServerFaehrtSchwelle = 10.f;
			if (!bPredicting
				&& ReplicatedDesiredSpeed > ServerFaehrtSchwelle
				&& DoesEntityHaveTag(EntityManager, Entity, FMassStateIdleTag::StaticStruct())
				&& !DoesEntityHaveTag(EntityManager, Entity, FMassStateRunTag::StaticStruct())
				&& !DoesEntityHaveTag(EntityManager, Entity, FMassStateChaseTag::StaticStruct())
				&& !DoesEntityHaveTag(EntityManager, Entity, FMassStateAttackTag::StaticStruct())
				&& !DoesEntityHaveTag(EntityManager, Entity, FMassStatePauseTag::StaticStruct()))
			{
				EntityManager.Defer().RemoveTag<FMassStateIdleTag>(Entity);
				EntityManager.Defer().AddTag<FMassStateRunTag>(Entity);
			}
			else if (!bAlreadyStable && !bPredicting)
			{
				// Idle is the wrong guess while the server is moving: it makes bIsStationaryAttack true
				// in UClientReplicationProcessor (Velocity *= 0.05f, Force/Steering zeroed, Kp pinned),
				// which pins velocity at 0 so the state sticks. Decide from the AUTHORITATIVE replicated
				// speed - NOT from Slot_TargetIsMove (bit 28 marks slot occupancy, and is set on standing
				// units too) and NOT from local velocity (the damping above has already zeroed it).
				constexpr float ServerMovingSpeedThreshold = 10.f;
				if (ReplicatedDesiredSpeed > ServerMovingSpeedThreshold)
				{
					EntityManager.Defer().AddTag<FMassStateRunTag>(Entity);
				}
				else
				{
					EntityManager.Defer().AddTag<FMassStateIdleTag>(Entity);
				}
			}
		}
		else if (!bPredicting)
		{
			// Server reports a real bit-backed state -> drive Idle from its own bit, clearing any Idle
			// we parked during an un-replicated window (prevents Idle sticking / accumulation).
			SetTag(UnitTagBits::Idle, FMassStateIdleTag());
		}

		// The server stopped, but the client still runs: Run has no replication bit, so nothing above ever removes
		// it. A replicated Run (the "Idle -> Run once the server moves" rule) stayed beside the server's Idle, and
		// ComputeState ranks Run first - measured 21.11.2026 on a listen server + client: the server's Vectors went
		// Idle 0.05 s after stopping, the client's ran on the spot for another 4 s. A predicted Run stayed until the
		// client's own arrival check passed against the clicked point, not where the server stopped. Once the
		// command is no longer fresh, the server's Idle with zero speed ends the client's Run.
		if ((Bits & UnitTagBits::Idle) && ReplicatedDesiredSpeed <= 10.f
			&& DoesEntityHaveTag(EntityManager, Entity, FMassStateRunTag::StaticStruct()))
		{
			const UWorld* IdleWorld = EntityManager.GetWorld();
			const float IdleNow = IdleWorld ? IdleWorld->GetTimeSeconds() : 0.f;
			constexpr float FreshCommandWindow = 1.5f; // a little over RTS.ClientFreshCommandWindow: the order must have reached the server
			const bool bCommandFresh = CommandPredictTime >= 0.f && (IdleNow - CommandPredictTime) < FreshCommandWindow;
			if (!bCommandFresh)
			{
				EntityManager.Defer().RemoveTag<FMassStateRunTag>(Entity);
				EntityManager.Defer().AddTag<FMassStateIdleTag>(Entity);
				EntityManager.Defer().PushCommand<FMassDeferredSetCommand>([Entity](FMassEntityManager& Manager)
				{
					if (!Manager.IsEntityValid(Entity))
					{
						return;
					}
					const FTransformFragment* Xf = Manager.GetFragmentDataPtr<FTransformFragment>(Entity);
					if (FMassClientPredictionFragment* PredFrag = Manager.GetFragmentDataPtr<FMassClientPredictionFragment>(Entity))
					{
						PredFrag->bHasData = false;
						if (Xf)
						{
							PredFrag->Location = Xf->GetTransform().GetLocation();
						}
					}
					// The client's Idle sends a unit back to StoredLocation once it stands further away - and that
					// was still the spot from BEFORE the move, so it predicted Run straight back every frame while
					// the server held the unit: the running on the spot (measured: pred=1, run=1 for 4 s).
					if (FMassAIStateFragment* AIState = Manager.GetFragmentDataPtr<FMassAIStateFragment>(Entity); AIState && Xf)
					{
						AIState->StoredLocation = Xf->GetTransform().GetLocation();
					}
				});
			}
		}

		// Latency kick for Pause state: Nur den Timer setzen, wenn der Server Pause meldet und der Client bereits lokal in Pause ist
		const bool bServerPause = (Bits & UnitTagBits::Pause) != 0;
		const bool bClientPause = DoesEntityHaveTag(EntityManager, Entity, FMassStatePauseTag::StaticStruct());
		const bool bKickApplied = DoesEntityHaveTag(EntityManager, Entity, FMassStatePauseKickAppliedTag::StaticStruct());

		if (bServerPause && bClientPause && !bKickApplied)
		{
			if (FMassAIStateFragment* StateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity))
			{
				StateFrag->StateTimerClient = 0.1f; // Latenz-Ausgleich
				EntityManager.Defer().AddTag<FMassStatePauseKickAppliedTag>(Entity);
			}
		}

		// Reset-Logik: Wenn der Client in Attack geht, den Kick-Status fr den nchsten Zyklus frei machen
		if (DoesEntityHaveTag(EntityManager, Entity, FMassStateAttackTag::StaticStruct()))
		{
			if (bKickApplied)
			{
				EntityManager.Defer().RemoveTag<FMassStatePauseKickAppliedTag>(Entity);
			}
		}

		if (!bPredicting)
		{
			// Skip syncing Idle tag while predicting so local fast-start isn't overridden
		}
	}
}


inline void VerifyChunkTags(const FMassEntityManager& EntityManager, const FMassExecutionContext& Context,
	const FChunkTagLookup& Lookup, std::initializer_list<const UScriptStruct*> TagTypes)
{
	static int32 Deviations = 0;
	static int32 CheckedChunks = 0;
	static int32 CheckedEntities = 0;
	static double LastReport = 0.0;

	const int32 Anzahl = Context.GetNumEntities();
	++CheckedChunks;

	for (int32 i = 0; i < Anzahl; ++i)
	{
		const FMassEntityHandle Entity = Context.GetEntity(i);
		++CheckedEntities;
		for (const UScriptStruct* TagType : TagTypes)
		{
			if (DoesEntityHaveTag(EntityManager, Entity, TagType) != Lookup.Has(TagType))
			{
				++Deviations;
				UE_LOG(LogTemp, Error,
					TEXT("[ChunkTagVerify] ABWEICHUNG: Tag %s, Entitaet %d von %d"),
					*GetNameSafe(TagType), i, Anzahl);
			}
		}
	}

	// Wieviele VERSCHIEDENE Tag-Kombinationen kamen ueberhaupt vor?
	//
	// WOFUER: eine Pruefung ohne Aussagekraft ist schlimmer als keine. Tun im Messfall alle
	// Einheiten dasselbe, ist jeder Chunk trivial einheitlich und "0 Deviations" belegt nichts.
	// Diese Zahl sagt, ob der Lauf die Annahme ueberhaupt auf die Probe gestellt hat: erst wenn
	// mehrere verschiedene Kombinationen auftauchen, hatten die Einheiten wirklich
	// unterschiedliche Tags - und die Chunk-Antwort stimmte trotzdem fuer jede einzelne.
	static TSet<uint32> SeenCombinations;
	uint32 Mask = 0;
	uint32 Bit = 1;
	for (const UScriptStruct* TagType : TagTypes)
	{
		if (Lookup.Has(TagType)) { Mask |= Bit; }
		Bit <<= 1;
	}
	SeenCombinations.Add(Mask);

	const double Now = FPlatformTime::Seconds();
	if (Now - LastReport > 5.0)
	{
		LastReport = Now;
		UE_LOG(LogTemp, Warning,
			TEXT("[ChunkTagVerify] %d Chunks / %d Entitaeten geprueft, %d ABWEICHUNGEN, %d verschiedene Tag-Kombinationen"),
			CheckedChunks, CheckedEntities, Deviations, SeenCombinations.Num());
		CheckedChunks = 0; CheckedEntities = 0;
	}
}

/**
 * How two units share making way for each other (separation push, attack nudge, avoidance), relative to two equal
 * units (= 1 each, the behaviour before 12.12.2026). Clearly heavier (HeavyRatio times or more): the heavy unit does
 * not move at all and the light one makes way alone (2). In between: by the weight ratio. User decision: a tank
 * pushes soldiers away completely.
 */
namespace RTSPushWeight
{
	constexpr float HeavyRatio = 2.f;

	inline void Shares(const float WeightA, const float WeightB, float& OutShareA, float& OutShareB)
	{
		const float A = FMath::Max(WeightA, KINDA_SMALL_NUMBER);
		const float B = FMath::Max(WeightB, KINDA_SMALL_NUMBER);
		if (A >= B * HeavyRatio)
		{
			OutShareA = 0.f;
			OutShareB = 2.f;
		}
		else if (B >= A * HeavyRatio)
		{
			OutShareA = 2.f;
			OutShareB = 0.f;
		}
		else
		{
			OutShareA = 2.f * B / (A + B);
			OutShareB = 2.f * A / (A + B);
		}
	}
}
