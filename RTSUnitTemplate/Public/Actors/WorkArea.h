// Copyright 2023 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
//#include "Characters/Unit/UnitBase.h"
#include "Components/SceneComponent.h"
#include "GameplayEffect.h"
#include "TimerManager.h"
#include "Core/WorkerData.h"
#include "Core/UnitData.h"
#include "Components/StaticMeshComponent.h"
#include "WorkArea.generated.h"

class AUnitBase;
class AWorkingUnitBase;
class UMaterialInstanceDynamic;
class UTexture;

/** Build-material textures for one more material slot of the work area mesh (slot 1, 2, ...). */
USTRUCT(BlueprintType)
struct FWorkAreaSlotTextures
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Material")
	TObjectPtr<UTexture> Base = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Material")
	TObjectPtr<UTexture> Metallic = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Material")
	TObjectPtr<UTexture> Normal = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Material")
	TObjectPtr<UTexture> Spec = nullptr;
};

UCLASS()
class RTSUNITTEMPLATE_API AWorkArea : public AActor
{
	GENERATED_BODY()
	
public:	
	// Sets default values for this actor's properties
	AWorkArea();

	FTimerHandle HideWorkAreaTimerHandle;
protected:
	// Called when the game starts or when spawned
	virtual void BeginPlay() override;
	// Clear timers only on EndPlay
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

public:	
	// Called every frame
	virtual void Tick(float DeltaTime) override;
	
	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;
	
	// Optional: if provided, a construction site will be spawned and tracked during build
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = Construction)
	TSubclassOf<class AUnitBase> ConstructionUnitClass;
	
	// Pointer to the active construction site actor (if any)
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = Construction)
	class AUnitBase* ConstructionUnit = nullptr;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = Construction)
	FVector ScaleConstructionUnit = FVector(1.f, 1.f, 1.f);

	/**
	 * Shrinks the BLOCKING capsule of the ConstructionUnit without shrinking its model.
	 *
	 * The ConstructionUnit is scaled to the footprint of the building site (factor up to over 7),
	 * its capsule grows with it: radius 50 quickly becomes 350 and more. The arrival distance
	 * when building, however, is a fixed value (5 x MovementAcceptanceRadius, i.e. 250 by default) -
	 * if the capsule is larger than this distance, the worker never gets close enough and stops
	 * in front of it. Exactly the picture "walks there but cannot".
	 *
	 * 1.0 leaves everything as before. Smaller values only shrink the collision, not the visuals.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate, meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float ConstructionUnitCollisionScale = 0.25f;

	/**
	 * How much the extent of what stands on the building site increases the arrival distance.
	 *
	 * When repairing, the capsule radii of both sides count, when building so far not - so
	 * there a fixed distance to the CENTER applies, regardless of how large the target is. 1.0 adds
	 * the radius of the ConstructionUnit fully, 0 restores the old behavior.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate, meta = (ClampMin = "0.0", ClampMax = "2.0"))
	// 0 = old behavior: the worker walks up to BuildAreaArrivalDistance from the center.
	// Turning it up lets it stop earlier, scaled with the footprint of the building site.
	float ConstructionUnitReachFactor = 0.f;

	// --- Per-build-site vertical tuning for DroneBehavior construction sites ---
	// Shifts the drone's whole vertical band up(+)/down(-) in world units, on top of the mesh-base
	// anchor. Use a negative value when the drone hovers too high for a particular building. (Too
	// large a negative value can push the band below ground, where SafeMin clamps it.)
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "Construction|Drone")
	float DroneVerticalOffset = 0.f;

	// When > 0, overrides the drone's "building height" (otherwise BoxExtent.Z * 2 from the WorkArea
	// mesh bounds). Set this to the real finished-building height when the WorkArea mesh bounds are
	// taller than the building, so the drone scan range / SafeMin don't scale up and float too high.
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "Construction|Drone")
	float DroneBuildingHeightOverride = 0.f;
	
	UFUNCTION(Server, Reliable,BlueprintCallable, Category = RTSUnitTemplate)
	void RemoveAreaFromGroup();
	
	UFUNCTION(Server, Reliable, Category = RTSUnitTemplate)
	void AddAreaToGroup();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void InitWorkerOverflowTimer();
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FString Tag;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Components")
	class UCapsuleComponent* TriggerCapsule;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	USceneComponent* SceneRoot;

	float GetCollisionRadiusInDirection(const FVector& Direction) const;
	
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	UStaticMeshComponent* Mesh;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	int TeamId = 0;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool IsNoBuildZone = false;

	/**
	 * The worker hands over construction to the ConstructionUnit on ARRIVAL and dies doing so.
	 *
	 * Why at all: on an ordinary building site the WORKER drives the progress
	 * (its UnitControlTimer goes into CurrentBuildTime). If it is sent away on the way or
	 * dies, the counter stops, and the cleanup deadlines tear down the area together with the
	 * progress. Measured: workers are torn out of their work into the movement state around
	 * 500 times per match - each of those is a possible construction abort.
	 *
	 * With this switch the ConstructionUnit takes over instead, exactly as with the
	 * extensions (IsExtensionArea). Construction can then no longer be interrupted by anything
	 * that happens to the worker - at that point it is already dead.
	 *
	 * Difference to IsExtensionArea: there construction starts IMMEDIATELY on order. Here the
	 * worker first walks there; only its arrival triggers the handover.
	 *
	 * Meant for the Xeno buildings, whose worker (Brood-Mite) is consumed by construction anyway.
	 */
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bConstructionUnitBuildsAlone = false;

	/**
	 * Class of the worker consumed for this area.
	 *
	 * Needed on abort to spawn a replacement at the building site. Empty = none
	 * was consumed, then there is nothing to give back.
	 */
	UPROPERTY(Transient, BlueprintReadOnly, Category = RTSUnitTemplate)
	TSubclassOf<class AUnitBase> ConsumedWorkerClass;

	/**
	 * Rebuilds the consumed worker unit at the building site. Does nothing without
	 * ConsumedWorkerClass - then none was consumed for this area.
	 *
	 * Blueprint callable, because the abort runs via an ability (GA_CancelBuild_Xeno_AH).
	 */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void RespawnConsumedWorker();

	/**
	 * Hands construction over to the ConstructionUnit and consumes the worker.
	 *
	 * Returns false if the handover did not happen - then the usual
	 * worker path continues instead of leaving an area without a builder.
	 */
	bool HandOverToConstructionUnit(AWorkingUnitBase* Worker);
	
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TSubclassOf<UGameplayEffect> AreaEffect;

	//UPROPERTY(EditAnywhere, BlueprintReadWrite,  Category = RTSUnitTemplate)
	//class UCapsuleComponent* TriggerCapsule;
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void OnOverlapBegin(UPrimitiveComponent* OverlappedComp, AActor* OtherActor, UPrimitiveComponent* OtherComp, int32 OtherBodyIndex, bool bFromSweep, const FHitResult& SweepResult);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleResourceExtractionArea(AUnitBase* UnitBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleBaseArea(AWorkingUnitBase* Worker, AUnitBase* UnitBase, AResourceGameMode* ResourceGameMode, bool CanAffordConstruction);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SwitchResourceArea(AWorkingUnitBase* Worker, AUnitBase* UnitBase, AResourceGameMode* ResourceGameMode);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	bool SwitchBuildArea(AWorkingUnitBase* Worker, AUnitBase* UnitBase, AResourceGameMode* ResourceGameMode);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void HandleBuildArea(AWorkingUnitBase* Worker, AUnitBase* UnitBase, AResourceGameMode* ResourceGameMode, bool CanAffordConstruction);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	EResourceType ConvertWorkAreaTypeToResourceType(WorkAreaData::WorkAreaType WorkAreaType);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void DespawnWorkResource(AWorkResource* WorkResource);
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TEnumAsByte<WorkAreaData::WorkAreaType> Type = WorkAreaData::Primary;

	/**
	 * Fog of war for planned build sites.
	 *
	 * A build area used to stand in plain sight from the moment a team planned it until
	 * construction began - the actor carries no fog logic of its own and, unlike a unit, it is not
	 * a Mass entity, so UUnitVisibilityProcessor never touched it. The screen-space fog is only a
	 * post process and dims rather than hides. Resource areas are map features and stay exempt.
	 *
	 * Evaluated on the rendering machine only, against the LOCAL alliance's vision, so a host and
	 * its clients each hide what their own fog says - see AFogActor::IsWorldPositionRevealed.
	 */
	void UpdateFogVisibility(float DeltaTime);

	/** Seconds between fog samples. The fog mask itself refreshes at FogUpdateRate (0.1 s). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|FogOfWar")
	float FogCheckInterval = 0.2f;

private:
	/** Fog actor of the local view. Resolved once; never replicated. */
	UPROPERTY(Transient)
	TWeakObjectPtr<class AFogActor> CachedFogActor;

	float FogCheckTimer = 0.f;

	/** What this actor last asked the engine for, so the call is made only on a real change. */
	bool bFogHidden = false;

	/**
	 * The bHiddenInGame that each component brought by itself - remembered once.
	 *
	 * Without it, revealing sets everything visible across the board and includes the TriggerCapsule,
	 * which comes from UShapeComponent with bHiddenInGame=true. That is exactly how the
	 * collision capsule became visible in the game.
	 */
	TMap<TObjectPtr<USceneComponent>, bool> FogOwnState;
	bool bFogOwnStateRemembered = false;

	/** Single point where the hidden flag is written, so the change test cannot be forgotten. */
	void ApplyFogHidden(bool bHide);

public:

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TSubclassOf<class AWorkResource> WorkResourceClass;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	USoundBase* ExtractionSound;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float ExtractionSoundFadeOutDuration = 1.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float ExtractionSoundVolume = 1.0f;
	
	// Replicated so the owning client can read the finished building's HasWaypoint flag
	// (used to gate the construction-site rally-waypoint feature) before the server RPC.
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TSubclassOf<class ABuildingBase> BuildingClass;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	ABuildingBase* Building;

	// ---- Buildings that stand ON a resource place (BaseType CollectOnlyWithoutWorker) ----

	/**
	 * BuildArea only: this area can only be placed on a free resource place of RequiredResourceType.
	 * While dragged it snaps onto the nearest one; the server checks the same when it is dropped.
	 */
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Logistics")
	bool bPlaceOnResource = false;

	/** BuildArea with bPlaceOnResource: the only resource this area may be placed on. */
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Logistics",
	          meta = (EditCondition = "bPlaceOnResource"))
	EResourceType RequiredResourceType = EResourceType::Primary;

	/** BuildArea with bPlaceOnResource: the resource place it was dropped on. */
	UPROPERTY(Replicated, VisibleInstanceOnly, BlueprintReadOnly, Category = "RTSUnitTemplate|Logistics")
	AWorkArea* TargetResourcePlace = nullptr;

	/** Resource place: the BuildArea that was placed on it and is not finished yet. */
	UPROPERTY(Replicated, VisibleInstanceOnly, BlueprintReadOnly, Category = "RTSUnitTemplate|Logistics")
	AWorkArea* OccupyingBuildArea = nullptr;

	/** Resource place: the building that stands on it and extracts it. */
	UPROPERTY(Replicated, VisibleInstanceOnly, BlueprintReadOnly, Category = "RTSUnitTemplate|Logistics")
	ABuildingBase* OccupyingBuilding = nullptr;

	/** True for a resource type area (Primary..Legendary), false for Base, BuildArea and NoBuildZone. */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|Logistics")
	bool IsResourcePlace() const;

	/** Resource place: a BuildArea or a living building already sits on it - nobody else may use it. */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|Logistics")
	bool IsOccupiedByBuilding() const;

	/**
	 * The resource place of ResourceType nearest to Location that still holds resources and is not
	 * occupied (a place occupied by IgnoreBuildArea counts as free). MaxDistance <= 0: no limit.
	 * Accept (optional): further filter, e.g. only places on screen.
	 */
	static AWorkArea* FindFreeResourcePlace(const UWorld* World, const FVector& Location, EResourceType ResourceType,
		float MaxDistance = 0.f, const AWorkArea* IgnoreBuildArea = nullptr,
		const TFunction<bool(const AWorkArea*)>& Accept = TFunction<bool(const AWorkArea*)>());

	/** BuildArea: links this area and Place both ways (nullptr releases the current place). Server only. */
	void SetTargetResourcePlace(AWorkArea* Place);

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float BuildTime = 5.f;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = Worker)
	float CurrentBuildTime = 0.0f;
	
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float AvailableResourceAmount = 200.f;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float MaxAvailableResourceAmount = AvailableResourceAmount;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool ShrinkResource = true;

	/**
	 * Grows back (procedural growing resources): when it runs empty it is not destroyed but turns invisible
	 * (bDepleted) and comes back once it has grown (AResourceGameMode::GrowResources). Server sets it.
	 */
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Growth")
	bool bRegrows = false;

	/** Empty and invisible (no collision) - a growing place waiting to grow. */
	UPROPERTY(ReplicatedUsing = OnRep_Depleted, BlueprintReadOnly, Category = "RTSUnitTemplate|Growth")
	bool bDepleted = false;

	UFUNCTION()
	void OnRep_Depleted();

	/** Server: hides (true) or shows the place. */
	void SetDepleted(bool bInDepleted);

	/** Server: the place ran empty - a growing place hides, any other one is destroyed. */
	void HandleDepleted();

	/** Server: more resource (growth), up to MaxAvailableResourceAmount; shows an empty place again. */
	void AddResourceAmount(float Amount);

	UPROPERTY()
	FVector OriginalActorScale = FVector(1.f);
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float BuildZOffset = 200.f;

	// Tracks how much build progress has already been converted into health for the ConstructionUnit
 // Not replicated/persisted intentionally -- used only to compute additive health gains during build syncing
	UPROPERTY(Transient, VisibleAnywhere, BlueprintReadOnly, Category = Worker)
	float LastAppliedBuildProgress = 0.f;

 // Ensures the ConstructionUnit spawns only once per build session (5-10% window)
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Construction)
	bool bConstructionUnitSpawned = false;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool PlannedBuilding = false;

	/**
	 * Construction has started. Replicated WITH OnRep (02.10.2026): every machine learns the build start as
	 * STATE - also on late join or when the area only becomes relevant later. A
	 * multicast in the worker Blueprint was lost in these cases. From C++ set via
	 * SetStartedBuilding, so the server updates the visuals too.
	 */
	UPROPERTY(ReplicatedUsing = OnRep_StartedBuilding, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool StartedBuilding = false;

	/** Sets StartedBuilding and applies the build-start visuals locally (server/standalone; clients via OnRep). */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SetStartedBuilding(bool bNewStarted);

	UFUNCTION()
	void OnRep_StartedBuilding();

	/** Fires on EVERY machine when StartedBuilding changes - replacement for multicasts at build start. */
	UFUNCTION(BlueprintImplementableEvent, Category = RTSUnitTemplate)
	void OnBuildStarted(bool bStarted);

	/** Hides the area mesh at build start (SetVisibility, not bHiddenInGame - that belongs to the fog). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bHideMeshOnBuildStart = false;

private:
	/** The mesh was hidden by bHideMeshOnBuildStart - only then show it again on reset. */
	bool bMeshHiddenByBuildStart = false;

	void ApplyStartedBuildingVisuals();

public:

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
    bool DestroyAfterBuild = true;

	/**
	 * Safety deadline in seconds after which the server destroys the area at the latest after construction ends
	 * (0 = immediately). Before that it is HIDDEN on every machine exactly when the finished building
	 * was first drawn visibly there (FinishedBuilding) - no gap, no overlap.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate, meta = (ClampMin = "0.0"))
	float DestroyAfterBuildDelay = 3.f;

	/** The finished building of this area (set by the server, replicated). See DestroyAfterBuildDelay. */
	UPROPERTY(Replicated, BlueprintReadOnly, Category = RTSUnitTemplate)
	TObjectPtr<AActor> FinishedBuilding = nullptr;

	/** true as soon as the area was locally hidden for FinishedBuilding. */
	bool bHiddenForFinishedBuilding = false;

	/** Hides the area locally as soon as FinishedBuilding was drawn visibly here. */
	void HideWhenFinishedBuildingVisible();

	/**
	 * Marks this as a DEFENSE build area (tower, spore, bunker...). Such areas are pushed toward the
	 * nearest enemy base on drop, because the AI otherwise places them behind its own base - it drops
	 * buildings under its camera, and the camera sits back with the workers. Measured: defense buildings
	 * ended up ~2300 units BEHIND the base centre while the rest of the base reached ~930 forward.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Construction)
	bool bIsDefenseArea = false;

	/**
	 * A build area that nobody ever starts is abandoned after this many seconds: it is destroyed and,
	 * if it had already been paid for, the ConstructionCost is refunded. Prevents stray areas from
	 * sitting on the map forever and blocking placement. Set <= 0 to disable.
	 *
	 * CURRENTLY 0 (off) while tracking down the Xeno collapse: with the defence push already ruled out,
	 * this timer is the next suspect - in the failing runs the Xeno base never grew past 4-6 buildings
	 * (14-22 in the good ones), which is what an over-eager cleanup looks like.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Construction)
	float AbandonTimeoutSeconds = 0.f;

	/** Server-side timer for AbandonTimeoutSeconds. */
	FTimerHandle AbandonTimerHandle;

	/** Destroys this area (with refund) if no worker/ConstructionUnit ever picked it up. */
	UFUNCTION()
	void AbandonIfUnclaimed();

	/**
	 * AI ONLY: how long a build area may stay orphaned before it is removed and refunded.
	 *
	 * Difference to AbandonTimeoutSeconds above: that one is a ONE-SHOT timer armed at BeginPlay, so it
	 * only ever catches areas that were never claimed at all. It cannot see an area that HAD a builder
	 * and lost it - worker killed on the way, worker pulled off by a group order - which is exactly the
	 * case the human player reported ("WorkAreas that nobody is building on and that have no ConstructionUnit").
	 * This check is recurring and ignores StartedBuilding, so a half-started area whose builder died is
	 * cleaned up too. <= 0 disables.
	 *
	 * The human player's areas are never touched by this - they are their own to manage.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Construction)
	float AiOrphanTimeoutSeconds = 45.f;

	/**
	 * Longer grace period for an area that was NEVER claimed by anyone. Such an area is not necessarily
	 * dead - the AI drops it and the worker is only assigned once one is free, which can take a while.
	 * Deleting those on the short timeout is exactly the over-eager cleanup that once cut the Xeno base
	 * from ~14-22 buildings down to 5-7.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Construction)
	float AiUnclaimedTimeoutSeconds = 150.f;

	/** Poll interval for AiOrphanTimeoutSeconds. Kept coarse: the claim scan walks all units. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Construction)
	float AiOrphanCheckInterval = 10.f;

	/** Server-side timer + accumulator for AiOrphanTimeoutSeconds. */
	FTimerHandle AiOrphanTimerHandle;
	float AiOrphanElapsed = 0.f;

	/** Set once this area has been claimed by anyone; picks the short timeout from then on. */
	bool bAiOrphanWasClaimed = false;

	UFUNCTION()
	void TickAiOrphanCheck();

	/** True if the team owning this area is played by an AI controller (not the human). */
	bool IsOwnedByAiTeam() const;

    // Guard to ensure the final building is spawned only once per build session
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Construction)
    bool bFinalBuildingSpawned = false;
 	
 	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
 	TArray<AWorkingUnitBase*> Workers;

	// Max workers that may mine this resource at once (enforced at the mining slot). <= 0 = unlimited.
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	int MaxWorkerCount = 3;

	// Workers currently occupying this resource (kept = Workers.Num()). Replicated so the HUD can draw
	// the "N/Max" count over resource nodes without a server round-trip. 0 => the HUD draws nothing.
	UPROPERTY(ReplicatedUsing = OnRep_WorkerCount, BlueprintReadOnly, Category = RTSUnitTemplate)
	int32 CurrentWorkers = 0;

	UFUNCTION()
	void OnRep_WorkerCount();

	UFUNCTION(BlueprintImplementableEvent, Category = RTSUnitTemplate)
	void StartedBuild();

	UFUNCTION(BlueprintImplementableEvent, Category = RTSUnitTemplate)
	void StartedResourceExtraction();
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FBuildingCost ConstructionCost;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float ResetStartBuildTime = 10.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float ControlTimer = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool IsPaid = false;
	//UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	//bool CanAffordConstruction(int32 TeamId, int32 NumberOfTeams, TArray<FResourceArray> TeamResources);
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	class AWaypoint* NextWaypoint;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Worker)
	FRotator ServerMeshRotationBuilding = FRotator (0.f, -90.f, 0.f);

	UFUNCTION(NetMulticast, Reliable)
	void Multicast_SetScale(FVector NewScale);

	// -- NEW TIMER HANDLE & PROPERTIES --
	/** Timer handle for reverting the material change. */
	FTimerHandle ChangeMaterialTimerHandle;

	/** Material to apply temporarily for 3 seconds when TemporarilyChangeMaterial is called. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	UMaterialInterface* TemporaryHighlightMaterial;

	/**
	 * How long the highlight material is visible, in seconds.
	 *
	 * It was hardcoded to 0.25 s. That is a flash, not a signal - the user reported
	 * several times "barely distinguishable", and the cause was not the color but the duration.
	 * Raising the value really shows the marking; staying at 0.25 gives the old
	 * behavior.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float HighlightDuration = 0.25f;

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void TemporarilyChangeMaterial();

	/**
	 * Placement hook for projects: override it in a child class (C++ or Blueprint) to add your own
	 * placement rules - terrain type, units in the footprint, ramp clearance - without editing the plugin.
	 * Return false to forbid placing the area where it stands right now; OutReason is written to the log.
	 *
	 * The default returns true, so nothing changes unless a project overrides it. It is asked
	 *  - while dragging, every frame on the local player: a "no" flashes TemporaryHighlightMaterial
	 *    (like the built-in rules), nothing else happens;
	 *  - at the start of the checks in AExtendedControllerBase::DropWorkAreaForUnit (server / AI):
	 *    a "no" rejects the drop exactly like the built-in rules (failed sound, area removed, ability cancelled).
	 */
	UFUNCTION(BlueprintNativeEvent, BlueprintCallable, Category = "RTSUnitTemplate|Placement")
	bool IsPlacementAllowed(FText& OutReason);
	virtual bool IsPlacementAllowed_Implementation(FText& OutReason);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Material")
	FName MaterializeParameterName = FName(TEXT("Materialize Amount"));

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Material")
	FName OffsetParameterName = FName(TEXT("Materialize Amount"));

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Material")
	float OffsetParameterValue = 0.f;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Material")
	float MaterializePower = 3.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Material")
	FName BaseTexParameterName = FName(TEXT("Base Texture"));

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Material")
	UTexture* BaseTexParameterValue = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Material")
	FName MetallicTexParameterName = FName(TEXT("Metallic Texture"));

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Material")
	UTexture* MetallicTexParameterValue = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Material")
	FName NormalTexParameterName = FName(TEXT("Normal Texture"));

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Material")
	UTexture* NormalTexParameterValue = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Material")
	FName SpecTexParameterName = FName(TEXT("Specular Texture"));

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Material")
	UTexture* SpecTexParameterValue = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Material")
	FName ColorTintParameterName = FName(TEXT("ColorTint"));

	/**
	 * Colour tint of the build material for THIS work area (alpha 0 = keep the build material's own tint).
	 * The build material shares one tint for all work areas, but the finished building multiplies its texture with
	 * its own MI tint - new imports with a brighter/bluer texture (FusionReactor 3b) ended the build animation in a
	 * different grey than the building. Measured per work area against its building (BASE_COLOR).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Material")
	FLinearColor BuildColorTint = FLinearColor(0.f, 0.f, 0.f, 0.f);

	/**
	 * Meshes with more than one material slot (e.g. a merged building): entry 0 is slot 1, entry 1 slot 2, ...
	 * Each slot gets its own build material with these textures. Slots without an entry keep their material.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Material")
	TArray<FWorkAreaSlotTextures> AdditionalSlotTextures;

	UPROPERTY(ReplicatedUsing = OnRep_MIDEnabled)
	bool bMIDEnabled = false;

	UFUNCTION()
	void OnRep_MIDEnabled();

	UPROPERTY()
	UMaterialInstanceDynamic* WorkAreaMID;

	/** Build materials of the slots in AdditionalSlotTextures. */
	UPROPERTY(Transient)
	TArray<TObjectPtr<UMaterialInstanceDynamic>> AdditionalSlotMIDs;

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void EnableMID();

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	UMaterialInterface* BuildMaterial;
public:
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void AddWorkerToArray(class AWorkingUnitBase* Worker);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void RemoveWorkerFromArray(class AWorkingUnitBase* Worker);

	// True if Worker could take a mining slot on Area right now: Area is valid, not depleted, and either
	// uncapped (MaxWorkerCount <= 0), below MaxWorkerCount, or already holding a slot for this worker.
	// Every assignment path must consult this BEFORE routing a worker, otherwise the worker walks to a
	// full deposit and is bounced by ReserveMiningSlotOrReassign on arrival.
	// A null Worker only checks the free-capacity part.
	UFUNCTION(BlueprintPure, Category = RTSUnitTemplate)
	static bool HasFreeMiningSlotFor(const AWorkArea* Area, const AWorkingUnitBase* Worker);

	// Server-only. Ensures the worker holds one of the MaxWorkerCount mining slots on this node: the
	// first MaxWorkerCount workers (by Workers order) may mine; any overflow worker is reassigned to
	// another deposit it is allowed to work (else sent Idle). Returns true if the worker may
	// mine here now, false if it was reassigned/idled (caller must NOT start extraction).
	//
	// OutFollowUpSignal: pass a non-null pointer when calling from inside a Mass command-buffer window
	// that is already removing state tags for this entity (UUnitStateProcessor::SwitchState does exactly
	// that). The function then does NOT touch Mass tags itself and instead reports the signal the caller
	// must fire afterwards - UnitSignals::GoToResourceExtraction or UnitSignals::Idle, or NAME_None.
	// Applying the tag directly in that situation is silently undone, because the enclosing
	// RemoveTag<...> is flushed after this AddTag<...>, leaving the entity with NO state tag at all -
	// which is precisely the "worker freezes on arrival at a full deposit" bug.
	bool ReserveMiningSlotOrReassign(class AWorkingUnitBase* Worker, FName* OutFollowUpSignal = nullptr);

	/** Duration after which a worker added to this WorkArea should be sent back to base and removed (defaults to BuildTime if <= 0). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float WorkerReturnDelay = 1.f;

protected:
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	UMaterialInterface* OriginalMaterial;
    
	/**
	 * Resets the material.
	 *
	 * Public because dropping has to do it early: otherwise the timer still runs and the
	 * highlight would remain after the drop. Clears the timer itself too.
	 */
public:
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void RevertMaterial();

protected:

	void SetupMID();

	// Internal: timer callback to process overflow workers and shrink the array to MaxWorkerCount
	void OnOverflowTimer();

	// Single timer handle used to process overflow workers
	FTimerHandle OverflowWorkersTimerHandle;

public:
	// Placement constraint: when true, this WorkArea cannot be placed closer than ResourcePlacementDistance to any resource WorkArea (Primary..Legendary)
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool DenyPlacementCloseToResources = false;

	// Least gap between this area's footprint (mesh, or the planned building's capsule if larger) and a resource
	// WorkArea's footprint when DenyPlacementCloseToResources is enabled. The area snaps to it while dragged.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float ResourcePlacementDistance = 1000.f;

	// A Converter keeps at least this gap (between the two footprints) to a storing base (Store Only,
	// Collect And Store) - and a storing base to a Converter. Read from the area being placed; 0 = no rule.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate, meta = (ClampMin = "0"))
	float ConverterStockGap = 700.f;

	// A Store Only base (stock) keeps at least this gap (between the two footprints) to Collect Only bases,
	// extractors (Collect Only Without Worker), resource places and the build areas of those - and they to it.
	// While dragged the area snaps to that gap. Read from the area being placed; 0 = no rule.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate, meta = (ClampMin = "0"))
	float StockCollectorGap = 500.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool NeedsBeacon = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool AllowAddingWorkers = true;

	/**
	 * Diagnostics only: highest number of workers ever registered at once and the time of
	 * creation. When the area is torn down this becomes a line answering whether a building site
	 * that was never finished ever saw a worker at all.
	 */
	int32 DiagMaxWorkers = 0;

	/** Only for the [Bauplatz] diagnostics: one message per 5 seconds and area. */
	float SlotDiagTimer = 0.f;
	float DiagBirthTime = -1.f;

	UPROPERTY(Replicated, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool IsExtensionArea = false;

	UPROPERTY(BlueprintReadWrite, Category = RTSUnitTemplate)
	AWorkingUnitBase* Origin = nullptr;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool KillOrigin = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool ResultCanBeSelected = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool InstantDrop = false;

	UPROPERTY(Replicated, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool AreaDropped = false;

	// Server-only marker: set on WorkArea ghosts re-armed by the Shift-chain placement. When such
	// a ghost is dropped, DropWorkAreaForUnit does NOT dispatch the placing worker; it enqueues the
	// area into the build group (PlannedBuilding=false) so the normal ReachedBase auto-assignment
	// (SwitchBuildArea) services it. Only the FIRST area of a chain dispatches the worker directly.
	UPROPERTY(BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bSkipWorkerDispatchOnDrop = false;

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	bool GetAreaDropped() const { return AreaDropped; }
};
