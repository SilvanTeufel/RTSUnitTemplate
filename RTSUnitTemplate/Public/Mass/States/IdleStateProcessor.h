// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "MassCommonTypes.h"
#include "MassSignalSubsystem.h"
#include "Core/RTSUnitUtils.h"
#include "MassEntityQuery.h"
#include "IdleStateProcessor.generated.h"

// Forward declare Fragments and Tags used
struct FMassEntityManager;
struct FMassAITargetFragment;
struct FMassAIStateFragment;
struct FMassCombatStatsFragment;
struct FMassAgentCharacteristicsFragment;
struct FMassPatrolFragment;
struct FMassStateTimerFragment;
struct FMassUnitPathFragment;
struct FMassStateIdleTag;
struct FMassStateChaseTag;
struct FMassStateRunTag;
struct FMassStatePauseTag;
struct FMassStatePatrolRandomTag;
struct FMassStatePatrolIdleTag;
struct FMassStateCastingTag;
struct FMassStateIsAttackedTag;
struct FMassStateGoToBaseTag;
struct FMassStateGoToBuildTag;
struct FMassStateBuildTag;
struct FMassStateGoToResourceExtractionTag;
struct FMassStateResourceExtractionTag;
struct FMassStateDetectTag;
struct FMassVelocityFragment;
struct FTransformFragment;


UCLASS()
class RTSUNITTEMPLATE_API UIdleStateProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UIdleStateProcessor();

protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;
	void ExecuteClient(FMassEntityManager& EntityManager, FMassExecutionContext& Context);
	void ExecuteServer(FMassEntityManager& EntityManager, FMassExecutionContext& Context);

	void SwitchToChaseState(FMassEntityManager& EntityManager, FMassExecutionContext& Context, const FMassEntityHandle Entity, FMassAIStateFragment& StateFrag);
	void SwitchToPauseState(FMassEntityManager& EntityManager, FMassExecutionContext& Context, const FMassEntityHandle Entity, FMassAIStateFragment& StateFrag);
	void SwitchToRunState(FMassEntityManager& EntityManager, FMassExecutionContext& Context, const FMassEntityHandle Entity, FMassAIStateFragment& StateFrag);
	void SwitchToPatrolRandomState(FMassEntityManager& EntityManager, FMassExecutionContext& Context, const FMassEntityHandle Entity, FMassAIStateFragment& StateFrag);

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	float ExecutionInterval = 0.1f;
	
private:
	FMassEntityQuery EntityQuery;

	float TimeSinceLastRun = 0.0f;
	float FollowAcceptanceMultiplier = 6.f;
	float TresholdAcceptanceMultiplier = 6.f;

	/**
	 * Aufschlag auf die Rueckkehrschwelle waehrend des Ruhens (Hysterese).
	 *
	 * Ein- und Ausstiegsschwelle waren identisch: sobald eine ruhende Einheit weiter als
	 * SlackRadius * TresholdAcceptanceMultiplier von ihrem Heimatpunkt entfernt lag, lief sie zurueck.
	 * Genau so weit schiebt die Vermeidung sie aber, wenn Einheiten dicht beieinander oder an einem
	 * Gebaeude stehen - die Einheit lief zurueck, wurde erneut geschoben, lief zurueck: das
	 * beobachtete Schwingen. Waehrend UnitMovingAvoidanceProcessor ruhende Einheiten (Action=Stand)
	 * ueberspringt, gilt das fuer die zurueck laufende Einheit nicht mehr, sie wird also weiter
	 * geschoben.
	 *
	 * Mit dem Aufschlag muss die Verschiebung deutlich groesser sein als die Ankunftstoleranz, bevor
	 * ueberhaupt zurueck gelaufen wird. 1.0 stellt das alte Verhalten wieder her.
	 */
	UPROPERTY(EditDefaultsOnly, Category = "AI")
	float IdleReturnHysteresis = 2.5f;

	/** Same for followers (server): smaller, so they walk back to their follow slot after a fight. */
	UPROPERTY(EditDefaultsOnly, Category = "AI")
	float FollowReturnHysteresis = 1.5f;
	// --- Konfigurationswerte ---
	// Besser: Diese Werte aus einem Shared Fragment lesen (z.B. FMassAIConfigSharedFragment)
	UPROPERTY(EditDefaultsOnly, Category = "AI")
	bool bSetUnitsBackToPatrol = true;

	UPROPERTY(EditDefaultsOnly, Category = "AI")
	float SetUnitsBackToPatrolTime = 3.f;

	UPROPERTY(Transient)
	TObjectPtr<UMassSignalSubsystem> SignalSubsystem;
};