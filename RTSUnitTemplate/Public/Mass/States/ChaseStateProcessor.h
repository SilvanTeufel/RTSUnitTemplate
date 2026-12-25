// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "MassSignalSubsystem.h"
#include "Core/RTSUnitUtils.h"
#include "MassEntityQuery.h"
#include "ChaseStateProcessor.generated.h"

struct FMassEntityManager;
struct FMassExecutionContext;
struct FMassStateChaseTag; // Tag for this state
struct FMassAIStateFragment;
struct FMassAITargetFragment;
struct FMassTransformFragment;
struct FMassCombatStatsFragment;
struct FMassMoveTargetFragment;
struct FMassAgentCharacteristicsFragment;
struct FMassEntityHandle;
struct FMassStatePauseTag; // Zielzustand
struct FMassStateIdleTag; // Zielzustand

UCLASS()
class RTSUNITTEMPLATE_API UChaseStateProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UChaseStateProcessor();

protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

	void ExecuteClient(FMassEntityManager& EntityManager, FMassExecutionContext& Context);
	void ExecuteServer(FMassEntityManager& EntityManager, FMassExecutionContext& Context);

	void SwitchToPlaceholderState(FMassEntityManager& EntityManager, FMassExecutionContext& Context, const FMassEntityHandle Entity, FMassAIStateFragment& StateFrag, AActor* UnitActor);
	// void CalculateRadii(const FMassEntityManager& EntityManager, const FMassEntityHandle TargetEntity,
	//					const FMassAgentCharacteristicsFragment& AttackerChar, const FTransform& AttackerTransform,
	//					const FVector& TargetLocation, float& OutAttackerRadius, float& OutTargetRadius) const;
	
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	float ExecutionInterval = 0.1f;

	/**
	 * Share of the attack range at which Chase counts as "arrived".
	 *
	 * MUST STAY 1.0 unless there is a compelling reason. A value < 1 requires the
	 * unit to get CLOSER than its attack range - and that can be physically impossible:
	 * the range is computed as AttackRange + sum of radii, for a melee fighter with
	 * range 200 and radius sum 150, 0.9 demands a whole 35 units more closeness that collision
	 * and separation do not allow at all. The unit then chases forever without ever arriving -
	 * reported as "they see the enemy but never get into attack range".
	 * The necessary dead band against flipping back and forth sits on the pause side instead
	 * (PauseRechaseEpsilon), where it does not force any closing in.
	 */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate, meta=(ClampMin="0.1", ClampMax="1.0"))
	float ChaseArrivalRangeFactor = 1.0f;

private:
	FMassEntityQuery EntityQuery;

	float TimeSinceLastRun = 0.0f;

	UPROPERTY(Transient)
	TObjectPtr<UMassSignalSubsystem> SignalSubsystem;
};