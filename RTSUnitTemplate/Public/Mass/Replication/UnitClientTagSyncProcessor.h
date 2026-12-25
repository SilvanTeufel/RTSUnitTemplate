// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "MassSignalProcessorBase.h"
#include "MassEntityTypes.h"
#include "Core/UnitData.h"
#include "MassEntityQuery.h"
#include "UnitClientTagSyncProcessor.generated.h"

class AAbilityUnit;
struct FMassSignalNameLookup;

UCLASS()
class RTSUNITTEMPLATE_API UUnitClientTagSyncProcessor : public UMassSignalProcessorBase
{
	GENERATED_BODY()
public:
	UUnitClientTagSyncProcessor();

	// Toggle debug logging for this processor at runtime
	bool bShowLogs = false;

protected:
	virtual void InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;
	virtual void SignalEntities(FMassEntityManager& EntityManager, FMassExecutionContext& Context, FMassSignalNameLookup& EntitySignals) override;

private:
	FMassEntityQuery EntityQuery;

	// Own query for signal handling.
	//
	// EntityQuery excludes NeedsInitialKick and Frozen - for ticked operation that is
	// right, but fatal for a ONE-TIME signal: UnitSpawned fires exactly once, and
	// whoever misses it never gets it again. If the entity still carries the
	// kick tag in this frame, it drops out of the query and stays without state and without tags on the client.
	FMassEntityQuery SpawnSignalQuery;
	FMassEntityQuery InitialKickCleanupQuery;
	FMassEntityQuery LoadingTagCleanupQuery;

	TEnumAsByte<UnitData::EState> ComputeState(const FMassEntityManager& EntityManager, const FMassEntityHandle& Entity, const struct FMassAIStateFragment* StateFrag, const struct FMassCombatStatsFragment* CombatStatsFrag, class AUnitBase* UnitBase) const;

	// Apply to owning actor if it's an AbilityUnit
	void ApplyStateToActor(AAbilityUnit* AbilityUnit, TEnumAsByte<UnitData::EState> NewState) const;

	void HandleUnitSpawned(FMassEntityHandle Entity, FMassEntityManager& EntityManager);
};
