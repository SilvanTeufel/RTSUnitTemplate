// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Animations/UnitAnimationProcessor.h"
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
#include "Controller/PlayerController/ControllerBase.h"  // Auswahl des Spielers fuer [StandDiag]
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

// Muss mit dem TimeMultiplier in Mat_Master_Skin_VAT uebereinstimmen: das Material rechnet
// Frames damit in Sekunden um. Wird die Zahl dort geaendert, muss sie hier nachgezogen werden.
static constexpr float VATBildrate = 30.0f;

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
        // Der Ruecktritt auf Idle ist der Grund, warum eine Einheit ploetzlich wieder in der
        // Leerlaufpose steht, obwohl sie tot ist oder etwas anderes tut: fuer ihren Zustand gibt
        // es keine Zeile, also greift die Leerlaufzeile. Ohne diese Meldung sieht man nur das
        // Ergebnis und raet ueber die Ursache.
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

// Diagnose nur fuer die aktuell AUSGEWAEHLTE Einheit.
//
// Am Wegpunkt stehen zwanzig Einheiten beieinander; im Log sind sie nur an ihrem Namen zu
// unterscheiden, und welche davon der Nutzer gerade laufen SIEHT, geht daraus nicht hervor.
// Mit diesem Schalter waehlt er die betroffene Einheit im Spiel aus, und nur sie schreibt -
// dafuer mit allen Zwischenwerten des Stillstandswaechters.
static TAutoConsoleVariable<int32> CVarRTS_StandDiagNurAuswahl(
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
        MaxRate = FMath::Min(MaxRate, MaxHz * Frames / VATBildrate);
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

bool RTSDiagIstAusgewaehlt(const AActor* Aktor)
{
    if (!Aktor) { return false; }
    const UWorld* Welt = Aktor->GetWorld();
    if (!Welt) { return false; }
    for (FConstPlayerControllerIterator It = Welt->GetPlayerControllerIterator(); It; ++It)
    {
        const AControllerBase* Steuerung = Cast<AControllerBase>(It->Get());
        if (Steuerung && Steuerung->SelectedUnits.Contains(Aktor))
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
    // Nur fuer den Anlauf: ein neuer Laufbefehl setzt die Stillstandsmessung zurueck.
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

            // Muss ausserhalb des UnitBase-Blocks liegen: die Ueberblendung der Mischpunkte
            // weiter unten steht in einem anderen Geltungsbereich und braucht das Ergebnis.
            bool bStehtStill = false;
            // Nur ueber die Nettostrecke erkannt - das alte Mass pro Einzelbild haette diese
            // Einheit fuer laufend gehalten. Wird weiter unten gezaehlt.
            bool bNurNetto = false;

            if (AUnitBase* UnitBase = Cast<AUnitBase>(ActorList[i].GetMutable()))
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
                bool bGleitet = false;
                bool bPushStep = false;
                uint8 ShownDirection = static_cast<uint8>(EISMAnimDirection::Forward);
                float MeasuredSpeed = -1.f;
                float CoupledGroundSpeed = -1.f;
                FAnimStandWatch* DiagWatch = nullptr;
                {
                    const FMassEntityHandle Entity = ChunkContext.GetEntity(i);

                    // Der Waechter laeuft fuer JEDEN Zustand, nicht nur fuer Bewegungszustaende.
                    //
                    // Vorher wurde er bei jedem Nicht-Bewegungszustand geloescht - und genau das
                    // hat die betroffenen Einheiten durchrutschen lassen: am Wegpunkt pendeln sie
                    // zwischen PatrolRandom und PatrolIdle, und PatrolIdle steht nicht in der
                    // Liste. Jeder Wechsel loeschte den Waechter, beim naechsten
                    // PatrolRandom-Frame war bHasLocation wieder false, und SecondsStanding fing
                    // von vorn an. Pendelt die Einheit schneller als AnimStandMinSeconds (0,5 s),
                    // wird die Schwelle NIE erreicht und die Laufanimation bleibt stehen.
                    //
                    // Gemessen wird deshalb immer; ausgewertet wird nur im Bewegungszustand. Das
                    // kostet nichts und macht die aufgelaufene Standzeit ueber einen
                    // Zustandswechsel hinweg haltbar.
                    if (!TransformList)
                    {
                        AnimStandWatches.Remove(Entity);
                    }
                    else
                    {
                        const FVector Location = TransformList[i].GetTransform().GetLocation();
                        FAnimStandWatch& Watch = AnimStandWatches.FindOrAdd(Entity);

                        // ---- Anlauf ------------------------------------------------------
                        //
                        // bFensterStill rastet nach einer halben Sekunde Stehen ein und loest
                        // sich erst nach 60 uu Strecke oder am Ende eines Fensters mit genug
                        // Fortschritt. Eine Einheit, die nach laengerem Stehen losgeschickt wird,
                        // beschleunigt erst - das kostete 0,5 bis 1,2 s Idle-Pose im Laufen.
                        // Ein frischer Befehl beweist aber, dass sie laufen soll: Messung neu.
                        //
                        // Bewusst NICHT bei jedem Wechsel in einen Bewegungszustand: am Wegpunkt
                        // pendeln Einheiten zwischen PatrolRandom und PatrolIdle (siehe unten),
                        // dort muss die Standzeit ueber den Wechsel hinweg erhalten bleiben. Nur
                        // ein neuer Befehl oder der Aufbruch aus echtem Idle setzen zurueck.
                        const bool bAusIdle = Watch.LetzterZustand == UnitData::Idle;
                        const float Befehlszeit = PredictionList ? PredictionList[i].CommandPredictTime : -1000.f;
                        const bool bNeuerBefehl = Befehlszeit > Watch.LetzteBefehlszeit + KINDA_SMALL_NUMBER;
                        if (Watch.bHasLocation && bMovementState && (bAusIdle || bNeuerBefehl))
                        {
                            Watch.SecondsStanding = 0.f;
                            Watch.bFensterStill = false;
                            Watch.FensterStart = TransformList[i].GetTransform().GetLocation();
                            Watch.FensterZeit = 0.f;
                            Watch.FensterWunschSumme = 0.f;
                        }
                        // ---- Stop out of a movement state ------------------------------
                        //
                        // The mirror image of the start above. A unit that was running carries
                        // bSichtbarUnterwegs and a measuring window full of running distance
                        // into Idle. Hold Position (or any stop) then showed the run cycle until
                        // that window ran out and AnimGleitAusSekunden had passed WITHOUT a single
                        // frame of displacement - the client's reconcile nudges reset that clock,
                        // so the idle pose came late. Entering Idle from a movement state starts
                        // the measurement fresh: a unit that really keeps sliding is caught again
                        // after AnimStandAusbruchStrecke or one window.
                        // PatrolIdle is deliberately not included: at a waypoint units swing
                        // between PatrolRandom and PatrolIdle and must keep their accumulated state.
                        if (Watch.bHasLocation
                            && CVarRTS_AnimStopResetsGlide.GetValueOnGameThread() != 0
                            && RealState == UnitData::Idle
                            && Watch.LetzterZustand != static_cast<uint8>(UnitData::Idle)
                            && IsMovementStateForStopReset(Watch.LetzterZustand))
                        {
                            Watch.bSichtbarUnterwegs = false;
                            Watch.SekundenOhneVerschiebung = 0.f;
                            Watch.FensterStart = Location;
                            Watch.FensterZeit = 0.f;
                            Watch.FensterWunschSumme = 0.f;
                        }
                        Watch.LetzterZustand = static_cast<uint8>(RealState);
                        Watch.LetzteBefehlszeit = Befehlszeit;
                        DiagWatch = &Watch;

                        if (!Watch.bHasLocation)
                        {
                            Watch.LastLocation = Location;
                            Watch.FensterStart = Location;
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
                            // STEHEND ist, wer nach EINEM der beiden Masse steht.
                            //
                            // Die gemessene Verschiebung allein reicht nicht. Am Wegpunkt draengen
                            // sich die Einheiten, schieben einander und ueberschreiten dabei
                            // staendig die 5 uu/s - SecondsStanding wurde dauernd zurueckgesetzt,
                            // bStehtStill nie wahr, und die Mischpunkte blieben auf halbem Weg
                            // stehen. Gemessen am 15.09.2026 an sieben Vectoren:
                            //   Aktor=7 Anzeige=7 Tempo=0.0 Ziel=25 Jetzt=56.2
                            // Das Geschwindigkeitsfragment sagt 0, die Einheit wird nur geschoben.
                            //
                            // Die beiden Masse decken GEGENSAETZLICHE Fehlrichtungen ab:
                            //   Verschiebung   faengt "Fragment will laufen, Einheit steht" -
                            //                  deswegen wurde sie urspruenglich gewaehlt.
                            //   Fragment       faengt "Fragment steht, Einheit wird geschoben" -
                            //                  Geschobenwerden ist keine Fortbewegung.
                            // Wer nach einem von beiden steht, steht. Deshalb das Minimum.
                            const float FragmentTempo = VelocityList
                                ? VelocityList[i].Value.Size2D() : MeasuredSpeed;
                            const float MassgeblichesTempo = FMath::Min(MeasuredSpeed, FragmentTempo);

                            if (MassgeblichesTempo <= AnimStandSpeedThreshold)
                            {
                                Watch.SecondsStanding += ChunkDeltaTime;
                            }
                            else
                            {
                                Watch.SecondsStanding = 0.f;
                            }

                            // ---- Nettostrecke ueber ein Zeitfenster ---------------------------
                            //
                            // Beide Masse oben schauen auf EIN Bild. Am Wegpunkt reicht das nicht:
                            // der Client rechnet acht Bilder lang vorwaerts und wird vom naechsten
                            // Serverstand in einem Bild zurueckgeworfen (gemessen 16.09.2026 an
                            // einem ausgewaehlten Vector: 8 x ~250 uu/s vorwaerts, dann ein Bild
                            // mit 1700 uu/s zurueck). Jedes einzelne Bild meldet dabei volle
                            // Laufgeschwindigkeit - die Einheit kommt aber nicht vom Fleck.
                            //
                            // Der Server hat Recht: dort ist die Einheit blockiert. Die Diagnose
                            // [Blockiert] nennt sie im selben Log ("1 von 9 laufwilligen Einheiten
                            // kommen nicht vom Fleck"). Nur der Client glaubt weiter, sie laufe.
                            //
                            // Deshalb die Strecke ueber AnimStandMinSeconds statt die
                            // Geschwindigkeit pro Bild. Ein echter Laeufer legt in 0,5 s rund
                            // 125 uu zurueck, der zappelnde kommt auf unter 5.
                            Watch.FensterZeit += ChunkDeltaTime;
                            Watch.FensterWunschSumme += FragmentTempo * ChunkDeltaTime;
                            const float FensterStrecke = FVector::Dist2D(Watch.FensterStart, Location);

                            if (FensterStrecke >= AnimStandAusbruchStrecke)
                            {
                                // Wirklich losgelaufen - nicht bis zum Fensterende warten, sonst
                                // steht eine anlaufende Einheit eine halbe Sekunde in der
                                // Stillstandspose.
                                Watch.bFensterStill = false;
                                Watch.FensterNettoTempo = Watch.FensterZeit > KINDA_SMALL_NUMBER
                                    ? FensterStrecke / Watch.FensterZeit : 0.f;
                                Watch.FensterWunschTempo = Watch.FensterZeit > KINDA_SMALL_NUMBER
                                    ? Watch.FensterWunschSumme / Watch.FensterZeit : 0.f;
                                Watch.bSichtbarUnterwegs = Watch.FensterNettoTempo >= AnimGleitTempo;
                                Watch.FensterStart = Location;
                                Watch.FensterZeit = 0.f;
                                Watch.FensterWunschSumme = 0.f;
                            }
                            else if (Watch.FensterZeit >= AnimStandMinSeconds)
                            {
                                Watch.FensterNettoTempo = FensterStrecke / Watch.FensterZeit;
                                Watch.FensterWunschTempo = Watch.FensterWunschSumme / Watch.FensterZeit;

                                // ZWEI Bedingungen, und die zweite ist die entscheidende.
                                //
                                // Die erste faengt die wirklich stehende Einheit. Sie reicht nicht:
                                // gemessen am 16.09.2026 kroch der Vector mit netto 14 bis 37 uu/s
                                // vorwaerts, waehrend er 300 wollte. Absolut ist das kein
                                // Stillstand - im Verhaeltnis zur Laufanimation, die 300 zeigt,
                                // aber sehr wohl. Genau so sieht Laufen auf der Stelle aus: ein
                                // Kriechen unter voller Laufpose.
                                //
                                // Deshalb der Anteil. Ein echter Laeufer erreicht ueber ein halbes
                                // Sekundenfenster fast 100 Prozent des Gewollten, der Vector kam
                                // auf 5 bis 12.
                                const bool bAbsolutStill =
                                    (Watch.FensterNettoTempo <= AnimStandSpeedThreshold);
                                const bool bKeinFortschritt =
                                    (Watch.FensterWunschTempo > AnimStandSpeedThreshold)
                                    && (Watch.FensterNettoTempo
                                        < AnimStandFortschrittsAnteil * Watch.FensterWunschTempo);

                                Watch.bFensterStill = bAbsolutStill || bKeinFortschritt;
                                Watch.bSichtbarUnterwegs = Watch.FensterNettoTempo >= AnimGleitTempo;
                                Watch.FensterStart = Location;
                                Watch.FensterZeit = 0.f;
                                Watch.FensterWunschSumme = 0.f;
                            }

                            // Nur im Bewegungszustand auswerten - im Stillstandszustand ist die
                            // stehende Darstellung ohnehin die richtige, dort gibt es nichts zu
                            // korrigieren.
                            // Wer nach EINEM der beiden Wege steht, steht. Die Masse decken
                            // verschiedene Fehlbilder ab: SecondsStanding faengt die wirklich
                            // eingefrorene Einheit sofort, das Nettofenster die zappelnde, bei der
                            // jedes Einzelbild volle Geschwindigkeit meldet.
                            // Sichtbar unterwegs = netto ueber AnimGleitTempo im letzten Fenster und
                            // gerade jetzt nicht stehend. Endet nach AnimGleitAusSekunden ohne
                            // Verschiebung.
                            if (MeasuredSpeed <= AnimStandSpeedThreshold)
                            {
                                Watch.SekundenOhneVerschiebung += ChunkDeltaTime;
                            }
                            else
                            {
                                Watch.SekundenOhneVerschiebung = 0.f;
                            }
                            if (Watch.SekundenOhneVerschiebung >= AnimGleitAusSekunden)
                            {
                                Watch.bSichtbarUnterwegs = false;
                            }

                            // SecondsStanding zaehlt nach dem MINIMUM aus Verschiebung und Fragment.
                            // Auf dem Client steht das Fragment aber auch dann auf null, wenn die
                            // Einheit von der Serverlage gezogen wird - sie lief dann nach 0,5 s in
                            // der Stillstandspose weiter (gemeldet 04.11.2026, "sliden"). Wer netto
                            // sichtbar vorankommt, steht nicht. Das Zappeln auf der Stelle bleibt
                            // erfasst: es kommt netto nie auf AnimGleitTempo (bFensterStill).
                            const bool bGemessenStill =
                                (Watch.SecondsStanding >= AnimStandMinSeconds && !Watch.bSichtbarUnterwegs)
                                || Watch.bFensterStill;
                            bNurNetto = Watch.bFensterStill
                                && (Watch.SecondsStanding < AnimStandMinSeconds);

                            // Die ANZEIGE wird nur im Bewegungszustand auf Idle gezogen - in einem
                            // Stillstandszustand ist die stehende Darstellung ohnehin richtig.
                            bStandingStill = bMovementState && bGemessenStill;

                            // [StandDiag] - jeder Zwischenwert des Waechters fuer EINE Einheit.
                            //
                            // Bisher zeigte das Log nur das Ergebnis (Ziel und Jetzt der
                            // Mischpunkte). Warum das Einschnappen ausbleibt, stand nie darin.
                            // Diese Zeile nennt alle Groessen, aus denen die Entscheidung faellt,
                            // und laeuft standardmaessig nur fuer die AUSGEWAEHLTE Einheit - am
                            // Wegpunkt draengen sich zwanzig Stueck, und welche der Nutzer laufen
                            // sieht, ist aus Namen allein nicht zu erkennen.
                            //
                            // Schalter: RTS.StandDiag 0 schaltet ab, RTS.StandDiagNurAuswahl 0
                            // schreibt fuer alle Einheiten.
                            if (CVarRTS_StandDiag.GetValueOnGameThread() != 0
                                && (CVarRTS_StandDiagNurAuswahl.GetValueOnGameThread() == 0
                                    || RTSDiagIstAusgewaehlt(UnitBase)))
                            {
                                const UWorld* DiagWelt = UnitBase->GetWorld();
                                const TCHAR* Seite = (DiagWelt && DiagWelt->GetNetMode() == NM_Client)
                                    ? TEXT("CLIENT") : TEXT("SERVER");
                                UE_LOG(LogTemp, Warning,
                                    TEXT("[StandDiag] %s %s Zustand=%d Gemessen=%.0f Fragment=%.0f Steht=%.2f FensterStill=%d Netto=%.0f Wunsch=%.0f Fenster=%.2f/%.0f -> Still=%d"),
                                    Seite, *GetNameSafe(UnitBase), (int32)RealState.GetValue(), MeasuredSpeed, FragmentTempo,
                                    Watch.SecondsStanding, Watch.bFensterStill ? 1 : 0, Watch.FensterNettoTempo, Watch.FensterWunschTempo,
                                    Watch.FensterZeit, FensterStrecke, bGemessenStill ? 1 : 0);
                            }

                            // Das EINSCHNAPPEN der Mischpunkte haengt dagegen NICHT am Zustand.
                            //
                            // Gemessen am 14.09.2026, nachdem CL 456 zu eng gegriffen hatte:
                            //   [AnimUebergabe] V0 Aktor=7 Anzeige=7 Tempo=0.0 | Jetzt=(54.1,75.0)
                            //   [AnimUebergabe] V4 Aktor=7 Anzeige=7 Tempo=0.0 | Jetzt=(42.3,75.0)
                            // Aktor=7 ist PatrolIdle, und PatrolIdle steht nicht in bMovementState.
                            // Also blieb bStandingStill dort falsch, das Einschnappen griff nicht,
                            // und der Wert kroch weiter durch die Mitte zwischen Idle (25) und
                            // Jog_Fwd (75) - also durch eine halbe Laufpose.
                            //
                            // Wer STEHT, soll sofort stehend aussehen. Aus welchem Zustand heraus,
                            // ist dafuer egal.
                            bStehtStill = bGemessenStill;

                            // ---- Gleiten im Stillstandszustand -------------------------------
                            //
                            // Die Umkehrung des Falls oben: Zustand Idle, aber die Einheit bewegt
                            // sich sichtbar fort - sie gleitet ohne Laufanimation. Gemessen wird
                            // nur die echte Verschiebung (das Fragment steht in Idle oft auf null,
                            // waehrend die Einheit vom Server oder einem alten Marschziel gezogen
                            // wird). Endet sofort, sobald die Einheit wirklich steht.
                            const bool bStillstandsZustand =
                                RealState == UnitData::Idle || RealState == UnitData::PatrolIdle;
                            // A unit on Hold Position does not walk anywhere by itself. Whatever still moves it
                            // there is a correction (the client pulled onto the server position: measured up to
                            // 4 s after the hold) or a push - showing the run cycle for that was the "idle starts
                            // late after Hold" of 21.11.2026.
                            const bool bHoldKeepsIdlePose = UnitBase->bHoldPosition
                                && CVarRTS_AnimStopResetsGlide.GetValueOnGameThread() != 0;
                            if (bAnimStandFix && bStillstandsZustand && Watch.bSichtbarUnterwegs && !bHoldKeepsIdlePose)
                            {
                                bGleitet = true;
                                bStehtStill = false;
                            }

                            // ---- Push step -------------------------------------------------------
                            //
                            // The separation pass shoves standing units (Pause and Attack hold their
                            // ground but still yield to each other, PatrolIdle is pushed like a runner),
                            // usually by 20-60 uu/s - far below AnimGleitTempo. They slid across the
                            // ground in their standing pose. Now: net displacement over a short window
                            // above PushStepMinSpeed shows the locomotion clip, and the direction of the
                            // shove relative to the body picks the Left/Right/Backward step row.
                            const bool bAttacking = RealState == UnitData::Attack;
                            const bool bPushStepState = bStillstandsZustand || RealState == UnitData::Pause || bAttacking;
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
                            if (bPushStep || bGleitet)
                            {
                                const FVector Shove = bPushStep ? Watch.StepDisplacement : (Location - Watch.FensterStart);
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
                                && (CVarRTS_PushStepDiag.GetValueOnGameThread() == 2 || RTSDiagIstAusgewaehlt(UnitBase)))
                            {
                                const uint8 DiagDir = bPushStep ? ShownDirection : 0xFF;
                                if (DiagDir != Watch.DiagLastStepDir)
                                {
                                    const UWorld* DiagWorld = UnitBase->GetWorld();
                                    UE_LOG(LogTemp, Warning, TEXT("[PushStep] %s %s t=%.2f state=%d step=%d dir=%d net=%.0f shove=(%.0f,%.0f)"),
                                        (DiagWorld && DiagWorld->GetNetMode() == NM_Client) ? TEXT("CLIENT") : TEXT("SERVER"),
                                        *GetNameSafe(UnitBase), CurrentWorldTime, (int32)RealState.GetValue(), bPushStep ? 1 : 0,
                                        (int32)ShownDirection, Watch.StepDisplacement.Size2D() / FMath::Max(PushStepWindowSeconds, 0.01f),
                                        Watch.StepDisplacement.X, Watch.StepDisplacement.Y);
                                    Watch.DiagLastStepDir = DiagDir;
                                }
                            }
                        }
                    }
                }

                const TEnumAsByte<UnitData::EState> CurrentState =
                    (bGleitet || bPushStep) ? TEnumAsByte<UnitData::EState>(UnitData::Run)
                    : (bAnimStandFix && bStandingStill) ? TEnumAsByte<UnitData::EState>(UnitData::Idle) : RealState;

                // [HoldAnimDiag] One line per change of the real state, the shown state or the
                // hold flag, for the selected unit only: when does the idle pose follow a stop?
                if (DiagWatch && CVarRTS_HoldAnimDiag.GetValueOnGameThread() != 0 && RTSDiagIstAusgewaehlt(UnitBase))
                {
                    const uint8 Real = static_cast<uint8>(RealState.GetValue());
                    const uint8 Shown = static_cast<uint8>(CurrentState.GetValue());
                    const bool bHold = UnitBase->bHoldPosition;
                    if (Real != DiagWatch->DiagLastReal || Shown != DiagWatch->DiagLastShown || bHold != DiagWatch->bDiagLastHold)
                    {
                        const UWorld* DiagWorld = UnitBase->GetWorld();
                        UE_LOG(LogTemp, Warning,
                            TEXT("[HoldAnimDiag] %s %s t=%.3f hold=%d real=%d shown=%d glide=%d still=%d speed=%.0f netWin=%.0f visMoving=%d"),
                            (DiagWorld && DiagWorld->GetNetMode() == NM_Client) ? TEXT("CLIENT") : TEXT("SERVER"),
                            *GetNameSafe(UnitBase), CurrentWorldTime, bHold ? 1 : 0, (int32)Real, (int32)Shown,
                            bGleitet ? 1 : 0, bStandingStill ? 1 : 0, MeasuredSpeed, DiagWatch->FensterNettoTempo,
                            DiagWatch->bSichtbarUnterwegs ? 1 : 0);
                        DiagWatch->DiagLastReal = Real;
                        DiagWatch->DiagLastShown = Shown;
                        DiagWatch->bDiagLastHold = bHold;
                    }
                }

                // ---- end standing-still handling --------------------------------------------

                // Zieht die Instanz auf eine ANDERE ISM um (der UUnitVisualManager holt sie von der
                // eigenen Komponente der Einheit auf eine gepoolte), stehen dort noch Nullen. Das Material
                // liest dann Frames 0..0 und die Einheit steht still, bis zufaellig ein Zustandswechsel
                // neu schreibt - genau das Standbild direkt nach dem Spawnen. Also den Wechsel erneut
                // anfordern, sobald sich Komponente oder Instanzindex geaendert haben.
                if (!VisualFrag.bUseSkeletalMovement && AnimFrag.ISMAnimationDataTable
                    && AnimFrag.LastWrittenInstanceIndex != INDEX_NONE
                    && VisualFrag.VisualInstances.Num() > 0)
                {
                    UInstancedStaticMeshComponent* AktuellesZiel = VisualFrag.VisualInstances[0].TargetISM.Get();
                    const int32 AktuellerIndex = VisualFrag.VisualInstances[0].InstanceIndex;

                    if (AktuellesZiel && AktuellerIndex != INDEX_NONE
                        && (AnimFrag.LastWrittenISM.Get() != AktuellesZiel
                            || AnimFrag.LastWrittenInstanceIndex != AktuellerIndex))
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

                                if (bUsedIdleFallback)
                                {
                                }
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
                            bool bIdleRuecktritt = false;
                            const FISMAnimationData* RowData = RTSResolveISMRow(
                                AnimFrag.ISMAnimationDataTable, CurrentState, ShownDirection, &bIdleRuecktritt);
                            if (bIdleRuecktritt)
                            {
                            }

                            // Mehrere Zustaende teilen sich denselben Clip: Run/Chase/Patrol laufen alle
                            // ueber die Lauf-Frames, Idle/Pause/PatrolIdle ueber die Leerlauf-Frames. Wechselt
                            // eine Einheit zwischen solchen Zustaenden, darf die Wiedergabe NICHT neu starten.
                            // Sonst wandert der laufende Stand in den Prev-Slot, der Current-Slot beginnt mit
                            // frischer Startzeit von vorn, und das Material blendet zwei phasenverschobene
                            // Kopien DERSELBEN Animation gegeneinander - im Bild ein Stocken mit Zuruecksetzen.
                            // Gleicher Clipwert und gleicher Bildbereich heisst: nur der Zustandsname hat sich
                            // geaendert, also lediglich den Zustand nachziehen.
                            // Abspielgeschwindigkeit des ANGRIFFSCLIPS aus der Angriffsdauer rechnen.
                            //
                            // Der Angriffszustand dauert AttackDuration Sekunden, danach schaltet der
                            // AttackStateProcessor auf Pause. Der Clip aus der Tabelle ist damit fast nie
                            // deckungsgleich: ist er kuerzer, haelt PlayOnce die letzte Frame und die Einheit
                            // steht still (beim MonsterFly 63 % der Angriffsdauer, beim SiegeColossus 77 %);
                            // ist er laenger, wird er mitten in der Bewegung abgeschnitten. Aus Bildzahl und
                            // Dauer laesst sich die passende Geschwindigkeit direkt ausrechnen - und sie
                            // bleibt richtig, wenn die Angriffsdauer spaeter geaendert wird.
                            //
                            // Nur fuer ISM/Vertex und nur fuer den Angriff: Leerlauf und Laufen loopen ohne
                            // feste Dauer, und der Todesclip soll seine letzte Frame ausdruecklich behalten.
                            // Der Skelettpfad macht dasselbe fuer ContinuousAttack schon weiter unten.
                            float EffektivePlayRate = RowData
                                ? RTSCoupledPlayRate(*RowData, CoupledGroundSpeed, RTSVisualMeshScale(VisualFrag, UnitBase))
                                : 1.0f;
                            if (RowData && AnimFrag.ClipDurationOverride > KINDA_SMALL_NUMBER)
                            {
                                // Mode clip with a fixed length (siege deploy = cast time of the ability).
                                const float Frames = RowData->EndFrame - RowData->StartFrame;
                                if (Frames > KINDA_SMALL_NUMBER)
                                {
                                    EffektivePlayRate = Frames / (VATBildrate * AnimFrag.ClipDurationOverride);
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
                                    EffektivePlayRate = Frames / (VATBildrate * Stats.AttackDuration);
                                }
                            }

                            const bool bGleicherClip =
                                RowData
                                && AnimFrag.LastProcessedState != UnitData::None
                                && FMath::IsNearlyEqual(RowData->StateCustomDataValue, AnimFrag.TargetStateCustomDataValue)
                                && FMath::IsNearlyEqual(RowData->StartFrame, AnimFrag.CurrentStartFrame)
                                && FMath::IsNearlyEqual(RowData->EndFrame, AnimFrag.CurrentEndFrame)
                                && (RowData->NoSlideSpeed > KINDA_SMALL_NUMBER   // coupled: the rate follows below
                                    || FMath::IsNearlyEqual(EffektivePlayRate, AnimFrag.CurrentPlayRate));

                            if (bGleicherClip)
                            {
                                // Nur die Uebergangsrate nachziehen. Startzeit, Prev-Slot und BlendAlpha
                                // bleiben unberuehrt, damit die laufende Animation ungestoert weiterlaeuft.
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
                                    AnimFrag.CurrentPlayRate = EffektivePlayRate;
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

                                // Beim ALLERERSTEN Schreiben gibt es keine Vorgeschichte: die Prev-Werte
                                // stuenden auf 0 und BlendAlpha auf 0, das Material zeigte also zu 100% den
                                // Prev-Slot mit Frames 0..0 - ein Standbild. Ohne vorherige Animation gibt es
                                // nichts zu blenden, also den aktuellen Clip gleich voll aufblenden.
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

                            // Genau EINMAL je Einheit: der Uebergang von "noch nie geschrieben" auf den
                            // ersten echten Zustand. Bleibt diese Zeile aus, obwohl die Einheit im Spiel
                            // steht, wurden nie Instanzdaten geschrieben - die Einheit steht dann auf
                            // Frame 0 still, statt ihre Animation zu zeigen.
                            if (AnimFrag.LastProcessedState == UnitData::None)
                            {
                            }
                        }
                        else
                        {
                            // Target ISM not ready/undersized -> retry next frame (do not latch).
                            bCommitted = false;
                        }
                    }
                    else
                    {
                        // Die Animationstabelle haengt am Fragment erst nach der Mass-Registrierung
                        // (UMassActorBindingComponent::InitializeMassEntityStatsFromOwner). Tickt dieser
                        // Prozessor davor - beim Spawn und bei im Level platzierten Einheiten der Regelfall -,
                        // greift KEINER der beiden Zweige. Ohne das Folgende galte der Wechsel trotzdem als
                        // erledigt: der allererste Zustand (meist Idle) wuerde verschluckt, die Instanzdaten
                        // blieben auf 0 und die Einheit stuende auf Frame 0 still, bis sie zufaellig den
                        // Zustand wechselt. Deshalb die Tabelle hier nachholen und den Wechsel offen lassen.
                        if (AMassUnitBase* MassUnit = Cast<AMassUnitBase>(UnitBase))
                        {
                            AnimFrag.ISMAnimationDataTable = MassUnit->ISMAnimationDataTable;
                        }

                        // Nur zurueckstellen, wenn es ueberhaupt etwas zu schreiben gibt - eine Einheit
                        // ganz ohne Tabelle wuerde sonst in jedem Takt erneut in diesen Block laufen.
                        bCommitted = (AnimFrag.ISMAnimationDataTable == nullptr);

                        if (!bCommitted)
                        {
                        }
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

                            if (CVarRTS_AnimSpeedDiag.GetValueOnGameThread() != 0 && RTSDiagIstAusgewaehlt(UnitBase))
                            {
                                UE_LOG(LogTemp, Warning, TEXT("[AnimSpeed] %s state=%d speed=%.0f scale=%.3f noSlide=%.1f rate %.2f -> %.2f (table %.2f)"),
                                    *GetNameSafe(UnitBase), (int32)CurrentState.GetValue(), CoupledGroundSpeed, MeshScale,
                                    Row->NoSlideSpeed, OldRate, NewRate, Row->PlayRate);
                            }
                        }
                    }
                }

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

            // Steht die Einheit, wird NICHT geblendet, sondern sofort gesetzt.
            //
            // Gemessen am 14.09.2026 auf dem Client:
            //   [AnimUebergabe] V3 Aktor=7 Anzeige=7 Tempo=0.0 | Ziel=(25.0,75.0) Jetzt=(50.1,75.0)
            //   [AnimUebergabe] V7 Aktor=7 Anzeige=7 Tempo=0.0 | Ziel=(25.0,75.0) Jetzt=(50.4,75.0)
            //
            // In BS_Vector liegt (25,75) auf Idle_NonCombat und (75,75) auf Jog_Fwd. Der Wert 50
            // ist damit exakt die Mitte - eine HALBE Laufpose. Genau so sieht "laeuft auf der
            // Stelle" aus, und es ist kein Fehler der Zielwerte, sondern der Weg dorthin.
            //
            // Die Ueberblendung braucht bei TransitionRate 5 (PatrolIdle/PatrolRandom) spuerbar
            // Zeit, und sie schnappt erst innerhalb von Resolution ein. Fuer einen Wechsel von
            // Laufen auf Stehen ist das die falsche Wahl: eine stehende Einheit soll auf der
            // Stelle stehend aussehen und nicht erst durch eine halbe Laufpose wandern. In die
            // andere Richtung (Stehen -> Laufen) bleibt die Ueberblendung erhalten.
            if (bStehtStill)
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
