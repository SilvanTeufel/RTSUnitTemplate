// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "MassEntityQuery.h"
#include "MassProjectileMovementProcessor.generated.h"

/**
 * Processor for projectile movement.
 */
UCLASS()
class RTSUNITTEMPLATE_API UMassProjectileMovementProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UMassProjectileMovementProcessor();

protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

private:
	FMassEntityQuery EntityQuery;

	// Counter for [TrailDiag]. Deliberately NOT static: that lives as long as the process and would
	// stay silent after eight shots until the editor restart - the same mistake that made the
	// server rotation drop out (see MassRotateToMouseProcessor.h). As a member it belongs
	// to the world and restarts with every PIE session.
	int32 TrailDiagFlightCount = 0;
};
