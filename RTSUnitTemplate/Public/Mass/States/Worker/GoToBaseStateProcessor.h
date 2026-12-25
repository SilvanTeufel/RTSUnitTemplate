// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "MassSignalSubsystem.h"
#include "MassEntityQuery.h"
#include "GoToBaseStateProcessor.generated.h"

/**
 * 
 */
UCLASS()
class RTSUNITTEMPLATE_API UGoToBaseStateProcessor : public UMassProcessor
{
	GENERATED_BODY()

	UGoToBaseStateProcessor();
public:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

	void ExecuteClient(FMassEntityManager& EntityManager, FMassExecutionContext& Context);
	void ExecuteServer(FMassEntityManager& EntityManager, FMassExecutionContext& Context);
	
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	float ExecutionInterval = 0.1f;

	// Must match UUnitStateProcessor::ArrivalDistanceMultiplier so client-predicted stop point
	// lands where the server actually halts (server uses this * MovementAcceptanceRadius).
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	float ArrivalDistanceMultiplier = 5.f;

	// --- Crowd settle (server) ---
	// When many workers return to a depleted base they pile up and the outer ones can never reach
	// the tight arrival ring, so they push against the crowd forever (Run-jitter, never Idle).
	// A worker that is already near the base (within ArrivalDistance * this multiplier) but is
	// effectively blocked (2D speed below the threshold for at least MinStateTime in GoToBase) is
	// treated as arrived: it runs the normal ReachedBase path (deposits its load, re-evaluates work,
	// goes Idle when nothing is left). Harmless during active mining (deposit + reassign still fire).
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	float CrowdSettleRadiusMultiplier = 4.0f;

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	float CrowdSettleSpeedThreshold = 50.f;

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	float CrowdSettleMinStateTime = 1.5f;

	// --- Diagnostic #150 (worker with resource spins on the spot) ---
	// The crowd settle above only catches blockages NEAR THE BASE. Whoever gets stuck on the way
	// has no exit, because the MoveTarget is deliberately no longer updated here (R105).
	// These two values only control a log line, they do NOT affect behavior.
	// Remove again before shipping.
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	float StuckLogSpeedThreshold = 50.f;

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	float StuckLogIntervalSeconds = 10.f;

	// --- Path-end settle (variant b of #150) ---
	// Measured: a worker stood for 150 s, 784 away from its base but only 12
	// units from its own MoveTarget.Center. The server clamps Center to the
	// path end; if the path does not reach the base, the unit has arrived at a target
	// that the state machine never accepts as arrival. A new target does not help - the
	// server clamps again immediately. Hence the same exit as with the crowd settle.
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	float PathEndSettleRadius = 150.f;

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	float PathEndSettleMinStateTime = 8.f;

private:
	FMassEntityQuery EntityQuery;

	float TimeSinceLastRun = 0.0f;

	UPROPERTY(Transient)
	TObjectPtr<UMassSignalSubsystem> SignalSubsystem;
};