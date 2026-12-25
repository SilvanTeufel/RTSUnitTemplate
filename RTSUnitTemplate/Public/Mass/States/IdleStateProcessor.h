// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "MassCommonTypes.h"
#include "MassSignalSubsystem.h"
#include "Core/RTSUnitUtils.h"
#include "MassEntityQuery.h"
#include "IdleStateProcessor.generated.h"

// Forward declare Fragments and Tags used
struct FMassEntityManager;
struct FMassAITargetFragment;
struct FMassAIStateFragment;
struct FMassCombatStatsFragment;
struct FMassAgentCharacteristicsFragment;
struct FMassPatrolFragment;
struct FMassStateTimerFragment;
struct FMassUnitPathFragment;
struct FMassStateIdleTag;
struct FMassStateChaseTag;
struct FMassStateRunTag;
struct FMassStatePauseTag;
struct FMassStatePatrolRandomTag;
struct FMassStatePatrolIdleTag;
struct FMassStateCastingTag;
struct FMassStateIsAttackedTag;
struct FMassStateGoToBaseTag;
struct FMassStateGoToBuildTag;
struct FMassStateBuildTag;
struct FMassStateGoToResourceExtractionTag;
struct FMassStateResourceExtractionTag;
struct FMassStateDetectTag;
struct FMassVelocityFragment;
struct FTransformFragment;


UCLASS()
class RTSUNITTEMPLATE_API UIdleStateProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UIdleStateProcessor();

protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;
	void ExecuteClient(FMassEntityManager& EntityManager, FMassExecutionContext& Context);
	void ExecuteServer(FMassEntityManager& EntityManager, FMassExecutionContext& Context);

	void SwitchToChaseState(FMassEntityManager& EntityManager, FMassExecutionContext& Context, const FMassEntityHandle Entity, FMassAIStateFragment& StateFrag);
	void SwitchToPauseState(FMassEntityManager& EntityManager, FMassExecutionContext& Context, const FMassEntityHandle Entity, FMassAIStateFragment& StateFrag);
	void SwitchToRunState(FMassEntityManager& EntityManager, FMassExecutionContext& Context, const FMassEntityHandle Entity, FMassAIStateFragment& StateFrag);
	void SwitchToPatrolRandomState(FMassEntityManager& EntityManager, FMassExecutionContext& Context, const FMassEntityHandle Entity, FMassAIStateFragment& StateFrag);

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	float ExecutionInterval = 0.1f;
	
private:
	FMassEntityQuery EntityQuery;

	float TimeSinceLastRun = 0.0f;
	float FollowAcceptanceMultiplier = 6.f;
	float TresholdAcceptanceMultiplier = 6.f;

	/**
	 * Margin on the return threshold while resting (hysteresis).
	 *
	 * Entry and exit threshold were identical: as soon as a resting unit was further than
	 * SlackRadius * TresholdAcceptanceMultiplier from its home point, it walked back.
	 * But that is exactly how far avoidance pushes it when units stand close together or at a
	 * building - the unit walked back, was pushed again, walked back: the
	 * observed oscillation. While UnitMovingAvoidanceProcessor skips resting units (Action=Stand),
	 * this no longer applies to the unit walking back, so it keeps being
	 * pushed.
	 *
	 * With the margin the displacement has to be clearly larger than the arrival tolerance before
	 * it walks back at all. 1.0 restores the old behavior.
	 */
	UPROPERTY(EditDefaultsOnly, Category = "AI")
	float IdleReturnHysteresis = 2.5f;

	/** Same for followers (server): smaller, so they walk back to their follow slot after a fight. */
	UPROPERTY(EditDefaultsOnly, Category = "AI")
	float FollowReturnHysteresis = 1.5f;
	// --- Configuration values ---
	// Better: read these values from a shared fragment (e.g. FMassAIConfigSharedFragment)
	UPROPERTY(EditDefaultsOnly, Category = "AI")
	bool bSetUnitsBackToPatrol = true;

	UPROPERTY(EditDefaultsOnly, Category = "AI")
	float SetUnitsBackToPatrolTime = 3.f;

	UPROPERTY(Transient)
	TObjectPtr<UMassSignalSubsystem> SignalSubsystem;
};