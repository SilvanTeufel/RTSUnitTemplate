// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "MassCommonTypes.h"   // For FMassEntityHandle
#include "MassEntitySubsystem.h"
#include "MassSignalSubsystem.h" // For signal delegates if using UFUNCTION handler
#include "MySignals.h"    // Include your signal definition header
#include "MassEntityTypes.h" // For FMassEntityHandle
#include "UObject/ObjectMacros.h" // Required for UFUNCTION
#include "Containers/ArrayView.h" // Ensure TConstArrayView/TArrayView is available
#include "Controller/PlayerController/ExtendedControllerBase.h"
#include "Delegates/Delegate.h" // <-- Explicitly include this header
#include "GameModes/ResourceGameMode.h"
#include "MassEntityQuery.h"
#include "UnitStateProcessor.generated.h"

// Forward declarations
class UMassSignalSubsystem;
class AUnitBase;
class AConstructionUnit;
struct FMassEntityManager;
struct FMassAIStateFragment;
struct FMassActorFragment; // Include MassActorFragment.h if needed

UCLASS()
class RTSUNITTEMPLATE_API UUnitStateProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UUnitStateProcessor();

	/**
	 * Writes the course of the pathfinding per unit into the log ([UnitStateProcessor][Path]).
	 *
	 * DEFAULT OFF, also corrected: it was true and produced warnings per unit
	 * and per waypoint.
	 */
	UPROPERTY(EditAnywhere, Category = RTSUnitTemplate)
	bool Debug = false;

	UPROPERTY(EditAnywhere, Category = RTSUnitTemplate)
	FVector BuildingSpawnTrace = FVector(0.f, 0.f, 2500.f);

	UPROPERTY(EditAnywhere, Category = RTSUnitTemplate)
	float RangedZPositionThreshold = 300.f;

	UPROPERTY(EditAnywhere, Category = RTSUnitTemplate)
	float RangedZPositionDamageMultiplier = 0.75f;

	UPROPERTY(EditAnywhere, Category = RTSUnitTemplate)
	float ArrivalDistanceMultiplier = 5.f;

	/**
	 * Hysteresis of the last range check before the shot in UnitRangedAttack.
	 *
	 * Up to here the unit has waited out its complete PauseDuration. A strict
	 * check would still discard the shot if the target walked away a bit
	 * during the pause - the whole cycle was for nothing.
	 *
	 * Deliberately somewhat larger than AttackRangeHysteresis (1.15): the decision to shoot
	 * is made in PauseStateProcessor at 1.15, after that the signal latency still passes, in
	 * which the target keeps moving. This check is the last one before the shot and
	 * must therefore not be tighter than the decision.
	 */
	UPROPERTY(EditAnywhere, Category = RTSUnitTemplate, meta = (ClampMin = "1.0"))
	float RangedAttackRangeHysteresis = 1.25f;
protected:
	// We don't need ConfigureQueries or Execute for typical frame updates
	// We only need to register our signal handler
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager) override;
	
	virtual void BeginDestroy() override;
private:
	UPROPERTY(Transient)
	UWorld* World;
	
	FMassEntityQuery EntityQuery;
	// Handler function for the signal (must match delegate signature)
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;
	// Thread-safe flags for shutdown/unbinding coordination
	FThreadSafeBool bDelegatesUnbound = false;
	// Set to true once BeginDestroy starts so handlers can early-out during teardown
	FThreadSafeBool bIsShuttingDown = false;

	/**
	 * Shared guard at the start of the AsyncTask(GameThread) lambdas: the processor still exists and is not shutting
	 * down, EntitySubsystem is set and its world is not tearing down. OutWorld = that world (the former local GTWorld).
	 */
	static bool CanRunGameThreadTask(const TWeakObjectPtr<UUnitStateProcessor>& WeakThis, UWorld*& OutWorld);

	// Helper functions to unbind signal delegates safely on the game thread
	void UnbindDelegates_Internal();
	void UnbindDelegates_GameThread();
	
	
	UFUNCTION()
	void IdlePatrolSwitcher(FName SignalName, TArray<FMassEntityHandle>& Entities);


	UFUNCTION()
	void ChangeUnitState(
	  FName SignalName,
	  TArray<FMassEntityHandle>& Entities
	);
	
	void SwitchState(FName SignalName, FMassEntityHandle& Entity, const FMassEntityManager& EntityManager);

	UFUNCTION() // Important for signal registration by name or delegate
	void SyncUnitBase(FName SignalName, TArray<FMassEntityHandle>& Entities);

	// Repair time sync handler (server-authoritative)
	UFUNCTION()
	void SyncRepairTime(FName SignalName, TArray<FMassEntityHandle>& Entities);

	UFUNCTION()
	void SynchronizeStatsFromActorToFragment(FMassEntityHandle Entity);

	UFUNCTION()
	void SynchronizeUnitState(FMassEntityHandle Entity);
	
	const TArray<FName> StateChangeSignals = {
		UnitSignals::Idle,
		UnitSignals::Chase,
		UnitSignals::Attack,
		UnitSignals::Dead,        // Or handle death differently
		UnitSignals::PatrolIdle,
		UnitSignals::PatrolRandom,
		UnitSignals::Pause,
		UnitSignals::Run,
		UnitSignals::Casting,
		UnitSignals::IsAttacked,
		// Worker routes
		UnitSignals::GoToBase,
		UnitSignals::GoToBuild,
		UnitSignals::Build,
		UnitSignals::GoToResourceExtraction,
		UnitSignals::ResourceExtraction,
		// Repair routes
		UnitSignals::GoToRepair,
		UnitSignals::Repair,
	};


	/** One subscription of this processor to a Mass signal: bound in InitializeInternal, removed in UnbindDelegates_Internal. */
	struct FSignalBinding
	{
		FName SignalName;
		FDelegateHandle Handle;
	};

	/**
	 * All subscriptions in binding order. The order matters: shared signals (RangedAttack, ResourceExtraction, ...) call
	 * their handlers in binding order, so AddSignalBinding calls must keep their sequence.
	 */
	TArray<FSignalBinding> SignalBindings;

	/** Subscribes HandlerName (a UFUNCTION of this class) to SignalName and remembers the handle for unbinding. */
	void AddSignalBinding(FName SignalName, FName HandlerName);

	
	// Cached subsystem pointers
	UPROPERTY(Transient)
	TObjectPtr<UMassSignalSubsystem> SignalSubsystem;

	UPROPERTY(Transient)
	TObjectPtr<UMassEntitySubsystem> EntitySubsystem;

	UPROPERTY()
	AResourceGameMode* ResourceGameMode;

	
	UFUNCTION()
	void UnitActivateRangedAbilities(
	  FName SignalName,
	  TArray<FMassEntityHandle>& Entities
	);
	
	UFUNCTION()
	void UnitMeeleAttack(
	  FName SignalName,
	  TArray<FMassEntityHandle>& Entities
	);

	UFUNCTION()
	void UnitRangedAttack(
	  FName SignalName,
	  TArray<FMassEntityHandle>& Entities
	);

	UFUNCTION()
	void SetUnitToChase(
	  FName SignalName,
	  TArray<FMassEntityHandle>& Entities
	);
	
	UFUNCTION()
	void HandleStartDead(
		FName SignalName,
		TArray<FMassEntityHandle>& Entities
	);

	UFUNCTION()
	void HandleEndDead(
		FName SignalName,
		TArray<FMassEntityHandle>& Entities
	);

	UFUNCTION()
	void HandleGetResource(
		FName SignalName,
		TArray<FMassEntityHandle>& Entities
	);

	UFUNCTION()
	void HandleReachedBase(
		FName SignalName,
		TArray<FMassEntityHandle>& Entities
	);


	UFUNCTION()
	void HandleGetClosestBaseArea(
		FName SignalName,
		TArray<FMassEntityHandle>& Entities
	);

	UFUNCTION()
	void HandleSpawnBuildingRequest(
		FName SignalName,
		TArray<FMassEntityHandle>& Entities
	);

	/**
	 * Gives a freshly finished AI building a rally point in front of itself.
	 *
	 * The AI never set one, so everything it produced stayed where it was spawned - in the middle of
	 * the base, between the buildings. The point is placed away from the team's own base, projected
	 * onto the navigation mesh, and only when nothing else has claimed the waypoint slot.
	 * Human-owned buildings are left alone: their rally point is the player's decision.
	 */
	void EnsureAiRallyPoint(class ABuildingBase* Building);

	UPROPERTY(VisibleAnywhere, Category = RTSUnitTemplate)
		AExtendedControllerBase* ControllerBase;

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
		AUnitBase* SpawnSingleUnit(FUnitSpawnParameter SpawnParameter, FVector Location,
								AUnitBase* UnitToChase, int TeamId, AWaypoint* Waypoint, bool bDoGroundTrace = true, class AWorkArea* BuildArea = nullptr);


	UFUNCTION()
	void SyncCastTime(
		FName SignalName,
		TArray<FMassEntityHandle>& Entities
	);

private:
	// Clean code helpers extracted from SyncCastTime
	// Returns true if the ConstructionUnit path handled the entity (skip worker path)
	bool HandleExtensionCastForConstructionUnit(FMassEntityManager& EntityManager, const FMassEntityHandle& Entity, FMassAIStateFragment* StateFrag, class AConstructionUnit* Construction);

	// Handles regular worker/building cast progress and optional construction-site support
	void HandleWorkerOrBuildingCastProgress(FMassEntityManager& EntityManager, const FMassEntityHandle& Entity, FMassAIStateFragment* StateFrag, class AUnitBase* UnitBase);

	UFUNCTION()
	void EndCast(
		FName SignalName,
		TArray<FMassEntityHandle>& Entities
	);

	UFUNCTION()
	void SetToUnitStatePlaceholder(
		FName SignalName,
		TArray<FMassEntityHandle>& Entities
	);
	
	UFUNCTION()
	void HandleUnitSpawnedSignal(FName SignalName, TArray<FMassEntityHandle>& Entities);


	UFUNCTION()
	void HandleLoadUnit(FName SignalName, TArray<FMassEntityHandle>& Entities);
	
		
	UFUNCTION()
	void UpdateWorkerMovement(FName SignalName, TArray<FMassEntityHandle>& Entities);
	
	UFUNCTION()
	void UpdateUnitMovement(FMassEntityHandle& Entity, AUnitBase* UnitBase);
	
	UFUNCTION()
	void UpdateUnitArrayMovement(FMassEntityHandle& Entity, AUnitBase* UnitBase);

		
};