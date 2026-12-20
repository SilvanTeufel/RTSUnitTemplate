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
     * Wohin die Instanzdaten zuletzt geschrieben wurden.
     *
     * Eine Einheit bekommt ihre Instanz zuerst auf der EIGENEN ISMComponent und wird danach vom
     * UUnitVisualManager auf eine gepoolte ISM umgezogen. Der Erstschreibvorgang landet dann auf der
     * alten Komponente, auf der neuen stehen weiter Nullen - also Frames 0..0 und damit ein Standbild,
     * bis zufaellig ein Zustandswechsel neu schreibt. Deshalb merken wir uns das Ziel und schreiben
     * neu, sobald es sich geaendert hat.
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
 * Ist der Aktor in der Auswahl des oertlichen Spielers?
 *
 * Nur fuer die Diagnose. Am Wegpunkt draengen sich zwanzig Einheiten; welche davon der Nutzer
 * laufen SIEHT, geht aus dem Namen im Log nicht hervor. Er waehlt sie im Spiel aus, und nur
 * sie schreibt dann.
 */
RTSUNITTEMPLATE_API bool RTSDiagIstAusgewaehlt(const AActor* Aktor);

UCLASS()
class RTSUNITTEMPLATE_API UUnitAnimationProcessor : public UMassProcessor
{
    GENERATED_BODY()

public:
    UUnitAnimationProcessor();

protected:
    virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
    virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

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

        // NETTO-FENSTER: wo die Einheit zu Beginn des laufenden Fensters stand.
        //
        // Das Mass pro Einzelbild taugt am Wegpunkt nicht. Gemessen am 16.09.2026 an einem
        // ausgewaehlten Vector auf dem Client, ueber achtzig aufeinanderfolgende Bilder:
        //   Verschiebung=241  Fragment=257  massgeblich=241   (x8)
        //   Verschiebung=1710 Fragment=245  massgeblich=245   <- Ruecksprung
        // Acht Bilder lang laeuft die Einheit mit ~250 uu/s vorwaerts (rund 33 uu), dann wirft
        // der naechste Serverstand sie in EINEM Bild wieder zurueck. Netto bleibt sie stehen -
        // aber jedes Einzelbild meldet volle Laufgeschwindigkeit, und beide Masse (Verschiebung
        // UND Geschwindigkeitsfragment) melden sie gleichzeitig. Das Minimum aus beiden half
        // deshalb nicht.
        //
        // Nur der Abstand ueber ein ZEITFENSTER trennt "laeuft" von "zappelt auf der Stelle".
        FVector  FensterStart = FVector::ZeroVector;
        float    FensterZeit = 0.f;
        float    FensterNettoTempo = 0.f;
        // Summe der GEWOLLTEN Geschwindigkeit ueber das Fenster, um daraus den Mittelwert zu
        // bilden. Der Vergleich Netto gegen Gewollt ist das eigentliche Mass - siehe
        // AnimStandFortschrittsAnteil.
        float    FensterWunschSumme = 0.f;
        float    FensterWunschTempo = 0.f;
        bool     bFensterStill = false;

        // ANLAUF: Zustand und Befehlszeit des letzten Bildes. Wechselt die Einheit aus einem
        // Stillstandszustand in einen Bewegungszustand oder kommt ein neuer Laufbefehl, beginnt
        // die Messung neu. Sonst hing das eingerastete bFensterStill vom Stehen davor nach, und
        // die Einheit lief 0,5 bis 1,2 s in der Idle-Pose los (gemeldet 19.10.2026).
        uint8    LetzterZustand = 0xFF;
        float    LetzteBefehlszeit = -1000.f;

        // GLEITEN: Einheit im Stillstandszustand (Idle/PatrolIdle), die sich trotzdem sichtbar
        // fortbewegt. Siehe AnimGleitTempo.
        float    SekundenOhneVerschiebung = 0.f;
        bool     bSichtbarUnterwegs = false;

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
     * Ab dieser Strecke vom Fensteranfang gilt die Einheit sofort wieder als laufend, ohne das
     * Fenster abzuwarten.
     *
     * Sonst haengt eine Einheit, die gerade wirklich losgelaufen ist, bis zu AnimStandMinSeconds
     * in der Stillstandspose fest. Der Wert muss ueber der gemessenen Zappelweite liegen: der
     * Vector kam am 16.09.2026 nie weiter als etwa 33 uu vom Fleck, bevor der Ruecksprung kam.
     * 60 uu liegt darueber und ist fuer einen echten Laeufer (rund 250 uu/s) nach 0,24 s erreicht.
     */
    float AnimStandAusbruchStrecke = 60.f;


    /**
     * Anteil der GEWOLLTEN Geschwindigkeit, den eine Einheit ueber das Fenster tatsaechlich
     * zuruecklegen muss, um als laufend zu gelten.
     *
     * Ein fester Schwellwert in uu/s kann den Fehler nicht fangen. Gemessen am 16.09.2026 an
     * einem ausgewaehlten Vector auf dem Client, drei Fenster hintereinander:
     *   netto=13.87   netto=36.58   netto=21.40      bei gewollt rund 300 uu/s
     * Die Einheit steht also NICHT still - sie kriecht mit 5 bis 12 Prozent ihrer Laufgeschwin-
     * digkeit vorwaerts, waehrend die Animation den vollen Lauf zeigt. Absolut betrachtet liegen
     * 37 uu/s ueber jeder sinnvollen Stillstandsschwelle; im Verhaeltnis zu den gewollten 300 sind
     * sie es nicht.
     *
     * Ein echter Laeufer erreicht ueber ein halbes Sekundenfenster nahezu 100 Prozent, selbst in
     * einer Kurve deutlich ueber die Haelfte.
     *
     * 15 statt 25 Prozent (04.11.2026): beim Anlaufen und beim langsamen Laufen (Bremsen am Ziel,
     * Gedraenge) fiel eine echt laufende Einheit zeitweise unter 25 Prozent und zeigte die
     * Stillstandspose. 15 liegt weiter ueber den gemessenen 5 bis 12 Prozent des Zappelns.
     */
    float AnimStandFortschrittsAnteil = 0.15f;

    /**
     * Gegenstueck zur Stillstandserkennung: eine Einheit im Zustand Idle oder PatrolIdle, die
     * sich ueber ein Fenster netto mindestens so schnell fortbewegt, zeigt die Laufanimation.
     *
     * Gemeldet 04.11.2026: "Einheiten sliden" - Bewegung ohne Laufanimation, besonders beim
     * Anlaufen und bei langsamer Bewegung. Gemessen am EdgeDancer: Zustand Idle, die Einheit
     * glitt aber noch Sekunden lang zum Ziel (der Server hatte auf Idle geschaltet, das
     * Marschziel aber stehen lassen). Diese Ursache ist im RunStateProcessor behoben; das hier
     * faengt jede weitere Quelle ab, ohne sie einzeln kennen zu muessen.
     *
     * Hoch genug, dass Anrempeln im Gedraenge (kurz, wenige uu) nicht als Laufen zaehlt.
     */
    float AnimGleitTempo = 70.f;

    /** So lange ohne messbare Verschiebung, und die Laufanimation des Gleitens endet wieder. */
    float AnimGleitAusSekunden = 0.15f;

    /**
     * Push step: a unit in Idle, PatrolIdle or Pause that is shoved at least this fast (net over
     * PushStepWindowSeconds) shows its locomotion clip - the side-step row when it is shoved sideways.
     * Far below AnimGleitTempo: a separation push moves a unit 20-60 uu/s.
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
