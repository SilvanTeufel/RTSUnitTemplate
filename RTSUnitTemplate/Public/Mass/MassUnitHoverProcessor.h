// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "MassEntityQuery.h"
#include "MassEntityTypes.h"
#include "UObject/WeakObjectPtr.h"
#include "MassUnitHoverProcessor.generated.h"

class AMassUnitBase;
class USkeletalMeshComponent;
class UMassSignalSubsystem;

/**
 * Processor that handles hover detection for Mass units and buildings.
 * Runs on the local client and triggers CustomOverlapStart/End on the unit actors via signals.
 */
UCLASS()
class RTSUNITTEMPLATE_API UMassUnitHoverProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UMassUnitHoverProcessor();

protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void BeginDestroy() override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

	UPROPERTY()
	FMassEntityHandle LastHoveredEntity;

	UPROPERTY()
	UMassSignalSubsystem* SignalSubsystem = nullptr;

	FMassEntityQuery EntityQuery;
	float AccumulatedTime = 0.f;

	/**
	 * Interval between two hover checks in seconds.
	 *
	 * Was fixed at 0.1 s (10 Hz) until 21.09.2026. That is up to 100 ms between
	 * mouse movement and detection - noticeable as sluggishness, and exactly that was the complaint.
	 * 0.05 s halves the waiting time; together with excluding dead entities (see
	 * ConfigureQueries) the processor still costs no more than before.
	 *
	 * Overridable at runtime via rts.hover.interval so the price can be measured
	 * without rebuilding.
	 */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate|Performance")
	float HoverUpdateInterval = 0.02f;

	/** Timer of the diagnostic from rts.hover.diag. */
	float HoverDiagTime = 0.f;

	/** Last measurement: checked entities and duration. See rts.hover.diag. */
	int32 LastCheckedEntities = 0;
	float LastCheckMilliseconds = 0.f;

	UFUNCTION()
	void HandleCustomOverlapStart(FName SignalName, TArray<FMassEntityHandle>& Entities);

	UFUNCTION()
	void HandleCustomOverlapEnd(FName SignalName, TArray<FMassEntityHandle>& Entities);

	FDelegateHandle CustomOverlapStartDelegateHandle;
	FDelegateHandle CustomOverlapEndDelegateHandle;

	UPROPERTY(EditAnywhere, Category = "RTS|Hover")
	bool bSetCustomDataValue = true;
};
