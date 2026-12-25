// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/States/CastingStateProcessor.h"
#include "Core/RTSLog.h"

#include "MassExecutionContext.h"
#include "MassSignalSubsystem.h"
#include "Mass/UnitMassTag.h"
#include "Core/RTSUnitUtils.h"
#include "Mass/Signals/MySignals.h"
#include "Async/Async.h"
#include "Characters/Unit/UnitBase.h"
#include "MassEntitySubsystem.h"
#include "MassEntityManager.h"
#include "MassCommonFragments.h"
#include "MassActorSubsystem.h"   // FMassActorFragment - only for the casting-stuck diagnostic
#include "ProfilingDebugging/CsvProfiler.h"


UCastingStateProcessor::UCastingStateProcessor(): EntityQuery()
{
	ExecutionFlags = (int32)EProcessorExecutionFlags::Server | (int32)EProcessorExecutionFlags::Client | (int32)EProcessorExecutionFlags::Standalone;
	ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::Behavior;
	ProcessingPhase = EMassProcessingPhase::PostPhysics;
	bAutoRegisterWithProcessingPhases = true;
	// Cross-entity fragment reads (target lookups) - same rule as the other state processors.
	bRequiresGameThreadExecution = true;
}

void UCastingStateProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.Initialize(EntityManager);
	EntityQuery.AddTagRequirement<FMassStateCastingTag>(EMassFragmentPresence::All); // Only for entities in this state

	// Required fragments:
	EntityQuery.AddRequirement<FMassAIStateFragment>(EMassFragmentAccess::ReadWrite);     // Read/write timer
	EntityQuery.AddRequirement<FMassCombatStatsFragment>(EMassFragmentAccess::ReadOnly);   // Read CastTime
	EntityQuery.AddRequirement<FMassAITargetFragment>(EMassFragmentAccess::ReadWrite);     // Set/reset rotate flag
	// Only for the casting-stuck diagnostic (name and team of the unit). Optional so the
	// query still matches every entity.
	EntityQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);

    EntityQuery.AddTagRequirement<FMassStateGoToBuildTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateBuildTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateGoToRepairTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateRepairTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateGoToBaseTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateGoToResourceExtractionTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateResourceExtractionTag>(EMassFragmentPresence::None);
	// Exclude dead entities
	EntityQuery.AddTagRequirement<FMassStateDeadTag>(EMassFragmentPresence::None);
	EntityQuery.AddTagRequirement<FMassStateAttackTag>(EMassFragmentPresence::None);
	EntityQuery.AddTagRequirement<FMassStatePauseTag>(EMassFragmentPresence::None);
	EntityQuery.AddTagRequirement<FMassStateRunTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassIsEffectAreaTag>(EMassFragmentPresence::None);
    
	EntityQuery.RegisterWithProcessor(*this);
}

void UCastingStateProcessor::InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager)
{
	Super::InitializeInternal(Owner, EntityManager);
	SignalSubsystem = UWorld::GetSubsystem<UMassSignalSubsystem>(Owner.GetWorld());

    if (SignalSubsystem && GetWorld() && GetWorld()->IsNetMode(NM_Client))
    {
        ClientSetToPlaceholderHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::ClientSetToPlaceholder)
            .AddUFunction(this, GET_FUNCTION_NAME_CHECKED(UCastingStateProcessor, HandleClientSetToPlaceholder));
    }
}

void UCastingStateProcessor::BeginDestroy()
{
    if (SignalSubsystem && ClientSetToPlaceholderHandle.IsValid())
    {
        SignalSubsystem->GetSignalDelegateByName(UnitSignals::ClientSetToPlaceholder).Remove(ClientSetToPlaceholderHandle);
        ClientSetToPlaceholderHandle.Reset();
    }
    Super::BeginDestroy();
}


void UCastingStateProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{

	// See mass_scopes: makes this processor visible as column Exclusive/UCastingStateProcessor in the CSV.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UCastingStateProcessor);

    // QUICK_SCOPE_CYCLE_COUNTER(STAT_UCastingStateProcessor_Execute);

    TimeSinceLastRun += Context.GetDeltaTimeSeconds();
    if (TimeSinceLastRun < ExecutionInterval)
    {
        return;
    }
    TimeSinceLastRun -= ExecutionInterval;

    UWorld* World = Context.GetWorld();
    if (!World)
    {
        return;
    }

    if (World->IsNetMode(NM_Client))
    {
        ExecuteClient(EntityManager, Context);
    }
    else
    {
        ExecuteServer(EntityManager, Context);
    }
}

void UCastingStateProcessor::ExecuteClient(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
    // Mirror server checks on client and update local-only flags/state
    UWorld* World = Context.GetWorld();
    if (!World) return;

    EntityQuery.ForEachEntityChunk(Context,
        [this, &EntityManager](FMassExecutionContext& ChunkContext)
    {
        const int32 NumEntities = ChunkContext.GetNumEntities();
        if (NumEntities == 0) return;

        auto StateList = ChunkContext.GetMutableFragmentView<FMassAIStateFragment>();
        const auto StatsList = ChunkContext.GetFragmentView<FMassCombatStatsFragment>();
        auto TargetList = ChunkContext.GetMutableFragmentView<FMassAITargetFragment>();

        for (int32 i = 0; i < NumEntities; ++i)
        {
            FMassAIStateFragment& StateFrag = StateList[i];
            const FMassCombatStatsFragment& StatsFrag = StatsList[i];
            FMassAITargetFragment& TargetFrag = TargetList[i];
            const FMassEntityHandle Entity = ChunkContext.GetEntity(i);

            if (DoesEntityHaveTag(EntityManager, Entity, FMassStateDeadTag::StaticStruct()))
            {
                continue;
            }
            // Set rotation flag at cast start
            //if (StateFrag.StateTimer < ExecutionInterval)
            {
                // Only request ability-facing rotation when a genuine target location exists.
                // Construction/drone units enter Casting without ever setting an ability target
                // (AbilityTargetLocation stays zero); requesting rotation there makes the base
                // yaw toward world origin and jitters the orbiting ISM (magnified by the lever arm).
                TargetFrag.bRotateTowardsAbility = !TargetFrag.AbilityTargetLocation.IsNearlyZero();
            }

            // Increase the timer by the processor interval
            StateFrag.StateTimer += ExecutionInterval;
            // End of cast on client: clear rotation flag
            if (StateFrag.StateTimer >= StatsFrag.CastTime)
            {
                //TargetFrag.bRotateTowardsAbility = false;
                // No signals on client; server will drive authoritative transitions
                if (SignalSubsystem)
                {
                    SignalSubsystem->SignalEntityDeferred(ChunkContext, UnitSignals::ClientSetToPlaceholder, Entity);
                }
                continue;
            }
        }
    });
}

void UCastingStateProcessor::HandleClientSetToPlaceholder(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
    UWorld* World = GetWorld();
    if (!World) return;

    TArray<FMassEntityHandle> EntitiesCopy = Entities;

    AsyncTask(ENamedThreads::GameThread, [this, World, EntitiesCopy]() mutable
    {
        UMassEntitySubsystem* EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>();
        if (!EntitySubsystem) return;

        FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

        for (const FMassEntityHandle& Entity : EntitiesCopy)
        {
            if (!EntityManager.IsEntityActive(Entity)) continue;

            FMassAIStateFragment* StateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity);
            FMassActorFragment* ActorFrag = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);

            if (StateFrag && ActorFrag)
            {
                AActor* Actor = ActorFrag->GetMutable();
                AUnitBase* UnitBase = Cast<AUnitBase>(Actor);

                auto& Defer = EntityManager.Defer();

                // Remove all common state tags on client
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
                Defer.RemoveTag<FMassStateGoToRepairTag>(Entity);
                Defer.RemoveTag<FMassStateRepairTag>(Entity);

                const FName Placeholder = StateFrag->PlaceholderSignal;
                
                if (Placeholder == UnitSignals::PatrolIdle)
                {
                    Defer.AddTag<FMassStatePatrolIdleTag>(Entity);
                    StateFrag->PlaceholderSignal = UnitSignals::PatrolIdle;
                    if (UnitBase) UnitBase->UnitStatePlaceholder = UnitData::PatrolIdle;
                }
                else if (Placeholder == UnitSignals::PatrolRandom)
                {
                    Defer.AddTag<FMassStatePatrolRandomTag>(Entity);
                    StateFrag->PlaceholderSignal = UnitSignals::PatrolRandom;
                    if (UnitBase) UnitBase->UnitStatePlaceholder = UnitData::PatrolRandom;
                }
                else if (Placeholder == UnitSignals::Run)
                {
                    Defer.AddTag<FMassStateRunTag>(Entity);
                    StateFrag->PlaceholderSignal = UnitSignals::Run;
                    if (UnitBase) UnitBase->UnitStatePlaceholder = UnitData::Run;
                }
                else // Default to Idle
                {
                    Defer.AddTag<FMassStateIdleTag>(Entity);
                    StateFrag->PlaceholderSignal = UnitSignals::Idle;
                    if (UnitBase) UnitBase->UnitStatePlaceholder = UnitData::Idle;
                }

                if (StateFrag->CanAttack && StateFrag->IsInitialized)
                {
                    Defer.AddTag<FMassStateDetectTag>(Entity);
                }

                StateFrag->StateTimer = 0.f;
                StateFrag->SwitchingState = false;
                if (UnitBase) UnitBase->UnitControlTimer = 0.f;
            }
        }
    });
}

void UCastingStateProcessor::ExecuteServer(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
    // Get World and Signal Subsystem once before the loop
    UWorld* World = EntityManager.GetWorld(); // Use EntityManager to get World
    if (!World) return;

    if (!SignalSubsystem) return;

    EntityQuery.ForEachEntityChunk(Context,
        [this, &EntityManager](FMassExecutionContext& ChunkContext)
    {
        const int32 NumEntities = ChunkContext.GetNumEntities();

        if (NumEntities == 0) return; // Skip empty chunks

        // Get required fragment views
        auto StateList = ChunkContext.GetMutableFragmentView<FMassAIStateFragment>();
        const auto StatsList = ChunkContext.GetFragmentView<FMassCombatStatsFragment>();
        auto TargetList = ChunkContext.GetMutableFragmentView<FMassAITargetFragment>();
        const auto ActorList = ChunkContext.GetFragmentView<FMassActorFragment>();   // optional, can be empty

        for (int32 i = 0; i < NumEntities; ++i)
        {
            const FMassEntityHandle Entity = ChunkContext.GetEntity(i);
            FMassAIStateFragment& StateFrag = StateList[i];
            const FMassCombatStatsFragment& StatsFrag = StatsList[i];
            FMassAITargetFragment& TargetFrag = TargetList[i];

            // Aimed at a unit: follow it while charging (the replication carries the location to the clients).
            if (TargetFrag.AbilityTargetEntity.IsSet())
            {
                const FTransformFragment* AimedAt = RTSUnitUtils::IsEntityUsable(EntityManager, TargetFrag.AbilityTargetEntity)
                    && !DoesEntityHaveTag(EntityManager, TargetFrag.AbilityTargetEntity, FMassStateDeadTag::StaticStruct())
                    ? EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetFrag.AbilityTargetEntity) : nullptr;
                if (AimedAt)
                {
                    TargetFrag.AbilityTargetLocation = AimedAt->GetTransform().GetLocation();
                }
                else
                {
                    TargetFrag.AbilityTargetEntity.Reset();
                }
            }

            // At cast start, set rotate towards ability flag
            //if (StateFrag.StateTimer < ExecutionInterval)
            {
                // Only request ability-facing rotation when a genuine target location exists.
                // Construction/drone units enter Casting without ever setting an ability target
                // (AbilityTargetLocation stays zero); requesting rotation there makes the base
                // yaw toward world origin and jitters the orbiting ISM (magnified by the lever arm).
                TargetFrag.bRotateTowardsAbility = !TargetFrag.AbilityTargetLocation.IsNearlyZero();
            }

            // 3. Increment cast timer. This modification stays here.
            StateFrag.StateTimer += ExecutionInterval;

            // PURE DIAGNOSTIC, no intervention - user point 8 (BroodHive stuck in casting).
            //
            // The exit below depends on `StateTimer >= CastTime`. Three things can
            // prevent that, and they need different fixes:
            //   (1) someone resets StateTimer          -> StateTimer stays small, CastDiagTimer grows
            //   (2) EndCast fires but has no effect    -> BOTH grow beyond CastTime
            //   (3) CastTime is simply too large       -> visible directly in the logged value
            // `CastDiagTimer` is therefore deliberately its OWN counter - StateTimer is the
            // suspect after all and does not work as a reference for itself.
            // A decrease of StateTimer counts as a new cast and resets the diagnostic.
            if (StateFrag.CastDiagLastStateTimer >= 0.f
                && StateFrag.StateTimer < StateFrag.CastDiagLastStateTimer)
            {
                StateFrag.CastDiagTimer = 0.f;
                StateFrag.bCastDiagReported = false;
            }
            StateFrag.CastDiagLastStateTimer = StateFrag.StateTimer;
            StateFrag.CastDiagTimer += ExecutionInterval;

            // Threshold RELATIVE to the own cast time, not absolute.
            //
            // At first a fixed 15 s was here - and exactly 15 s is the regular CastTime of many
            // buildings. The line then reported 111 "stuck" cases which in truth were normal
            // casts that had just finished (StateTimer=15.0 CastTime=15.0). An
            // absolute threshold cannot tell a stuck cast from a long one.
            if (StateFrag.CastDiagTimer >= StatsFrag.CastTime + 10.f && !StateFrag.bCastDiagReported)
            {
                StateFrag.bCastDiagReported = true;
                FString Name = TEXT("?");
                int32 Team = -1;
                if (ActorList.Num() > i)
                {
                    if (const AActor* A = ActorList[i].Get())
                    {
                        Name = A->GetName();
                        if (const AUnitBase* U = Cast<AUnitBase>(A)) Team = U->TeamId;
                    }
                }
            }

            if (SignalSubsystem)
            {
                SignalSubsystem->SignalEntityDeferred(ChunkContext, UnitSignals::SyncCastTime, Entity);
            }
            // 4. Check if cast time is finished
            
            
            if (StateFrag.StateTimer >= StatsFrag.CastTime) // Use >= for safety
            {
                // Clear rotate flag at end of cast
                //TargetFrag.bRotateTowardsAbility = false;
                TargetFrag.AbilityTargetEntity.Reset();
                if (SignalSubsystem)
                {
                    SignalSubsystem->SignalEntityDeferred(ChunkContext, UnitSignals::EndCast, Entity);
                }
                continue;
            }
        }
    }); // End ForEachEntityChunk
}
