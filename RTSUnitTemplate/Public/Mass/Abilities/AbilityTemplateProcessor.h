// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "AbilityTemplateProcessor.generated.h"

/**
 * Re-applies the abilities chosen in the AbilityChooser to units that only get enough points
 * later.
 *
 * Deliberately runs slowly: the template rarely changes, and it only needs checking whether
 * a unit has points by now. Every few seconds is entirely enough for that.
 *
 * bRequiresGameThreadExecution is on because GAS data of other actors is touched here -
 * that is the same reason the CurrentArchetype assert used to hit.
 */
UCLASS()
class RTSUNITTEMPLATE_API UAbilityTemplateProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UAbilityTemplateProcessor();

protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

	/** Interval between two passes in seconds. */
	UPROPERTY(EditAnywhere, Category = "RTSUnitTemplate")
	float ExecutionInterval = 5.f;

private:
	FMassEntityQuery EntityQuery;
	float TimeSinceLastRun = 0.f;
};
