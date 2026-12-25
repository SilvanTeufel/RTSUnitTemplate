// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "MassEntityQuery.h"
#include "GameModes/ResourceGameMode.h"
#include "UnitActorToFragmentSyncProcessor.generated.h"

class AUnitBase;
class AEffectArea;
struct FMassEntityManager;
struct FMassEntityHandle;
struct FMassCombatStatsFragment;
struct FMassAgentCharacteristicsFragment;
struct FMassAIStateFragment;
struct FMassVisibilityFragment;
struct FMassPatrolFragment;
struct FMassMoveTargetFragment;
struct FMassAITargetFragment;
struct FEffectAreaImpactFragment;
struct FTransformFragment;

/**
 * Processor to synchronize data from AUnitBase actors to Mass fragments locally on both Server and Client.
 * This allows reducing the network payload by not replicating data that is already replicated via the Actor system.
 */
UCLASS()
class RTSUNITTEMPLATE_API UUnitActorToFragmentSyncProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UUnitActorToFragmentSyncProcessor();

	
protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

	FMassEntityQuery EntityQuery;
	


private:
	void SyncCombatStats(const AUnitBase& Unit, FMassCombatStatsFragment& CombatStatsFragment);
	void SyncCharacteristics(const AUnitBase& Unit, FMassAgentCharacteristicsFragment& CharacteristicsFragment);
	void SyncAIState(const AUnitBase& Unit, FMassAIStateFragment& AIStateFragment, FMassCombatStatsFragment& CombatStatsFragment);
	void SyncMoveTarget(const AUnitBase& Unit, FMassMoveTargetFragment& MoveTargetFragment);
	void SyncAITarget(const AUnitBase& Unit, FMassAITargetFragment& AITarget, FMassEntityManager& EntityManager);
	void SyncVisibility(const AUnitBase& Unit, FMassVisibilityFragment& VisibilityFragment);
	void SyncVisualEffect(const AUnitBase& Unit, FMassVisualEffectFragment& VisualEffectFragment,
	                      const struct FMassAgentCharacteristicsFragment* Characteristics = nullptr);
	void SyncPatrol(const AUnitBase& Unit, FMassPatrolFragment& PatrolFragment, FMassEntityManager& EntityManager, FMassEntityHandle EntityHandle);

	/**
	 * Follows on the CLIENT the patrol target rolled by the server.
	 *
	 * UPatrolRandomStateProcessor runs with `Server | Standalone` - on the client nobody
	 * processes the PatrolRandom tag, so the unit stands still. Everything except the target is
	 * there. The server chooses the point alone and stores it in
	 * AMassUnitBase::PatrolTargetLocation; here it is only followed.
	 */
	void SyncClientPatrolTarget(const AUnitBase& Unit, FMassMoveTargetFragment& MoveTarget,
		FMassAIStateFragment& StateFrag, const FMassCombatStatsFragment& Stats);

	void SyncEffectArea(const AEffectArea& Area, FEffectAreaImpactFragment& ImpactFragment, FMassCombatStatsFragment* CombatStatsFragment, FMassAgentCharacteristicsFragment* CharacteristicsFragment, FTransformFragment* TransformFragment);
};
