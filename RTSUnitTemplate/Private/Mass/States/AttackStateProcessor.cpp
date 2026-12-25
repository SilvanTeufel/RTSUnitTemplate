// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/States/AttackStateProcessor.h" // Passe Pfad an
#include "MassExecutionContext.h"
#include "MassEntityManager.h"
#include "MassSignalSubsystem.h" // For damage signal

// Fragments and tags
#include "MassActorSubsystem.h"   
#include "MassMovementFragments.h"
#include "Mass/UnitMassTag.h"
#include "MassCommonFragments.h" // For transform
#include "MassActorSubsystem.h"  
#include "MassReplicationFragments.h"
#include "Mass/Replication/RTSWorldCacheSubsystem.h"
#include "Mass/Replication/UnitClientBubbleInfo.h"
// For actor cast and projectile spawn (example)
#include "MassArchetypeTypes.h"
#include "Characters/Unit/UnitBase.h"
#include "Mass/Signals/MySignals.h"
#include "Core/RTSUnitUtils.h"
#include "Mass/States/CombatPlaceholder.h"
#include "Async/Async.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "ProfilingDebugging/CsvProfiler.h"


UAttackStateProcessor::UAttackStateProcessor(): EntityQuery()
{
    ExecutionFlags = (int32)EProcessorExecutionFlags::All;
    ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::Behavior;
    ProcessingPhase = EMassProcessingPhase::PostPhysics;
    bAutoRegisterWithProcessingPhases = true;
    bRequiresGameThreadExecution = true;
}

void UAttackStateProcessor::InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager)
{
    Super::InitializeInternal(Owner, EntityManager);
    SignalSubsystem = UWorld::GetSubsystem<UMassSignalSubsystem>(Owner.GetWorld());
}


void UAttackStateProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
    EntityQuery.Initialize(EntityManager);
    EntityQuery.AddTagRequirement<FMassStateAttackTag>(EMassFragmentPresence::All);

    EntityQuery.AddRequirement<FMassAIStateFragment>(EMassFragmentAccess::ReadWrite);
    EntityQuery.AddRequirement<FMassAITargetFragment>(EMassFragmentAccess::ReadOnly);
    EntityQuery.AddRequirement<FMassCombatStatsFragment>(EMassFragmentAccess::ReadOnly);
    EntityQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadOnly);
    EntityQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadWrite);
    EntityQuery.AddRequirement<FMassNetworkIDFragment>(EMassFragmentAccess::ReadOnly);

    EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadWrite);
    EntityQuery.AddRequirement<FMassMoveTargetFragment>(EMassFragmentAccess::ReadWrite);
    EntityQuery.AddRequirement<FMassVelocityFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
    EntityQuery.AddRequirement<FMassForceFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
    EntityQuery.AddRequirement<FMassClientPredictionFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);

    EntityQuery.AddTagRequirement<FMassStateGoToBuildTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateBuildTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateGoToRepairTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateRepairTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateGoToBaseTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateGoToResourceExtractionTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateResourceExtractionTag>(EMassFragmentPresence::None);
    
    EntityQuery.AddTagRequirement<FMassStateCastingTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStatePauseTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassStateChaseTag>(EMassFragmentPresence::None); // Exclude Chase too
    EntityQuery.AddTagRequirement<FMassStateDeadTag>(EMassFragmentPresence::None); // Already excluded by other logic, but explicit
    EntityQuery.AddTagRequirement<FMassIsEffectAreaTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassRotateToMouseTag>(EMassFragmentPresence::None);
    //EntityQuery.AddTagRequirement<FRunAnimationTag>(EMassFragmentPresence::None);
    EntityQuery.AddTagRequirement<FMassRotateToMouseTag>(EMassFragmentPresence::None);
    
    EntityQuery.RegisterWithProcessor(*this);
}

void UAttackStateProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{

	// See mass_scopes: makes this processor visible as column Exclusive/UAttackStateProcessor in the CSV.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UAttackStateProcessor);

    TimeSinceLastRun += Context.GetDeltaTimeSeconds();
    if (TimeSinceLastRun < ExecutionInterval)
    {
        return; 
    }
    TimeSinceLastRun -= ExecutionInterval;
    // Ensure the member SignalSubsystem is valid (initialized in Initialize)
    if (!SignalSubsystem) return;

    UWorld* World = Context.GetWorld(); // Use Context to get World
    if (!World) return;
    EntityQuery.ForEachEntityChunk(Context,
        // Use deferred signaling via ChunkContext; do NOT dispatch AsyncTask here
        [this, World, &EntityManager](FMassExecutionContext& ChunkContext)
    {
        const int32 NumEntities = ChunkContext.GetNumEntities();
        auto StateList = ChunkContext.GetMutableFragmentView<FMassAIStateFragment>();
        const auto TargetList = ChunkContext.GetFragmentView<FMassAITargetFragment>();
        const auto StatsList = ChunkContext.GetFragmentView<FMassCombatStatsFragment>();
        const auto NetIDList = ChunkContext.GetFragmentView<FMassNetworkIDFragment>();

        const bool bIsClient = (World->GetNetMode() == NM_Client);
        const bool bIsServer = (World->GetNetMode() != NM_Client);

        auto ActorList = ChunkContext.GetMutableFragmentView<FMassActorFragment>();

        for (int32 i = 0; i < NumEntities; ++i)
        {
            FMassAIStateFragment& StateFrag = StateList[i];
            const FMassAITargetFragment& TargetFrag = TargetList[i];
            const FMassCombatStatsFragment& Stats = StatsList[i];
            const FMassEntityHandle Entity = ChunkContext.GetEntity(i);
            const FMassNetworkID& NetID = NetIDList[i].NetID;

            StateFrag.StateTimer += ExecutionInterval;

            if (bIsClient)
            {
                ClientExecute(EntityManager, ChunkContext, StateFrag, TargetFrag, Stats, Entity, i, ActorList[i].GetMutable());
            }
            
            if (bIsServer)
            {
                ServerExecute(EntityManager, ChunkContext, StateFrag, TargetFrag, Stats, Entity, i, ActorList[i].GetMutable());
            }
        }
    }); // End ForEachEntityChunk
}

void UAttackStateProcessor::ClientExecute(FMassEntityManager& EntityManager, FMassExecutionContext& Context, 
    FMassAIStateFragment& StateFrag, const FMassAITargetFragment& TargetFrag, 
    const FMassCombatStatsFragment& Stats, const FMassEntityHandle Entity, const int32 EntityIdx, AActor* Actor)
{
    UWorld* World = Context.GetWorld();
    if (!World) return;

    if (StateFrag.SwitchingStateClient)
    {
        StateFrag.SwitchingStateClient = false;
    }


    StateFrag.StateTimerClient += ExecutionInterval;

    FUnitReplicationItem* Item = nullptr;
    if (URTSWorldCacheSubsystem* CacheSubsystem = World->GetSubsystem<URTSWorldCacheSubsystem>())
    {
        if (AUnitClientBubbleInfo* Bubble = CacheSubsystem->GetBubble())
        {
            const auto NetIDList = Context.GetFragmentView<FMassNetworkIDFragment>();
            Item = Bubble->Agents.FindItemByNetID(NetIDList[EntityIdx].NetID);
            if (Item)
            {
                Item->PredictionTimer += ExecutionInterval;
            }
        }
    }

    auto TransformList = Context.GetFragmentView<FTransformFragment>();
    const FTransform& Transform = TransformList[EntityIdx].GetTransform();
    auto VelocityList = Context.GetMutableFragmentView<FMassVelocityFragment>();
    auto ForceList = Context.GetMutableFragmentView<FMassForceFragment>();
    auto PredictionList = Context.GetMutableFragmentView<FMassClientPredictionFragment>();
    auto MoveTargetList = Context.GetMutableFragmentView<FMassMoveTargetFragment>();
    FMassMoveTargetFragment& MoveTarget = MoveTargetList[EntityIdx];

    if (!Stats.bCanMoveWhileAttacking)
    {
        if (VelocityList.IsValidIndex(EntityIdx)) VelocityList[EntityIdx].Value *= 0.1f;
        if (ForceList.IsValidIndex(EntityIdx)) ForceList[EntityIdx].Value = FVector::ZeroVector;

        if (PredictionList.Num() > 0)
        {
            FMassClientPredictionFragment& Pred = PredictionList[EntityIdx];
            Pred.Location = Transform.GetLocation();
            Pred.PredDesiredSpeed = 0.f;
            Pred.bHasData = true;
            Pred.PredSource = 20; // [PredDiag]
        }
    }

    bool bIsTargetActive = EntityManager.IsEntityActive(TargetFrag.TargetEntity) && EntityManager.IsEntityBuilt(TargetFrag.TargetEntity);
    const auto CharList = Context.GetFragmentView<FMassAgentCharacteristicsFragment>();
    const FMassAgentCharacteristicsFragment* CharFragPtr = CharList.IsValidIndex(EntityIdx) ? &CharList[EntityIdx] : nullptr;
    const bool bIsFriendlyActive = EntityManager.IsEntityActive(TargetFrag.FriendlyTargetEntity);

    if (bIsFriendlyActive && !RTSUnitUtils::IsWithinFollowThreshold(EntityManager, Entity, TargetFrag, CharFragPtr, Transform.GetLocation(), MoveTarget, EntityManager.GetWorld(), FollowAcceptanceMultiplier))
    {
        if (!StateFrag.SwitchingStateClient)
        {
            StateFrag.SwitchingStateClient = true;
            StateFrag.StateTimerClient = 0.f;
            if (Item) Item->PredictionTimer = 0.f;

            RTSUnitUtils::ResolvePlaceholderAfterCombat(StateFrag, Actor);

            auto& Defer = Context.Defer();
            Defer.RemoveTag<FMassStateAttackTag>(Entity);
            Defer.AddTag<FMassStateIdleTag>(Entity);
        }
        return;
    }

    FMassCombatStatsFragment* TgtStatsPtr = bIsTargetActive ? EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(TargetFrag.TargetEntity) : nullptr;
    const bool bIsTargetDead = TgtStatsPtr && TgtStatsPtr->Health <= 0.f;

    if (!bIsTargetActive || !TargetFrag.bHasValidTarget || bIsTargetDead)
    {
        if (!StateFrag.SwitchingStateClient)
        {
            StateFrag.SwitchingStateClient = true;
            StateFrag.StateTimerClient = 0.f;
            if (Item) Item->PredictionTimer = 0.f;

            RTSUnitUtils::ResolvePlaceholderAfterCombat(StateFrag, Actor);

            auto& Defer = Context.Defer();
            if (StateFrag.CanAttack && StateFrag.IsInitialized)
            {
                Defer.AddTag<FMassStateDetectTag>(Entity);
            }
            Defer.RemoveTag<FMassStateAttackTag>(Entity);
            Defer.AddTag<FMassStateIdleTag>(Entity);
        }
        return;
    }

    const float Dist = FVector::Dist2D(Transform.GetLocation(), TargetFrag.LastKnownLocation);
    const FMassAgentCharacteristicsFragment& CharFrag = *CharFragPtr;
    // Same defect as in PauseStateProcessor (occurred there as a crash:
    // "Assertion failed: CurrentArchetype", MassEntityManager.cpp:2367): bIsTargetActive is
    // computed at the function start, between there and here lie ~45 lines with deferred
    // commands. If the target dies in that window or changes archetype, the
    // old flag still claims "active" and the access asserts. The GameThread binding
    // protects against foreign threads, not against a stale guard of our own.
    // Model for the clean variant: ChaseStateProcessor.cpp:395 checks inline at the access.
    bIsTargetActive = bIsTargetActive && RTSUnitUtils::IsEntityUsable(EntityManager, TargetFrag.TargetEntity);

    FMassAgentCharacteristicsFragment* TargetCharFrag = bIsTargetActive ? EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(TargetFrag.TargetEntity) : nullptr;
    FTransformFragment* TargetTransformFrag = bIsTargetActive ? EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetFrag.TargetEntity) : nullptr;
    const FTransform* TargetTransform = TargetTransformFrag ? &TargetTransformFrag->GetTransform() : nullptr;

    const float CombinedRadii = RTSUnitUtils::GetCombinedRadii(CharFrag, Transform, TargetCharFrag, TargetTransform, TargetFrag.LastKnownLocation);
    const float AttackRange = Stats.AttackRange + CombinedRadii;

    // The server's hysteresis keeps a unit at the range edge attacking; the client follows it (ClientServerHoldsCombat).
    if (Dist <= AttackRange || RTSUnitUtils::ClientServerHoldsCombat(EntityManager, Entity, Actor))
    {
        if (StateFrag.StateTimerClient >= Stats.AttackDuration)
        {
            if (!StateFrag.SwitchingStateClient)
            {
                StateFrag.SwitchingStateClient = true;
                StateFrag.StateTimerClient = 0.f;
                if (Item) Item->PredictionTimer = 0.f;

                auto& Defer = Context.Defer();
                if (PredictionList.Num() > 0)
                {
                    if (!Stats.bCanMoveWhileAttacking)
                    {
                        FMassClientPredictionFragment& Pred = PredictionList[EntityIdx];
                        Pred.Location = Transform.GetLocation();
                        Pred.PredDesiredSpeed = 0.f;
                        Pred.bHasData = true;
                        Pred.PredSource = 21; // [PredDiag]
                    }
                }
                Defer.RemoveTag<FMassStateAttackTag>(Entity);
                Defer.AddTag<FMassStatePauseTag>(Entity);
            }
        }
    }
    else if (!StateFrag.SwitchingStateClient)
    {
        StateFrag.SwitchingStateClient = true;
        StateFrag.StateTimerClient = 0.f;
        if (Item) Item->PredictionTimer = 0.f;

        auto& Defer = Context.Defer();
        if (PredictionList.Num() > 0)
        {
            FMassClientPredictionFragment& Pred = PredictionList[EntityIdx];
            if (const FMassMoveTargetFragment* MoveTargetFrag = EntityManager.GetFragmentDataPtr<FMassMoveTargetFragment>(Entity))
            {
                Pred.Location = MoveTargetFrag->Center;
            }
            else
            {
                Pred.Location = TargetFrag.LastKnownLocation;
            }
            Pred.PredDesiredSpeed = Stats.RunSpeed;
            Pred.bHasData = true;
            Pred.PredSource = 22; // [PredDiag]
        }
        Defer.RemoveTag<FMassStateAttackTag>(Entity);
        
        if (Stats.bCanMoveWhileAttacking)
        {
            Defer.AddTag<FMassStateRunTag>(Entity);
        }
        else
        {
            Defer.AddTag<FMassStateChaseTag>(Entity);
        }
    }
}

void UAttackStateProcessor::ServerExecute(FMassEntityManager& EntityManager, FMassExecutionContext& Context, 
    FMassAIStateFragment& StateFrag, const FMassAITargetFragment& TargetFrag, 
    const FMassCombatStatsFragment& Stats, const FMassEntityHandle Entity, const int32 EntityIdx, AActor* Actor)
{
    auto TransformList = Context.GetFragmentView<FTransformFragment>();
    const FTransform& Transform = TransformList[EntityIdx].GetTransform();
    auto VelocityList = Context.GetMutableFragmentView<FMassVelocityFragment>();
    auto ForceList = Context.GetMutableFragmentView<FMassForceFragment>();
    auto MoveTargetList = Context.GetMutableFragmentView<FMassMoveTargetFragment>();
    FMassMoveTargetFragment& MoveTarget = MoveTargetList[EntityIdx];

    if (!Stats.bCanMoveWhileAttacking)
    {
        if (VelocityList.IsValidIndex(EntityIdx)) VelocityList[EntityIdx].Value *= 0.1f;
        if (ForceList.IsValidIndex(EntityIdx)) ForceList[EntityIdx].Value = FVector::ZeroVector;
                
        MoveTarget.DesiredSpeed.Set(0.f);
        MoveTarget.IntentAtGoal = EMassMovementAction::Stand;
    }

    // Release a stuck SwitchingState - BEFORE any exit from this function.
    // The call used to be behind the "friend out of range" and "target lost" branches,
    // which set the flag themselves and then return: the unit set the flag, skipped
    // the watchdog, hit the same condition in the next tick and stayed stuck permanently.
    // The same bug was in ChaseStateProcessor and became measurable there (160 s without a
    // single position change).
    RTSUnitUtils::TickSwitchingStateWatchdog(StateFrag, ExecutionInterval);

    bool bIsTargetActive = EntityManager.IsEntityActive(TargetFrag.TargetEntity) && EntityManager.IsEntityBuilt(TargetFrag.TargetEntity);
    const auto CharList = Context.GetFragmentView<FMassAgentCharacteristicsFragment>();
    const FMassAgentCharacteristicsFragment* CharFragPtr = CharList.IsValidIndex(EntityIdx) ? &CharList[EntityIdx] : nullptr;
    const bool bIsFriendlyActive = EntityManager.IsEntityActive(TargetFrag.FriendlyTargetEntity);

    if (bIsFriendlyActive && !RTSUnitUtils::IsWithinFollowThreshold(EntityManager, Entity, TargetFrag, CharFragPtr, Transform.GetLocation(), MoveTarget, EntityManager.GetWorld(), FollowAcceptanceMultiplier))
    {
        StateFrag.SwitchingState = true;
        RTSUnitUtils::ResolvePlaceholderAfterCombat(StateFrag, Actor);

        if (SignalSubsystem)
        {
            SignalSubsystem->SignalEntityDeferred(Context, UnitSignals::SetUnitStatePlaceholder, Entity);
        }
        return;
    }

    FMassCombatStatsFragment* TgtStatsPtr = bIsTargetActive ? EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(TargetFrag.TargetEntity) : nullptr;
    const bool bIsTargetDead = TgtStatsPtr && TgtStatsPtr->Health <= 0.f;

    const bool bLostTarget = !bIsTargetActive || !TargetFrag.bHasValidTarget || bIsTargetDead;

    // An attack already running is finished instead of being aborted when the target
    // dies. Otherwise the state change resets StateTimer and a unit with a
    // long AttackDuration starts over with every new target - in the melee
    // it therefore never gets a shot off. The shot goes to LastKnownLocation.
    const bool bAttackInProgress = bFinishAttackOnTargetLoss
        && StateFrag.StateTimer > 0.f
        && StateFrag.StateTimer <= Stats.AttackDuration;

    if (bLostTarget && !bAttackInProgress)
    {
        StateFrag.SwitchingState = true;
        RTSUnitUtils::ResolvePlaceholderAfterCombat(StateFrag, Actor);

        if (SignalSubsystem)
        {
            SignalSubsystem->SignalEntityDeferred(Context, UnitSignals::SetUnitStatePlaceholder, Entity);
        }
        return;
    }

    // (Watchdog now runs further up, before the exit branches.)

    const FMassAgentCharacteristicsFragment& CharFrag = *CharFragPtr;
    // Same defect as in PauseStateProcessor (occurred there as a crash:
    // "Assertion failed: CurrentArchetype", MassEntityManager.cpp:2367): bIsTargetActive is
    // computed at the function start, between there and here lie ~45 lines with deferred
    // commands. If the target dies in that window or changes archetype, the
    // old flag still claims "active" and the access asserts. The GameThread binding
    // protects against foreign threads, not against a stale guard of our own.
    // Model for the clean variant: ChaseStateProcessor.cpp:395 checks inline at the access.
    bIsTargetActive = bIsTargetActive && RTSUnitUtils::IsEntityUsable(EntityManager, TargetFrag.TargetEntity);

    FMassAgentCharacteristicsFragment* TargetCharFrag = bIsTargetActive ? EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(TargetFrag.TargetEntity) : nullptr;
    FTransformFragment* TargetTransformFrag = bIsTargetActive ? EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetFrag.TargetEntity) : nullptr;
    const FTransform* TargetTransform = TargetTransformFrag ? &TargetTransformFrag->GetTransform() : nullptr;

    // Living target = its current position is the last known one. Without that the
    // unit attacked a frozen ghost point next to itself endlessly; detailed
    // reasoning in UPauseStateProcessor::ServerExecute. Server side only - the
    // client path lives off the replicated values.
    if (bIsTargetActive && TargetTransform)
    {
        const_cast<FMassAITargetFragment&>(TargetFrag).LastKnownLocation = TargetTransform->GetLocation();
    }

    const float Dist = FVector::Dist2D(Transform.GetLocation(), TargetFrag.LastKnownLocation);

    const float CombinedRadii = RTSUnitUtils::GetCombinedRadii(CharFrag, Transform, TargetCharFrag, TargetTransform, TargetFrag.LastKnownLocation);
    const float AttackRange = Stats.AttackRange + CombinedRadii;

    // Exit from the attack with hysteresis: entry happens at AttackRange, the
    // abort only from AttackRange * AttackRangeHysteresis. Without this gap a
    // unit at the range border flipped between attack and chase/run every tick and visibly
    // twitched although the enemy stood right next to it.
    const float BreakOffRange = AttackRange * FMath::Max(1.f, AttackRangeHysteresis);

    if (Dist <= BreakOffRange)
    {
        // --- Melee Impact Check ---
        if (StateFrag.StateTimer <= Stats.AttackDuration)
        {
            if (!Stats.bUseProjectile && !StateFrag.HasAttacked)
            {
                if (SignalSubsystem)
                {
                    SignalSubsystem->SignalEntityDeferred(Context, UnitSignals::MeleeAttack, Entity);
                }
                StateFrag.HasAttacked = true;
            }
            // Ranged with SpawnProjectileAtPercentage > 0: the shot no longer happens on
            // entry into the attack (end of the pause), but after the configured share of the
            // attack duration. HasAttacked serves as a lock so it triggers exactly once per
            // attack; in the melee branch the field has the same job.
            else if (Stats.bUseProjectile && Stats.SpawnProjectileAtPercentage > 0.f && !StateFrag.HasAttacked)
            {
                const float Share = FMath::Clamp(Stats.SpawnProjectileAtPercentage, 0.f, 1.f);
                if (StateFrag.StateTimer >= Stats.AttackDuration * Share)
                {
                    if (SignalSubsystem)
                    {
                        SignalSubsystem->SignalEntityDeferred(Context, UnitSignals::RangedAttack, Entity);
                    }
                    StateFrag.HasAttacked = true;
                }
            }
        }
        else if (!StateFrag.SwitchingState) // --- Attack Duration Over ---
        {
            StateFrag.SwitchingState = true;
            if (SignalSubsystem)
            {
                // Straggler: with a share close to 1.0 the tick can skip the threshold,
                // then the shot happens here. RangedAttack carries out the whole attack (damage,
                // abilities, projectile), so it must come before the pause signal - both
                // are delivered in this order.
                if (Stats.bUseProjectile && Stats.SpawnProjectileAtPercentage > 0.f && !StateFrag.HasAttacked)
                {
                    SignalSubsystem->SignalEntityDeferred(Context, UnitSignals::RangedAttack, Entity);
                }
                SignalSubsystem->SignalEntityDeferred(Context, UnitSignals::Pause, Entity);
            }
            StateFrag.HasAttacked = false;
        }
    }
    else if (!StateFrag.SwitchingState)
    {
        StateFrag.SwitchingState = true;
        if (SignalSubsystem)
        {
            if (Stats.bCanMoveWhileAttacking)
            {
                SignalSubsystem->SignalEntityDeferred(Context, UnitSignals::Run, Entity);
            }
            else
            {
                SignalSubsystem->SignalEntityDeferred(Context, UnitSignals::Chase, Entity);
            }
        }
    }
}

// float UAttackStateProcessor::GetCombinedRadii...