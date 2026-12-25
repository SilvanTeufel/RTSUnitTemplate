// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "MassEntityTypes.h"
#include "MassCommonFragments.h"
// === ADD THIS INCLUDE ===
#include "MassSignalTypes.h" // Contains FMassSignalPayloadBase
// ================================
#include "Core/UnitData.h" // Your enum etc.
#include "MassEntityQuery.h"
#include "AttackStateProcessor.generated.h"

// Forward decls for fragments, tags and systems
struct FMassExecutionContext;
struct FMassStateAttackTag;
struct FMassAIStateFragment;
struct FMassAITargetFragment;
struct FMassCombatStatsFragment;
struct FMassAgentCharacteristicsFragment;
struct FMassVelocityFragment;
struct FMassActorFragment;
struct FTransformFragment;
struct FMassStatePauseTag;
struct FMassStateChaseTag;
struct FMassStateIdleTag; // In case the target is lost
class UMassSignalSubsystem; // For damage signals

// Example of a signal payload struct (optional, but good for clear data passing)
USTRUCT()
struct FMassDamageSignalPayload
{
    GENERATED_BODY()

    UPROPERTY()
    float DamageAmount = 0.f;

    UPROPERTY()
    bool bIsMagicDamage = false; // Or DamageType enum

    UPROPERTY()
    FMassEntityHandle Instigator; // Who caused the damage?
};


UCLASS()
class RTSUNITTEMPLATE_API UAttackStateProcessor : public UMassProcessor
{
    GENERATED_BODY()

public:
    UAttackStateProcessor();

protected:
    virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
    virtual void InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager) override;
    virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

    UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
    float ExecutionInterval = 0.1f;

    /**
     * Hysteresis for the transition attack -> chase/run.
     *
     * Entering the attack happens at Dist <= AttackRange, leaving used to run at exactly
     * the same threshold. A unit right at the range limit therefore flipped every tick
     * between attack and chase - visible as
     * twitching in the animation although the enemy stands right next to it.
     * The attack is now only aborted at AttackRange * this factor.
     */
    UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate, meta = (ClampMin = "1.0"))
    float AttackRangeHysteresis = 1.15f;

    /**
     * Lets an already started attack run to the end if the target dies in between,
     * instead of aborting immediately.
     *
     * Without this, a unit with a long AttackDuration (siege cannon) never got to
     * shoot in the melee: target dies during aiming -> abort -> state change sets
     * StateTimer to 0 -> next target -> from the start. The shot now goes to the last
     * known position; after that the normal pause transition applies.
     */
    UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
    bool bFinishAttackOnTargetLoss = true;

    static float GetCombinedRadii(const FMassAgentCharacteristicsFragment& AttackerChar, const FTransform& AttackerTransform,
                                  const FMassAgentCharacteristicsFragment* TargetChar, const FTransform* TargetTransform,
                                  const FVector& TargetLocation);
	
    void ClientExecute(FMassEntityManager& EntityManager, FMassExecutionContext& Context, FMassAIStateFragment& StateFrag, const FMassAITargetFragment& TargetFrag, const FMassCombatStatsFragment& Stats, const FMassEntityHandle Entity, const int32 EntityIdx, AActor* Actor);
    void ServerExecute(FMassEntityManager& EntityManager, FMassExecutionContext& Context, FMassAIStateFragment& StateFrag, const FMassAITargetFragment& TargetFrag, const FMassCombatStatsFragment& Stats, const FMassEntityHandle Entity, const int32 EntityIdx, AActor* Actor);

private:
    FMassEntityQuery EntityQuery;

    float TimeSinceLastRun = 0.0f;
    
    // Cached Subsystem Pointer
    UPROPERTY(Transient)
    TObjectPtr<UMassSignalSubsystem> SignalSubsystem;

    float FollowAcceptanceMultiplier = 6.f;
};