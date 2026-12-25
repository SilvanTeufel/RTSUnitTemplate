// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "MassEntityTypes.h"         // Required for FMassEntityQuery
#include "MassSignalSubsystem.h"
#include "MassEntityQuery.h"
#include "GoToResourceExtractionStateProcessor.generated.h"

// Forward declaration
struct FMassExecutionContext;

/**
 * Processor for units moving towards a resource node to start extraction.
 * Checks for arrival and signals when the unit is close enough.
 */
UCLASS()
class RTSUNITTEMPLATE_API UGoToResourceExtractionStateProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UGoToResourceExtractionStateProcessor();

protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

	void ExecuteServer(FMassEntityManager& EntityManager, FMassExecutionContext& Context);
	void ExecuteClient(FMassEntityManager& EntityManager, FMassExecutionContext& Context);

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	float ExecutionInterval = 0.1f;

	// Must match UUnitStateProcessor::ArrivalDistanceMultiplier so client-predicted stop point
	// lands where the server actually halts (server uses this * MovementAcceptanceRadius).
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	float ArrivalDistanceMultiplier = 5.f;

	/**
	 * From which deviation between move target and resource position it is set anew.
	 *
	 * MUST stay clearly above 0: `UpdateMoveTarget` calls `CreateNewAction` internally,
	 * called every tick it restarts the movement endlessly and the worker never gets going.
	 * That is exactly why the call was commented out here. Leaving it out entirely is equally wrong -
	 * then a newly assigned worker keeps the OLD target. Measured: 8 of 19
	 * stall reports with about 1700 units of deviation.
	 */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate, meta=(ClampMin="50.0"))
	float WorkerRetargetTolerance = 250.f;

	/**
	 * Multiple of `ResourceArrivalDistance` up to which a worker stuck at the end of the path
	 * counts as arrived.
	 *
	 * Background: `UnitMovementProcessor.cpp:488` considers the worker arrived as soon as he
	 * reaches `MoveTarget.Center` - and there (line 726) Center is clamped to the end of the WALKABLE
	 * path. This processor, however, waits for the REAL node. If the navmesh does not
	 * reach close enough, the two contradict each other permanently and the worker stands until the
	 * game ends. Measured over 2 runs: median distance 294 at arrival radius 125.
	 *
	 * 3.0 covers this median with reserve, without a worker "arriving" from across the
	 * map. The intervention only takes hold after 8 seconds without progress anyway.
	 */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate, meta=(ClampMin="1.0"))
	float StuckArrivalFactor = 3.f;
	
private:
	FMassEntityQuery EntityQuery;

	float TimeSinceLastRun = 0.0f;

	UPROPERTY(Transient)
	TObjectPtr<UMassSignalSubsystem> SignalSubsystem;
};