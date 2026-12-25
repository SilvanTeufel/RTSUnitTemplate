// Copyright 2022 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Core/UnitData.h"
#include "Core/LogisticsData.h"
#include "Core/WorkerData.h"
#include "LevelUnit.h"
#include "TimerManager.h"
#include "AbilityUnit.generated.h"


class UAutoAbility;

/** One automatic ability of a unit and when it is ready again (server time, AGameStateBase::GetServerWorldTimeSeconds). */
USTRUCT(BlueprintType)
struct RTSUNITTEMPLATE_API FAutoAbilityStatus
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "AutoAbility")
	TSubclassOf<UAutoAbility> Ability;

	UPROPERTY(BlueprintReadOnly, Category = "AutoAbility")
	float ReadyAt = 0.f;

	/** 0.5 = halved (card + attribute tree). */
	UPROPERTY(BlueprintReadOnly, Category = "AutoAbility")
	float CooldownMultiplier = 1.f;

	/** Defined in AbilityUnit.cpp (UAutoAbility is only forward declared here). */
	bool operator==(const FAutoAbilityStatus& O) const;
};

UCLASS()
class RTSUNITTEMPLATE_API AAbilityUnit : public ALevelUnit
{
	GENERATED_BODY()

private:
	FTimerHandle AccelerationTimerHandle;
	FTimerHandle StartAbilitiesActivationTimer;
	bool bStartAbilitiesActivationScheduled = false;
	/** Has at least one StartAbility really started? Only then can it be "finished". */
	bool bStartAbilitiesLaunched = false;
	/**
	 * Game time since creation at the FIRST activation attempt, -1 = none yet.
	 *
	 * The clock for retries and for the AI latch runs from here and NOT from
	 * creation: PossessedBy and BeginPlay add GatherControllerTimer to the delay,
	 * so the first attempt can come only after 20 s or more. A window from
	 * creation time would then have long expired before anything was even tried.
	 */
	float StartAbilitiesFirstAttemptTime = -1.f;
	/** The retry window has expired without anything activating. */
	bool bStartAbilitiesGaveUp = false;
	bool bAbilitiesGranted = false;
	FVector TargetVelocity;
	FVector CurrentVelocity;
	float AccelerationRate;
	FVector ChargeDestination;
	float RequiredDistanceToStart;
	
	void Accelerate();
	void AccelerateFrom();

public:	
	
	virtual void Tick(float DeltaTime) override;
	
	virtual void GetLifetimeReplicatedProps(TArray< FLifetimeProperty > & OutLifetimeProps) const override;

	virtual void PossessedBy(AController* NewController) override;
	virtual void BeginPlay() override;

	virtual void LevelUp_Implementation() override;

	UFUNCTION(BlueprintCallable, Category=Ability)
	void ActivateStartAbilitiesOnSpawn();

	/** What this unit is for: combat, worker, or logistics (drives the roads on its own). */
	UPROPERTY(ReplicatedUsing = OnRep_UnitRole, EditAnywhere, BlueprintReadOnly, Category = Worker)
	EUnitRole UnitRole = EUnitRole::Combat;

	UFUNCTION()
	void OnRep_UnitRole() { IsWorker = (UnitRole == EUnitRole::Worker); }

	/**
	 * Read-only mirror of UnitRole == Worker, kept so the many existing worker checks (C++ and
	 * Blueprint) keep working unchanged. Set UnitRole instead. Assets saved with the old
	 * IsWorker = true are migrated to UnitRole = Worker when they load.
	 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = Worker)
	bool IsWorker = false;

	/** Changes the role at runtime (server). Also registers / unregisters with the logistics dispatcher. */
	UFUNCTION(BlueprintCallable, Category = Worker)
	void SetUnitRole(EUnitRole NewRole);

	UFUNCTION(BlueprintPure, Category = Logistics)
	bool IsLogisticsUnit() const { return UnitRole == EUnitRole::Logistics; }

	/** How much a logistics unit carries per trip, all resource types together. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Logistics, meta = (ClampMin = "1"))
	float LogisticsCapacity = 20.f;

	/** Seconds spent loading at the CollectOnly base and unloading at the storing base. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Logistics)
	float LogisticsLoadTime = 1.5f;

	/**
	 * Flying logistics units land to load and unload: they stand on the ground for at least this
	 * long (or LogisticsLoadTime, whichever is longer), then take off again. 0 = stay airborne.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Logistics, meta = (ClampMin = "0"))
	float LogisticsLandingTime = 3.f;

	/** How this logistics unit behaves on its round trip (e.g. flyers landing on the roof). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Logistics)
	ELogisticsBehavior LogisticsBehavior = ELogisticsBehavior::Default;

	/**
	 * After the player gives this logistics unit an order of their own, it goes back to work once it
	 * has stood idle for this long. Right-clicking one of the team's bases sends it back at once.
	 * Negative = never resume on its own.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Logistics)
	float LogisticsResumeDelay = 1.f;

	/** Cargo per EResourceType (index = enum value). Replicated for HUD and widgets. Server-owned. */
	UPROPERTY(Replicated, VisibleInstanceOnly, BlueprintReadOnly, Category = Logistics)
	TArray<float> LogisticsCargo;

	UFUNCTION(BlueprintPure, Category = Logistics)
	float GetLogisticsCargoTotal() const;

	/** Current step of the round trip. Replicated for HUD only, the server's dispatcher owns it. */
	UPROPERTY(Replicated, VisibleInstanceOnly, BlueprintReadOnly, Category = Logistics)
	ELogisticsJobState LogisticsJobState = ELogisticsJobState::Idle;

	/**
	 * The resource type this unit shows as carried (MAX = nothing). Workers set it while they carry a
	 * resource, logistics units set it to the type they carry most of. OnRep spawns / removes the ISM
	 * instance (UResourceVisualManager), which UMassResourcePlacementProcessor then moves with the unit.
	 */
	UPROPERTY(ReplicatedUsing = OnRep_CarryingResourceType, EditAnywhere, BlueprintReadWrite, Category = Worker)
	EResourceType CarryingResourceType = EResourceType::MAX;

	UFUNCTION()
	void OnRep_CarryingResourceType();

	/** Mesh / material / scale / offset / rotation of the carried resource, indexed by EResourceType. Same for workers and logistics units. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Worker)
	TArray<FWorkResourceVisuals> WorkResourceVisuals;

	virtual void PostLoad() override;
#if WITH_EDITOR
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
#endif

	/** Migrates a legacy IsWorker = true into UnitRole and re-derives the IsWorker mirror. Idempotent. */
	void SyncUnitRoleMirror();

	/** Re-entry guard for the build handover - see AAbilityUnit::SetUnitState. */
	bool bHandoverRuns = false;
	
	UFUNCTION(NetMulticast, Reliable, BlueprintCallable, Category = Ability)
	void TeleportToValidLocation(const FVector& Destination, float MaxZDifference = 1000.f, float ZOffset = 70.f);
	
	UFUNCTION(BlueprintCallable, Category = Ability)
	void StartAcceleratingFromDestination(const FVector& NewDestination, const FVector& NewTargetVelocity, float NewAccelerationRate, float NewRequiredDistanceToStart);
	
	// Set Unit States  //////////////////////////////////////////
	UFUNCTION(BlueprintCallable, Category = Ability)
	void SetUnitState(TEnumAsByte<UnitData::EState> NewUnitState);

	/**
	 * True while this unit must not receive ANY new order.
	 *
	 * Declared here and not on the transport class because SetUnitState (this class) and
	 * SwitchEntityTagByState (AMassUnitBase) are the two chokepoints every order-giving path runs
	 * through - and both sit ABOVE ATransportUnit in the hierarchy, so they cannot see its flag.
	 * ATransportUnit overrides this for loaded cargo.
	 */
	virtual bool IsOrderLocked() const { return false; }

	//FTimerHandle CollisionTimerHandle;
	
	UFUNCTION(BlueprintImplementableEvent, Category = RTSUnitTemplate)
	void IsDead();

	UFUNCTION(BlueprintImplementableEvent, Category = RTSUnitTemplate)
	void StartedMoving();

	UFUNCTION(BlueprintImplementableEvent, Category = RTSUnitTemplate)
	void StoppedMoving();

	UFUNCTION(BlueprintImplementableEvent, Category = RTSUnitTemplate)
	void GotAttacked();

	UFUNCTION(BlueprintImplementableEvent, Category = RTSUnitTemplate)
	void GoToResource();

	UFUNCTION(BlueprintImplementableEvent, Category = RTSUnitTemplate)
	void GoToBuild();

	UFUNCTION(BlueprintImplementableEvent, Category = RTSUnitTemplate)
	void GoToBase();
	
	UFUNCTION(BlueprintImplementableEvent, Category = RTSUnitTemplate)
	void WorkerGoToOther();
	
	UFUNCTION(BlueprintImplementableEvent, Category = RTSUnitTemplate)
	void ChangedUnitState(UnitData::EState OldUnitState, UnitData::EState NewUnitState);
	
	UFUNCTION(BlueprintCallable, Category = Ability)
	TEnumAsByte<UnitData::EState> GetUnitState() const;

	UFUNCTION(BlueprintCallable, Category=Ability)
	virtual void GetAbilitiesArrays();

	UFUNCTION(BlueprintCallable, Category=Ability)
	virtual void GetSelectedAbilitiesArray(TSubclassOf<UGameplayAbilityBase>& SAbility);
	
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	TEnumAsByte<UnitData::EState> UnitState = UnitData::Idle;
	
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TEnumAsByte<UnitData::EState> UnitStatePlaceholder = UnitData::Patrol;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TEnumAsByte<UnitData::EState> StoredUnitState = UnitData::Idle;

	UPROPERTY(EditAnywhere, Replicated, BlueprintReadWrite, Category = RTSUnitTemplate)
	float ContinuousAttackDuration = 1.0f;
	///////////////////////////////////////////////////////////////////
	UPROPERTY(BlueprintReadWrite, EditDefaultsOnly, Category=Ability)
	TArray<TSubclassOf<class UGameplayAbilityBase>>StartAbilities;
	
	UPROPERTY(BlueprintReadWrite, EditDefaultsOnly, Category=Ability)
	TArray<TSubclassOf<class UGameplayAbilityBase>>SelectableAbilities;
	
	UPROPERTY(BlueprintReadWrite, EditDefaultsOnly, Category=Ability)
	TArray<TSubclassOf<class UGameplayAbilityBase>>OffensiveAbilities;
	
	UPROPERTY(BlueprintReadWrite, EditDefaultsOnly, Category=Ability)
	TArray<TSubclassOf<class UGameplayAbilityBase>>DefensiveAbilities;
	
	UPROPERTY(BlueprintReadWrite, EditDefaultsOnly, Category=Ability)
	TArray<TSubclassOf<class UGameplayAbilityBase>>AttackAbilities;
	
	UPROPERTY(BlueprintReadWrite, EditDefaultsOnly, Category=Ability)
	TArray<TSubclassOf<class UGameplayAbilityBase>>ThrowAbilities;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Ability)
	EGASAbilityInputID OffensiveAbilityID;

	/**
	 * Fire the offensive ability at most ONCE per unit lifetime, on first engagement,
	 * instead of on every attack event. Off by default, so existing units are unaffected.
	 *
	 * Needed for one-shot toggles like the Siege tank: GetAbilityForInputID resolves the
	 * ability by ARRAY INDEX (InputID - AbilityOne), and the AI always passes
	 * OffensiveAbilityID, so it can only ever reach index 0. A Siege/UnSiege pair therefore
	 * never un-sieges from the offensive slot - the unit just re-triggers Siege forever.
	 * With this ticked the unit sieges once when it first engages and then stays that way.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Ability)
	bool bFireOffensiveAbilityOnce = false;

	/** Runtime latch for bFireOffensiveAbilityOnce. Not for authoring. */
	UPROPERTY(BlueprintReadWrite, Category = Ability)
	bool bOffensiveAbilityFired = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Ability)
	EGASAbilityInputID DefensiveAbilityID;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Ability)
	EGASAbilityInputID AttackAbilityID;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Ability)
	EGASAbilityInputID ThrowAbilityID;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Ability)
	EGASAbilityInputID DefaultAbilityID;
	
	UPROPERTY(EditAnywhere, Category = Ability)
	int32 AutoAbilitySequence[4] = {0, 1, 2, 3};

	UFUNCTION(BlueprintCallable, Category = Ability)
	void SetAutoAbilitySequence(int Index, int32 Value);
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Ability)
	bool AutoApplyAbility = true;

	/** Every this many levels (5, 10, 15, 20 ...) the unit gets one more random automatic ability of its type
	 *  (UAutoAbilitySubsystem, pool = the auto ability cards). 0 = none. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Ability, meta = (ClampMin = "0"))
	int32 AutoAbilityEveryXLevels = 5;

	/** Server: draws the level abilities the unit is owed. True = the automatic abilities handle it. */
	bool SyncAutoAbilityLevels();

	/** The unit's automatic abilities and their cooldowns, for the UI on every machine (UAutoAbilitySubsystem writes it). */
	UPROPERTY(Replicated, BlueprintReadOnly, Category = Ability)
	TArray<FAutoAbilityStatus> AutoAbilityStatus;

	// Delay before attempting to activate StartAbilities on spawn (server-only). Adjustable in Details panel.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Ability, meta=(ClampMin="0.0"))
	float StartAbilitiesActivationDelay = 0.1f;

	/**
	 * How long after creation the activation is retried, in seconds.
	 *
	 * StartAbilitiesActivationDelay is a bet on the clock. There used to be exactly ONE
	 * retry, so 0.2 s in total - if the game start takes longer (many units, a
	 * late joining client, slow machine), the StartAbility never ran. With
	 * GA_ActivateAbilities_Build_Barracks this means: the abilities are not
	 * unlocked, for everyone.
	 *
	 * In the normal case this changes nothing - the first attempt succeeds. 0 turns retrying
	 * off and restores the old behaviour.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Ability, meta=(ClampMin="0.0"))
	float StartAbilitiesRetryWindow = 10.0f;

	/**
	 * Are the StartAbilities still running? As long as that is true, the AI leaves the unit alone.
	 *
	 * The BroodHive has GA_UpgradeBuildingExtension_Slime_Free as StartAbility. But as soon as the AI had
	 * resources, it pressed its own abilities on the same building - and because
	 * ActivateAbilityByInputID rejects any further ability while one is running, the
	 * StartAbility never got its turn. It should run ONCE before the AI intervenes.
	 *
	 * Three states, checked in this order:
	 *   no StartAbilities        -> never block
	 *   time window expired      -> no longer block (see StartAbilitiesBlockTimeout)
	 *   not started yet          -> block
	 *   started and still active -> block
	 */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = Ability)
	bool AreStartAbilitiesPending() const;

	/**
	 * After this many seconds since creation nothing is blocked any more - safety net.
	 *
	 * Without it, a StartAbility that never activates (missing precondition, broken
	 * class) could lock the AI out of this building for the rest of the match. 0 turns the
	 * net off and then really blocks indefinitely.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Ability, meta=(ClampMin="0.0"))
	float StartAbilitiesBlockTimeout = 15.0f;

	UFUNCTION(BlueprintCallable, Category = Ability)
	bool IsAbilityAllowed(EGASAbilityInputID AbilityID, int Ability);
	
	UFUNCTION(BlueprintCallable, Category = Ability)
	void SpendAbilityPoints( EGASAbilityInputID AbilityID, int AbilityIndex);

	/** Sets an ability slot directly from the AbilityChooser's template (02.09.2026).
	 *
	 *  Unlike SpendAbilityPoints this neither requires nor consumes AbilityPoints: the choice
	 *  in the chooser is a template per animal class and should apply regardless of points,
	 *  otherwise the player would have to click again for every new unit.
	 *
	 *  Returns true if this changed something. */
	UFUNCTION(BlueprintCallable, Category = Ability)
	bool ApplyAbilityFromTemplate(EGASAbilityInputID AbilityID, int32 AbilityIndex);

	UFUNCTION(BlueprintCallable, Category = Ability)
	int32 DetermineAbilityID(int32 Level);

	UFUNCTION(BlueprintCallable, Category = Ability)
	void AutoAbility();

	UFUNCTION(BlueprintCallable, Category = Ability)
	void AddAbilityPoint();

	UFUNCTION(BlueprintCallable, Category = Ability)
	void SaveAbilityAndLevelData(const FString& SlotName);

	UFUNCTION(BlueprintCallable, Category = Ability)
	void LoadAbilityAndLevelData(const FString& SlotName);

	UFUNCTION(BlueprintCallable, Category = Ability)
	void ResetAbility();

	UFUNCTION(BlueprintCallable, Category = Ability)
	void RollRandomAbilitys();
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Ability)
	int AbilityResetPenalty = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Ability)
	int AbilityCostIncreaser = 1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Ability)
	int MaxAbilityPointsToInvest = 5;

	//UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Ability)
	//TArray<FUnitSpawnData> SummonedUnitsDataSet;

//	UFUNCTION(BlueprintCallable, Category = Ability)
//	void SpawnUnitsFromParameters(FUnitSpawnParameter SpawnParameter, FVector Location, AUnitBase* UnitToChase, int NewTeamId, AWaypoint* Waypoint, int UIndex);


};
