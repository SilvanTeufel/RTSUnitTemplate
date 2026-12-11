// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "MassEntityQuery.h"
#include "FlamethrowerProcessor.generated.h"

/**
 * Flamethrower units (FMassFlamethrowerFragment, AUnitBase::Flamethrower).
 *
 * A unit flames while it is in Attack or Pause state and its target is within attack range - on every machine, from
 * the state the server replicates anyway, so the flame needs no network traffic of its own.
 * - Server: every rts.Flame.DamageInterval seconds everything hostile inside the cone takes damage and starts burning;
 *   burning units take damage over time. Damage is collected per victim and applied once per interval.
 * - Every machine with a screen: one instanced flame plane per flame (UFlamethrowerSubsystem), and the burn end time
 *   written into the victims' material (custom data 43) so they glow and flicker until it runs out.
 * Neighbours are found through a uniform grid that is built once per interval, so the cost grows with the number of
 * units, not with flamers x units.
 */
UCLASS()
class RTSUNITTEMPLATE_API UFlamethrowerProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UFlamethrowerProcessor();

protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

private:
	FMassEntityQuery FlamerQuery;
	FMassEntityQuery UnitQuery;

	float DamageAccumulator = 0.f;
	float ApplyAccumulator = 0.f;
	float SoundBudgetTime = 0.f;
	int32 SoundsThisWindow = 0;
};
