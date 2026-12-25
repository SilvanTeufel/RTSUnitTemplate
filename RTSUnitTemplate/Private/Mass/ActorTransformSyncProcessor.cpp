// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/ActorTransformSyncProcessor.h"
#include "Core/RTSLog.h"
#include "Mass/UnitMassTag.h"

#include "MassExecutionContext.h"
#include "MassEntityManager.h"
#include "MassCommonFragments.h"          // For FTransformFragment
#include "MassRepresentationFragments.h"  // For FMassRepresentationLODFragment
#include "MassRepresentationTypes.h"      // For FMassRepresentationLODParams, EMassLOD
#include "MassActorSubsystem.h"           // Potentially useful, good to know about
#include "Characters/Unit/UnitBase.h"
#include "EngineUtils.h"
#include "Characters/Unit/BuildingBase.h"
#include "Actors/WorkArea.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Volume.h"
#include "Async/Async.h"
#include "NavigationSystem.h"
#include "LandscapeProxy.h"
#include "Core/RTSGround.h"
#include "HAL/IConsoleManager.h"
#include "Engine/World.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "Steering/MassSteeringFragments.h"

UActorTransformSyncProcessor::UActorTransformSyncProcessor()
    : RepresentationSubsystem(nullptr) // Initialize pointer here
{
    //ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::All);
    // Standalone MUST be included: in NM_Standalone this processor is otherwise dropped entirely,
    // and it is the only writer of PositionedTransform/bTransformDirty for non-yaw-follow units —
    // ISM units would then never rotate (or work-face) in a packaged standalone game.
    ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::Server | EProcessorExecutionFlags::Client | EProcessorExecutionFlags::Standalone);
    ProcessingPhase = EMassProcessingPhase::PostPhysics;
    bAutoRegisterWithProcessingPhases = true;
    bRequiresGameThreadExecution = true;
    // Optional ExecutionOrder settings...
}
#include "ActorTransformSyncProcessor_Internal.h"

TAutoConsoleVariable<int32> CVarRTS_SkmDiag(
	TEXT("RTS.SkmDiag"),
	0,
	TEXT("1 = einmal je Sekunde eine Zeile fuer die ERSTE skelettale Einheit ausgeben. 0 = aus.")
	TEXT("")
	TEXT("WOFUER: gemeldet wurde 'Einheiten mit bUseSkeletalMovement bewegen sich nicht mehr'. ")
	TEXT("Dafuer gibt es genau zwei Erklaerungen, und sie liegen weit auseinander:")
	TEXT("  (a) die MASS-ENTITAET bewegt sich nicht - dann liegt es an den Bewegungsprozessoren")
	TEXT("  (b) die Mass-Entitaet bewegt sich, aber der AKTOR wird nicht nachgezogen - dann liegt ")
	TEXT("es an dieser Uebertragung hier.")
	TEXT("")
	TEXT("Die Zeile zeigt beides nebeneinander: Mass-Ziel, vorherige Lage, Aktorlage und ob der ")
	TEXT("Uebertrag eingereiht wurde. Raten kostet mehr als messen."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarRTS_ActorSyncStartUnits(
	TEXT("RTS.ActorSync.StartUnits"),
	-1,
	TEXT("Ab wievielen Einheiten die Aktor-Taktung einsetzt. -1 = Wert aus dem Prozessor ")
	TEXT("(ActorSyncScaleStartUnits, Vorgabe 300). Darunter wird jedes Bild uebertragen."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarRTS_ActorSyncFullUnits(
	TEXT("RTS.ActorSync.FullUnits"),
	-1,
	TEXT("Ab wievielen Einheiten die volle Taktung (ActorSyncMaxInterval) gilt. -1 = Wert aus ")
	TEXT("dem Prozessor (ActorSyncScaleFullUnits, Vorgabe 500)."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarRTS_ActorSyncInterval(
	TEXT("RTS.ActorSync.Interval"),
	-1.0f,
	TEXT("Ueberschreibt VisualISMActorSyncTime zur Laufzeit. Negativ = Wert aus dem Prozessor. ")
	TEXT("WOFUER: die Drossel steht im Header auf 0.f, damit ist bNeedsActorSync IMMER wahr und ")
	TEXT("DispatchPendingUpdates ruft je Bild fuer ~509 von 510 Einheiten Actor->SetActorTransform ")
	TEXT("auf. Gemessen am 18.09.2026: 2,38 ms von 3,93 ms des Prozessors - 61 %. ISM-Einheiten ")
	TEXT("werden aber ueber die ISM-Instanz gezeichnet, nicht ueber den Aktor; die Aktortransformation ")
	TEXT("braucht nur, wer sie liest (HUD-Indikatoren, Faehigkeiten, Auswahl). Mit diesem Schalter ")
	TEXT("laesst sich der Gewinn messen, BEVOR das Verhalten dauerhaft geaendert wird."),
	ECVF_Default);

void UActorTransformSyncProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
        EntityQuery.Initialize(EntityManager);
        EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadWrite);
        EntityQuery.AddRequirement<FMassVelocityFragment>(EMassFragmentAccess::ReadOnly);
        EntityQuery.AddRequirement<FMassSteeringFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
        EntityQuery.AddRequirement<FMassMoveTargetFragment>(EMassFragmentAccess::ReadOnly);
        EntityQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadWrite);
        EntityQuery.AddRequirement<FMassCombatStatsFragment>(EMassFragmentAccess::ReadWrite);
        EntityQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadWrite);
        EntityQuery.AddRequirement<FMassAIStateFragment>(EMassFragmentAccess::ReadOnly);
        EntityQuery.AddRequirement<FMassAITargetFragment>(EMassFragmentAccess::ReadWrite);
        EntityQuery.AddRequirement<FMassRepresentationLODFragment>(EMassFragmentAccess::ReadOnly);
        EntityQuery.AddRequirement<FMassWorkerStatsFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
    
        EntityQuery.AddTagRequirement<FUnitMassTag>(EMassFragmentPresence::All);
        EntityQuery.AddTagRequirement<FMassStateRunTag>(EMassFragmentPresence::Any);
        EntityQuery.AddTagRequirement<FMassStateChaseTag>(EMassFragmentPresence::Any);
        EntityQuery.AddTagRequirement<FMassStatePatrolRandomTag>(EMassFragmentPresence::Any); 
        EntityQuery.AddTagRequirement<FMassStatePatrolTag>(EMassFragmentPresence::Any);
        EntityQuery.AddTagRequirement<FMassStatePatrolIdleTag>(EMassFragmentPresence::Any);
        EntityQuery.AddTagRequirement<FMassStateIdleTag>(EMassFragmentPresence::Any);
        //EntityQuery.AddTagRequirement<FMassStateStopMovementTag>(EMassFragmentPresence::Any); // Added to any group
        
        EntityQuery.AddTagRequirement<FMassStateGoToBaseTag>(EMassFragmentPresence::Any);
        EntityQuery.AddTagRequirement<FMassStateGoToResourceExtractionTag>(EMassFragmentPresence::Any);
        EntityQuery.AddTagRequirement<FMassStateGoToBuildTag>(EMassFragmentPresence::Any);
        EntityQuery.AddTagRequirement<FMassStateGoToRepairTag>(EMassFragmentPresence::Any);

        EntityQuery.AddTagRequirement<FMassStateResourceExtractionTag>(EMassFragmentPresence::Any);
        EntityQuery.AddTagRequirement<FMassStateBuildTag>(EMassFragmentPresence::Any);
        EntityQuery.AddTagRequirement<FMassStateRepairTag>(EMassFragmentPresence::Any);
    
        EntityQuery.AddTagRequirement<FMassStateAttackTag>(EMassFragmentPresence::Any);
        EntityQuery.AddTagRequirement<FMassStatePauseTag>(EMassFragmentPresence::Any);
        EntityQuery.AddTagRequirement<FMassStateCastingTag>(EMassFragmentPresence::Any);
        EntityQuery.AddTagRequirement<FMassStateDeadTag>(EMassFragmentPresence::Any);
    
        EntityQuery.AddTagRequirement<FMassStateIsAttackedTag>(EMassFragmentPresence::None);
        EntityQuery.AddTagRequirement<FMassStateStopMovementTag>(EMassFragmentPresence::None);
        EntityQuery.AddTagRequirement<FMassStateFrozenTag>(EMassFragmentPresence::None);
        EntityQuery.AddTagRequirement<FMassIsEffectAreaTag>(EMassFragmentPresence::None);
        // LUX-ANPASSUNG (16.08.2026): blocks on FMassStopWhileAimingTag instead of
        // FMassRotateToMouseTag, so the directly controlled CameraUnit may walk while
        // aiming. All other units carry both tags -> behaviour unchanged.
        // Original: AddTagRequirement<FMassRotateToMouseTag>(EMassFragmentPresence::None);
        EntityQuery.AddTagRequirement<FMassStopWhileAimingTag>(EMassFragmentPresence::None);
        EntityQuery.AddTagRequirement<FRunAnimationTag>(EMassFragmentPresence::None);

		EntityQuery.RegisterWithProcessor(*this);

		ClientEntityQuery.Initialize(EntityManager);
		ClientEntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadWrite);
		ClientEntityQuery.AddRequirement<FMassVelocityFragment>(EMassFragmentAccess::ReadOnly);
		ClientEntityQuery.AddRequirement<FMassSteeringFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
		ClientEntityQuery.AddRequirement<FMassMoveTargetFragment>(EMassFragmentAccess::ReadOnly);
		ClientEntityQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadWrite);
		ClientEntityQuery.AddRequirement<FMassCombatStatsFragment>(EMassFragmentAccess::ReadWrite);
		ClientEntityQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadWrite);
		ClientEntityQuery.AddRequirement<FMassAIStateFragment>(EMassFragmentAccess::ReadOnly);
		ClientEntityQuery.AddRequirement<FMassAITargetFragment>(EMassFragmentAccess::ReadWrite);
		ClientEntityQuery.AddRequirement<FMassRepresentationLODFragment>(EMassFragmentAccess::ReadOnly);

        ClientEntityQuery.AddTagRequirement<FUnitMassTag>(EMassFragmentPresence::All);
        ClientEntityQuery.AddTagRequirement<FMassStateRunTag>(EMassFragmentPresence::Any);
        ClientEntityQuery.AddTagRequirement<FMassStateChaseTag>(EMassFragmentPresence::Any);
        ClientEntityQuery.AddTagRequirement<FMassStatePatrolRandomTag>(EMassFragmentPresence::Any); 
        ClientEntityQuery.AddTagRequirement<FMassStatePatrolTag>(EMassFragmentPresence::Any);
        ClientEntityQuery.AddTagRequirement<FMassStatePatrolIdleTag>(EMassFragmentPresence::Any);
        ClientEntityQuery.AddTagRequirement<FMassStateIdleTag>(EMassFragmentPresence::Any);
        //ClientEntityQuery.AddTagRequirement<FMassStateStopMovementTag>(EMassFragmentPresence::Any); // Added to any group
            
        ClientEntityQuery.AddTagRequirement<FMassStateGoToBaseTag>(EMassFragmentPresence::Any);
        ClientEntityQuery.AddTagRequirement<FMassStateGoToResourceExtractionTag>(EMassFragmentPresence::Any);
        ClientEntityQuery.AddTagRequirement<FMassStateGoToBuildTag>(EMassFragmentPresence::Any);
        ClientEntityQuery.AddTagRequirement<FMassStateGoToRepairTag>(EMassFragmentPresence::Any);

        ClientEntityQuery.AddTagRequirement<FMassStateResourceExtractionTag>(EMassFragmentPresence::Any);
        ClientEntityQuery.AddTagRequirement<FMassStateBuildTag>(EMassFragmentPresence::Any);
        ClientEntityQuery.AddTagRequirement<FMassStateRepairTag>(EMassFragmentPresence::Any);
    
        ClientEntityQuery.AddTagRequirement<FMassStateAttackTag>(EMassFragmentPresence::Any);
        ClientEntityQuery.AddTagRequirement<FMassStatePauseTag>(EMassFragmentPresence::Any);
        ClientEntityQuery.AddTagRequirement<FMassStateCastingTag>(EMassFragmentPresence::Any);
        ClientEntityQuery.AddTagRequirement<FMassStateDeadTag>(EMassFragmentPresence::Any);
    
        ClientEntityQuery.AddTagRequirement<FMassStateIsAttackedTag>(EMassFragmentPresence::None);
        ClientEntityQuery.AddTagRequirement<FMassStateStopMovementTag>(EMassFragmentPresence::None); 
        ClientEntityQuery.AddTagRequirement<FMassStateFrozenTag>(EMassFragmentPresence::None); 
        ClientEntityQuery.AddTagRequirement<FMassIsEffectAreaTag>(EMassFragmentPresence::None);
        // LUX-ANPASSUNG (16.08.2026): blocks on FMassStopWhileAimingTag instead of
        // FMassRotateToMouseTag, so the directly controlled CameraUnit may walk while
        // aiming. All other units carry both tags -> behaviour unchanged.
        // Original: AddTagRequirement<FMassRotateToMouseTag>(EMassFragmentPresence::None);
        ClientEntityQuery.AddTagRequirement<FMassStopWhileAimingTag>(EMassFragmentPresence::None);
        ClientEntityQuery.AddTagRequirement<FRunAnimationTag>(EMassFragmentPresence::None);
    /*
		ClientEntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
		ClientEntityQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadWrite);
		ClientEntityQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadWrite);
		ClientEntityQuery.AddRequirement<FMassRepresentationLODFragment>(EMassFragmentAccess::ReadOnly);
	*/
	ClientEntityQuery.AddRequirement<FMassWorkerStatsFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
    ClientEntityQuery.RegisterWithProcessor(*this);
}

/**
 * @brief Checks if the processor should execute its main logic based on a dynamic tick rate.
 * @param FrameDeltaTime The delta time for the current frame.
 * @param OutAccumulatedDeltaTime The accumulated delta time since last execution, to be used for interpolation.
 * @return True if the processor should execute, false otherwise.
 */
bool UActorTransformSyncProcessor::ShouldProceedWithTick(const float FrameDeltaTime, float& OutAccumulatedDeltaTime)
{
    // --- Dynamic Tick Rate Calculation ---
    HighFPSThreshold = FMath::Max(HighFPSThreshold, LowFPSThreshold + 1.0f);
    MinTickInterval = FMath::Max(0.001f, MinTickInterval);
    MaxTickInterval = FMath::Max(MinTickInterval, MaxTickInterval);

    if (FrameDeltaTime <= 0.0f) return false;

    const float LowDeltaTimeThreshold = 1.0f / HighFPSThreshold;
    const float HighDeltaTimeThreshold = 1.0f / LowFPSThreshold;

    const FVector2D InputDeltaTimeRange(LowDeltaTimeThreshold, HighDeltaTimeThreshold);
    const FVector2D OutputIntervalRange(MinTickInterval, MaxTickInterval);
    const float CurrentDynamicTickInterval = FMath::GetMappedRangeValueClamped(InputDeltaTimeRange, OutputIntervalRange, FrameDeltaTime);

    AccumulatedTimeA += FrameDeltaTime;
    if (AccumulatedTimeA < CurrentDynamicTickInterval)
    {
        return false;
    }

    // Output the full accumulated time for use as delta in interpolations
    OutAccumulatedDeltaTime = AccumulatedTimeA;
    AccumulatedTimeA = 0.0f;
    return true;
}

void UActorTransformSyncProcessor::DispatchPendingUpdates(TArray<FActorTransformUpdatePayload>&& PendingUpdates)
{
    if (PendingUpdates.IsEmpty())
    {
        return;
    }

    // NOTE: the client render smoothing (Idea 1) is applied UPSTREAM in ExecuteClient (the payload's NewTransform is
    // already the smoothed VisualXf for units; the Mass fragment stays exact). Here we just apply it.
    for (const FActorTransformUpdatePayload& Update : PendingUpdates)
    {
        if (AActor* Actor = Update.ActorPtr.Get())
        {
            Actor->SetActorTransform(Update.NewTransform, false, nullptr, ETeleportType::None);
        }
    }
}

float UActorTransformSyncProcessor::CalculateActorSyncInterval() const
{
	// See ActorSyncScaleStartUnits in the header. The CVar switch takes precedence (measurements).
	const float Override = CVarRTS_ActorSyncInterval.GetValueOnAnyThread();
	if (Override >= 0.f)
	{
		return Override;
	}
	// Both thresholds can be overridden at runtime (RTS.ActorSync.StartUnits and
	// RTS.ActorSync.FullUnits). Without that you would have to rebuild for every measurement series.
	const int32 StartUnitsOverride = CVarRTS_ActorSyncStartUnits.GetValueOnAnyThread();
	const int32 FullUnitsOverride = CVarRTS_ActorSyncFullUnits.GetValueOnAnyThread();
	const int32 StartUnits = StartUnitsOverride >= 0 ? StartUnitsOverride : ActorSyncScaleStartUnits;
	const int32 FullUnits = FullUnitsOverride >= 0 ? FullUnitsOverride : ActorSyncScaleFullUnits;

	if (ActorSyncMaxInterval <= 0.f || FullUnits <= StartUnits)
	{
		return VisualISMActorSyncTime;
	}

	const float Ratio = FMath::Clamp(
		float(LastFrameUnitCount - StartUnits)
		/ float(FullUnits - StartUnits), 0.f, 1.f);

	return FMath::Max(VisualISMActorSyncTime, Ratio * ActorSyncMaxInterval);
}

// DIAGNOSTIC rts.massz.dump (value = interval in game seconds, 0 = off).
//
// BUILT IN AGAIN for measuring in the PACKAGE: the preview area of the extension sits correctly in the
// editor and too low again in the built game. Whether the FTransformFragment deviates from the actor
// again there can only be measured in the package itself.
static TAutoConsoleVariable<int32> CVarMassZDump(
	TEXT("rts.massz.dump"),
	0,
	TEXT("Intervall in Spielsekunden, in dem Fragment-Z und Aktor-Z aller Gebaeude verglichen werden. 0 = aus."),
	ECVF_Default);

void UActorTransformSyncProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	// See mass_scopes: makes this processor visible as column Exclusive/UActorTransformSyncProcessor in the CSV.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UActorTransformSyncProcessor);

	{
		const int32 DumpIntervalSeconds = CVarMassZDump.GetValueOnAnyThread();
		static float MassZNextDumpTime = 0.f;
		if (DumpIntervalSeconds > 0 && GetWorld() && GetWorld()->GetTimeSeconds() > MassZNextDumpTime)
		{
			MassZNextDumpTime = GetWorld()->GetTimeSeconds() + (float)DumpIntervalSeconds;
			int32 Counted = 0;
			int32 Deviating = 0;
			for (TActorIterator<ABuildingBase> It(GetWorld()); It; ++It)
			{
				ABuildingBase* Building = *It;
				if (!IsValid(Building)) continue;

				const FMassEntityHandle BuildingHandle = Building->MassActorBindingComponent
					? Building->MassActorBindingComponent->GetEntityHandle()
					: FMassEntityHandle();
				const bool bValid = BuildingHandle.IsSet() && EntityManager.IsEntityValid(BuildingHandle);

				float TFragZ = -99999.f, PosTransZ = -99999.f;
				if (bValid)
				{
					if (const FTransformFragment* TFrag = EntityManager.GetFragmentDataPtr<FTransformFragment>(BuildingHandle))
					{
						TFragZ = TFrag->GetTransform().GetLocation().Z;
					}
					if (const FMassAgentCharacteristicsFragment* CharFrag = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(BuildingHandle))
					{
						PosTransZ = CharFrag->PositionedTransform.GetLocation().Z;
					}
				}

				const float ActorZ = Building->GetActorLocation().Z;
				const float Deviation = Building->GetMassActorLocation().Z - ActorZ;
				++Counted;
				if (FMath::Abs(Deviation) > 1.f) ++Deviating;

			}
		}
	}

	if (GetWorld() && GetWorld()->IsNetMode(NM_Client))
	{
		ExecuteClient(EntityManager, Context);
	}
	else
	{
		ExecuteServer(EntityManager, Context);
	}
}
