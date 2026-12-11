// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "MassSignalSubsystem.h"
#include "MassEntityQuery.h"
#include "GoToRepairStateProcessor.generated.h"

UCLASS()
class RTSUNITTEMPLATE_API UGoToRepairStateProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UGoToRepairStateProcessor();
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

	void ExecuteServer(FMassEntityManager& EntityManager, FMassExecutionContext& Context);
	void ExecuteClient(FMassEntityManager& EntityManager, FMassExecutionContext& Context);

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	float ExecutionInterval = 0.1f;

	/** Repair slot search: angle step (degrees) around the building, starting at the worker's own side. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	float RepairSlotAngleStep = 15.f;

	/** A worker counts as arrived at its repair slot within this distance (uu). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	float RepairSlotArrivalDistance = 60.f;

	/** In repair reach but not at the slot for this long (s, e.g. blocked by other units): start repairing anyway. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	float RepairSlotMaxWait = 1.5f;

	/**
	 * A slot may lie this much (uu) beyond the normal repair reach when the navmesh closer to the building is building
	 * obstacle area (NavArea_Obstacle, e.g. between two buildings): UnitSoftAvoidanceProcessor pushes every unit out of
	 * that area, so a worker repairing there slid away and walked back over and over (reported 04.12.2026).
	 */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	float RepairSlotMaxExtraReach = 250.f;

	/** Radial step (uu) of the slot search outwards from the building. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	float RepairSlotRadiusStep = 40.f;

private:
	FMassEntityQuery EntityQuery;
	/** Workers already repairing: their positions are taken slots. */
	FMassEntityQuery RepairingQuery;
	float TimeSinceLastRun = 0.0f;
	UPROPERTY(Transient)
	TObjectPtr<UMassSignalSubsystem> SignalSubsystem;
};
