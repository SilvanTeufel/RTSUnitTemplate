// Copyright 2023 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "GAS.h"
#include "Abilities/GameplayAbility.h"
#include "Actors/WorkArea.h"
class AUnitBase;
class AGASUnit;
class USoundBase;
class UNiagaraSystem;
#include "GameplayAbilityBase.generated.h"

/**
 * 
 */
UCLASS()
class RTSUNITTEMPLATE_API UGameplayAbilityBase : public UGameplayAbility
{
	GENERATED_BODY()

	
	
public:
	UGameplayAbilityBase();
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float ManaCost = 0.f;

	// Play a 2D sound only for the owning player of this ability (works from server or client)
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void PlayOwnerLocalSound(class USoundBase* Sound, float VolumeMultiplier = 1.f, float PitchMultiplier = 1.f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool AbilityCanBeCanceled = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bRefundOnCancel = false;

	/**
	 * Has this activation already handed its supply over to a spawned unit?
	 *
	 * From the spawn on the supply belongs to the unit: SpawnUnitsFromParameters writes its
	 * ChargedSupplyAmount, and ReleaseUnitSupply returns exactly that on death. A
	 * refund by EndAbility would then be the SECOND one - measured on 25.09.2026 in a
	 * 662-second match: 8 of 12 cancel refunds happened after a finished cast, together
	 * 10 supply too much, all on the Singularian side (their production abilities carry
	 * bRefundOnCancel = true, the Xeno ones do not).
	 *
	 * The invariant is: EITHER the ability refunds (cancel during building) OR
	 * the unit returns it on death. Never both.
	 *
	 * No UPROPERTY with editor access: this is state of ONE activation, not a setting.
	 * ActivateAbility resets it so a reused instance starts clean.
	 */
	UPROPERTY(BlueprintReadOnly, Transient, Category = RTSUnitTemplate)
	bool bSupplyHandedOverToUnit = false;

	/**
	 * Reports that the supply of this activation has passed to a unit.
	 *
	 * Called by AUnitBase::SpawnUnitsFromParameters via ActivatedAbilityInstance -
	 * deliberately there and not in the Blueprint: that way the rule applies to every production ability,
	 * including future ones, without anyone being able to forget a node.
	 */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void MarkSupplyHandedOverToUnit() { bSupplyHandedOverToUnit = true; }


	// New: Ability can be globally disabled via this flag (per ability asset)
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bDisabled = false;

	/**
	 * Fallback unlock, checked live: the ability is unlocked (like a team force-enable of its key) as soon as a
	 * building of the OWNER's class in the owner's team carries an Extension of this class - e.g. the
	 * MatterForge's "Build Resonance Cannon" once an Ascension Module sits on a MatterForge.
	 * The regular unlock is a one-time event when the extension is finished (an activate-ability on the host);
	 * if that activation is dropped (host busy, on cooldown, queue full) nothing re-checks it. None = off.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TSubclassOf<class ABuildingBase> UnlockedByExtensionClass;

	// Set only by the owner's own automation (e.g. the Logistics auto-cast) around its TryActivateAbility call:
	// such an ability is flagged bDisabled so the player cannot trigger it, but the unit itself still may.
	UPROPERTY(Transient)
	bool bBypassKeyGate = false;

	/**
	 * One-time abilities (research / upgrades that disable themselves after one run, e.g. a cooldown reduction):
	 * refused while the same ability already runs or waits in a queue anywhere in the owner's team - a second
	 * copy would only ever be wasted.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bQueueOnlyOnce = false;

	// New: Keep units selected after executing this ability
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bKeepSelectionAfterAbility = false;

	// If true and this ability was saved as Disabled, execute it once when loading instead of disabling it
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bExecuteOnLoadIfDisabled = false;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	TEnumAsByte<UnitData::EState> UnitAnimOnRotateFinished = UnitData::Attack;
	
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	float AnimTimeOnRotateFinished = 0.6f;
	
	/**
	 * Research (AUpgradeGameState::ResearchUpgradeByName, e.g. an upgrade ability's UpgradeName "UpgradeMultishot")
	 * that shortens this ability's cooldown: once the owner's team has researched it, the cooldown effect's
	 * duration is multiplied by ResearchedCooldownMultiplier. Empty = off.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FString CooldownResearchName;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate, meta = (ClampMin = "0.01"))
	float ResearchedCooldownMultiplier = 0.5f;

	/** True when CooldownResearchName is set and researched by the team of ActorInfo's avatar. */
	bool IsCooldownResearched(const FGameplayAbilityActorInfo* ActorInfo) const;

	virtual void ApplyCooldown(const FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo, const FGameplayAbilityActivationInfo ActivationInfo) const override;

	// New: Unique key to group abilities, default "None"
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FString AbilityKey = "None";
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	UTexture2D* AbilityIcon;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category= RTSUnitTemplate)
	EGASAbilityInputID AbilityInputID = EGASAbilityInputID::None;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bExecuteOnPressed = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bIsContinuousAbility = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TSubclassOf<class AAbilityIndicator> AbilityIndicatorClass;

	/** Channel the mouse ray for the target marker is traced against. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Indicator")
	TEnumAsByte<ECollisionChannel> IndicatorTraceChannel = ECC_Visibility;

	/** If true, ONLY the landscape counts as target surface: marker and click point
	 *  are pulled vertically down from the hit point onto the terrain. Without it
	 *  the marker climbs onto units and buildings, because they block the visibility channel. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Indicator")
	bool bTargetLandscapeOnly = false;

	UFUNCTION(BlueprintImplementableEvent, Category = RTSUnitTemplate)
	void OnInputReleased();

	UFUNCTION(BlueprintCallable, BlueprintPure, Category = RTSUnitTemplate)
	FVector GetTargetLocation() const;

	UFUNCTION(BlueprintImplementableEvent, Category = RTSUnitTemplate)
	void OnAbilityCastComplete( const FHitResult& InHitResult = FHitResult());

	/**
	 * Native entry point for "the cast finished". The engine paths that complete a cast call this,
	 * not the Blueprint event directly. The default just raises OnAbilityCastComplete, so every
	 * Blueprint ability behaves exactly as before; C++ abilities override it, because a
	 * BlueprintImplementableEvent cannot be implemented in C++.
	 */
	virtual void HandleCastComplete(const FHitResult& InHitResult = FHitResult()) { OnAbilityCastComplete(InHitResult); }
	
	UFUNCTION(BlueprintNativeEvent, Category = RTSUnitTemplate)
	void OnAbilityMouseHit(const FHitResult& InHitResult);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SpawnProjectileFromClass(FVector Aim, AActor* Attacker, TSubclassOf<class AProjectile> ProjectileClass, int MaxPiercedTargets, int ProjectileCount, float Spread, bool IsBouncingNext, bool IsBouncingBack, float ZOffset, float Scale = 1.f);

	// Override to prevent activation when disabled by flag or by team/key
	virtual bool CanActivateAbility(const FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo, const FGameplayTagContainer* SourceTags, const FGameplayTagContainer* TargetTags, FGameplayTagContainer* OptionalRelevantTags) const override;

	// Track execution to know if an ability class has ever been executed this session
	virtual void ActivateAbility(const FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo, const FGameplayAbilityActivationInfo ActivationInfo, const FGameplayEventData* TriggerEventData) override;

	virtual bool CheckCost(const FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo, FGameplayTagContainer* OptionalRelevantTags) const override;

	virtual void ApplyCost(const FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo, const FGameplayAbilityActivationInfo ActivationInfo) const override;

	virtual void EndAbility(const FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo, const FGameplayAbilityActivationInfo ActivationInfo, bool bReplicateEndAbility, bool bWasCancelled) override;

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	bool UseAbilityQue = true;

	/**
	 * Runs BESIDE the unit's ability slot (AGASUnit::ActivatedAbilityInstance): it is never queued, never waits for the
	 * running ability (a building's production) and never blocks it or shows up as the current ability. Only for
	 * abilities that finish at once - research unlocks (GA_ActivateAbilities_*) and extension placement, whose mouse hit
	 * comes with the activating press. Before this, the unlock took the production slot (power icon, queue stuck) and
	 * an extension could not be placed while the building produced.
	 */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	bool bRunsBesideAbilitySlot = false;

	/**
	 * Queued abilities only: also queued when the queue is full (MaxAbilityQueueSize), and at its FRONT, so it runs
	 * next. For abilities that occupy the slot but must not be blocked by a full production queue - the Xeno building
	 * extensions (reported 12.12.2026: a full queue blocked building an extension).
	 */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate, meta = (EditCondition = "UseAbilityQue"))
	bool bSkipsAbilityQueueLimit = false;

	/**
	 * Watchdog: > 0 = the ability cancels itself when it is still active this many seconds after activation and its
	 * unit has not started casting (e.g. it waits for the unit to reach a spot it never reaches). While the unit
	 * casts, it checks again later. 0 = off.
	 */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate, meta = (ClampMin = "0"))
	float AutoCancelAfterSeconds = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bRotateUnitsToMouse = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bStopMovementOnActivation = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FString AbilityName = "Ability X: \n\n";
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FBuildingCost ConstructionCost = FBuildingCost{0, 0, 0, 0, 0, 0};

	/**
	 * Population cap for ONE unit type, checked in CanActivateAbility.
	 *
	 * The rule AI presses a single key for a whole group of production buildings, and every building
	 * resolves its own ability from that slot - so one press can produce four different units. A cap
	 * in the rule table would therefore stop all four. Here the cap sits on the ability that spawns
	 * the unit, so a capped type simply stops while the other units of the same slot keep coming -
	 * which is what "cap the Vector so the AI builds something else" actually needs.
	 *
	 * Set UnitCapClass to the unit this ability spawns. Subclasses count too, so pointing it at a
	 * parent Blueprint caps a whole family on purpose. MaxUnitsOfType 0 (default) = no cap, and no
	 * cap is applied while UnitCapClass is unset - existing content keeps its behaviour.
	 *
	 * Deliberately NOT in CheckCost: CommitAbility calls that a second time, and Blueprints such as
	 * GA_BuildUnit_Parent_AH enter the Casting state BEFORE they commit. A refusal at commit would
	 * strand the unit in Casting, and its own "UnitState == Casting -> EndAbility" gate would then
	 * block every later press for good.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Cap")
	TSubclassOf<class AUnitBase> UnitCapClass;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Cap", meta = (ClampMin = "0"))
	int32 MaxUnitsOfType = 0;

	/** True when the team already holds MaxUnitsOfType units of UnitCapClass. False when no cap is set. */
	bool IsUnitTypeCapReached(const FGameplayAbilityActorInfo* ActorInfo) const;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FString KeyboardKey = "X";

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FText ToolTipText;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FText Type;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FText Description;
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void UpdateTooltipText();

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	int ClickCount = 0;

	// ================================================================================================
	// LUX-ANPASSUNG (28.08.2026) - a click while aiming belongs to the aiming ability.
	// Must be carried over when taking this into the original template. See REAPPLY_AFTER_PLUGIN_SWAP.md.
	// ================================================================================================
	/**
	 * A click while the target indicator of THIS ability is up counts for it further
	 * (ClickCount++ via AGASUnit::FireMouseHitAbility) instead of starting a new ability.
	 *
	 * Only the directly controlled CameraUnit needs this: there the left click triggers
	 * AbilityOne (the shot). Without this switch a click while aiming
	 * therefore starts the shot instead of confirming the throw target. In normal RTS operation
	 * AControllerBase::LeftClickSelect already does exactly that by itself (IsAnyAbilityActive ->
	 * FireAbilityMouseHit); only the direct control path bypassed it.
	 *
	 * The flag belongs on the ability WITH the indicator (e.g. the grenade), not on the one
	 * that would otherwise be triggered. Off (default) means: unchanged behaviour.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bIndicatorClicksAdvanceAbility = false;
	// ===================== ENDE LUX-ANPASSUNG =======================================================

	// ================================================================================================
	// LUX-ANPASSUNG (28.08.2026) - play a montage from an ability, replicated.
	// Must be carried over when taking this into the original template. See REAPPLY_AFTER_PLUGIN_SWAP.md.
	// ================================================================================================
	/**
	 * Plays a montage on the owner of this ability - on ALL machines.
	 *
	 * Deliberately via UAbilitySystemComponent::PlayMontage instead of an own multicast event:
	 * GAS carries the running montage in RepAnimMontageInfo and replicates it by itself to
	 * every client that sees the unit (there OnRep_ReplicatedAnimMontage). A hand-built
	 * multicast would do the same again next to it and would not catch up late-joining clients -
	 * replication via GAS is a state, a multicast only an event.
	 *
	 * Call on the authority only (abilities run there anyway); on a client
	 * nothing happens. Another call replaces the previous montage in the same slot - that is exactly
	 * how the switch from the aiming to the throwing pose is intended.
	 *
	 * @return Length of the started montage in seconds, 0 if nothing was started.
	 */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	float PlayMontageOnAvatar(class UAnimMontage* Montage, float PlayRate = 1.f, FName StartSection = NAME_None);

	/** Blends out a montage started via PlayMontageOnAvatar. */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void StopMontageOnAvatar(float BlendOutTime = 0.25f);

	/**
	 * Played on the avatar every time this ability activates (e.g. a boss war cry), through
	 * PlayMontageOnAvatar - so on all machines. The avatar's AnimBP needs a slot for the montage. Empty = none.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TObjectPtr<class UAnimMontage> ActivationMontage = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate, meta = (ClampMin = "0.05"))
	float ActivationMontagePlayRate = 1.f;
	// ===================== ENDE LUX-ANPASSUNG =======================================================

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bUseCastingFallbackProcessor = false;

	/**
	 * Stop rotating towards the mouse when switching to casting.
	 *
	 * On (default): while aiming the unit rotates towards the mouse; as soon as the cast starts,
	 * it stays facing the last direction. Side effect, which is intended:
	 * without FMassRotateToMouseTag, UnitClientTagSyncProcessor derives the state as Casting instead of Aim -
	 * only then does the cast bar become visible at all, since it depends on the state.
	 *
	 * Off: the unit keeps rotating with the mouse during the cast (old behaviour).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bStopRotateToMouseWhileCasting = true;

	/**
	 * True between AddCastingFallback and the end of the ability.
	 *
	 * Runtime value, not a setting - hence Transient and not EditAnywhere.
	 */
	UPROPERTY(BlueprintReadOnly, Transient, Category = RTSUnitTemplate)
	bool bBlueprintCastActive = false;

	/**
	 * Tells the cast watchdog that FROM NOW ON a real cast of this ability is running.
	 *
	 * Meant for abilities that start their cast THEMSELVES in the Blueprint - typically walk
	 * first, then cast (GA_Mine_AH). Without this report AGASUnit::EnforceCastingInvariant sees
	 * a unit in casting state without an associated cast ability, treats it as an orphaned cast
	 * and dissolves it after two ticks (~0.5 s) - the cast reproducibly died at around
	 * 20 percent.
	 *
	 * Why not simply set bUseCastingFallbackProcessor: that flag is already evaluated on
	 * ACTIVATION and makes the ability cast immediately instead of letting the unit walk
	 * first. It is a setting for the whole flow, not for a point in time. And the
	 * ability instance survives the activation with InstancedPerActor, so a permanently set flag
	 * would trigger exactly that instant cast from the second use on.
	 *
	 * Automatically revoked when the ability ends. RemoveCastingFallback exists for the
	 * case that the Blueprint aborts the cast early itself.
	 */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void AddCastingFallback();

	/**
	 * Charging up while the cast runs: AddCastingFallback plays CastChargeVFX / CastChargeSound at the caster's
	 * projectile spawn point (the muzzle, the blade) for the unit's CastTime, for every player. Both optional.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Casting")
	UNiagaraSystem* CastChargeVFX = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Casting")
	FVector CastChargeVFXScale = FVector(1.f);

	/**
	 * Units with ball turrets (VertexTurrets3D): when the cast starts, the ground-capable turret nearest to the
	 * cast target turns to it, the charge effect plays at that turret and the projectile leaves its barrel.
	 * The target is read from the Blueprint variable "StoredHit" (FVector, set by the projectile abilities
	 * before StartCast).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Casting")
	bool bAimVertexTurretsAtCastTarget = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Casting")
	USoundBase* CastChargeSound = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Casting")
	float CastChargeSoundScale = 1.f;

	/** Counterpart to AddCastingFallback - the cast of this ability is no longer running. */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void RemoveCastingFallback();
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float Range = 0.f;

	// Enable/Disable abilities by AbilityKey for the owner team (uses Owner from ActorInfo)
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SetAbilitiesEnabledForTeamByKey(const FString& Key, bool bEnable);

	// Enable/Disable only this owner's ability by key (call from within an ability instance)
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SetAbilityEnabledByKey(const FString& Key, bool bEnable);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SetAbilityEnabledByKeyForUnit(AUnitBase* Unit, const FString& Key, bool bEnable);
		
	// Static helpers to toggle/query by key/team id
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	static void SetAbilitiesEnabledForTeamByKey_Static(const FString& Key, int32 TeamId, bool bEnable);
		
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	static bool IsAbilityKeyDisabledForTeam(const FString& Key, int32 TeamId);

	// Force-enable abilities by AbilityKey for the owner team (overrides bDisabled and disabled-by-key)
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SetAbilitiesForceEnabledForTeamByKey(const FString& Key, bool bForceEnable);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	static void SetAbilitiesForceEnabledForTeamByKey_Static(const FString& Key, int32 TeamId, bool bForceEnable);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	static bool IsAbilityKeyForceEnabledForTeam(const FString& Key, int32 TeamId);

	/**
	 * Resolves whether the enable/disable key gate is open for an ability, with the precedence:
	 *   1) owner force-enable  2) owner disable  3) team force-enable  4) asset bDisabled  5) team disable
	 *
	 * This is the ONLY place that precedence is expressed. CanActivateAbility() delegates to it, and any
	 * code that needs to know "can this ability be used?" outside of GAS activation (the mouse-follow
	 * ability indicator, ability buttons) must use it too. Reading bDisabled directly is a bug: an
	 * ability may be force-enabled for the team/owner at runtime (that is how research unlocks work),
	 * in which case the asset flag is still true but the ability is perfectly usable.
	 *
	 * Does NOT check cost/cooldown/tags -- that is Super::CanActivateAbility's job.
	 */
	static bool IsAbilityKeyGateOpen(const UGameplayAbilityBase* AbilityCDO, int32 TeamId, const class UAbilitySystemComponent* OwnerASC);

	/** IsAbilityKeyGateOpen for callers that have a unit rather than resolved ActorInfo. */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = RTSUnitTemplate)
	static bool IsAbilityKeyGateOpenForUnit(const UGameplayAbilityBase* AbilityCDO, const AGASUnit* Unit);

	// Owner-level queries (per AbilitySystemComponent)
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	static bool IsAbilityKeyDisabledForOwner(class UAbilitySystemComponent* OwnerASC, const FString& Key);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	static bool IsAbilityKeyForceEnabledForOwner(class UAbilitySystemComponent* OwnerASC, const FString& Key);

	// Apply owner-scoped ability key toggle on the local machine (client/UI side)
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	static void ApplyOwnerAbilityKeyToggle_Local(class UAbilitySystemComponent* OwnerASC, const FString& Key, bool bEnable);

	// Apply team-scoped ability key toggle on the local machine (client/UI side)
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	static void ApplyTeamAbilityKeyToggle_Local(int32 TeamId, const FString& Key, bool bEnable);

	// Returns true if this exact ability BP class was ever executed in this play session
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	bool WasThisAbilityClassExecuted() const;

	// Returns true if the given ability BP class was ever executed in this play session
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	static bool WasAbilityClassExecuted(TSubclassOf<UGameplayAbilityBase> AbilityClass);

	// Upgrade units by applying a Gameplay Effect to all units of a certain team and matching a specific tag.
	// Also ensures that future units matching these conditions will receive the effect upon spawning.
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	static void UpgradeUnits(TSubclassOf<class UGameplayEffect> UpgradeEffect, int32 TeamId, FGameplayTag Tag);

	static void ApplyActiveUpgradesToUnit(class AUnitBase* Unit);
		
	// Debug: dump disabled/force-enabled keys per team to log
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	static void Debug_DumpDisabledAbilityKeys();
	 
protected:
	float ActivationStartTime = 0.f;

	/** Timer of the AutoCancelAfterSeconds watchdog. */
	FTimerHandle AutoCancelTimer;

	/** AutoCancelAfterSeconds is up: cancel, unless the unit is casting (then check again later). */
	void CheckAutoCancel();

private:
	FText CreateTooltipText() const;
};
