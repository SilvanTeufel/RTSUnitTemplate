// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
//#include "AbilityUnit.h"
#include "PathSeekerBase.h"
#include "Components/CapsuleComponent.h"

class AUnitBase;

#include "TransportUnit.generated.h"

class UMaterialInterface;

/** How a transporter takes units on board. */
UENUM(BlueprintType)
enum class ETransportLandingMode : uint8
{
	/** Loads where it is, no landing (bunker, ground transporters). */
	None,
	/** Lands for loading/unloading and is locked on the ground (CanMove = false) until it is sent off again. */
	LandAndHold,
	/** Lands for loading/unloading but stays movable on the ground (it can be pushed around). */
	LandMovable,
};

/**
 *
 */
UCLASS()
class RTSUNITTEMPLATE_API ATransportUnit : public APathSeekerBase
{
	GENERATED_BODY()

public:


	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool CanBeSelected = true;
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void BindTransportOverlap();
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SetCollisionAndVisibility(bool IsVisible);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void KillLoadedUnits();
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SetRdyForTransport(bool Rdy);
	
	// Loads a unit into this transport.
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void LoadUnit(AUnitBase* UnitToLoad);

	// Unloads all loaded units.
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void UnloadAllUnits();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void UnloadNextUnit();

	// Unloads only the first loaded unit (no follow-up timer). A flying lander touches down first.
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void UnloadSingleUnit();
	// Multicast to apply unload effects client-side for a unit
	UFUNCTION(NetMulticast, Reliable, Category = RTSUnitTemplate)
	void MulticastApplyUnloadEffects(class AUnitBase* LoadedUnit, const FVector& FinalUnloadLocation);

	// Multicast to apply load effects client-side for a unit
	UFUNCTION(NetMulticast, Reliable, Category = RTSUnitTemplate)
	void MulticastApplyLoadEffects(class AUnitBase* UnitToLoad, const FVector& TransporterLocation);

	UFUNCTION(BlueprintImplementableEvent, Category="RTSUnitTemplate")
	void LoadedUnit(int RemainingUnitCount);

	UFUNCTION(BlueprintImplementableEvent, Category="RTSUnitTemplate")
	void UnloadedUnit(int RemainingUnitCount); 
	
	// Replication of properties.
	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

	// Overlap callback function.
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void OnCapsuleOverlapBegin(
		UPrimitiveComponent* OverlappedComponent,
		AActor* OtherActor,
		UPrimitiveComponent* OtherComp,
		int32 OtherBodyIndex,
		bool bFromSweep,
		const FHitResult& SweepResult
	);
	
	UPROPERTY(BlueprintReadWrite, Replicated, EditAnywhere, Category = Transport)
	bool IsATransporter = false;
	// Whether this unit can be transported.
	UPROPERTY(BlueprintReadWrite, Replicated, EditAnywhere, Category = Transport)
	bool CanBeTransported = false;

	UPROPERTY(BlueprintReadWrite, Replicated, Category = Transport)
	bool RdyForTransport = false;

	/**
	 * True while this unit sits inside a transporter.
	 *
	 * Loading hides the unit and parks it in Idle without a ResourcePlace or a BuildArea - which is
	 * exactly the signature the AI's "send idle workers back to work" sweep looks for. It kept picking
	 * loaded workers out of the reactor and marching them off invisibly. Anything that hands out new
	 * orders has to skip units carrying this flag. Set in MulticastApplyLoadEffects, cleared in
	 * MulticastApplyUnloadEffects, so server and clients agree without an extra replication entry.
	 */
	UPROPERTY(BlueprintReadOnly, Category = Transport)
	bool IsInsideTransport = false;

	/** Cargo takes no orders - see AAbilityUnit::IsOrderLocked. */
	virtual bool IsOrderLocked() const override { return IsInsideTransport; }
	
	UPROPERTY(BlueprintReadWrite, Replicated, EditAnywhere, Category = Transport)
	float InstantLoadRange = 300.f;
	
	UPROPERTY(BlueprintReadWrite, Replicated, EditAnywhere, Category = Transport)
	FVector UnloadOffset = FVector(0.f, 0.f, 100.f);
	
	UPROPERTY(BlueprintReadWrite, Replicated, EditAnywhere, Category = Transport)
	float UnloadVariationMin = 100.f;

	UPROPERTY(BlueprintReadWrite, Replicated, EditAnywhere, Category = Transport)
	float UnloadVariatioMax = 200.f;


	UPROPERTY(BlueprintReadWrite, Replicated, EditAnywhere, Category = Transport)
	float UnloadInterval = 0.5f;

	UPROPERTY(BlueprintReadWrite,  EditAnywhere, Replicated, Category = Transport)
	int TransportId = 0;
	
	UPROPERTY(BlueprintReadWrite,  EditAnywhere, Replicated, Category = Transport)
	int UnitSpaceNeeded = 1;

	UPROPERTY(BlueprintReadWrite,  EditAnywhere, Replicated, Category = Transport)
	int MaxSpacePerUnitAllowed = 4;

	UPROPERTY(BlueprintReadWrite,  EditAnywhere, Replicated, Category = Transport)
	bool KillLoadedUnitsIfDestroyed = true;
	// Maximum number of units this transport can hold.
	UPROPERTY(BlueprintReadWrite, Replicated, EditAnywhere, Category = Transport)
	int MaxTransportUnits = 4;

	UPROPERTY(BlueprintReadWrite, Replicated, Category = Transport)
	int CurrentUnitsLoaded = 0;

	/**
	 * Bunker: fires the projectiles of the loaded units instead of its own - one at a time, each unit as often
	 * as it would outside, so the bunker has their combined DPS (sets PauseDuration / AttackDuration), and the
	 * hits use that unit's attack values. Loaded units share the bunker's XP gain, each 1 / their count. Units
	 * without a projectile do not shoot; none loaded with one: the bunker's own projectile and timing.
	 */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Transport)
	bool bFireLoadedUnitsProjectiles = false;

	/** Called after a unit was loaded or unloaded (after LoadedUnit / UnloadedUnit). */
	virtual void OnLoadedUnitsChanged() {}

	/**
	 * Flying transporter (dropship): when units are sent into it or it unloads, it lands (IsFlying = false, it sinks
	 * like a logistics drone) and plays LandedAnimationTable (gear extend); units board only once it is down. It stays
	 * there until it gets a move order - then IsFlying = true and TakeOffAnimationTable (gear retract).
	 * LandAndHold also locks it on the ground (CanMove = false) so nothing pushes it while units get in or out.
	 */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Transport|Landing")
	ETransportLandingMode LandingMode = ETransportLandingMode::None;

	/** Old switch (before LandingMode): true = LandAndHold. Only read in PostLoad. */
	UPROPERTY()
	bool bLandToLoad = false;

	virtual void PostLoad() override;

	/** Lands to load / unload (LandingMode is not None). */
	bool LandsToLoad() const { return LandingMode != ETransportLandingMode::None; }

	/**
	 * Server: a move order is about to be given to Unit. A transporter locked on the ground (LandAndHold) takes off
	 * first, so the order is not dropped by its CanMove = false. Returns true if it took off.
	 */
	static bool ReleaseLandedForMoveOrder(AUnitBase* Unit);

	/**
	 * Unit is a transporter held on the ground (LandAndHold, CanMove = false): it still takes move orders - the order
	 * lifts it off. Replicated, so the client's right click (which skips units with CanMove = false) sends it too.
	 */
	static bool IsHeldOnGround(const AUnitBase* Unit);

	/**
	 * Engine effects (Niagara components tagged EngineComponentTag) are switched off while it stands on the ground
	 * and on again when it takes off. Empty tag = leave them alone.
	 */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Transport|Landing")
	FName EngineComponentTag = TEXT("Engine");

	/** ISM animation table played once the transporter touched down (all rows: gear-extend clip, play once + hold). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Transport|Landing")
	TObjectPtr<class UDataTable> LandedAnimationTable = nullptr;

	/** ISM animation table played on take-off (all rows: gear-retract clip, play once + hold). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Transport|Landing")
	TObjectPtr<class UDataTable> TakeOffAnimationTable = nullptr;

	/** Tolerance (uu) on the descent of half the fly height after which the transporter counts as landed. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Transport|Landing", meta = (ClampMin = "0.0"))
	float LandedHeightTolerance = 40.f;

	/** Stays on the ground at least this long (the gear-extend clip should finish before it lifts off again). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Transport|Landing", meta = (ClampMin = "0.0"))
	float LandedMinSeconds = 1.5f;

	/** Lift off by itself once everybody is on board. Off (default): it stays down until it gets a move order. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Transport|Landing")
	bool bTakeOffWhenLoaded = false;

	/**
	 * Dust whirled up on the ground when it touches down and when it lifts off: a ground decal with the death shock
	 * wave material (M_DeathShockwave_AH - Center/StartTime/Duration/MaxRadius/Strength/RingWidth). Empty = none.
	 */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Transport|Landing")
	TObjectPtr<UMaterialInterface> LandingDustMaterial = nullptr;

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Transport|Landing")
	float LandingDustRadius = 900.f;

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Transport|Landing")
	float LandingDustDuration = 1.8f;

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Transport|Landing")
	float LandingDustStrength = 0.7f;

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Transport|Landing")
	float LandingDustRingWidth = 380.f;

	/** Take-off dust is this much of the landing dust (radius and strength). 0 = no dust on take-off. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Transport|Landing")
	float TakeOffDustScale = 0.7f;

	/** Everybody sees the dust (the landing itself runs on the server). */
	UFUNCTION(NetMulticast, Unreliable)
	void MulticastLandingDust(FVector Location, float Scale);

	/**
	 * The dust on this machine only (no replication): on the ground below Location (trace against WorldStatic - the
	 * pooled visual mesh is WorldDynamic). Also used by the Hover/Fly switch (UMassUnitVisualTweenProcessor: a unit
	 * with LandingDustMaterial gets this dust instead of its "StateGroundDecal" when the cast starts and ends).
	 */
	void SpawnLandingDustLocal(FVector Location, float Scale);

	/** With bTakeOffWhenLoaded: gives up waiting for units that never arrive after this many seconds (0 = wait forever). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Transport|Landing", meta = (ClampMin = "0.0"))
	float LandedMaxWaitSeconds = 30.f;

	/** True while this transporter should not load anybody yet (still airborne or descending for a load). */
	bool WantsToLandForLoad() const;

	/** Server: the units were ordered into this transporter - land and wait for them (LandsToLoad only). */
	UFUNCTION(BlueprintCallable, Category = "Transport|Landing")
	void BeginLandForLoad(const TArray<class AUnitBase*>& Units);

protected:
	void TickLandForLoad();
	void TakeOffAfterLoad();
	float GetHeightAboveGround() const;

	FTimerHandle LandForLoadTimer;
	TArray<TWeakObjectPtr<class AUnitBase>> PendingLoaders;
	bool bLandingForLoad = false;
	bool bLandedForLoad = false;
	float LandedSince = 0.f;
	float LandStartZ = 0.f;
	float LastLandZ = 0.f;
	float LandZStableSince = 0.f;
	float LandStartTime = 0.f;
	bool bHeldStillForLoad = false;
	/** UnloadAllUnits came while it was flying: it unloads once it touched down. */
	bool bUnloadWhenLanded = false;
	/** UnloadSingleUnit came while it was flying: only one unit comes out once it touched down. */
	bool bUnloadOnlyOneWhenLanded = false;

	/** Puts the first loaded unit on the ground next to the transporter. False if nothing is loaded. */
	bool UnloadFrontUnit();

	/** IsFlying = false, stop, gear out + dust, and the landing timer (TickLandForLoad). */
	void StartLandingForLoad();

	/** LandAndHold: CanMove was switched off on touch-down (switched on again at take-off). Replicated for the clients' orders. */
	UPROPERTY(Replicated)
	bool bLockedOnGround = false;

	/** Sets CanMove and lets the Mass side follow at once (stop tag on / off). */
	void SetGroundLock(bool bLock);

	/** Everybody: engine effects (Niagara tagged EngineComponentTag) on or off. */
	UFUNCTION(NetMulticast, Reliable)
	void MulticastSetEnginesActive(bool bActive);

	// Timer handle used to schedule unloading.
	FTimerHandle UnloadTimerHandle;
	
	
	// Array holding the loaded units.
	UPROPERTY(BlueprintReadWrite, Replicated, EditAnywhere, Category = Transport)
	TArray<ATransportUnit*> LoadedUnits;
	
};