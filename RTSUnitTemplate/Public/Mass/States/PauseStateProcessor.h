// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "MassSignalSubsystem.h"
#include "MassEntityQuery.h"
#include "PauseStateProcessor.generated.h"

class UMassSignalSubsystem;
class UMassEntitySubsystem;
struct FMassExecutionContext;
struct FMassStatePauseTag;
struct FMassAIStateFragment;
struct FMassAITargetFragment;
struct FMassCombatStatsFragment;
struct FMassAgentCharacteristicsFragment;
struct FMassEntityHandle;
struct FMassStateAttackTag;
struct FMassStateChaseTag;

UCLASS()
class RTSUNITTEMPLATE_API UPauseStateProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UPauseStateProcessor();

protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;
	
	// Handler for the shot signal
	UFUNCTION()
	void OnProjectileSignalReceived(FName SignalName, const TArray<FMassEntityHandle>& Entities);

	// Encapsulation of the spawn logic
	void ExecuteProjectileSpawn(FMassEntityManager& EntityManager, const FMassEntityHandle Entity);

	static float GetCombinedRadii(const FMassAgentCharacteristicsFragment& AttackerChar, const FTransform& AttackerTransform, 
								  const FMassAgentCharacteristicsFragment* TargetChar, const FTransform* TargetTransform, 
								  const FVector& TargetLocation);

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	float ExecutionInterval = 0.1f;

	/**
	 * Lets an already running attack pause run to completion if the target dies
	 * in between, instead of aborting immediately.
	 *
	 * The shot of a projectile unit does NOT fall in the Attack state but at the end of
	 * this pause (UnitSignals::RangedAttack). The ResonanceCannon had a
	 * PauseDuration of 3 s - so it has to keep the same target alive for three seconds.
	 * If it died earlier, the state aborted, StateTimer went to 0 and the cannon started
	 * from scratch on the next target: in a melee it thereby never got to shoot.
	 */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	bool bFinishPauseOnTargetLoss = true;

	/**
	 * Hysteresis for leaving Pause towards Chase/Run - the same dead band as
	 * in AttackStateProcessor, so that a unit at the range limit does not flicker between
	 * the states and lose its attack cycle each time.
	 */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate, meta = (ClampMin = "1.0"))
	float AttackRangeHysteresis = 1.15f;

	/**
	 * Small ABSOLUTE margin on the range before Pause sends the unit off again.
	 *
	 * Creates the dead band between "Chase has arrived" (Dist <= AttackRange) and "Pause
	 * sends off again" (Dist > AttackRange). Without it both thresholds are complementary and
	 * a unit on the edge constantly tips back and forth.
	 * Deliberately absolute and small: multiplicative on THIS side parked the units visibly
	 * at a distance (at range 900, 15 % is a whole 135 units), multiplicative on the
	 * CHASE side demanded physically impossible proximity and let them chase forever.
	 */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate, meta=(ClampMin="0.0"))
	float PauseRechaseEpsilon = 25.f;

private:
	void ServerExecute(FMassEntityManager& EntityManager, FMassExecutionContext& Context, 
		FMassAIStateFragment& StateFrag, const FMassAITargetFragment& TargetFrag, 
		const FMassCombatStatsFragment& CombatStats, const FMassEntityHandle Entity, const int32 EntityIdx, AActor* Actor);

	void ClientExecute(FMassEntityManager& EntityManager, FMassExecutionContext& Context, 
		FMassAIStateFragment& StateFrag, const FMassAITargetFragment& TargetFrag, 
		const FMassCombatStatsFragment& CombatStats, const FMassEntityHandle Entity, const int32 EntityIdx, AActor* Actor);

	void ApplyAttackStopLogic(FMassExecutionContext& Context, 
		const FMassCombatStatsFragment& Stats, const FMassAITargetFragment& TargetFrag, 
		const FMassEntityHandle Entity, const int32 EntityIdx);

	FMassEntityQuery EntityQuery;

	float TimeSinceLastRun = 0.0f;


	UPROPERTY(Transient)
	TObjectPtr<UMassSignalSubsystem> SignalSubsystem;

	UPROPERTY(Transient)
	TObjectPtr<UMassEntitySubsystem> EntitySubsystem;

	FDelegateHandle ProjectileSignalDelegateHandle;

	float FollowAcceptanceMultiplier = 6.f;
};
