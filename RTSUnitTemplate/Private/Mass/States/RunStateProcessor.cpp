// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/States/RunStateProcessor.h"

#include "MassExecutionContext.h"
#include "MassSignalSubsystem.h"
#include "MassCommonFragments.h"
#include "MassMovementFragments.h"
#include "MassNavigationFragments.h"
#include "Mass/UnitMassTag.h"
#include "Mass/UnitNavigationFragments.h"  // nur fuer die Stall-Diagnose
#include "NavigationSystem.h"
#include "NavigationData.h"
#include "Core/RTSUnitUtils.h"
#include "Mass/Signals/MySignals.h"
#include "Characters/Unit/UnitBase.h"
#include "Mass/States/CombatPlaceholder.h"
#include "Async/Async.h"
#include "NavigationSystem.h"
#include "NavMesh/RecastNavMesh.h"
#include "NavAreas/NavArea_Obstacle.h"
#include "ProfilingDebugging/CsvProfiler.h"

URunStateProcessor::URunStateProcessor(): EntityQuery()
{
    ExecutionFlags = (int32)EProcessorExecutionFlags::Server | (int32)EProcessorExecutionFlags::Client | (int32)EProcessorExecutionFlags::Standalone;
    ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::Behavior;
    ProcessingPhase = EMassProcessingPhase::PostPhysics;
    bAutoRegisterWithProcessingPhases = true;
    // This processor randomly accesses fragments of OTHER entities (TargetEntity /
    // FriendlyTargetEntity), which is outside the per-chunk safety contract of a parallel
    // ForEachEntityChunk: the IsEntityActive/IsEntityBuilt check and the GetFragmentDataPtr
    // that follows are not atomic, so another thread can move the target to a different
    // archetype in between (assert "CurrentArchetype", MassEntityManager.cpp:2367).
    // Attack/Chase/PauseStateProcessor do the same cross-entity reads and are game-thread
    // for exactly this reason - keep this one consistent with them.
    bRequiresGameThreadExecution = true;
}

void URunStateProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
    EntityQuery.Initialize(EntityManager);
    
 EntityQuery.AddTagRequirement<FMassStateRunTag>(EMassFragmentPresence::All); // Tag optional auf Client prüfen
    
	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);       // Aktuelle Position lesen
	EntityQuery.AddRequirement<FMassMoveTargetFragment>(EMassFragmentAccess::ReadWrite); // Ziel-Daten lesen, Stoppen erfordert Schreiben
    EntityQuery.AddRequirement<FMassClientPredictionFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
    EntityQuery.AddRequirement<FMassVelocityFragment>(EMassFragmentAccess::ReadWrite);
    EntityQuery.AddRequirement<FMassAIStateFragment>(EMassFragmentAccess::ReadWrite);
    EntityQuery.AddRequirement<FMassAITargetFragment>(EMassFragmentAccess::ReadOnly);
   	EntityQuery.AddRequirement<FMassCombatStatsFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadWrite);
    // Nur fuer die Stall-Diagnose: existiert ueberhaupt ein Navigationspfad?
    EntityQuery.AddRequirement<FUnitNavigationPathFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);

    EntityQuery.AddTagRequirement<FMassStateGoToBuildTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateBuildTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateGoToRepairTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateRepairTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateGoToBaseTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateGoToResourceExtractionTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateResourceExtractionTag>(EMassFragmentPresence::None);
    
    EntityQuery.AddTagRequirement<FMassStateCastingTag>(EMassFragmentPresence::None);
	EntityQuery.AddTagRequirement<FMassStateDeadTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassIsEffectAreaTag>(EMassFragmentPresence::None);
    
    EntityQuery.AddTagRequirement<FMassRotateToMouseTag>(EMassFragmentPresence::None);
	EntityQuery.RegisterWithProcessor(*this);
}

void URunStateProcessor::InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager)
{
	Super::InitializeInternal(Owner, EntityManager);
	SignalSubsystem = UWorld::GetSubsystem<UMassSignalSubsystem>(Owner.GetWorld());
}

void URunStateProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{

	// Siehe mass_scopes: macht diesen Prozessor als Spalte Exclusive/URunStateProcessor im CSV sichtbar.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(URunStateProcessor);

 TimeSinceLastRun += Context.GetDeltaTimeSeconds();
    if (TimeSinceLastRun < ExecutionInterval)
    {
        return; 
    }
    TimeSinceLastRun -= ExecutionInterval;
    
    if (GetWorld() && GetWorld()->IsNetMode(NM_Client))
    {
        ExecuteClient(EntityManager, Context);
    }
    else
    {
        ExecuteServer(EntityManager, Context);
    }

}

static TAutoConsoleVariable<int32> CVarRTS_RunSettleLog(
    TEXT("RTS.RunSettleLog"), 0,
    TEXT("1 = log every crowd-settle arrival ([RunSettle], server and client)."));

namespace
{
    // Wie lange nach einem Laufbefehl die Regel "nah am Ziel UND Geschwindigkeit null -> Idle" NICHT
    // greift. Im ersten Takt eines Befehls steht jede Einheit noch (sie beschleunigt erst) - bei einem
    // Ziel unter VelocityDistanceCheck schaltete Run dann sofort auf Idle, die Bewegung lief aber
    // weiter: die Einheit glitt ohne Laufanimation ans Ziel (gemessen 04.11.2026 am EdgeDancer,
    // Befehl ueber 150 uu: Zustand Idle bei bis zu 360 uu/s). Fuer wirklich festhaengende Einheiten
    // greift die Regel nach der Frist weiter, dazu der Fortschrittswaechter (RunStallTimeout).
    // 1 s statt knapp: die Pfadsuche laeuft asynchron, bei niedriger Bildrate stand die Einheit
    // nach 0,7 s noch und fiel trotz Frist auf Idle.
    constexpr float RunVelocityIdleGraceSeconds = 1.0f;
}

void URunStateProcessor::ExecuteClient(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
    UWorld* World = Context.GetWorld();
    if (!World)
    {
        return;
    }

    // On client, only check for arrival and switch to Idle locally by adjusting tags via deferred commands.
    EntityQuery.ForEachEntityChunk(Context,
        [this, World, &EntityManager](FMassExecutionContext& ChunkContext)
    {
        const int32 NumEntities = ChunkContext.GetNumEntities();
        auto StateList = ChunkContext.GetMutableFragmentView<FMassAIStateFragment>();
        const auto TransformList = ChunkContext.GetFragmentView<FTransformFragment>();
        auto MoveTargetList = ChunkContext.GetMutableFragmentView<FMassMoveTargetFragment>();
        auto PredictionList = ChunkContext.GetMutableFragmentView<FMassClientPredictionFragment>();
        const bool bHasPredList = PredictionList.Num() > 0;
        auto VelocityList = ChunkContext.GetMutableFragmentView<FMassVelocityFragment>();
        const auto StatsList = ChunkContext.GetFragmentView<FMassCombatStatsFragment>();
        const auto TargetList = ChunkContext.GetFragmentView<FMassAITargetFragment>();
        auto ActorList = ChunkContext.GetMutableFragmentView<FMassActorFragment>();

        for (int32 i = 0; i < NumEntities; ++i)
        {
            const FMassEntityHandle Entity = ChunkContext.GetEntity(i);
            FMassAIStateFragment& StateFrag = StateList[i];
            FMassMoveTargetFragment& MoveTarget = MoveTargetList[i];
            const FMassCombatStatsFragment& Stats = StatsList[i];
            const FMassAITargetFragment& TargetFrag = TargetList[i];


            if (StateFrag.SwitchingStateClient)
            {
                StateFrag.SwitchingStateClient = false;
            }

            // If already dead, do not modify any tags on client
            if (DoesEntityHaveTag(EntityManager, Entity, FMassStateDeadTag::StaticStruct()))
            {
                continue;
            }
            // If health is zero or below, mark as dead and skip further processing
            if (Stats.Health <= 0.f)
            {
                auto& Defer = ChunkContext.Defer();
                Defer.AddTag<FMassStateDeadTag>(Entity);
                continue;
            }

            const FTransform& CurrentMassTransform = TransformList[i].GetTransform();
            const FVector CurrentLocation = CurrentMassTransform.GetLocation();
            
            if (StateFrag.HoldPosition)
            {
                if (!StateFrag.SwitchingStateClient)
                {
                    StateFrag.StoredLocation = CurrentLocation;
                    // Hold stops on the spot: without this the unit rolled on with its old velocity (measured
                    // ~0.9 s / 130 uu after the hold) and the animation showed running all that time.
                    VelocityList[i].Value = FVector::ZeroVector;

                    if (bHasPredList)
                    {
                        FMassClientPredictionFragment& Pred = PredictionList[i];
                        Pred.Location = StateFrag.StoredLocation;
                        Pred.PredDesiredSpeed = Stats.RunSpeed;
                        Pred.PredAcceptanceRadius = 100.f;
                        Pred.bHasData = true;
                        Pred.PredSource = 16; // [PredDiag]
                    }
                    
                    SwitchToIdleState(EntityManager, ChunkContext, Entity, StateFrag, ActorList[i].GetMutable());
                }
                continue;
            }
            
            // A unit with a FRESH client prediction (bHasData) must measure "arrival" against its COMMANDED target
            // (Pred.Location), NOT the replicated MoveTarget.Center. The latter can be stale (the new target hasn't
            // round-tripped through the server yet — and with replication off it NEVER updates), so the unit standing
            // near the OLD MoveTarget.Center is falsely flagged "arrived" right after a command -> SwitchToIdleState
            // resets Pred.Location to the current position -> the mover's convergence check clears bHasData -> the
            // prediction is destroyed before it can drive movement. Using Pred.Location breaks that cycle.
            const bool bClientPredicting = bHasPredList && PredictionList[i].bHasData;
            FVector FinalDestination = bClientPredicting ? PredictionList[i].Location : MoveTarget.Center;
            float AcceptanceRadius = bClientPredicting
                ? FMath::Max(PredictionList[i].PredAcceptanceRadius, MoveTarget.SlackRadius)
                : MoveTarget.SlackRadius;

            // Fortschrittswaechter - dasselbe wie im Serverzweig, das dem Client bisher fehlte.
            //
            // Der Client kannte nur ZWEI Ausgaenge aus Run: "nah genug am Ziel" oder "nah genug
            // UND Geschwindigkeit null". Haelt eine Kollision die Einheit WEIT vom Ziel fest,
            // greift keiner von beiden - der RunTag bleibt fuer immer, die Laufanimation spielt
            // weiter, und die Einheit bewegt sich nie wieder. Genau das passiert beim Wechsel
            // zwischen PatrolRandom und PatrolIdle, wenn zwei Einheiten zusammenstossen.
            //
            // Fortschritt heisst NAEHER AM ZIEL, nicht "irgendwie bewegt": wer vor einem
            // Hindernis hin- und herzappelt, verschiebt sich jeden Takt und wuerde einen
            // Wegstrecken-Timer dauernd zuruecksetzen.
            if (RunStallTimeout > 0.f)
            {
                const float DistZumZiel = FVector::Dist2D(CurrentLocation, FinalDestination);

                if (FVector::Dist2D(StateFrag.BestTargetRefDestination, FinalDestination) > 250.f)
                {
                    // Neues Ziel - die alte Bestmarke ist bedeutungslos.
                    StateFrag.BestTargetRefDestination = FinalDestination;
                    StateFrag.BestTargetDistance = DistZumZiel;
                    StateFrag.LastProgressLocation = CurrentLocation;
                    StateFrag.NoProgressTimer = 0.f;
                }
                // Netto-Verschiebung zaehlt auch als Fortschritt - wie im Serverzweig (08.10.). Gemessen: 36
                // Client-Ausloesungen mit Versatz 1200-4800, also Einheiten auf einem Umweg. Der Waechter
                // loeschte ihre Vorhersage und setzte sie auf Idle - danach zog der Server sie zurecht (Snaps).
                else if (DistZumZiel < StateFrag.BestTargetDistance - RunStallProgressDistance
                    || FVector::Dist2D(CurrentLocation, StateFrag.LastProgressLocation) > 400.f)
                {
                    StateFrag.BestTargetDistance = FMath::Min(StateFrag.BestTargetDistance, DistZumZiel);
                    StateFrag.LastProgressLocation = CurrentLocation;
                    StateFrag.NoProgressTimer = 0.f;
                }
                else
                {
                    StateFrag.NoProgressTimer += ExecutionInterval;
                    // Crowd settle: close to the goal and no longer getting closer counts as arrived. In a group
                    // the neighbours keep the unit from its own point and push it around, so neither the radius
                    // nor "speed ~0" fires and it ran on the spot for 1-2 s (measured most on Vector).
                    const bool bClientAnlaufVorbei = !bHasPredList || PredictionList[i].CommandPredictTime < 0.f
                        || (World->GetTimeSeconds() - PredictionList[i].CommandPredictTime) >= RunVelocityIdleGraceSeconds;
                    if (bClientAnlaufVorbei && DistZumZiel <= VelocityDistanceCheck && RunSettleSeconds > 0.f && StateFrag.NoProgressTimer >= RunSettleSeconds
                        && !StateFrag.SwitchingStateClient)
                    {
                        if (CVarRTS_RunSettleLog.GetValueOnAnyThread())
                        {
                            UE_LOG(LogTemp, Log, TEXT("[RunSettle] CLIENT %s dist %.0f speed %.0f no progress %.2f s -> Idle"),
                                ActorList[i].Get() ? *ActorList[i].Get()->GetName() : TEXT("?"), DistZumZiel, VelocityList[i].Value.Size2D(), StateFrag.NoProgressTimer);
                        }
                        StateFrag.NoProgressTimer = 0.f;
                        if (bHasPredList)
                        {
                            PredictionList[i].bHasData = false;
                        }
                        VelocityList[i].Value = FVector::ZeroVector;
                        SwitchToIdleState(EntityManager, ChunkContext, Entity, StateFrag, ActorList[i].GetMutable());
                        continue;
                    }
                    if (StateFrag.NoProgressTimer >= RunStallTimeout && !StateFrag.SwitchingStateClient)
                    {
                        UE_LOG(LogTemp, Warning,
                            TEXT("[RunStallClient] %s DistZiel=%.0f Versatz=%.0f Vorhersage=%d"),
                            ActorList[i].Get() ? *ActorList[i].Get()->GetName() : TEXT("?"),
                            DistZumZiel,
                            FVector::Dist2D(CurrentLocation, StateFrag.LastProgressLocation),
                            bClientPredicting ? 1 : 0);

                        StateFrag.NoProgressTimer = 0.f;
                        StateFrag.BestTargetDistance = TNumericLimits<float>::Max();
                        StateFrag.LastProgressLocation = CurrentLocation;

                        // Die Vorhersage muss mit weg. Sie ueberstimmt im UnitMovementProcessor
                        // das Serverziel - bleibt sie stehen, laeuft die Einheit sofort wieder
                        // gegen denselben unerreichbaren Punkt und haengt erneut.
                        if (bHasPredList)
                        {
                            PredictionList[i].bHasData = false;
                        }
                        VelocityList[i].Value = FVector::ZeroVector;
                        SwitchToIdleState(EntityManager, ChunkContext, Entity, StateFrag, ActorList[i].GetMutable());
                        continue;
                    }
                }
            }

            // Only arrival check on client (skip if following a unit)
            const bool bHasFriendly = EntityManager.IsEntityValid(TargetFrag.FriendlyTargetEntity);
         
            // Anlauf: kurz nach dem Befehl gilt "steht" nicht als "angekommen" (RunVelocityIdleGraceSeconds).
            const bool bAnlaufVorbei = !bHasPredList || PredictionList[i].CommandPredictTime < 0.f
                || (World->GetTimeSeconds() - PredictionList[i].CommandPredictTime) >= RunVelocityIdleGraceSeconds;
            if (FVector::Dist2D(CurrentLocation, FinalDestination) <= AcceptanceRadius || 
                (bAnlaufVorbei && FVector::Dist2D(CurrentLocation, FinalDestination) <= VelocityDistanceCheck && VelocityList[i].Value.IsNearlyZero(VelocityToIdle)))
            {
                if (!StateFrag.SwitchingStateClient)
                {
                    VelocityList[i].Value = FVector::ZeroVector;
                    SwitchToIdleState(EntityManager, ChunkContext, Entity, StateFrag, ActorList[i].GetMutable());
                }
                continue;
            }

            const bool bHasDetectTag = DoesEntityHaveTag(EntityManager, Entity, FMassStateDetectTag::StaticStruct());

            if (bHasDetectTag && (!bHasFriendly || RTSUnitUtils::FollowerMayEngage(EntityManager, TargetFrag, CurrentLocation)))
            {
                const bool bIsTargetActive = EntityManager.IsEntityActive(TargetFrag.TargetEntity) && EntityManager.IsEntityBuilt(TargetFrag.TargetEntity);
                if (TargetFrag.bHasValidTarget && bIsTargetActive)
                {
                    if (!Stats.bCanMoveWhileAttacking)
                    {
                        if (!StateFrag.SwitchingStateClient)
                        {
                            SwitchToChaseState(EntityManager, ChunkContext, Entity, StateFrag);
                        }
                        continue;
                    }
                    else
                    {
                        // For bCanMoveWhileAttacking units, we check if they should switch to Pause (start attacking)
                        const float DistSq = FVector::DistSquared2D(CurrentLocation, TargetFrag.LastKnownLocation);

                        const FMassAgentCharacteristicsFragment* CharFrag = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(Entity);
                        const bool bIsEnemyActive = EntityManager.IsEntityActive(TargetFrag.TargetEntity) && EntityManager.IsEntityBuilt(TargetFrag.TargetEntity);
                        const FMassAgentCharacteristicsFragment* TargetCharFrag = bIsEnemyActive ? EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(TargetFrag.TargetEntity) : nullptr;
                        const FTransformFragment* TargetTransformFrag = bIsEnemyActive ? EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetFrag.TargetEntity) : nullptr;
                        const FTransform* TargetTransform = TargetTransformFrag ? &TargetTransformFrag->GetTransform() : nullptr;

                        const float CombinedRadii = CharFrag ? RTSUnitUtils::GetCombinedRadii(*CharFrag, CurrentMassTransform, TargetCharFrag, TargetTransform, TargetFrag.LastKnownLocation) : 0.f;
                        const float EffectiveAttackRange = Stats.AttackRange + CombinedRadii;
                        const float AttackRangeSq = FMath::Square(EffectiveAttackRange);

                        if (DistSq <= AttackRangeSq)
                        {
                            if (!StateFrag.SwitchingStateClient)
                            {
                                SwitchToPauseState(EntityManager, ChunkContext, Entity, StateFrag);
                            }
                            continue;
                        }
                    }
                }
            }
        }
    });
}

void URunStateProcessor::ExecuteServer(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	UWorld* World = Context.GetWorld(); // Use Context to get World
    if (!World) return;

    if (!SignalSubsystem) return;
    
    EntityQuery.ForEachEntityChunk(Context,

        [this, World, &EntityManager](FMassExecutionContext& ChunkContext)
    {
        const int32 NumEntities = ChunkContext.GetNumEntities();
        auto StateList = ChunkContext.GetMutableFragmentView<FMassAIStateFragment>(); // Keep mutable if State needs updates
        const auto TransformList = ChunkContext.GetFragmentView<FTransformFragment>();
        auto MoveTargetList = ChunkContext.GetMutableFragmentView<FMassMoveTargetFragment>(); // Mutable for Update/Stop
        auto VelocityList = ChunkContext.GetMutableFragmentView<FMassVelocityFragment>();
        // Diagnose + Neusuche statt Idle beim Stillstand (RunStall)
        const auto NavPathList = ChunkContext.GetMutableFragmentView<FUnitNavigationPathFragment>();
        const bool bHasNavPathFrag = NavPathList.Num() > 0;
        const auto TargetList = ChunkContext.GetFragmentView<FMassAITargetFragment>();
        const auto StatsList = ChunkContext.GetFragmentView<FMassCombatStatsFragment>();
        const auto CharList = ChunkContext.GetFragmentView<FMassAgentCharacteristicsFragment>();
        auto ActorList = ChunkContext.GetMutableFragmentView<FMassActorFragment>();
            
        for (int32 i = 0; i < NumEntities; ++i)
        {
            const FMassEntityHandle Entity = ChunkContext.GetEntity(i);
            if (!DoesEntityHaveTag(EntityManager, Entity, FMassStateRunTag::StaticStruct()))
            {
                continue;
            }

            FMassAIStateFragment& StateFrag = StateList[i]; // Keep reference if State needs updates
            FMassMoveTargetFragment& MoveTarget = MoveTargetList[i]; // Mutable for Update/Stop
            const FMassAITargetFragment& TargetFrag = TargetList[i];
            const FMassCombatStatsFragment& Stats = StatsList[i];
            const FMassAgentCharacteristicsFragment& CharFrag = CharList[i];
            
            const FTransform& CurrentMassTransform = TransformList[i].GetTransform();
            const FVector CurrentLocation = CurrentMassTransform.GetLocation();

            // Recalculate follow position if moving and following
          const bool bIsFriendlyActiveServer = EntityManager.IsEntityActive(TargetFrag.FriendlyTargetEntity) && EntityManager.IsEntityBuilt(TargetFrag.FriendlyTargetEntity);
            /*
            if (bIsFriendlyActiveServer)
            {
                FVector FriendlyLoc = TargetFrag.LastKnownFriendlyLocation;
                if (const FTransformFragment* FriendlyXform = EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetFrag.FriendlyTargetEntity))
                {
                    FriendlyLoc = FriendlyXform->GetTransform().GetLocation();
                }

                FVector DesiredPos = RTSUnitUtils::CalculateFollowPosition(EntityManager, Entity, TargetFrag, &CharFrag, CurrentLocation, FriendlyLoc, World);
                UpdateMoveTarget(MoveTarget, DesiredPos, Stats.RunSpeed, World);
            }
            */
            if (bIsFriendlyActiveServer)
            {
                // On the server LastKnownFriendlyLocation is only set once (when the follow target is
                // assigned) and is NOT kept up to date while the friendly moves. Read the live transform
                // of the friendly entity so the follow position tracks its current position.
                FVector FriendlyLoc = TargetFrag.LastKnownFriendlyLocation;
                if (const FTransformFragment* FriendlyXform = EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetFrag.FriendlyTargetEntity))
                {
                    FriendlyLoc = FriendlyXform->GetTransform().GetLocation();
                }
                StateFrag.StoredLocation = RTSUnitUtils::CalculateFollowPosition(EntityManager, Entity, TargetFrag, &CharFrag, CurrentLocation, FriendlyLoc, World);
            }
            
            if (StateFrag.HoldPosition)
            {
                StateFrag.StoredLocation = CurrentLocation;
                StopMovement(MoveTargetList[i], World);
                // See the client branch: stop at once instead of rolling out with the old velocity.
                VelocityList[i].Value = FVector::ZeroVector;
                SwitchToIdleState(EntityManager, ChunkContext, Entity, StateFrag, ActorList[i].GetMutable());
                continue;
            }
            
            const FVector FinalDestination = MoveTarget.Center;
            const float AcceptanceRadius = MoveTarget.SlackRadius; //150.f;

            StateFrag.StateTimer += ExecutionInterval;

            // Ein Laufbefehl auf einen UNERREICHBAREN Punkt hatte bisher keinen Ausgang: beide
            // Idle-Bedingungen weiter unten verlangen Naehe zum Ziel. Steht die Einheit weit
            // entfernt still - blockierter Weg, Ziel hinter unpassierbarem Gelaende, oder der auf
            // eine Klippenkante geschnappte Angriffspunkt (siehe AttackWaypointInwardPull im
            // RuleBasedDecider) - dann ist die Entfernung gross UND die Geschwindigkeit null, also
            // greift keine der beiden. Der RunTag blieb fuer immer haengen: die Laufanimation
            // spielt, die Einheit bewegt sich nie wieder. Deshalb hier ein Fortschrittswaechter,
            // und zwar VOR allen Ausstiegszweigen, damit ihn kein continue ueberspringt.
            if (RunStallTimeout > 0.f)
            {
                // FORTSCHRITT HEISST NAEHER AM ZIEL, nicht "irgendwie bewegt" - derselbe Fehler,
                // der schon im ChaseStateProcessor stand. Wer vor einem Hindernis hin- und
                // herzappelt, verschiebt sich jeden Takt um mehr als die Schwelle und setzte den
                // Timer damit dauernd zurueck; der Waechter konnte nie ausloesen.
                const float DistToDest = FVector::Dist2D(CurrentLocation, FinalDestination);

                // Neues Ziel? Dann ist die alte Bestmarke bedeutungslos - neu ansetzen statt
                // faelschlich Stillstand zu melden (siehe BestTargetRefDestination).
                if (FVector::Dist2D(StateFrag.BestTargetRefDestination, FinalDestination) > 250.f)
                {
                    StateFrag.BestTargetRefDestination = FinalDestination;
                    StateFrag.BestTargetDistance = DistToDest;
                    StateFrag.LastProgressLocation = CurrentLocation;
                    StateFrag.NoProgressTimer = 0.f;
                    if (bHasNavPathFrag) { NavPathList[i].StallRepathCount = 0; }
                }
                // Zweite Fortschrittsart (08.10.): ein Umweg entfernt sich in Luftlinie eine Weile vom Ziel.
                // Gemessen: Einheit mit Vel 788, 19 Pfadpunkten und 1199 zurueckgelegt wurde als Stillstand
                // auf Idle gesetzt. Wer sich netto so weit verschiebt, zappelt nicht - Zappeln bleibt weit darunter.
                else if (DistToDest < StateFrag.BestTargetDistance - RunStallProgressDistance
                    || FVector::Dist2D(CurrentLocation, StateFrag.LastProgressLocation) > 400.f)
                {
                    StateFrag.BestTargetDistance = FMath::Min(StateFrag.BestTargetDistance, DistToDest);
                    StateFrag.LastProgressLocation = CurrentLocation;
                    StateFrag.NoProgressTimer = 0.f;
                    if (bHasNavPathFrag) { NavPathList[i].StallRepathCount = 0; }
                }
                else
                {
                    StateFrag.NoProgressTimer += ExecutionInterval;
                    // Crowd settle (see the client branch): near the goal, no longer closing in, no path search.
                    if (DistToDest <= VelocityDistanceCheck && RunSettleSeconds > 0.f && StateFrag.NoProgressTimer >= RunSettleSeconds
                        && (World->GetTimeSeconds() - MoveTarget.GetCurrentActionStartTime()) >= RunVelocityIdleGraceSeconds
                        && !(bHasNavPathFrag && NavPathList[i].bIsPathfindingInProgress))
                    {
                        if (CVarRTS_RunSettleLog.GetValueOnAnyThread())
                        {
                            UE_LOG(LogTemp, Log, TEXT("[RunSettle] SERVER %s dist %.0f speed %.0f no progress %.2f s -> Idle"),
                                ActorList[i].Get() ? *ActorList[i].Get()->GetName() : TEXT("?"), DistToDest, VelocityList[i].Value.Size2D(), StateFrag.NoProgressTimer);
                        }
                        StateFrag.NoProgressTimer = 0.f;
                        StopMovement(MoveTarget, World);
                        VelocityList[i].Value = FVector::ZeroVector;
                        SwitchToIdleState(EntityManager, ChunkContext, Entity, StateFrag, ActorList[i].GetMutable());
                        continue;
                    }
                    if (StateFrag.NoProgressTimer >= RunStallTimeout)
                    {
                        // Gleiche Triage wie bei [ChaseStall]: trennt "kein Befehl" von
                        // "Befehl da, aber blockiert" von "bewegt sich ohne Fortschritt", und
                        // zeigt die Navigationslage dazu.
                        int32 PfadPunkte = -1, PfadIndex = -1, SuchtGerade = -1;
                        float NaechsterWP = -1.f;
                        if (bHasNavPathFrag)
                        {
                            const FUnitNavigationPathFragment& Nav = NavPathList[i];
                            SuchtGerade = Nav.bIsPathfindingInProgress ? 1 : 0;
                            PfadIndex = Nav.CurrentPathPointIndex;
                            if (Nav.CurrentPath.IsValid())
                            {
                                const TArray<FNavPathPoint>& Punkte = Nav.CurrentPath->GetPathPoints();
                                PfadPunkte = Punkte.Num();
                                if (Punkte.IsValidIndex(Nav.CurrentPathPointIndex))
                                {
                                    NaechsterWP = FVector::Dist2D(CurrentLocation, Punkte[Nav.CurrentPathPointIndex].Location);
                                }
                            }
                            else { PfadPunkte = 0; }
                        }
                        UE_LOG(LogTemp, Warning,
                            TEXT("[RunStall] Team=%d bei (%.0f, %.0f) DistZiel=%.0f SollTempo=%.0f Versatz=%.0f Pfadpunkte=%d Index=%d NaechsterWP=%.0f Sucht=%d"),
                            Stats.TeamId, CurrentLocation.X, CurrentLocation.Y, DistToDest,
                            MoveTarget.DesiredSpeed.Get(),
                            FVector::Dist2D(CurrentLocation, StateFrag.LastProgressLocation),
                            PfadPunkte, PfadIndex, NaechsterWP, SuchtGerade);

                        // Erst neu planen, dann aufgeben (08.10.): ein erreichbares Ziel mit einem Pfad, der an
                        // einer Kante haengt, endete hier im Idle - die Einheit stand bis zum naechsten Befehl.
                        // Zwei frische Suchen ab der jetzigen Position (mit sicherer Weiterschaltung); erst wer
                        // danach immer noch nicht vorankommt, gilt als unerreichbar.
                        if (bHasNavPathFrag && NavPathList[i].StallRepathCount < 2)
                        {
                            FUnitNavigationPathFragment& Nav = NavPathList[i];
                            ++Nav.StallRepathCount;
                            if (!Nav.bIsPathfindingInProgress)
                            {
                                Nav.ResetPath();
                                Nav.bAutoRepath = true;
                            }
                            StateFrag.NoProgressTimer = 0.f;
                            StateFrag.BestTargetDistance = DistToDest;
                            StateFrag.LastProgressLocation = CurrentLocation;
                        }
                        else
                        {
                            if (bHasNavPathFrag) { NavPathList[i].StallRepathCount = 0; }
                            StateFrag.NoProgressTimer = 0.f;
                            StateFrag.BestTargetDistance = TNumericLimits<float>::Max();
                            StateFrag.LastProgressLocation = CurrentLocation;
                            StateFrag.StoredLocation = CurrentLocation;
                            VelocityList[i].Value = FVector::ZeroVector;
                            StopMovement(MoveTargetList[i], World);
                            // Idle setzt den Detect-Tag wieder, die Einheit kann also sofort neu
                            // erfassen und neue Befehle annehmen, statt blockiert zu bleiben.
                            SwitchToIdleState(EntityManager, ChunkContext, Entity, StateFrag, ActorList[i].GetMutable());
                            continue;
                        }
                    }
                }
            }

            const bool bIsTargetActive = EntityManager.IsEntityActive(TargetFrag.TargetEntity) && EntityManager.IsEntityBuilt(TargetFrag.TargetEntity);
            
            if (DoesEntityHaveTag(EntityManager,Entity, FMassStateDetectTag::StaticStruct()) && TargetFrag.bHasValidTarget && bIsTargetActive && !Stats.bCanMoveWhileAttacking
                && (!bIsFriendlyActiveServer || RTSUnitUtils::FollowerMayEngage(EntityManager, TargetFrag, CurrentLocation)))
            {
                SwitchToChaseState(EntityManager, ChunkContext, Entity, StateFrag);
                continue;
            }
            else if (FVector::Dist2D(CurrentLocation, FinalDestination) <= AcceptanceRadius || 
                     ((World->GetTimeSeconds() - MoveTarget.GetCurrentActionStartTime()) >= RunVelocityIdleGraceSeconds
                      // Waehrend einer Pfadsuche lenkt der Mover bewusst auf null (FIX A im
                      // UnitMovementProcessor) - "steht" heisst dann "wartet auf den Pfad", nicht
                      // "angekommen". Sonst fiel die Einheit hier auf Idle und lief mit dem
                      // eintreffenden Pfad ohne Laufanimation weiter.
                      && !(bHasNavPathFrag && NavPathList[i].bIsPathfindingInProgress)
                      && FVector::Dist2D(CurrentLocation, FinalDestination) <= VelocityDistanceCheck && VelocityList[i].Value.IsNearlyZero(VelocityToIdle)))
            {
                // Idle heisst STEHEN - das Marschziel muss mit weg.
                //
                // Vorher blieb das MoveTarget mit vollem Tempo stehen. Der UnitMovementProcessor
                // bewegt auch Einheiten im Zustand Idle, solange ihr MoveTarget ein Tempo traegt -
                // die Einheit glitt also im Idle-Zustand weiter ans Ziel, ohne Laufanimation
                // (gemeldet 04.11.2026: "Einheiten sliden"). Die Zweige fuer Stillstand und
                // Neusuche weiter oben halten die Einheit hier ebenfalls an.
                StopMovement(MoveTarget, World);
                VelocityList[i].Value = FVector::ZeroVector;
                SwitchToIdleState(EntityManager, ChunkContext, Entity, StateFrag, ActorList[i].GetMutable());
                continue;
            }
            else if ( DoesEntityHaveTag(EntityManager, Entity, FMassStateDetectTag::StaticStruct()) &&
                    TargetFrag.bHasValidTarget && bIsTargetActive && Stats.bCanMoveWhileAttacking && !bIsFriendlyActiveServer)
            {
                    const float DistSq = FVector::DistSquared2D(CurrentLocation, TargetFrag.LastKnownLocation);
                    
                    const FMassAgentCharacteristicsFragment* TargetCharFragPtr = bIsTargetActive ? EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(TargetFrag.TargetEntity) : nullptr;
                    const FTransformFragment* TargetTransformFrag = bIsTargetActive ? EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetFrag.TargetEntity) : nullptr;
                    const FTransform* TargetTransform = TargetTransformFrag ? &TargetTransformFrag->GetTransform() : nullptr;

                    const float CombinedRadii = RTSUnitUtils::GetCombinedRadii(CharFrag, CurrentMassTransform, TargetCharFragPtr, TargetTransform, TargetFrag.LastKnownLocation);
                    const float EffectiveAttackRange = Stats.AttackRange + CombinedRadii;
                    const float AttackRangeSq = FMath::Square(EffectiveAttackRange);

                    if (DistSq <= AttackRangeSq && !StateFrag.SwitchingState)
                    {
                        SwitchToPauseState(EntityManager, ChunkContext, Entity, StateFrag);
                        continue;
                    }
            }
            
        }
    }); // End ForEachEntityChunk

}

void URunStateProcessor::SwitchToIdleState(FMassEntityManager& EntityManager, FMassExecutionContext& Context, const FMassEntityHandle Entity, FMassAIStateFragment& StateFrag, AActor* UnitActor)
{
    auto& Defer = Context.Defer();

    if (StateFrag.CanAttack && StateFrag.IsInitialized)
    {
        Defer.AddTag<FMassStateDetectTag>(Entity);
    }

    RTSUnitUtils::ResolvePlaceholderAfterCombat(StateFrag, UnitActor, /*bFromCombat*/ false);
    
    if (Context.GetWorld() && Context.GetWorld()->IsNetMode(NM_Client))
    {
        if (FMassClientPredictionFragment* Pred = EntityManager.GetFragmentDataPtr<FMassClientPredictionFragment>(Entity))
        {
            if (const FTransformFragment* TransformFrag = EntityManager.GetFragmentDataPtr<FTransformFragment>(Entity))
            {
                Pred->Location = TransformFrag->GetTransform().GetLocation();
            }
            Pred->PredDesiredSpeed = 0.f;
            Pred->bHasData = true;
            Pred->PredSource = 17; // [PredDiag]
        }
        // Where the client stopped is its idle spot. Otherwise the client's Idle compared against the
        // commanded point (or, without a client command, the spot from before the move) and predicted a run
        // back to it every frame while the server held the unit - running on the spot. Returning to a spot is
        // the server's call; once it really does, its replicated move brings the client along.
        if (const FTransformFragment* IdleXf = EntityManager.GetFragmentDataPtr<FTransformFragment>(Entity))
        {
            StateFrag.StoredLocation = IdleXf->GetTransform().GetLocation();
        }

        StateFrag.SwitchingStateClient = true;
        Defer.RemoveTag<FMassStateRunTag>(Entity);
        Defer.RemoveTag<FMassStateChaseTag>(Entity);
        Defer.RemoveTag<FMassStateAttackTag>(Entity);
        Defer.RemoveTag<FMassStatePauseTag>(Entity);
        Defer.RemoveTag<FMassStatePatrolRandomTag>(Entity);
        Defer.RemoveTag<FMassStatePatrolIdleTag>(Entity);
        Defer.RemoveTag<FMassStateCastingTag>(Entity);
        Defer.RemoveTag<FMassStateIsAttackedTag>(Entity);
        Defer.RemoveTag<FMassStateGoToBaseTag>(Entity);
        Defer.RemoveTag<FMassStateGoToBuildTag>(Entity);
        Defer.RemoveTag<FMassStateBuildTag>(Entity);
        Defer.RemoveTag<FMassStateGoToResourceExtractionTag>(Entity);
        Defer.RemoveTag<FMassStateResourceExtractionTag>(Entity);
        Defer.AddTag<FMassStateIdleTag>(Entity);
    }
    else
    {
        StateFrag.SwitchingState = true;
        if (SignalSubsystem)
        {
            SignalSubsystem->SignalEntityDeferred(Context, UnitSignals::Idle, Entity);
        }
    }
}

void URunStateProcessor::SwitchToChaseState(FMassEntityManager& EntityManager, FMassExecutionContext& Context, const FMassEntityHandle Entity, FMassAIStateFragment& StateFrag)
{
    auto& Defer = Context.Defer();
    
    if (StateFrag.CanAttack && StateFrag.IsInitialized)
    {
        Defer.AddTag<FMassStateDetectTag>(Entity);
    }
    
    if (Context.GetWorld() && Context.GetWorld()->IsNetMode(NM_Client))
    {
        if (FMassClientPredictionFragment* Pred = EntityManager.GetFragmentDataPtr<FMassClientPredictionFragment>(Entity))
        {
            if (const FMassAITargetFragment* TargetFrag = EntityManager.GetFragmentDataPtr<FMassAITargetFragment>(Entity))
            {
                Pred->Location = TargetFrag->LastKnownLocation;
                if (const FMassCombatStatsFragment* Stats = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(Entity))
                {
                    Pred->PredDesiredSpeed = Stats->RunSpeed;
                }
                Pred->bHasData = true;
                Pred->PredSource = 18; // [PredDiag]
            }
        }
        
        StateFrag.SwitchingStateClient = true;
        Defer.RemoveTag<FMassStateRunTag>(Entity);
        Defer.RemoveTag<FMassStateIdleTag>(Entity);
        Defer.RemoveTag<FMassStateAttackTag>(Entity);
        Defer.RemoveTag<FMassStatePauseTag>(Entity);
        Defer.RemoveTag<FMassStatePatrolRandomTag>(Entity);
        Defer.RemoveTag<FMassStatePatrolIdleTag>(Entity);
        Defer.RemoveTag<FMassStateCastingTag>(Entity);
        Defer.RemoveTag<FMassStateIsAttackedTag>(Entity);
        Defer.RemoveTag<FMassStateGoToBaseTag>(Entity);
        Defer.RemoveTag<FMassStateGoToBuildTag>(Entity);
        Defer.RemoveTag<FMassStateBuildTag>(Entity);
        Defer.RemoveTag<FMassStateGoToResourceExtractionTag>(Entity);
        Defer.RemoveTag<FMassStateResourceExtractionTag>(Entity);
        Defer.AddTag<FMassStateChaseTag>(Entity);
    }
    else
    {
        StateFrag.SwitchingState = true;
        if (SignalSubsystem)
        {
            SignalSubsystem->SignalEntityDeferred(Context, UnitSignals::Chase, Entity);
        }
    }
}

void URunStateProcessor::SwitchToPauseState(FMassEntityManager& EntityManager, FMassExecutionContext& Context, const FMassEntityHandle Entity, FMassAIStateFragment& StateFrag)
{
    if (Context.GetWorld() && Context.GetWorld()->IsNetMode(NM_Client))
    {
        const FMassCombatStatsFragment* Stats = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(Entity);
        if (FMassClientPredictionFragment* Pred = EntityManager.GetFragmentDataPtr<FMassClientPredictionFragment>(Entity))
        {
            if (!Stats || !Stats->bCanMoveWhileAttacking)
            {
                if (const FTransformFragment* TransformFrag = EntityManager.GetFragmentDataPtr<FTransformFragment>(Entity))
                {
                    Pred->Location = TransformFrag->GetTransform().GetLocation();
                }
                Pred->PredDesiredSpeed = 0.f;
                Pred->bHasData = true;
                Pred->PredSource = 19; // [PredDiag]
            }
        }
        
        auto& Defer = Context.Defer();
        StateFrag.SwitchingStateClient = true;
        Defer.RemoveTag<FMassStateRunTag>(Entity);
        Defer.RemoveTag<FMassStateIdleTag>(Entity);
        Defer.RemoveTag<FMassStateChaseTag>(Entity);
        Defer.RemoveTag<FMassStateAttackTag>(Entity);
        Defer.RemoveTag<FMassStatePatrolRandomTag>(Entity);
        Defer.RemoveTag<FMassStatePatrolIdleTag>(Entity);
        Defer.RemoveTag<FMassStateCastingTag>(Entity);
        Defer.RemoveTag<FMassStateIsAttackedTag>(Entity);
        Defer.RemoveTag<FMassStateGoToBaseTag>(Entity);
        Defer.RemoveTag<FMassStateGoToBuildTag>(Entity);
        Defer.RemoveTag<FMassStateBuildTag>(Entity);
        Defer.RemoveTag<FMassStateGoToResourceExtractionTag>(Entity);
        Defer.RemoveTag<FMassStateResourceExtractionTag>(Entity);
        Defer.AddTag<FMassStatePauseTag>(Entity);
    }
    else
    {
        StateFrag.SwitchingState = true;
        if (SignalSubsystem)
        {
            SignalSubsystem->SignalEntityDeferred(Context, UnitSignals::Pause, Entity);
        }
    }
}
