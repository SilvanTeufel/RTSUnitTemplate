// Copyright 2022 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "AbilityUnit.h"
#include "NavModifierVolume.h"
#include "GameFramework/Character.h"
#include "Components/WidgetComponent.h"
#include "Core/UnitData.h"
#include "Core/LogisticsData.h"
#include "Actors/WorkArea.h"
#include "Actors/WorkResource.h"
#include "PathSeekerBase.h"
#include "UnitBase.h"
#include "BuildingBase.generated.h"

class AEnergyWall;
class UMaterialInterface;

UENUM(BlueprintType)
enum class EExtensionSnapMethod : uint8
{
	None      UMETA(DisplayName = "Fixed Offset (No Snap)"),
	Snap1Way  UMETA(DisplayName = "1-Way Snap (Fix Direction)"),
	Snap2Way  UMETA(DisplayName = "2-Way Snap (180 Degree)"),
	Snap4Way  UMETA(DisplayName = "4-Way Snap (90 Degree)"),
	Snap8Way  UMETA(DisplayName = "8-Way Snap (45 Degree)")
};

UCLASS()
class RTSUNITTEMPLATE_API ABuildingBase : public AUnitBase
{
	GENERATED_BODY()
	
public:

	// Constructor declaration
	ABuildingBase(const FObjectInitializer& ObjectInitializer);
	
	// Rotate a Niagara component to face the Origin (AWorkingUnitBase) of the WorkArea, with an optional rotation offset.
	UFUNCTION(BlueprintCallable, NetMulticast, Reliable, Category = Construction)
	void MulticastRotateNiagaraToOrigin(UNiagaraComponent* NiagaraToRotate, const FRotator& RotationOffset, float InRotateDuration, float InRotationEaseExponent, ERotationAxis AxisSelection = ERotationAxis::Full);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool RunTimeCustomDepthSwitch = true;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool HasWaypoint = true;

	// --- Rally / waypoint line origin (HUD) ---------------------------------
	// Local-space offset (rotated by the building's actor rotation) from which the rally/waypoint
	// line is drawn in AHUDBase::DrawSelectedBuildingWaypointLinks. Lets designers lift the line off
	// the pivot to a sensible spot (door, flag, roof). Zero = legacy pivot behavior. If this is left
	// at zero AND WaypointLineOriginSocket does not resolve, the HUD's WPLineDefaultOriginOffset is
	// used instead.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Waypoint")
	FVector WaypointLineOriginOffset = FVector::ZeroVector;

	// Optional socket/bone on this building's primary skeletal mesh (ACharacter::GetMesh()). When set
	// and it resolves on a FINISHED building, its world location overrides WaypointLineOriginOffset.
	// Ignored for construction sites and for ISM-only buildings whose skeletal mesh has no such socket
	// — those fall back to the offset.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Waypoint")
	FName WaypointLineOriginSocket = NAME_None;

	// Optional local-space offset (rotated by the WAYPOINT's actor rotation) applied to the END of the
	// rally line. Symmetric target control; zero keeps the historical waypoint-actor location.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Waypoint")
	FVector WaypointLineTargetOffset = FVector::ZeroVector;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool CancelsAbilityOnRightClick = false;
	
	/**
	 * What this building does with delivered resources - see EBaseType.
	 *   CollectAndStore: workers deliver, credited at once (the old IsBase = true).
	 *   CollectOnly:     workers deliver, kept in StoredResources until logistics units haul it away.
	 *   StoreOnly:       only logistics units deliver; credited at once.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	EBaseType BaseType = EBaseType::None;

	/**
	 * How much of the CLIFF vegetation/rocks (PCG graphs with "Cliff" in their name) this building clears when
	 * it is placed, as a fraction of its clear radius (UPCGClearingBlueprintLibrary::ClearPCGInstancesInRadius).
	 * Plain-ground PCG keeps the full radius. 0 = keep cliffs completely. Negative = automatic: 0 for
	 * extractors (CollectOnlyWithoutWorker - they stand right at the cliffs), 0.4 for every other building.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "RTSUnitTemplate|PCG")
	float PCGCliffClearScale = -1.f;

	float GetPCGCliffClearScale() const
	{
		return PCGCliffClearScale >= 0.f ? PCGCliffClearScale
			: (BaseType == EBaseType::CollectOnlyWithoutWorker ? 0.f : 0.4f);
	}

	/**
	 * Read-only mirror: true when WORKERS deliver here (CollectAndStore or CollectOnly). Kept so every
	 * existing IsBase check - worker routing, AI base logic, Blueprints - keeps working. A StoreOnly
	 * depot is deliberately not IsBase. Set BaseType instead; assets saved with IsBase = true are
	 * migrated to CollectAndStore when they load.
	 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	bool IsBase = false;

	/** Migrates a legacy IsBase = true into BaseType and re-derives the IsBase mirror. Idempotent. */
	void SyncBaseTypeMirror();

	virtual void PostLoad() override;
#if WITH_EDITOR
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
#endif

	/** Workers may drop their load here (CollectAndStore, CollectOnly). */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|Logistics")
	bool AcceptsWorkerDelivery() const { return BaseType == EBaseType::CollectAndStore || BaseType == EBaseType::CollectOnly; }

	/** Delivered resources go straight to the team counter (CollectAndStore, StoreOnly) - a road ends here. */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|Logistics")
	bool CreditsOnReceive() const { return BaseType == EBaseType::CollectAndStore || BaseType == EBaseType::StoreOnly; }

	/**
	 * Resources are kept here until logistics units collect them - a road starts here. CollectOnly and
	 * CollectOnlyWithoutWorker keep what they collect, a Converter keeps what it produces.
	 */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|Logistics")
	bool StoresLocally() const { return BaseType == EBaseType::CollectOnly || BaseType == EBaseType::CollectOnlyWithoutWorker || BaseType == EBaseType::Converter; }

	/** Extracts the resource place it stands on by itself (CollectOnlyWithoutWorker). */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|Logistics")
	bool ExtractsByItself() const { return BaseType == EBaseType::CollectOnlyWithoutWorker; }

	/** Converts one resource type into another (Converter). */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|Logistics")
	bool IsConverter() const { return BaseType == EBaseType::Converter; }

	/** Logistics units may load Converter supply here: the collecting bases (CollectAndStore, CollectOnly, CollectOnlyWithoutWorker). */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|Logistics")
	bool SuppliesConverters() const { return BaseType == EBaseType::CollectAndStore || BaseType == EBaseType::CollectOnly || BaseType == EBaseType::CollectOnlyWithoutWorker; }

	/**
	 * True if this base can hand out ResourceType as Converter supply. A CollectAndStore base gives from
	 * the team account, so it always can; a CollectOnly base can if it takes that type from workers; a
	 * CollectOnlyWithoutWorker if its resource place is of that type.
	 */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|Logistics")
	bool CanProvideResource(EResourceType ResourceType) const;

	/**
	 * Road actor of the logistics links this building starts (or, if the other end sets none, ends) - per
	 * faction, e.g. the organic pipelines on the Xeno parent. Empty = the game mode's choice. A
	 * TeamLogisticsSettings entry of the game mode still wins (a level that wants something else per team).
	 */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RTSUnitTemplate|Logistics")
	TSubclassOf<class ALogisticsRoad> LogisticsRoadClass;

	/** Total amount a CollectOnly base (or the output store of a Converter) can hold, all types together. 0 = unlimited. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Logistics",
	          meta = (EditCondition = "BaseType == EBaseType::CollectOnly || BaseType == EBaseType::CollectOnlyWithoutWorker || BaseType == EBaseType::Converter", ClampMin = "0"))
	float StorageCapacity = 0.f;

	/**
	 * Height of the roof above the bottom of the building's capsule, where flying logistics units with
	 * LogisticsBehavior = LandOnRoof touch down. 0 = automatic (top of the building's ISM mesh, or of its
	 * skeletal mesh when bUseSkeletalMovement).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Logistics", meta = (ClampMin = "0", EditCondition = "bAllowRoofLanding"))
	float RoofLandingHeight = 0.f;

	/**
	 * Flying logistics units with LogisticsBehavior = LandOnRoof land on the roof of this building. Off = they
	 * land on the ground beside it, like LogisticsBehavior = Default.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Logistics")
	bool bAllowRoofLanding = true;

	// --- Converter --------------------------------------------------------------------------------
	// The input is kept apart from StoredResources (the output), so the logistics units that empty the
	// output store never carry supply away again.

	/** A conversion is picked. Set in the Blueprint for a converter that starts working at once. */
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadOnly, Category = "RTSUnitTemplate|Logistics|Converter",
	          meta = (EditCondition = "BaseType == EBaseType::Converter"))
	bool bHasConversion = false;

	/** The type this converter is supplied with. */
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadOnly, Category = "RTSUnitTemplate|Logistics|Converter",
	          meta = (EditCondition = "BaseType == EBaseType::Converter"))
	EResourceType ConversionInput = EResourceType::Primary;

	/** The type it produces. */
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadOnly, Category = "RTSUnitTemplate|Logistics|Converter",
	          meta = (EditCondition = "BaseType == EBaseType::Converter"))
	EResourceType ConversionOutput = EResourceType::Secondary;

	/** Input used per conversion cycle. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Logistics|Converter",
	          meta = (EditCondition = "BaseType == EBaseType::Converter", ClampMin = "0.01"))
	float ConversionInputAmount = 5.f;

	/** Output produced per conversion cycle. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Logistics|Converter",
	          meta = (EditCondition = "BaseType == EBaseType::Converter", ClampMin = "0"))
	float ConversionOutputAmount = 5.f;

	/** Seconds between two conversion cycles. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Logistics|Converter",
	          meta = (EditCondition = "BaseType == EBaseType::Converter", ClampMin = "0.1"))
	float ConversionInterval = 2.f;

	/** How much input the converter holds. Logistics units stop supplying once it is full. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Logistics|Converter",
	          meta = (EditCondition = "BaseType == EBaseType::Converter", ClampMin = "1"))
	float ConversionInputCapacity = 100.f;

	/** Input delivered and not converted yet (of type ConversionInput). Server-owned. */
	UPROPERTY(Replicated, VisibleInstanceOnly, BlueprintReadOnly, Category = "RTSUnitTemplate|Logistics|Converter")
	float ConversionInputStock = 0.f;

	UPROPERTY(Replicated, VisibleInstanceOnly, BlueprintReadOnly, Category = "RTSUnitTemplate|Logistics|Converter")
	EConversionState ConversionState = EConversionState::NoRecipe;

	/**
	 * Picks the conversion (server). Input still waiting for the old conversion is moved into the output
	 * store as what it is, so the logistics units take it to a storing base - nothing is lost. Supply on
	 * its way for the old conversion is carried back to where it was loaded.
	 */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Logistics|Converter")
	void SetConversion(EResourceType Input, EResourceType Output);

	/**
	 * Switches the converter off (server): no conversion until one is picked again. Input still waiting is
	 * moved into the output store as what it is; supply on its way goes back to where it was loaded.
	 */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Logistics|Converter")
	void ClearConversion();

	/** True if Input -> Output is the conversion running now. */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|Logistics|Converter")
	bool IsConversionActive(EResourceType Input, EResourceType Output) const { return bHasConversion && ConversionInput == Input && ConversionOutput == Output; }

	/** Room left for input. */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|Logistics|Converter")
	float GetConversionInputSpace() const { return FMath::Max(0.f, ConversionInputCapacity - ConversionInputStock); }

	/** A logistics unit unloads supply (server). Only the current input type, up to the capacity. Returns the amount accepted. */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Logistics|Converter")
	float ReceiveConversionInput(EResourceType ResourceType, float Amount);

	/** CollectOnlyWithoutWorker: amount taken from the resource place per extraction cycle. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Logistics",
	          meta = (EditCondition = "BaseType == EBaseType::CollectOnlyWithoutWorker", ClampMin = "0"))
	float ExtractionAmount = 5.f;

	/** CollectOnlyWithoutWorker: seconds between two extraction cycles. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Logistics",
	          meta = (EditCondition = "BaseType == EBaseType::CollectOnlyWithoutWorker", ClampMin = "0.1"))
	float ExtractionInterval = 2.f;

	/**
	 * CollectOnlyWithoutWorker: share of each extracted amount that the resource place loses.
	 * 1 = the place shrinks by what is extracted, 0.5 = by half of it (the place lasts twice as long),
	 * 0 = the place never runs out.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Logistics",
	          meta = (EditCondition = "BaseType == EBaseType::CollectOnlyWithoutWorker", ClampMin = "0"))
	float ExtractionDepletionFactor = 1.f;

	/** CollectOnlyWithoutWorker: the building dies (SetHealth(0) - death effects, sounds and all) once its resource place is used up. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Logistics",
	          meta = (EditCondition = "BaseType == EBaseType::CollectOnlyWithoutWorker"))
	bool bDieWhenResourceDepleted = false;

	/**
	 * CollectOnlyWithoutWorker: the resource place this building extracts. Set when its BuildArea
	 * finishes; a building placed in the level (or restored from a save) finds the place it stands on.
	 */
	UPROPERTY(Replicated, VisibleInstanceOnly, BlueprintReadOnly, Category = "RTSUnitTemplate|Logistics")
	AWorkArea* ExtractionResourcePlace = nullptr;

	/** True while the last extraction cycle actually moved resources (false when the store is full,
	 *  the place is gone or the building is dead). Replicated; drives e.g. CastOscillation. */
	UPROPERTY(Replicated, VisibleInstanceOnly, BlueprintReadOnly, Category = "RTSUnitTemplate|Logistics")
	bool bIsExtracting = false;

	/** Links this building and Place both ways (nullptr releases the current place). Server only. */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Logistics")
	void SetExtractionResourcePlace(AWorkArea* Place);

	/** CollectOnlyWithoutWorker without a place: link the free resource place it stands on, if any. Server only. */
	void LinkResourcePlaceUnderneath();

	/**
	 * Components (by name, e.g. the jets under a hovering reactor) only shown while switched on with
	 * SetToggleVFXActive: hidden from the start, shown and hidden again on the server and every client
	 * (replicated, so a player joining later sees the current state too). Niagara systems are activated and
	 * deactivated along with it.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Visual")
	TArray<FName> ToggleVFXComponentNames;

	/** Server: shows (true) or hides (false) the ToggleVFXComponentNames components everywhere. */
	UFUNCTION(BlueprintCallable, BlueprintAuthorityOnly, Category = "RTSUnitTemplate|Visual")
	void SetToggleVFXActive(bool bActive);

	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|Visual")
	bool IsToggleVFXActive() const { return bToggleVFXActive; }

	/**
	 * Switches the ToggleVFXComponentNames on by itself while the building flies (IsFlying) and off again
	 * FlightVFXLandingHoldSeconds after IsFlying went false (the descent) - the thrusters under a flying main base.
	 * Server; the state replicates like SetToggleVFXActive.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Visual")
	bool bToggleVFXWhileFlying = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Visual", meta = (ClampMin = "0", EditCondition = "bToggleVFXWhileFlying"))
	float FlightVFXLandingHoldSeconds = 1.5f;

	/** Shown toggle effects hang on the actor: it has to follow the Mass transform every frame while they are on. */
	virtual bool HasActiveAttachedEffect() const override;

protected:
	UPROPERTY(ReplicatedUsing = OnRep_ToggleVFXActive)
	bool bToggleVFXActive = false;

	UFUNCTION()
	void OnRep_ToggleVFXActive();

	/** Shows or hides the ToggleVFXComponentNames components by bToggleVFXActive. */
	void ApplyToggleVFX();

private:
	FTimerHandle FlightVFXTimerHandle;
	double FlightVFXLandingSince = -1.0;
	void UpdateFlightVFX();

	/**
	 * A base that flies and lands somewhere else (DataCenter "migration", tester 10.12.2026): roads and the
	 * workers on their way to it still pointed at the old site. Watches IsFlying on the server and, once it
	 * landed, rebuilds the roads and sends the workers that head for a base to the closest one again.
	 */
	FTimerHandle RelocationWatchHandle;
	bool bRelocationWasFlying = false;
	FTimerHandle RelocationRedispatchHandle;
	void WatchBaseRelocation();
	void OnBaseRelocated();

	FTimerHandle ExtractionTimerHandle;

	/** A resource place was linked at least once - with bDieWhenResourceDepleted losing it kills the building. */
	bool bHadExtractionResourcePlace = false;

	/** bDieWhenResourceDepleted: unlinks, stops extracting and calls SetHealth(0). */
	void DieFromDepletedResource();

	/** One extraction cycle: moves ExtractionAmount from the resource place into StoredResources. */
	void ExtractionTick();

	FTimerHandle ConversionTimerHandle;

	/** One conversion cycle: ConversionInputAmount of the input stock becomes ConversionOutputAmount in StoredResources. */
	void ConversionTick();

public:

	/** What a CollectOnly base currently holds, per EResourceType (index = enum value). Server-owned. */
	UPROPERTY(Replicated, VisibleInstanceOnly, BlueprintReadOnly, Category = "RTSUnitTemplate|Logistics")
	TArray<float> StoredResources;

	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|Logistics")
	float GetStoredResourceAmount(EResourceType ResourceType) const;

	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|Logistics")
	float GetStoredResourceTotal() const;

	/** True when a capacity is set and reached. Workers then look for another base. */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|Logistics")
	bool IsStorageFull() const;

	/**
	 * The one place delivered resources enter a base (server). Credits the team or keeps them in
	 * storage, depending on BaseType. bForce stores past a full capacity: workers deliver with it,
	 * because they only come here while the store still has room (or no other base can take the
	 * load) - so a load is always taken whole and a worker is never stuck holding it. Returns the
	 * amount accepted.
	 */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Logistics")
	float ReceiveResource(EResourceType ResourceType, float Amount, int32 FromTeamId, bool bForce = false);

	/**
	 * Let the building's material wobble when resources arrive or leave (workers, logistics units, pipelines -
	 * anything through ReceiveResource / ReceiveConversionInput / TakeStoredResource, and a CollectAndStore base
	 * supplying from its team's account): per-instance custom data 20 = world time of the last one, on every client. The material turns it into a short jiggle that dies down by itself (e.g.
	 * MF_ResourceArrivalWobble). Needs a pooled visual (21 custom data floats).
	 */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RTSUnitTemplate|Logistics")
	bool bPulseOnResourceArrival = true;

	/** At most one pulse per this many seconds (each one is an unreliable multicast). */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RTSUnitTemplate|Logistics", meta = (ClampMin = "0"))
	float ResourcePulseMinInterval = 0.3f;

	UFUNCTION(NetMulticast, Unreliable)
	void MulticastResourcePulse();

	/** Server: a delivery arrived or left - sends the pulse (see bPulseOnResourceArrival). */
	void PulseResourceArrival();

	/** Server world time of the last pulse. */
	double LastResourcePulseTime = -1.0e9;

	/** Pulses sent (server) / received and written into the visual (clients). For checking in the editor. */
	UPROPERTY(Transient, VisibleInstanceOnly, Category = "RTSUnitTemplate|Logistics")
	int32 ResourcePulseCount = 0;

	/** Removes up to MaxAmount of one type from storage (server). Returns what was taken. */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Logistics")
	float TakeStoredResource(EResourceType ResourceType, float MaxAmount);

	/**
	 * Resource capacity this building adds to its team while it stands, and gives back when it dies.
	 *
	 * Mainly for supply: units cost Rare, which is supply-like, so without a building that raises the Rare
	 * cap a faction simply cannot train anything once it reaches the starting limit. The Singularian Reactor
	 * does this from its own Blueprint; expressing it as data means any building can, without duplicating
	 * that graph. Leave at zero for buildings that grant nothing.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Supply")
	FBuildingCost SupplyCapacityGain;

	/** Upper bound for the capacity this building may contribute to, matching the Reactor's own cap. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Supply")
	float SupplyCapacityLimit = 150.f;

	// --- Rally point ------------------------------------------------------------------------
	// Where units this building produces go once they exist. Without one they are left standing on
	// the spawn spot, which is inside the base, so they block the next production and the workers
	// squeezing past them.

	/** False means "no explicit point set", and GetRallyPointLocation falls back to the base edge. */
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Rally")
	bool bHasRallyPoint = false;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Rally")
	FVector RallyPointLocation = FVector::ZeroVector;

	/** Set when the rally point was placed on a deposit: produced workers start mining there directly. */
	UPROPERTY(BlueprintReadWrite, Category = "RTSUnitTemplate|Rally")
	TObjectPtr<class AWorkArea> RallyResourceArea = nullptr;

	/** How far out the default (unset) rally point sits - the "edge of the base". */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Rally")
	float DefaultRallyDistance = 900.f;

	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Rally")
	void SetRallyPoint(FVector NewLocation, class AWorkArea* ResourceArea);

	/** The explicit point when one is set, otherwise a point on the base edge facing away from home. */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Rally")
	FVector GetRallyPointLocation() const;

	/** Sends a newly produced unit on its way; workers to the rallied deposit, everything else to the point. */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Rally")
	void ApplyRallyPointToUnit(AUnitBase* NewUnit);

	/**
	 * Gives the granted capacity back.
	 *
	 * Public because Destroyed() is not enough: a building that is killed in combat only goes to the
	 * Dead state - the actor stays around as a ruin - so the capacity was never handed back and a team
	 * kept the supply of buildings it had already lost. AUnitBase calls this from the death path too;
	 * bSupplyCapacityApplied makes the double call harmless.
	 */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Supply")
	void ReleaseSupplyCapacity();

	/**
	 * Raises the capacity this building grants by Bonus - at once, and as part of SupplyCapacityGain, so
	 * ReleaseSupplyCapacity hands it back together with the rest when the building dies (supply like).
	 * Server only. Returns false and changes nothing while the building grants nothing (not yet applied,
	 * already released) or the team is at SupplyCapacityLimit - the caller must not charge for it then.
	 */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Supply")
	bool AddSupplyCapacityBonus(const FBuildingCost& Bonus);

	/** How often AddSupplyCapacityBonus succeeded on this building. Replicated for the visual. */
	UPROPERTY(ReplicatedUsing = OnRep_SupplyBoostCount, BlueprintReadOnly, Category = "RTSUnitTemplate|Supply")
	int32 SupplyBoostCount = 0;

	/** Component name of the mesh that shows the boost (the reactor: "Sphere"). None = no visual. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Supply")
	FName SupplyBoostMeshName = NAME_None;

	/** Material that mesh gets once the building is boosted. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Supply")
	TObjectPtr<UMaterialInterface> SupplyBoostMaterial = nullptr;

	/** Server and clients, whenever SupplyBoostCount changes. Default: SupplyBoostMaterial on SupplyBoostMeshName. */
	UFUNCTION(BlueprintNativeEvent, Category = "RTSUnitTemplate|Supply")
	void OnSupplyBoostChanged();

	UFUNCTION()
	void OnRep_SupplyBoostCount();

	/**
	 * Transporter buildings that only produce while staffed (Antimatter, MetabolicSiphon) pull their crew
	 * in themselves shortly after completion. The AI could never do it reliably: its click lands under its
	 * camera, and the workers it selects get re-tasked by the next decision tick before they arrive.
	 * Only fills up to MaxTransportUnits and only takes this team's own workers.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Transport")
	bool bAutoLoadNearbyWorkers = false;

	/** Search radius for bAutoLoadNearbyWorkers. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Transport",
	          meta = (EditCondition = "bAutoLoadNearbyWorkers"))
	float AutoLoadWorkerRadius = 6000.f;

	/** Delay before the auto-load runs; TeamId is only assigned after spawn. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Transport",
	          meta = (EditCondition = "bAutoLoadNearbyWorkers"))
	float AutoLoadDelaySeconds = 1.5f;

	/**
	 * How long into a match the auto-load keeps re-asking who owns this team before settling on
	 * "human player".
	 *
	 * Controllers are not all in place during the first seconds: a building placed in the level starts
	 * its timer before the AI controller for its team exists. Measured in Level_AITest_Xeno_AH - at
	 * 1.5 s team 2 answers "player", twenty seconds later the same team answers "AI". A building the AI
	 * actually constructs is finished long after that and answers correctly on the first try, so this
	 * only costs level-placed transporters a few seconds.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Transport",
	          meta = (EditCondition = "bAutoLoadNearbyWorkers"))
	float AutoLoadOwnerResolveSeconds = 10.f;

	/**
	 * The worker that finished this building, handed over by the build-completion path.
	 *
	 * Only used for the human player's auto-load: a player who places a reactor expects the one worker
	 * they sent to walk in, not four of them pulled off their resource nodes without being asked. Weak,
	 * because that worker may well be dead by the time the load timer fires.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "RTSUnitTemplate|Transport")
	TWeakObjectPtr<AUnitBase> BuilderWorker;

	/**
	 * Everyone who worked on this building's site, handed over at completion.
	 *
	 * A site can have several workers, and a player who sent three of them expects all three to walk
	 * in - not one, with the rest wandering back to the nearest ore. BuilderWorker (the one who
	 * finished it) stays as the fallback for sites that never registered a worker list.
	 */
	// Ohne BlueprintReadOnly: UHT laesst TArray<TWeakObjectPtr<>> nicht ins Blueprint durch
	// ("is not supported by blueprint"). Als reines UPROPERTY bleibt es fuer die Serialisierung
	// sichtbar, und gebraucht wird es ohnehin nur im C++-Ladeweg.
	UPROPERTY()
	TArray<TWeakObjectPtr<AUnitBase>> BuilderWorkers;

	/**
	 * Loads own workers once the building is up.
	 *
	 * AI teams get filled to MaxTransportUnits - see bAutoLoadNearbyWorkers for why they cannot do it by
	 * hand. Human teams only get BuilderWorker, because for them this is a convenience, not a crutch.
	 */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Transport")
	void AutoLoadNearbyWorkers();

	/** True if the controller owning this building's team is flagged bIsAi. Twin of AWorkArea::IsOwnedByAiTeam. */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Transport")
	bool IsOwnedByAiTeam() const;

protected:
	/** Grants SupplyCapacityGain once the team id is known. */
	void ApplySupplyCapacity();

	/** Guards against granting twice and against giving back what was never granted. */
	bool bSupplyCapacityApplied = false;

public:

	// --- Which resources may be delivered here? (Details panel) ----------------------------
	// Only meaningful while IsBase is true. Off by default, which keeps the historical
	// behavior: this base accepts EVERY resource type.
	// Config only - set it on the Blueprint default. It is not replicated (clients read the same
	// CDO value); change it at runtime on the SERVER only, where the worker AI runs.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Resources")
	bool bRestrictAcceptedResources = false;

	// The resource types a worker may drop off here. Only used when bRestrictAcceptedResources
	// is true. An EMPTY list then means "this base accepts nothing".
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Resources", meta = (EditCondition = "bRestrictAcceptedResources"))
	TArray<EResourceType> AcceptedResourceTypes;

	// True if a worker may deliver ResourceType to this base. Always true while
	// bRestrictAcceptedResources is off. EResourceType::MAX ("carrying nothing") always passes,
	// so an empty-handed worker can still walk home to be re-dispatched.
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|Resources")
	bool AcceptsResourceType(EResourceType ResourceType) const;

	// Per-building adjustment to controller SnapGap (can be negative). Effective gap is clamped to >= 0.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = BuildingSnap)
	float SnapGapAdjustment = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float BeaconRange = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FVector ExtensionOffset = FVector(20.f, 20.f, 0.f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool ExtensionGroundTrace = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	EExtensionSnapMethod ExtensionSnapMethod = EExtensionSnapMethod::Snap4Way;

	/**
	 * Eigener Grenzwert fuer den Bodenhoehenunterschied beim Ablegen eines Anbaus. Negativ = der
	 * Wert des PlayerControllers (ExtensionGroundZThreshold) gilt.
	 *
	 * WARUM je Gebaeude und nicht global: fuer die meisten Anbauten sind 10 uu richtig - sie sollen
	 * buendig am Gebaeude sitzen. WallTower sind der Gegenfall: eine Mauer laeuft ueber Gelaende und
	 * muss Hoehenunterschiede ueberbruecken duerfen. Ein einziger globaler Wert kann nur eines von
	 * beidem richtig machen.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float ExtensionGroundZThresholdOverride = -1.f;

	/**
	 * Die Vorschau dieses Anbaus uebernimmt die HOEHE DES WIRTSGEBAEUDES statt sich auf den Boden
	 * unter sich selbst zu setzen.
	 *
	 * Fuer WallTower gedacht. Gemessen am 22.09.2026: die Vorschau sass korrekt auf IHREM Boden,
	 * der aber an Gelaendestufen konstant 51 bis 503 uu unter dem Turmsockel lag - am Schirm sah
	 * es aus, als starte die Wand im Boden. Fuer eine Wand zaehlt der Anschluss am Turm, nicht das
	 * Gelaende darunter; sie darf ruhig durchs Gelaende laufen.
	 *
	 * Fuer alle anderen Anbauten bleibt es beim Bodenbezug - die sollen buendig aufsitzen.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bExtensionFollowsHostHeight = false;

	/**
	 * Stay at the height the building was built at instead of following the ground below - for a building
	 * that sits on another one (e.g. a turret on a bunker roof). The ground trace ignores buildings, so
	 * without this it sinks down to the terrain.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bKeepSpawnHeight = false;

	/**
	 * Extra yaw for extensions of THIS building, on top of the snap direction.
	 *
	 * The snap turns an extension so its local +X faces away from the host. Some buildings want it
	 * turned across that instead - the BioIntegrator attaches on its short, angular end, where the
	 * extension only sits flush when it is rotated 90 degrees. This rotates the facing only; the
	 * extension stays on the side the snap picked. The work area carries its own rotation over into
	 * ServerMeshRotationBuilding, so the finished building turns with the preview - one value, both.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float ExtensionRotationOffset = 0.f;

	/**
	 * Derive the extension distance from the two footprints instead of the length of ExtensionOffset.
	 *
	 * A single fixed offset per host cannot be right when one building constructs extensions of very
	 * different size - the CybernaticFactory places a 177 and a 623 unit wide one on the same edge,
	 * so any single value leaves one of them either buried or floating. With this on, ExtensionOffset
	 * only says WHICH axis and direction to use (and keeps its Z); the distance comes from the real
	 * meshes. Off by default so existing projects keep their hand-tuned values.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bExtensionAutoDistance = false;

	/** Clearance between host and extension when bExtensionAutoDistance is on. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate,
	          meta = (EditCondition = "bExtensionAutoDistance"))
	float ExtensionGap = 20.f;

	/**
	 * An extension whose mesh sits sideways off its actor (ISM relative Y) keeps that offset in the SAME world
	 * direction on the opposite side of this host. Without it the snap turns the extension by 180 deg there and the
	 * offset flips to the other end (09.12.2026: CybernaticFactory, Ascension Module fitted on one long side only).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bExtensionMirrorSideOffset = false;

	/**
	 * Centre-to-centre distance for an extension on each side of this host (+X, -X, +Y, -Y), when
	 * bExtensionAutoDistance is on: host mesh edge on that side + the extension's extent towards the host + ExtensionGap.
	 * Both footprints come from the ISM meshes WITH their component offset, yaw and scale (07.12.2026: the
	 * CybernaticFactory mesh sits 55 uu off-centre, Extension D is turned 90 deg - the old half-width formula
	 * buried the extension on one side). The extension's inner side is its local -X (the snap turns +X outwards),
	 * turned by ExtensionRotationOffset. Returns false when a footprint is unknown (then ExtensionOffset applies).
	 */
	bool GetExtensionSideDistances(TSubclassOf<class AWorkArea> ExtensionArea, float OutDist[4]) const;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool ExtensionMovementAllowed = false;
	
	// Replicated so clients can evaluate UGameplayAbilityBase::UnlockedByExtensionClass too.
	UPROPERTY(Replicated, BlueprintReadWrite, Category = RTSUnitTemplate)
	ABuildingBase* Extension = nullptr;

	UPROPERTY(Replicated, BlueprintReadWrite, Category = RTSUnitTemplate)
	ABuildingBase* Origin = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TSubclassOf<AEnergyWall> EnergyWallClass;

	UPROPERTY(Replicated, BlueprintReadWrite, Category = RTSUnitTemplate)
	TArray<AEnergyWall*> EnergyWallArray;

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SpawnEnergyWall(TSubclassOf<AEnergyWall> InEnergyWallClass, ABuildingBase* InOrigin);

	/**
	 * Wie viele EnergyWalls ein Turm hoechstens hat. Solange er weniger hat, bleibt seine
	 * Bau-Ability (Schluessel ExtensionAbility) frei - er kann also auch nach dem ersten Turm
	 * einen zweiten bauen. Nur fuer Gebaeude mit EnergyWallClass; 0 = Ability nicht anfassen.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	int32 MaxEnergyWalls = 2;

	/** Gueltige EnergyWalls dieses Gebaeudes. */
	UFUNCTION(BlueprintPure, Category = RTSUnitTemplate)
	int32 GetEnergyWallCount() const;

	/** Extensions dieses Gebaeudes, die gerade noch gebaut werden (laufende Baustellen). */
	UFUNCTION(BlueprintPure, Category = RTSUnitTemplate)
	int32 GetPendingExtensionBuildCount() const;

	/**
	 * Schaltet die Bau-Ability nach der Zahl der Waende plus laufender Baustellen frei oder ab
	 * (Server). Laeuft einen Takt verzoegert, damit es nach dem Blueprint-BeginPlay der Extension
	 * greift, das den Wirt sperrt.
	 */
	void RefreshEnergyWallBuildAbility();

	/**
	 * Server: unlocks or locks the extension build ability (key ExtensionAbility) from the actual state - free when
	 * the building has no living extension and no extension site under construction. Energy-wall towers use
	 * RefreshEnergyWallBuildAbility instead. Called when an extension or an extension site dies or goes away: the
	 * unlock used to happen only in the Blueprint IsDead events, which some deaths never reach (the Mass death signal
	 * clears the site's WorkArea/BuildArea first, or the unit dies without DeadEffectsAndEvents) - then the host
	 * could never build its extension (Bunker turret) again. Runs one tick later, like the energy-wall version.
	 */
	void RefreshExtensionBuildAbility();

	/** Server: tells the host (Origin) of this extension to re-check its extension build ability. */
	void NotifyOriginExtensionGone();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SetEnergyWallsActive(bool bActive);

	UFUNCTION(BlueprintPure, Category = RTSUnitTemplate)
	bool GetEnergyWallActive() const;
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SetBeaconRange(float NewRange);
	
	virtual void Tick(float DeltaTime) override;

	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

	virtual void BeginPlay() override;
	
	virtual void Destroyed() override;

	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

	virtual void SyncAttachedAssetsVisibility() override;
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void OnOverlapBegin(
		UPrimitiveComponent* OverlappedComp, 
		AActor* OtherActor,
		UPrimitiveComponent* OtherComp, 
		int32 OtherBodyIndex,
		bool bFromSweep, 
		const FHitResult& SweepResult
	);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleBaseArea(AUnitBase* UnitBase, AResourceGameMode* ResourceGameMode, bool CanAffordConstruction);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SwitchResourceArea(AUnitBase* UnitBase, AResourceGameMode* ResourceGameMode, int32 RecursionCount = 0);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	bool SwitchBuildArea(AUnitBase* UnitBase, AResourceGameMode* ResourceGameMode);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void DespawnWorkResource(AWorkResource* ResourceToDespawn);


	virtual void SetEnemyVisibility(AActor* DetectingActor, bool bVisible) override;

	// Returns true if this building's location is within range of any Beacon (any BuildingBase with BeaconRange > 0)
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	bool IsInBeaconRange() const;

	// Utility: Returns true if the given world location is within range of any Beacon (any BuildingBase with BeaconRange > 0)
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	static bool IsLocationInBeaconRange(UWorld* World, const FVector& Location);
};








