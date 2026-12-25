// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "MassSignalSubsystem.h"
#include "MassEntityQuery.h"
#include "PreventIdlingProcessor.generated.h"

struct FMassExecutionContext;
struct FMassAIStateFragment;
struct FMassAITargetFragment;
struct FMassPatrolFragment;
struct FMassPreventIdlingTag;
struct FMassStateIdleTag;
struct FMassStatePatrolIdleTag;

/**
  * Brings units standing around back onto patrol.
  *
  * Runs exclusively via FMassPreventIdlingTag. The tag is set by
  * UMassActorBindingComponent when creating the entity if the spawn row has
  * bPreventIdling set - off by default, a project without this
  * checkbox notices nothing of this processor.
  *
  * There are two ways into standstill, and neither resolves by itself:
  *  - PatrolIdle: the prescribed standing pause at the waypoint. It only ends
  *    once RandomPatrolMin/MaxIdleTime have elapsed AND the roll against
  *    IdleChance falls.
  *  - Idle: the fallback state after combat. If the target dies during a
  *    chase, PlaceholderSignal stays on Idle and the unit
  *    waits until a new enemy happens to walk into sight. For this case
  *    IdleStateProcessor already has bSetUnitsBackToPatrol - but the value
  *    is hard set to false on binding and is therefore without effect.
  *
  * Nothing is bypassed: the processor sends the same signal PISwitcher that
  * the unit would have triggered itself in the normal case. It only shortens the
  * waiting time to MaxIdleSeconds.
  */
UCLASS()
class RTSUNITTEMPLATE_API UPreventIdlingProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UPreventIdlingProcessor();

protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

	/** Tick rate of the processor. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	float ExecutionInterval = 0.5f;

	/**
	  * Minimum standing time before intervening, measured by FMassAIStateFragment::StateTimer.
	  *
	  * Deliberately set to 0. The timer is reset on every entry into the state,
	  * and units in combat switch between states so often that it practically
	  * never gets beyond fractions of a second.
	  * Measured with a value of 1.5: every single seen unit fell through
	  * this check, making the feature completely ineffective. Anyone entering
	  * something greater than 0 here effectively switches it off again.
	  */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate, meta = (ClampMin = "0.0"))
	float MaxIdleSeconds = 0.f;

	/**
	  * Sets PlaceholderSignal to PatrolRandom.
	  *
	  * Without it the processor only treats the symptom: the unit starts walking,
	  * but after the next fight falls back into the same Idle, because the
	  * placeholder stayed there.
	  */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	bool bRepairPlaceholderSignal = true;

	/** Temporary: writes a line "PREVIDLE ..." with the abort reasons every 3 s. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	bool bDebugLog = false;

private:
	/** Standing pause at the waypoint. */
	FMassEntityQuery PatrolIdleQuery;

	/** Fallback state after combat. */
	FMassEntityQuery IdleQuery;

	float TimeSinceLastRun = 0.0f;

	void RunQuery(FMassEntityQuery& Query, FMassExecutionContext& Context);

	// Diagnostics: counts per pass why a unit was not nudged.
	FString DbgReport() const;
	float DbgLogAccu = 0.f;
	int32 DbgSeen = 0;
	int32 DbgSwitching = 0;
	int32 DbgHasTarget = 0;
	int32 DbgNoWaypoint = 0;
	int32 DbgTooEarly = 0;
	int32 DbgSignalled = 0;

	UPROPERTY(Transient)
	TObjectPtr<UMassSignalSubsystem> SignalSubsystem;
};
