// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/DetectionProcessor.h" // Adjust the path
#include "Core/RTSLog.h"
#include "MassExecutionContext.h"
#include "MassEntityManager.h"
#include "MassCommonFragments.h"
#include "MassEntityUtils.h" // For loops over all entities (inefficient!)
#include "MassSignalSubsystem.h"
#include "Mass/UnitMassTag.h"
#include "Mass/Signals/MySignals.h"
#include "MassSignalTypes.h" 
#include "MassStateTreeFragments.h"  // For FMassStateDeadTag
#include "MassNavigationFragments.h" // For FMassAgentCharacteristicsFragment
#include "Async/Async.h"
#include "Mass/Signals/UnitSignalingProcessor.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "HAL/IConsoleManager.h"
#include "AI/BehaviorTree/RTSAITeamRegistry.h"

// DIAGNOSE 20.12.2026 (boss cocoons with Health > 0 were never attacked): every 2 s, for each effect area in the
// target list, the nearest enemy detector and every check of the target scan. 0 = off.
static TAutoConsoleVariable<int32> CVarRTS_DiagEffectAreaTarget(
	TEXT("RTS.Diag.EffectAreaTarget"),
	0,
	TEXT("1 = log why effect areas (e.g. boss cocoons) are or are not picked as targets ([EATarget])."),
	ECVF_Default);

// Focus-fire micro for AI teams (21.12.2026). Among enemies inside attack range an AI unit takes the one with
// the least health instead of the nearest, so the team kills one target after another instead of spreading
// damage. Only teams registered in FRTSAITeamRegistry (marked by the AI decision task, never a human's team)
// are affected; player units keep the nearest-target rule. 0 = off.
static TAutoConsoleVariable<int32> CVarRTS_AIMicroFocus(
	TEXT("rts.ai.micro.focus"),
	1,
	TEXT("1 = AI-team units focus the weakest enemy in attack range (player teams unaffected). 0 = nearest target like the player."),
	ECVF_Default);

// Measurement aid: bit mask of teams that may use the focus micro (default -1 = every AI team). The AI registry
// still applies on top, so a human team is never affected whatever the mask says.
static TAutoConsoleVariable<int32> CVarRTS_AIMicroFocusTeamMask(
	TEXT("rts.ai.micro.focus.teammask"),
	-1,
	TEXT("Bit mask of AI teams using focus-fire micro (bit i = team i). -1 = all AI teams."),
	ECVF_Default);

// An AI unit keeps its current in-range target unless a candidate has less than this share of its health.
static constexpr float AIMicroFocusSwitchRatio = 0.6f;

UDetectionProcessor::UDetectionProcessor(): EntityQuery()
{
    // Should run before the state machine
    ProcessingPhase = EMassProcessingPhase::PostPhysics;
    bAutoRegisterWithProcessingPhases = true;
    ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::All);
    // This processor random-accesses fragments of OTHER entities (targets, sight, characteristics)
    // 17 times. Mass only guarantees safe access to entities in your own chunk, so doing that from
    // a worker thread races against archetype moves and asserts on CurrentArchetype
    // (MassEntityManager.cpp:2367). The flag was never set here, so it defaulted to false - this was
    // the odd one out among the cross-entity readers (Attack/Chase/Pause/Run/Idle are all true).
    bRequiresGameThreadExecution = true;
}

void UDetectionProcessor::InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager)
{
    Super::InitializeInternal(Owner, EntityManager);
    World = Owner.GetWorld();
    if (World)
    {
        SignalSubsystem = World->GetSubsystem<UMassSignalSubsystem>();
        EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>();
        
        if (SignalSubsystem)
        {

            if (SignalDelegateHandle.IsValid())
            {
                SignalSubsystem->GetSignalDelegateByName(UnitSignals::UnitInDetectionRange).Remove(SignalDelegateHandle);
            }

            SignalDelegateHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::UnitInDetectionRange)
                                      .AddUObject(this, &UDetectionProcessor::HandleUnitPresenceSignal);

        }
    }
}

void UDetectionProcessor::BeginDestroy()
{
	Super::BeginDestroy();
}

// Called by the Signal Subsystem when the corresponding signal is processed
void UDetectionProcessor::HandleUnitPresenceSignal(FName SignalName, TConstArrayView<FMassEntityHandle> Entities)
{
    ReceivedSignalsBuffer.FindOrAdd(SignalName).Append(Entities.GetData(), Entities.Num());
}

void UDetectionProcessor::InjectCurrentTargetIfMissing(const FDetectorUnitInfo& DetectorInfo,
    TArray<FTargetUnitInfo>& InOutTargetUnits, FMassEntityManager& EntityManager)
{
    // 1. Check if the detector has a valid target stored.
    if (DetectorInfo.TargetFrag->bHasValidTarget && DetectorInfo.TargetFrag->TargetEntity.IsSet())
    {
        const FMassEntityHandle CurrentTargetEntity = DetectorInfo.TargetFrag->TargetEntity;

        // 2. Check if this target is already in our list of potential targets.
        const bool bAlreadyInList = InOutTargetUnits.ContainsByPredicate(
            [&CurrentTargetEntity](const FTargetUnitInfo& Info) {
                return Info.Entity == CurrentTargetEntity;
            });

        // 3. If it's NOT in the list, we need to add it.
        if (!bAlreadyInList)
        {
            // We must fetch its data directly from the EntityManager to build the FTargetUnitInfo struct.
            if (EntityManager.IsEntityActive(CurrentTargetEntity) && !DoesEntityHaveTag(EntityManager, CurrentTargetEntity, FMassStopUnitDetectionTag::StaticStruct()))
            {
                const FMassCombatStatsFragment* TgtStats = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(CurrentTargetEntity);
                
                // NEW: alliance check here! If the current target is allied, we do not add it to TargetUnits at all.
                if (TgtStats && DetectorInfo.Alliance && (DetectorInfo.Alliance->AlliedTeamsMask & (1LL << TgtStats->TeamId)) && !DetectorInfo.TargetFrag->IsFocusedOnTarget)
                {
                    return;
                }

                FTransformFragment* TgtTransformFrag = EntityManager.GetFragmentDataPtr<FTransformFragment>(CurrentTargetEntity);
                FMassAIStateFragment* TgtState = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(CurrentTargetEntity);
                const FMassAgentCharacteristicsFragment* TgtChar = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(CurrentTargetEntity);
                const FMassSightFragment* SightFragment = EntityManager.GetFragmentDataPtr<FMassSightFragment>(CurrentTargetEntity);

                // Ensure all data is valid before adding
                if (TgtTransformFrag && TgtState && TgtStats)
                {
                    if (TgtStats->Health > 0)
                    {
                        InOutTargetUnits.Add({
                            CurrentTargetEntity,
                            TgtTransformFrag->GetTransform().GetLocation(),
                            TgtState,
                            TgtStats,
                            TgtChar, // Optional
                            SightFragment // Optional
                            });
                    }
                }
            }
        }
    }
}

void UDetectionProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
    // Tell the base class which signal we care about:
    EntityQuery.Initialize(EntityManager);
    // This processor runs for all units that should acquire targets
    EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
    EntityQuery.AddRequirement<FMassAITargetFragment>(EMassFragmentAccess::ReadWrite); // Write target
    EntityQuery.AddRequirement<FMassCombatStatsFragment>(EMassFragmentAccess::ReadOnly); // Read own stats
    EntityQuery.AddRequirement<FMassSightFragment>(EMassFragmentAccess::ReadOnly);
    EntityQuery.AddRequirement<FMassAllianceFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::All);
    EntityQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadOnly); // Read own abilities
    EntityQuery.AddRequirement<FMassAIStateFragment>(EMassFragmentAccess::ReadWrite);
    EntityQuery.AddTagRequirement<FMassStateDetectTag>(EMassFragmentPresence::All);
    EntityQuery.AddTagRequirement<FMassStateDeadTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassIsEffectAreaTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateFrozenTag>(EMassFragmentPresence::None);
    EntityQuery.RegisterWithProcessor(*this);
}


void UDetectionProcessor::Execute(
    FMassEntityManager&   EntityManager,
    FMassExecutionContext& Context)
{
	// See mass_scopes: makes this processor visible as column Exclusive/UDetectionProcessor in the CSV.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UDetectionProcessor);


    // 1) Timer
    TimeSinceLastRun += Context.GetDeltaTimeSeconds();
    if (TimeSinceLastRun < ExecutionInterval)
    {
        return;
    }
    TimeSinceLastRun = 0.f;
    
    TArray<FMassEntityHandle> PotentialTargets;
    if (const TArray<FMassEntityHandle>* ReceivedEntities = ReceivedSignalsBuffer.Find(UnitSignals::UnitInDetectionRange))
    {
        PotentialTargets = *ReceivedEntities;
    }
    
    // NEW: Clear the buffer for the next frame.
    ReceivedSignalsBuffer.Reset();

    TArray<FTargetUnitInfo> TargetUnits;
    TargetUnits.Reserve(256);
    
    for (const FMassEntityHandle& TgtEntity : PotentialTargets)
    {
        if (!EntityManager.IsEntityActive(TgtEntity) || DoesEntityHaveTag(EntityManager, TgtEntity, FMassStopUnitDetectionTag::StaticStruct()))
        {
             continue;
        }

        // Fetch all required fragments for this target
        FTransformFragment* TgtTransformFrag = EntityManager.GetFragmentDataPtr<FTransformFragment>(TgtEntity);
        FMassAIStateFragment* TgtState = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(TgtEntity);
        const FMassCombatStatsFragment* TgtStats = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(TgtEntity);
        const FMassAgentCharacteristicsFragment* TgtChar = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(TgtEntity);
        const FMassSightFragment* SightFragment = EntityManager.GetFragmentDataPtr<FMassSightFragment>(TgtEntity);

        if (!TgtTransformFrag || !TgtState || !TgtStats)
        {
            continue;
        }
        
        const float Age = World->GetTimeSeconds() - TgtState->BirthTime;
        if (Age < 0.1f && Age >= 0.f) 
        {
            continue;
        }

        if (TgtStats->Health <= 0)
        {
            continue;
        }
        
        TargetUnits.Add({
                TgtEntity,
                TgtTransformFrag->GetTransform().GetLocation(),
                TgtState,
                TgtStats,
                TgtChar,
                SightFragment
            });
    }
    
    TArray<FDetectorUnitInfo> DetectorUnits;
    DetectorUnits.Reserve(256);
    int32 DiagPotentialAreas = 0;
    if (CVarRTS_DiagEffectAreaTarget.GetValueOnGameThread() != 0)
    {
        for (const FMassEntityHandle& P : PotentialTargets)
        {
            if (EntityManager.IsEntityActive(P) && DoesEntityHaveTag(EntityManager, P, FMassIsEffectAreaTag::StaticStruct()))
            {
                ++DiagPotentialAreas;
            }
        }
    }
    
    
    EntityQuery.ForEachEntityChunk(Context,
        [&DetectorUnits, this](FMassExecutionContext& ChunkCtx)
    {
        const int32 N = ChunkCtx.GetNumEntities();
        const auto& Transforms    = ChunkCtx.GetFragmentView<FTransformFragment>();
        auto*        StateList    = ChunkCtx.GetMutableFragmentView<FMassAIStateFragment>().GetData();
        auto*        TargetList   = ChunkCtx.GetMutableFragmentView<FMassAITargetFragment>().GetData();
        //auto*        MoveList     = ChunkCtx.GetMutableFragmentView<FMassMoveTargetFragment>().GetData();
        const auto&  StatsList    = ChunkCtx.GetFragmentView<FMassCombatStatsFragment>();
        const auto&  CharList     = ChunkCtx.GetFragmentView<FMassAgentCharacteristicsFragment>();
        const auto*  AllianceList = ChunkCtx.GetFragmentView<FMassAllianceFragment>().GetData();

        for (int32 i = 0; i < N; ++i)
        {
            // skip too‐young
            const float Age = World->GetTimeSeconds() - StateList[i].BirthTime;
            if (Age < 0.1f && Age >= 0.f) 
                continue;

            DetectorUnits.Add({
                ChunkCtx.GetEntity(i),
                Transforms[i].GetTransform().GetLocation(),
                &StateList[i],
                &TargetList[i],
                //&MoveList[i],
                &StatsList[i],
                &CharList[i],
                AllianceList ? &AllianceList[i] : nullptr
            });
        }
    });

    if (CVarRTS_DiagEffectAreaTarget.GetValueOnGameThread() != 0)
    {
        static double LastDiagTime = -100.0;
        const double DiagNow = World->GetTimeSeconds();
        if (DiagNow - LastDiagTime > 2.0)
        {
            LastDiagTime = DiagNow;
            int32 TargetAreas = 0;
            for (const FTargetUnitInfo& Tgt : TargetUnits)
            {
                if (!DoesEntityHaveTag(EntityManager, Tgt.Entity, FMassIsEffectAreaTag::StaticStruct()))
                {
                    continue;
                }
                ++TargetAreas;
                const FDetectorUnitInfo* Nearest = nullptr;
                float NearestDistSq = TNumericLimits<float>::Max();
                for (const FDetectorUnitInfo& Det : DetectorUnits)
                {
                    if (Det.Stats && Det.Stats->TeamId != Tgt.Stats->TeamId)
                    {
                        const float D = FVector::DistSquared2D(Det.Location, Tgt.Location);
                        if (D < NearestDistSq) { NearestDistSq = D; Nearest = &Det; }
                    }
                }
            }
        }
    }

    // 3) For each detector, scan every other unit to pick BestEntity / CurrentStillViable
    TArray<FMassEntityHandle> AlertNeighbours; // detectors that found a new enemy this pass (AllyAlertRadius)
    TArray<FMassSignalPayload> PendingSignals;
    PendingSignals.Reserve(DetectorUnits.Num());

    // AI teams that use focus-fire micro this pass. Server / standalone only - the client follows the server's targets.
    const int32 FocusTeamFilter = CVarRTS_AIMicroFocusTeamMask.GetValueOnGameThread();
    const uint64 AIFocusTeamMask = (CVarRTS_AIMicroFocus.GetValueOnGameThread() != 0 && World->GetNetMode() != NM_Client)
        ? (FRTSAITeamRegistry::GetAITeamMask(World) & (FocusTeamFilter == -1 ? ~0ull : static_cast<uint64>(static_cast<uint32>(FocusTeamFilter))))
        : 0;

    for (auto& Det : DetectorUnits)
    {

        const float Now = World->GetTimeSeconds();
        const float DetCapsule = Det.Char ? Det.Char->CapsuleRadius : 0.f;
        
        FMassEntityHandle BestEntity;
        FVector BestLocation = FVector::ZeroVector;
        bool bFoundNew = false;
        bool bCurrentStillViable = false;
        bool bCurrentTargetCanAttack = true; // Assume true if no focused target
        FVector CurrentLocation = FVector::ZeroVector;
        // Track best candidate distance separately from threshold checks
        bool bHasBestCandidate = false;
        float BestCandidateDistSq = 0.f;
        const int32 DetectorTeamId = Det.Stats->TeamId;

        // Focus-fire micro (AI teams only, see CVarRTS_AIMicroFocus).
        const bool bFocusMicro = DetectorTeamId >= 0 && DetectorTeamId < 64
            && (AIFocusTeamMask & (1ull << DetectorTeamId)) != 0;
        bool bBestInAttackRange = false;
        float BestCandidateHealth = TNumericLimits<float>::Max();
        bool bCurrentInAttackRange = false;
        float CurrentTargetHealth = -1.f;

        if (!Det.State->CanAttack)
        {
            Det.TargetFrag->TargetEntity.Reset();
            Det.TargetFrag->bHasValidTarget = false;
            continue;
        }
        
        InjectCurrentTargetIfMissing(Det, TargetUnits, EntityManager);

        // Protection against client flapping:
        if (World->GetNetMode() == NM_Client && Det.TargetFrag->bHasValidTarget && Det.TargetFrag->TargetEntity.IsSet())
        {
            if (EntityManager.IsEntityActive(Det.TargetFrag->TargetEntity))
            {
                if (const FTransformFragment* TgtXf = EntityManager.GetFragmentDataPtr<FTransformFragment>(Det.TargetFrag->TargetEntity))
                {
                    const FVector TgtLoc = TgtXf->GetTransform().GetLocation();
                    Det.TargetFrag->LastKnownLocation = TgtLoc;

                    // Check whether the target is still roughly in sight range (with a buffer for replication differences)
                    const float DistSq = FVector::DistSquared2D(Det.Location, TgtLoc);
                    const float LoseSightSq = FMath::Square(Det.Stats->LoseSightRadius * 1.5f);

                    // NEW: Also check if target is allied. If so, don't protect it.
                    bool bIsAllied = false;
                    if (const FMassCombatStatsFragment* TgtStats = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(Det.TargetFrag->TargetEntity))
                    {
                        bIsAllied = (Det.Alliance && (Det.Alliance->AlliedTeamsMask & (1LL << TgtStats->TeamId))) && !Det.TargetFrag->IsFocusedOnTarget;
                    }

                    if (DistSq < LoseSightSq && !bIsAllied)
                    {
                        continue; // Stick to the target given by the server
                    }
                }
            }
        }
   
        // Add  Det.TargetFrag->TargetEntity to TargetUnits if it is not already inside
        if (Det.TargetFrag->IsFocusedOnTarget)
        {
            bool bFoundInList = false;
            for (auto& Tgt : TargetUnits)
            {
                if (Tgt.Entity != Det.TargetFrag->TargetEntity) 
                    continue;
                
                bFoundInList = true;
                const int32* SightCount = Tgt.Sight ? Tgt.Sight->ConsistentTeamOverlapsPerTeam.Find(DetectorTeamId) : nullptr;
                const int32* DetectorSightCount = Tgt.Sight ? Tgt.Sight->ConsistentDetectorOverlapsPerTeam.Find(DetectorTeamId) : nullptr;

                const float DistSq = FVector::DistSquared2D(Det.Location, Tgt.Location);
                const float TgtCapsule = Tgt.Char ? Tgt.Char->CapsuleRadius : 0.f;
                const float EffectiveMinRangeSq = Det.Stats->MinRange > 0.f ? FMath::Square(Det.Stats->MinRange + DetCapsule + TgtCapsule) : 0.f;
      
                const bool bIsAllied = (Det.Alliance && (Det.Alliance->AlliedTeamsMask & (1LL << Tgt.Stats->TeamId)));
                if (Tgt.Entity == Det.TargetFrag->TargetEntity && Tgt.Stats->Health > 0)
                {
                    bCurrentStillViable = true;
                    bCurrentTargetCanAttack = Tgt.State->CanAttack;
                    
                    const bool bIsAlliedOrSameTeam = (Tgt.Stats->TeamId == Det.Stats->TeamId || bIsAllied);
                    const bool bInSight = ((Tgt.Char && !Tgt.Char->bIsInvisible && SightCount && *SightCount > 0) || (Tgt.Char && Tgt.Char->bIsInvisible && DetectorSightCount && *DetectorSightCount > 0) || !Tgt.Char);

                    if (bIsAlliedOrSameTeam || bInSight)
                    {
                        CurrentLocation = Tgt.Location;
                    }
                    else
                    {
                        // Focused targets stay focused even out of sight, but we keep the last known location
                        CurrentLocation = Det.TargetFrag->LastKnownLocation;
                    }
                }
                break;
            }
        }

        // Squad target sharing: if this unit is in a squad (> 0) and has no target,
        // copy the target from any squadmate with the same SquadId and TeamId.
        if (Det.Stats->SquadId > 0 && (!Det.TargetFrag->bHasValidTarget || !Det.TargetFrag->TargetEntity.IsSet() || !bCurrentTargetCanAttack))
        {
            for (const auto& Mate : DetectorUnits)
            {
                if (Mate.Entity == Det.Entity) continue;
                if (!Mate.Stats || !Mate.TargetFrag) continue;
                if (Mate.Stats->TeamId != Det.Stats->TeamId) continue;
                if (Mate.Stats->SquadId != Det.Stats->SquadId || Mate.Stats->SquadId <= 0) continue;
                if (!Mate.TargetFrag->bHasValidTarget || !Mate.TargetFrag->TargetEntity.IsSet()) continue;

                const FMassEntityHandle SquadTarget = Mate.TargetFrag->TargetEntity;

                // Validate basic target conditions (alive and enemy). Range does not matter here.
                if (!EntityManager.IsEntityActive(SquadTarget)) continue;
                const FMassCombatStatsFragment* SquadTgtStats = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(SquadTarget);
                if (!SquadTgtStats || DoesEntityHaveTag(EntityManager, SquadTarget, FMassStopUnitDetectionTag::StaticStruct())) continue;
                if (SquadTgtStats->TeamId == Det.Stats->TeamId && !Mate.TargetFrag->IsFocusedOnTarget) continue;
                if (Det.Alliance && (Det.Alliance->AlliedTeamsMask & (1LL << SquadTgtStats->TeamId)) && !Mate.TargetFrag->IsFocusedOnTarget) continue;
                if (SquadTgtStats->Health <= 0) continue;

                const FMassAIStateFragment* SquadTgtState = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(SquadTarget);
                if (!SquadTgtState) continue;

                // If current target can't attack, but squad target also can't attack, don't switch unless we have NO target
                if (!bCurrentTargetCanAttack && !SquadTgtState->CanAttack && Det.TargetFrag->bHasValidTarget) continue;

                FTransformFragment* SquadTgtTransform = EntityManager.GetFragmentDataPtr<FTransformFragment>(SquadTarget);
                const FVector SquadTgtLocation = SquadTgtTransform ? SquadTgtTransform->GetTransform().GetLocation() : FVector::ZeroVector;

                const float DistSq = FVector::DistSquared2D(Det.Location, SquadTgtLocation);
                const FMassAgentCharacteristicsFragment* SquadTgtChar = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(SquadTarget);
                const float TgtCapsule = SquadTgtChar ? SquadTgtChar->CapsuleRadius : 0.f;
                const float EffectiveMinRangeSq = Det.Stats->MinRange > 0.f ? FMath::Square(Det.Stats->MinRange + DetCapsule + TgtCapsule) : 0.f;
                if (DistSq < EffectiveMinRangeSq) continue;

                // Mark as newly found target. The normal update section will set the fragment and send chase signal.
                BestEntity   = SquadTarget;
                BestLocation = SquadTgtLocation;
                bFoundNew    = true;
                bCurrentTargetCanAttack = SquadTgtState->CanAttack; // Update for subsequent checks in this tick
                break;
            }
        }

        if (!Det.TargetFrag->IsFocusedOnTarget)
        {
            for (auto& Tgt : TargetUnits)
            {
                if (Tgt.Entity == Det.Entity) 
                    continue;
                
                // skip friendly
                if (Tgt.Stats->TeamId == Det.Stats->TeamId)
                    continue;

                // skip allied
                if (Det.Alliance && (Det.Alliance->AlliedTeamsMask & (1LL << Tgt.Stats->TeamId)))
                {
                    continue;
                }

                // skip too‐young / too‐old
                const float TgtAge = Now - Tgt.State->BirthTime;
                const float SinceDeath = Now - Tgt.State->DeathTime;
                if ((TgtAge < 1.f && TgtAge >= 0.f) || (SinceDeath > 4.f && SinceDeath >= 0.f))
                    continue;

                const float DistSq = FVector::DistSquared2D(Det.Location, Tgt.Location);

                // can I attack their type?
                // Char is OPTIONAL on a target (it is fetched with GetFragmentDataPtr and the
                // population sites let it stay null). A missing Char means "unknown" -> treat the
                // target as a normal ground, visible unit, matching the !Tgt.Char handling below.
                const bool bTgtIsFlying    = Tgt.Char && Tgt.Char->bIsFlying;
                const bool bTgtIsInvisible = Tgt.Char && Tgt.Char->bIsInvisible;
                if ((Det.Char && Det.Char->bCanOnlyAttackGround && bTgtIsFlying) ||
                    (Det.Char && Det.Char->bCanOnlyAttackFlying && !bTgtIsFlying) ||
                    (bTgtIsInvisible && !(Det.Char && Det.Char->bCanDetectInvisible)))
                {
                    continue;
                }

                const float TgtCapsule = Tgt.Char ? Tgt.Char->CapsuleRadius : 0.f;

                // Effective radii: add both capsule radii to base sight radii (2D), plus the temporary
                // "I was just hit and have no target" bonus (ApplyAttackedDetectionBonus, UnitMassTag.h).
                // The bonus lives only here - UUnitSightProcessor, the fog circle and the minimap keep
                // using the plain SightRadius, so widening detection never widens what the player sees.
                const float DetBonus = Det.State ? Det.State->DetectionBonusRadius : 0.f;
                const float EffectiveSight = Det.Stats->SightRadius + DetBonus + DetCapsule + TgtCapsule;
                const float EffectiveSightSq = FMath::Square(EffectiveSight);

                const float EffectiveMinRangeSq = Det.Stats->MinRange > 0.f ? FMath::Square(Det.Stats->MinRange + DetCapsule + TgtCapsule) : 0.f;

                const bool bNewTargetCanAttack = Tgt.State->CanAttack;

                // Focus micro: is this enemy inside the detector's attack range (capsules included)?
                const bool bInAttackRange = bFocusMicro
                    && DistSq <= FMath::Square(Det.Stats->AttackRange + DetCapsule + TgtCapsule);
                if (bFocusMicro && Tgt.Entity == Det.TargetFrag->TargetEntity && Tgt.Stats->Health > 0)
                {
                    bCurrentInAttackRange = bInAttackRange;
                    CurrentTargetHealth = Tgt.Stats->Health;
                }

                // “new” target if within effective sight radius and closer than previous best, and alive
                if (DistSq < EffectiveSightSq && DistSq >= EffectiveMinRangeSq && Tgt.Stats->Health > 0)
                {
                    // NEW: prevent immediately re-finding targets discarded by the server (hysteresis at the sight edge)
                    if (World->GetNetMode() == NM_Client && !Det.TargetFrag->bHasValidTarget && Det.TargetFrag->TargetEntity == Tgt.Entity)
                    {
                        continue;
                    }

                    bool bBetterPriority = false;
                    if (!bHasBestCandidate)
                    {
                        bBetterPriority = true;
                    }
                    else
                    {
                        // Priority: CanAttack target > CannotAttack target
                        // If current best cannot attack, but this one can -> switch
                        if (!bCurrentTargetCanAttack && bNewTargetCanAttack)
                        {
                            bBetterPriority = true;
                        }
                        // If both have same attack priority, pick closer
                        else if (bCurrentTargetCanAttack == bNewTargetCanAttack)
                        {
                            if (bFocusMicro)
                            {
                                // AI focus fire: in range beats out of range; in range the weakest wins,
                                // out of range the nearest (unchanged).
                                if (bInAttackRange != bBestInAttackRange)
                                {
                                    bBetterPriority = bInAttackRange;
                                }
                                else if (bInAttackRange)
                                {
                                    bBetterPriority = Tgt.Stats->Health < BestCandidateHealth;
                                }
                                else
                                {
                                    bBetterPriority = DistSq < BestCandidateDistSq;
                                }
                            }
                            else if (DistSq < BestCandidateDistSq)
                            {
                                bBetterPriority = true;
                            }
                        }
                    }

                    if (bBetterPriority)
                    {
                        BestEntity           = Tgt.Entity;
                        BestLocation         = Tgt.Location;
                        bFoundNew            = true;
                        bHasBestCandidate    = true;
                        BestCandidateDistSq  = DistSq;
                        bCurrentTargetCanAttack = bNewTargetCanAttack;
                        bBestInAttackRange   = bInAttackRange;
                        BestCandidateHealth  = Tgt.Stats->Health;
                    }
                }

                // “current” target still viable if it’s the same one and within effective lose‐sight radius
                {
                    const float EffectiveLoseSight = Det.Stats->LoseSightRadius + DetBonus + DetCapsule + TgtCapsule;
                    const float EffectiveLoseSightSq = FMath::Square(EffectiveLoseSight);
                    bool bIsAllied = (Det.Alliance && (Det.Alliance->AlliedTeamsMask & (1LL << Tgt.Stats->TeamId)));
    
                    if (Tgt.Entity == Det.TargetFrag->TargetEntity && DistSq < EffectiveLoseSightSq && DistSq >= EffectiveMinRangeSq && Tgt.Stats->Health > 0 && !bIsAllied)
                    {
                        // NEW: on the client we respect the server's loss.
                        // If the server discarded the target (bHasValidTarget == false), we do not revive it locally here.
                        if (World->GetNetMode() == NM_Client && !Det.TargetFrag->bHasValidTarget)
                        {
                            continue;
                        }

                        CurrentLocation      = Tgt.Location; // CRITICAL: must be set!
                        bCurrentStillViable  = true;
                    }
                }

                // Fallback: use attacker sight counts if present AND within target’s effective lose-sight
                if (!bFoundNew && !bCurrentStillViable)
                {
                    // Sight is an OPTIONAL fragment (see the two population sites above, and the guarded
                    // reads further up) - a target entity without FMassSightFragment leaves it null.
                    // Dereferencing it here crashed UDetectionProcessor::Execute.
                    const int32* AttackingSightCount = Tgt.Sight ? Tgt.Sight->ConsistentAttackerTeamOverlapsPerTeam.Find(DetectorTeamId) : nullptr;
                    const float DetEffectiveLoseSight = Det.Stats->LoseSightRadius + DetBonus + DetCapsule + TgtCapsule;
                    const float DetEffectiveLoseSightSq = FMath::Square(DetEffectiveLoseSight);
                    if (Tgt.Stats->Health > 0 && AttackingSightCount && *AttackingSightCount > 0 && DistSq < DetEffectiveLoseSightSq && DistSq >= EffectiveMinRangeSq)
                    {
                        // Even for fallback, we should prioritize attack capability if we were to pick it
                        // But here we only reach if we haven't found anything else yet.
                        BestEntity             = Tgt.Entity;
                        BestLocation           = Tgt.Location;
                        bFoundNew              = true;
                        bHasBestCandidate      = true;
                        BestCandidateDistSq    = DistSq;
                        bCurrentTargetCanAttack = bNewTargetCanAttack;
                    }
                }
                
            }
        }

        // Focus micro hysteresis: a unit already shooting at an enemy in range only switches for a clearly weaker
        // one. Without it every damage tick could reshuffle "the weakest" and each switch restarts the attack.
        if (bFocusMicro && bFoundNew && bCurrentStillViable && bCurrentInAttackRange && CurrentTargetHealth > 0.f
            && BestEntity != Det.TargetFrag->TargetEntity
            && !(bBestInAttackRange && BestCandidateHealth < CurrentTargetHealth * AIMicroFocusSwitchRatio))
        {
            bFoundNew = false;
        }

        // 4) Update target fragment
        if (bFoundNew && (BestEntity != Det.TargetFrag->TargetEntity || !Det.TargetFrag->bHasValidTarget))
        {
            Det.TargetFrag->TargetEntity      = BestEntity;
            Det.TargetFrag->LastKnownLocation = BestLocation;
            Det.TargetFrag->bHasValidTarget   = true;
            // Allies help (AllyAlertRadius): idle neighbours without a target get the "just attacked" detection
            // bonus, so they spot this enemy THEMSELVES and keep it (lose sight + bonus) - no target hand-over.
            if (AllyAlertRadius > 0.f && World->GetNetMode() != NM_Client)
            {
                AlertNeighbours.Add(Det.Entity);
            }
            if (!Det.State->SwitchingState)
            {
                PendingSignals.Emplace(Det.Entity, UnitSignals::SetUnitToChase);
            }
        }
        else if (bCurrentStillViable)
        {
            Det.TargetFrag->LastKnownLocation = CurrentLocation;
            Det.TargetFrag->bHasValidTarget   = true;
        }
        else
        {
            // On the client we keep the TargetEntity as memory for the hysteresis at the sight edge
            if (World->GetNetMode() != NM_Client)
            {
                Det.TargetFrag->TargetEntity.Reset();
            }
            Det.TargetFrag->bHasValidTarget = false;
            Det.TargetFrag->IsFocusedOnTarget = false;
        }
    }
    
    // Allies help: neighbours of a detector that found a new enemy get the detection bonus of an attacked unit.
    if (AlertNeighbours.Num() > 0)
    {
        const float AlertSq = FMath::Square(AllyAlertRadius);
        for (const FMassEntityHandle& Spotter : AlertNeighbours)
        {
            const FDetectorUnitInfo* SpotterInfo = DetectorUnits.FindByPredicate([&Spotter](const FDetectorUnitInfo& I) { return I.Entity == Spotter; });
            if (!SpotterInfo || !SpotterInfo->Stats)
            {
                continue;
            }
            for (auto& Mate : DetectorUnits)
            {
                if (Mate.Entity == Spotter || !Mate.State || !Mate.TargetFrag || !Mate.Stats) continue;
                if (Mate.Stats->TeamId != SpotterInfo->Stats->TeamId || Mate.TargetFrag->bHasValidTarget || Mate.State->HoldPosition) continue;
                if (FVector::DistSquared2D(Mate.Location, SpotterInfo->Location) > AlertSq) continue;
                if (!DoesEntityHaveTag(EntityManager, Mate.Entity, FMassStateIdleTag::StaticStruct())
                    && !DoesEntityHaveTag(EntityManager, Mate.Entity, FMassStatePatrolIdleTag::StaticStruct())) continue;
                ApplyAttackedDetectionBonus(*Mate.State, *Mate.TargetFrag, *Mate.Stats);
            }
        }
    }

    if (!PendingSignals.IsEmpty() && SignalSubsystem)
    {
        TWeakObjectPtr<UMassSignalSubsystem> SubPtr = SignalSubsystem;
        AsyncTask(ENamedThreads::GameThread,
            [SubPtr, Signals = MoveTemp(PendingSignals)]()
        {
            if (auto* Sub = SubPtr.Get())
            {
                for (auto& P : Signals)
                {
                    if (!P.SignalName.IsNone())
                    {
                        Sub->SignalEntity(P.SignalName, P.TargetEntity);
                    }
                }
            }
        });
    }
}
