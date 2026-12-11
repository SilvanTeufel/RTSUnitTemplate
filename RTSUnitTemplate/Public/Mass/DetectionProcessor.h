// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "MassEntitySubsystem.h"
#include "MassProcessor.h"
#include "MassSignalSubsystem.h"
#include "MassSignalTypes.h"
#include "UnitMassTag.h"
#include "Signals/UnitSignalingProcessor.h"
#include "MassEntityQuery.h"
#include "DetectionProcessor.generated.h"

struct FMassExecutionContext;
struct FTransformFragment;
struct FMassAITargetFragment;
struct FMassCombatStatsFragment;
struct FMassAgentCharacteristicsFragment;
struct FTargetUnitInfo
{
	FMassEntityHandle                          Entity;
	FVector                                    Location;
	FMassAIStateFragment*                      State;
	//FMassAITargetFragment*                     TargetFrag;
	//FMassMoveTargetFragment*                   MoveFrag;
	const FMassCombatStatsFragment*            Stats;
	const FMassAgentCharacteristicsFragment*   Char;
	const FMassSightFragment* Sight;
};
struct FDetectorUnitInfo
{
	FMassEntityHandle                          Entity;
	FVector                                    Location;
	FMassAIStateFragment*                      State;
	FMassAITargetFragment*                     TargetFrag;
	//FMassMoveTargetFragment*                   MoveFrag;
	const FMassCombatStatsFragment*            Stats;
	const FMassAgentCharacteristicsFragment*   Char;
	const FMassAllianceFragment*               Alliance;
};

UCLASS()
class RTSUNITTEMPLATE_API UDetectionProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UDetectionProcessor();

protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void BeginDestroy() override;

	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;
	
private:

	UPROPERTY(Transient)
	UWorld* World;

	void HandleUnitPresenceSignal(FName SignalName, TConstArrayView<FMassEntityHandle> Entities);

	void InjectCurrentTargetIfMissing(const FDetectorUnitInfo& DetectorInfo, TArray<FTargetUnitInfo>& InOutTargetUnits, FMassEntityManager& EntityManager);

	FMassEntityQuery EntityQuery;
	
	float TimeSinceLastRun = 0.0f;
	const float ExecutionInterval = 0.2f; // Intervall für die Detektion (z.B. 5x pro Sekunde)

	/**
	 * Allies help (08.12.2026): when a unit spots a new enemy itself, idle units of its team within this radius (not
	 * on HoldPosition, without a target) get the detection bonus of an attacked unit (ApplyAttackedDetectionBonus:
	 * SightRadius x (LoseSightRadiusFaktor - 1) for LoseSightRadiusFaktorTimer s). They then find the enemy themselves
	 * and keep it - the first version handed the target over, which the helper dropped again on the next pass (out of
	 * its own sight): Idle <-> Chase flicker. 0 = off. Server / standalone.
	 */
	UPROPERTY(EditDefaultsOnly, Category = "RTSUnitTemplate|Detection")
	float AllyAlertRadius = 900.f;

	UPROPERTY(Transient)
	TObjectPtr<UMassSignalSubsystem> SignalSubsystem;

	UPROPERTY(Transient)
	TObjectPtr<UMassEntitySubsystem> EntitySubsystem;
	
	FDelegateHandle SignalDelegateHandle;

	TMap<FName, TArray<FMassEntityHandle>> ReceivedSignalsBuffer;
	
	TSet<FMassEntityHandle> SignaledEntitiesProcessedThisTick;
};