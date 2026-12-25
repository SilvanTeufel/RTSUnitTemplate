// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

class AWorkArea;
class AActor;
class UStaticMeshComponent;
class USoundBase;
class AUnitBase;
class AAbilityIndicator;
class UGameplayAbilityBase;
class UBuildPlacementPreviewComponent;

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"
#include "Controller/PlayerController/WidgetController.h"
#include "Core/WorkerData.h"
#include "Core/UnitData.h"
#include "MassEntityTypes.h"
#include "Components/AudioComponent.h"
#include "ExtendedControllerBase.generated.h"

struct FMassEntityManager;

USTRUCT()
struct FExtractionAudioData
{
	GENERATED_BODY()

	UPROPERTY()
	AWorkArea* WorkArea = nullptr;

	UPROPERTY()
	float Distance = MAX_FLT;

	UPROPERTY()
	float Volume = 0.f;

	UPROPERTY()
	float LastSignalTime = 0.f;

	FExtractionAudioData() {}
	FExtractionAudioData(AWorkArea* InArea, float InDist, float InVol, float InTime) 
		: WorkArea(InArea), Distance(InDist), Volume(InVol), LastSignalTime(InTime) {}
};


/**
 * 
 */
UCLASS()
class RTSUNITTEMPLATE_API AExtendedControllerBase : public AWidgetController
{
	GENERATED_BODY()
private:
	/** Handle for the timer that logs entity tags after BeginPlay. */

	UPROPERTY()
	TMap<EResourceType, FExtractionAudioData> SignaledExtractions;
	FDelegateHandle ExtractionSignalHandle;
	
public:
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool LogSelectedTags = false;

	/**
	 * Minimum 2D distance a dropped WorkArea must keep from ANOTHER WorkArea. Buildings use the larger
	 * ResourcePlacementDistance-derived reach; work areas only need to be kept from literally
	 * overlapping, otherwise dense resource fields would block building altogether.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|Building")
	float WorkAreaBlockRadius = 120.f;

	/**
	 * Slack for the spacing rules at the drop (resource, converter / stock distances): the drag pushes the area
	 * to exactly the required distance, so float noise must not turn that spot into a rejection.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|Building", meta = (ClampMin = "0"))
	float PlacementSpacingTolerance = 5.f;

	/**
	 * Floor for the distance a WorkArea must keep from an existing BUILDING. The actual reach is the
	 * larger of this and the building's own bounds - 120 was far too small, areas landed visually on top
	 * of buildings (reported for enemy buildings and extension sites).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|Building")
	float MinBuildingClearance = 400.f;

	/**
	 * How far a WorkArea flagged `bIsDefenseArea` is pushed toward the NEAREST ENEMY BASE when dropped.
	 * Deliberately the nearest base, not AverageEnemyPosition - that is a unit centroid and points into
	 * the middle when enemies stand on two sides. 0 disables the push.
	 *
	 * Was temporarily 0 while hunting the Xeno collapse. The push turned out to be INNOCENT - the culprit
	 * was the 60s abandon timer, which killed the far-away areas the push created (a long walk plus a
	 * short cleanup timer cancel each other out). With that timer off the push is safe again.
	 *
	 * 2800 measured as not enough: defence went from -2253/-2399 to -684/-1328 while the rest of the base
	 * sat at +251 - moved the right way, still behind. They start at the very back (the AI camera sits
	 * with the workers), so the push has to cover that first.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|Building")
	float DefenseAreaForwardPush = 5000.f;
	// Set to true when a keyboard ability was just executed; consumed on next left click
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	bool bUsedKeyboardAbilityBeforeClick = false;

	virtual void BeginPlay() override;
	
	virtual void Tick(float DeltaSeconds) override;

	virtual void GetLifetimeReplicatedProps(TArray< FLifetimeProperty > & OutLifetimeProps) const override;

	// Called by the engine when the viewport loses focus; key Released events are never delivered
	// in that case, so held ability inputs have to be released here or they stay stuck forever.
	virtual void FlushPressedKeys() override;

	//UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	//AWorkArea* CurrentDraggedWorkArea;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	USoundBase* AbilitySound;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	USoundBase* AttackSound;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	USoundBase* DropWorkAreaFailedSound;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	USoundBase* DropWorkAreaSound;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Sound)
	float ExtractionSoundDistance = 3000.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Sound)
	float ExtractionSoundFadeInDuration = 1.0f;

protected:
	UPROPERTY()
	TMap<EResourceType, UAudioComponent*> ExtractionAudioComponents;

	void UpdateExtractionSounds(float DeltaSeconds);

	void LogSelectedUnitsMassTags();


	// Separate function for processing held abilities
	void ProcessHeldAbilities();

	UFUNCTION(Category = RTSUnitTemplate)
	void HandleExtractionSignal(FName SignalName, TArray<FMassEntityHandle>& Entities);

public:
	UPROPERTY()
	int32 AbilityIndicatorRefCount = 0;

	UFUNCTION(Client, Reliable, Category = RTSUnitTemplate)
	void Client_ApplyCustomizations(
		USoundBase* InWaypointSound,
		USoundBase* InRunSound,
		USoundBase* InAbilitySound,
		USoundBase* InAttackSound,
		USoundBase* InDropWorkAreaFailedSound,
		USoundBase* InDropWorkAreaSound);

	// Play a 2D sound only for this owning client (call from server or client)
	UFUNCTION(Client, Reliable, Category = RTSUnitTemplate)
	void Client_PlaySound2D(USoundBase* Sound, float VolumeMultiplier = 1.f, float PitchMultiplier = 1.f);

	void SetAbilityEnabledByKey(AUnitBase* UnitBase, const FString& Key, bool bEnable);
	// New variant that operates on a specific unit (no UFUNCTION to avoid UHT overloading conflicts)
	bool DropWorkAreaForUnit(class AUnitBase* UnitBase, bool bWorkAreaIsSnapped, USoundBase* InDropWorkAreaFailedSound);

	/** Shared rejection of a dropped work area (sound, destroy, reset the unit, send it home). Always true. */
	bool RejectWorkAreaDrop(class AUnitBase* UnitBase, class AWorkArea* DraggedWorkArea, USoundBase* InDropWorkAreaFailedSound);
	/** DropWorkAreaForUnit step (22.12.2026, moved out unchanged): Defense areas of the AI are pushed toward the nearest enemy base before any placement check (see body). */
	void PushDefenseAreaTowardEnemy(AUnitBase* UnitBase, AWorkArea* DraggedWorkArea);
	/** DropWorkAreaForUnit step (22.12.2026, moved out unchanged): Areas that must stand ON a resource place: snap to a free place or reject. Unset = continue, set = DropWorkAreaForUnit returns this value. */
	TOptional<bool> DropOnResourcePlace(AUnitBase* UnitBase, AWorkArea* DraggedWorkArea, USoundBase* InDropWorkAreaFailedSound);
	/** DropWorkAreaForUnit step (22.12.2026, moved out unchanged): A work area must never come down on top of an existing building or another work area (push away or reject). Unset = continue, set = DropWorkAreaForUnit returns this value. */
	TOptional<bool> CheckDropAgainstBuildings(AUnitBase* UnitBase, AWorkArea* DraggedWorkArea, bool bIsExtensionArea, bool bWorkAreaIsSnapped);
	/** DropWorkAreaForUnit step (22.12.2026, moved out unchanged): Placement rules of normal (non-extension, non-resource) areas incl. the AI relocation search. Unset = continue, set = DropWorkAreaForUnit returns this value. */
	TOptional<bool> PlaceStandardWorkArea(AUnitBase* UnitBase, AWorkArea* DraggedWorkArea, bool bIsExtensionArea, bool bWorkAreaIsSnapped, USoundBase* InDropWorkAreaFailedSound);
	/** DropWorkAreaForUnit step (22.12.2026, moved out unchanged): Placement rules of extension areas: forced snap, overlap with the initiator, energy wall, wall span, height. Unset = continue, set = DropWorkAreaForUnit returns this value. */
	TOptional<bool> PlaceExtensionWorkArea(AUnitBase* UnitBase, AWorkArea* DraggedWorkArea, bool bWorkAreaIsSnapped, USoundBase* InDropWorkAreaFailedSound);
	/** DropWorkAreaForUnit step (22.12.2026, moved out unchanged): The drop succeeded for a worker: finalize the area and send the worker (Shift = queue the next area). Unset = continue, set = DropWorkAreaForUnit returns this value. */
	TOptional<bool> DispatchWorkerToDroppedArea(AUnitBase* UnitBase, AWorkArea* DraggedWorkArea, bool bIsExtensionArea);

	/**
	 * OFF. The attempt was measured and FAILED - do not re-enable it without first
	 * fixing the cause below.
	 *
	 * The idea was: reject build sites the worker has no path to. The other
	 * placement checks only concern the site itself (navmesh, slope, cliff,
	 * no-build zone); none of them asks whether the worker can get there.
	 *
	 * Measurement with a log line only (2026-08-14): Singularians 30 build sites, all 30 fully
	 * reachable. Xeno 36 build sites, 11 of them without any path. The finding is real.
	 *
	 * Measurement WITH intervention: Xeno only 6 accepted build sites, 165 rejections, at the
	 * end of the game 0 Xeno buildings - the faction collapses completely. The reason is in
	 * the log lines: on EVERY rejection the worker stood on the same position
	 * (3818, -6648), the targets were 2456 to 5674 away. It is not the build sites that are
	 * unreachable - the WORKER is off the navmesh, so every path search from
	 * him fails and the guard rejects everything indiscriminately.
	 *
	 * Before this may be true again: project the start position onto the navmesh first
	 * and skip the check if the worker himself is not on it. Then it measures
	 * the build site instead of the worker.
	 */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RTSUnitTemplate)
	bool bCheckBuildSiteReachability = false;

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	bool TryConnectEnergyWall(class AUnitBase* UnitBase, class AWorkArea* DraggedWorkArea, bool bIsSnapped = false);

	/** May these two buildings form an energy wall? Blueprint version, unchanged. */
	UFUNCTION(BlueprintPure, Category = RTSUnitTemplate)
	bool IsCompatibleForEnergyWall(class ABuildingBase* Initiator, class ABuildingBase* Target) const;

	/**
	 * The same check with a reason.
	 *
	 * bOutOnlyHeightFailed tells whether ALL other conditions were met and only the
	 * height difference prevents the connection. Only then may the preview turn red - otherwise
	 * any unsuitable building nearby would trigger a false alarm.
	 *
	 * Deliberately NOT a UFUNCTION: Blueprint does not allow raw pointers to bool/float, and the
	 * Blueprint version above should keep its signature.
	 */
	bool IsCompatibleForEnergyWallDetailed(class ABuildingBase* Initiator, class ABuildingBase* Target,
	                                       bool& bOutOnlyHeightFailed, float& OutHeightDiff) const;

	// Specialized trace for energy walls (extensions). Checks for blocking units, buildings or obstacles.
	bool WallTrace(class ABuildingBase* Unit, AActor* TargetActor, FVector& OutStart, FVector& OutEnd, float& OutTraceZOffset, AActor* IgnoreBuilding = nullptr);

	class ABuildingBase* GetBuildingBaseFromActor(AActor* Actor) const;

	UFUNCTION(Server, Reliable, Category = RTSUnitTemplate)
	void Server_DropWorkAreaForUnit(class AUnitBase* UnitBase, bool bWorkAreaIsSnapped, USoundBase* InDropWorkAreaFailedSound, FTransform ClientWorkAreaTransform);
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FGameplayTag KeyTagF1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FGameplayTag KeyTagF2;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FGameplayTag KeyTagF3;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FGameplayTag KeyTagF4;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FGameplayTag KeyTagF5;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FGameplayTag KeyTagF6;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FGameplayTag KeyTagCtrl1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FGameplayTag KeyTagCtrl2;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FGameplayTag KeyTagCtrl3;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FGameplayTag KeyTagCtrl4;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FGameplayTag KeyTagCtrl5;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FGameplayTag KeyTagCtrl6;
	

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FGameplayTag KeyTagCtrlQ;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FGameplayTag KeyTagCtrlW;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FGameplayTag KeyTagCtrlE;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FGameplayTag KeyTagCtrlR;


	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FGameplayTag KeyTagAlt1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FGameplayTag KeyTagAlt2;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FGameplayTag KeyTagAlt3;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FGameplayTag KeyTagAlt4;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FGameplayTag KeyTagAlt5;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	FGameplayTag KeyTagAlt6;


	
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void ActivateAbilitiesByIndex(AGASUnit* UnitBase, EGASAbilityInputID InputID, int32 InAbilityArrayIndex, const FHitResult& HitResult = FHitResult());

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void ActivateDefaultAbilities(AGASUnit* UnitBase, EGASAbilityInputID InputID, const FHitResult& HitResult = FHitResult());

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void ActivateSecondAbilities(AGASUnit* UnitBase, EGASAbilityInputID InputID, const FHitResult& HitResult = FHitResult());


	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void ActivateThirdAbilities(AGASUnit* UnitBase, EGASAbilityInputID InputID, const FHitResult& HitResult = FHitResult());


	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void ActivateFourthAbilities(AGASUnit* UnitBase, EGASAbilityInputID InputID, const FHitResult& HitResult = FHitResult());

	/** Shared body of ActivateDefault/Second/Third/FourthAbilities: spectator check, server throttle, activation from Abilities. */
	void ActivateAbilityArrayThrottled(AGASUnit* UnitBase, EGASAbilityInputID InputID, const TArray<TSubclassOf<UGameplayAbilityBase>>* Abilities, const FHitResult& HitResult);
	
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void ActivateAbilities(AGASUnit* UnitBase, EGASAbilityInputID InputID, const TArray<TSubclassOf<UGameplayAbilityBase>>& Abilities);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void ActivateDefaultAbilitiesByTag(EGASAbilityInputID InputID, FGameplayTag Tag);
	
	UPROPERTY(BlueprintReadWrite, Category = RTSUnitTemplate)
	int AbilityArrayIndex = 0;

	UPROPERTY(BlueprintReadOnly, Category = BuildingSnap)
	bool WorkAreaIsSnapped = false;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = BuildingSnap)
	float SnapGap = 50.f;

	/**
	 * Additional range within which a dragged construction site snaps to a building.
	 *
	 * Adds to SnapGap and the half extents of both bodies, so it is already size dependent.
	 * Raised from 100 to 180: a snapped site lowers the blocking distance on release to 35
	 * percent, without a snap the full MinBuildingClearance of 400 applies - and exactly that
	 * made placing a reactor next to an existing building fail. Snapping earlier therefore means not
	 * only more comfortable but fewer false alarms on drop. SnapReleaseDistance (400) stays clearly
	 * larger, so the hysteresis for releasing again is preserved.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = BuildingSnap)
	float SnapDistance = 180.f;
	
	// Distance threshold between mouse and snapped actor to release the snap
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = BuildingSnap)
	float SnapReleaseDistance = 400.f;

	/**
	 * How far a construction site may reach into a building or another site before the
	 * placement is rejected - in cm.
	 *
	 * Before, EVERY touch counted as overlap: GetOverlappingActors also reports a contact
	 * of a few millimetres, so a site right next to a building was discarded
	 * although it visibly stood free. Now the actual penetration of the two
	 * footprints in XY is measured; it only blocks above this value. 0 restores the old, strict
	 * behaviour.
	 *
	 * Does NOT apply to no-build zones - there the edge is intentionally already the limit.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = BuildingSnap, meta = (ClampMin = "0.0", ClampMax = "500.0"))
	float PlacementOverlapTolerance = 60.f;

	/**
	 * Player placement only (the agent has AICliffClearance). How far past its footprint the navmesh must
	 * still be there in every direction, so a building no longer sits right on a cliff edge. Measured on a
	 * fixed world lattice of BuildCliffCellSize: every lattice point inside footprint + clearance must
	 * project onto the navmesh. Gaps that a building or work area cuts into the navmesh do not count (see
	 * BuildCliffObstacleMargin). Only affects placing buildings, not movement. 0 = off.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = BuildingSnap, meta = (ClampMin = "0.0", ClampMax = "2000.0"))
	float PlayerCliffClearance = 250.f;

	/** Lattice of the player cliff test; keep it equal to the CellSize of the placement grid, then grid and drop agree exactly. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = BuildingSnap, meta = (ClampMin = "25.0"))
	float BuildCliffCellSize = 100.f;

	/** A navmesh gap within this distance of a building / work area footprint is that obstacle, not a cliff. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = BuildingSnap, meta = (ClampMin = "0.0"))
	float BuildCliffObstacleMargin = 450.f;

	/**
	 * Largest height difference (base to base) at which two buildings may still form an energy
	 * wall.
	 *
	 * Was called EnergyWallSnapZTolerance until 22.09.2026. The "Snap" in the name was misleading:
	 * the value has nothing to do with snapping, it alone decides WHETHER a wall may be
	 * created. For values already set there is a redirect in DefaultEngine.ini under
	 * [CoreRedirects] - without it a value set in the editor would be lost on renaming.
	 *
	 * If exceeded, the preview turns RED instead of merely not snapping. Before,
	 * simply nothing happened and the player never learned why.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = BuildingSnap)
	float EnergyWallMaxHeightDifference = 10.f;

	/**
	 * Largest ground height difference at which an extension may still be PLACED at all.
	 *
	 * Do NOT confuse with EnergyWallMaxHeightDifference: that one decides whether two finished
	 * buildings may form a wall. THIS value decides whether the build site can be
	 * placed at all - if exceeded, the area is destroyed and the ability
	 * aborted. It is thus the value the player experiences as "tower cannot be placed",
	 * and therefore it also colours the preview red.
	 *
	 * When placing snapped, twice the value applies (see DropWorkAreaForUnit).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = BuildingSnap)
	float ExtensionGroundZThreshold = 10.f;

	/**
	 * Slack of the span check of an energy wall, in units.
	 *
	 * NEGATIVE makes the lock more lenient: the candidate may then come this much closer to
	 * the wall span without blocking it. Computed against the VISIBLE
	 * extent, not the actor bounds - those include extensions and effects.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = BuildingSnap)
	float WallSpanClearance = -50.f;

	/**
	 * Half width of the energy wall for the path check, in units. The tower-tower segment is widened
	 * by this amount and checked against the footprint of every building (capsule,
	 * BoxCollision box, mesh box - see RTSUnitGeometry). WallSpanClearance is added.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = BuildingSnap, meta = (ClampMin = "0.0"))
	float WallPathHalfWidth = 50.f;

	/**
	 * The limit actually in effect: the building's override, otherwise the value above.
	 *
	 * BOTH users read through this one place - the red colouring of the preview and the
	 * placement check. The calculation used to exist twice, and exactly that is why the
	 * red colouring depended on a different quantity than the rejection.
	 */
	float GetEffectiveExtensionGroundZThreshold(const class ABuildingBase* Initiator) const;
	
	// The actor we are currently snapped to (if any)
	UPROPERTY(BlueprintReadOnly, Category = BuildingSnap)
	AActor* CurrentSnapActor = nullptr;

	// Cooldown between initiating new snap targets to prevent flicker
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = BuildingSnap)
	float SnapCooldownSeconds = 0.3f;

	// Internal time when next snap is allowed (not replicated)
	UPROPERTY(Transient)
	float NextAllowedSnapTime = 0.f;

	// Time the mouse must remain beyond the release threshold before we actually unsnap
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = BuildingSnap)
	float UnsnapGraceSeconds = 0.15f;

	// Acquire distance is tighter than release distance to add hysteresis (0.1..1.0)
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = BuildingSnap, meta=(ClampMin="0.1", ClampMax="1.0"))
	float AcquireHysteresisFactor = 0.85f;

	// Internal timestamp when we first detected being beyond release distance
	UPROPERTY(Transient)
	float LastBeyondReleaseTime = -1.f;
	
	UPROPERTY(BlueprintReadWrite, Category = BuildingSnap)
	float DraggedAreaZOffset = 10.f;

	UPROPERTY(BlueprintReadWrite, Category = BuildingSnap)
	int MaxAbilityArrayIndex = 3;
	
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void Server_ClearAbilityIndicator();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	TArray<TSubclassOf<UGameplayAbilityBase>> GetAbilityArrayByIndex();

	TArray<TSubclassOf<UGameplayAbilityBase>> GetAbilityArrayForUnit(AGASUnit* Unit, int32 InAbilityArrayIndex = -1);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	TArray<UGameplayAbilityBase*> GetAbilityObjectArrayByIndex();
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void AddAbilityIndex(int Add);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void GetClosestUnitTo(FVector Position, int PlayerTeamId, EGASAbilityInputID InputID);
	
	UFUNCTION(Server, Reliable, Category = RTSUnitTemplate)
	void ServerGetClosestUnitTo(FVector Position, int PlayerTeamId, EGASAbilityInputID InputID);

	UFUNCTION(Client, Reliable, Category = RTSUnitTemplate)
	void ClientReceiveClosestUnit(AUnitBase* ClosestUnit, EGASAbilityInputID InputID);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void ActivateKeyboardAbilitiesOnCloseUnits(EGASAbilityInputID InputID, FVector CameraLocation, int PlayerTeamId, AHUDBase* HUD);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void ActivateKeyboardAbilitiesOnMultipleUnits(EGASAbilityInputID InputID);

	/**
	 * Builds a valid ground hit under the controlled agent pawn, standing in for the cursor hit a human
	 * would produce. An AI controller has no cursor, so GetHitResultUnderCursor returns an invalid hit and
	 * AGASUnit::ActivateAbilityByInputID never calls FireMouseHitAbility - which is where every build
	 * ability actually places its work area. Without this the rule AI can decide to build but never does.
	 * Returns false only when there is no pawn or world.
	 */
	bool GetAbilityHitResultForAI(FHitResult& OutHit) const;

	/**
	 * How many construction sites the AI may have running at once.
	 *
	 * Unit caps count FINISHED buildings, so while a dozen builds are in flight the cap never bites: the
	 * agent kept starting new ones every decision and ended up with 38 open sites, 17 pods against a cap
	 * of 6, its workers morphed away to 5 and every resource spent - so it never afforded a single combat
	 * unit. Only the AI is bounded here; a player opens sites by hand and needs no limit.
 *
 * Raised 3 -> 6 on 18.08. after measuring it: at 3 the Xeno threw away 143 of 195 and 161 of 211
 * build orders in two matches (73-76%, against the Singularians' 38%) while the three slots sat
 * idle roughly two thirds of the time. The cap was not limiting throughput, only clipping bursts -
 * and every clipped order is destroyed outright, so the rule has to win the weighted draw again.
 * 6 is still far below the 38 that caused the runaway above. Counted per class, the Xeno lost 31
 * LarvalPod orders in a single match this way.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|AI", meta=(ClampMin="1"))
	int32 AIMaxConcurrentBuildSites = 6;

	/**
	 * AI placement only. Largest height difference tolerated across a candidate building's footprint.
	 * Anything steeper is a ramp, and a building wedged onto one blocks the route past it.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|AI Placement", meta=(ClampMin="0.0"))
	float AIMaxGroundStep = 150.f;

	/**
	 * AI placement only. How far past its own footprint the navmesh must still reach in every direction,
	 * so the agent keeps clear of cliff edges instead of sealing off the path along them.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|AI Placement", meta=(ClampMin="0.0"))
	float AICliffClearance = 350.f;

	/**
	 * AI placement only. A deposit within this range of one of our own bases counts as already served, so an
	 * expansion looks for the next field out instead of stacking another base on the one we already mine.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|AI Placement", meta=(ClampMin="0.0"))
	float ExpansionClaimedRadius = 3500.f;

	/**
	 * AI only. Farthest an ordinary building (no main base, no resource extractor, no defence area) may
	 * stand from the nearest own CollectAndStore base. The agent drops buildings under its camera and the
	 * camera drifts towards the enemy; a drop that is merely LEGAL used to be kept wherever it was, so
	 * Singularian buildings crept from the start base (0.7-1.3k) out to 5.5k and into the map centre
	 * (measured 20.10.2026 on Helix_Basin_KITraining_AH). A drop beyond this is re-anchored on the base.
	 * 0 switches the rule off.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|AI Placement", meta=(ClampMin="0.0"))
	float AIMaxBuildDistFromBase = 3200.f;

	/**
	 * AI only. An extractor (bPlaceOnResource area) takes the free resource place of its type that is
	 * nearest to the own storing base, not the one nearest to the camera - and only within this distance
	 * of a storing base (its logistics units have to haul the load home). 0 = no limit.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|AI Placement", meta=(ClampMin="0.0"))
	float AIExtractorMaxDistFromBase = 7000.f;

	/**
	 * Minimum distance of a base to a deposit when it is created on an AIExpansionSite marker.
	 *
	 * The marker path deliberately skips the general distance resolution and the large
	 * ResourcePlacementDistance test (1000 uu), because a marker is intentionally placed NEXT TO a
	 * deposit and the base was otherwise pushed 1076 uu away from the marker every time.
	 *
	 * This smaller value is the remaining lower bound: close is allowed, ON TOP is not. Measured on
	 * 09.09.2026 in Helix_Basin_KITraining_AH: all six markers are 190-255 uu from a
	 * Primary deposit, so the bases landed right on it and buried the deposit.
	 *
	 * 0 disables the lock and restores the old behaviour.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|AI Placement", meta=(ClampMin="0.0"))
	float MarkerMinResourceDistance = 600.f;

	/**
	 * May bases be created ONLY on hand-placed AIExpansionSite markers?
	 *
	 * True (default): no marker released for this team, no expansion. That is the
	 * desired control - but requires every level to bring markers. Measured on
	 * 19.08.: Level_2_Survive has not a single one, so the AI does not expand there at all.
	 *
	 * False: if a level has no marker for this team, the old search for the
	 * nearest unclaimed deposit applies again. Levels WITH markers remain strictly
	 * limited to them in both cases.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bRequireExpansionSiteMarkers = true;

	void SetAbilityInputHeld(EGASAbilityInputID InputID, bool bIsHeld);

	// Releases every held ability input. Must be called whenever input can stop being delivered
	// (menu opens, focus loss), otherwise a stale entry blocks all deselection in
	// Client_ContinueSelectionAfterAbility.
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void ClearHeldAbilityInputs();

	UFUNCTION(Server, Reliable)
	void Server_StopContinuousAbility(EGASAbilityInputID InputID, const TArray<AUnitBase*>& Units);

	TArray<AUnitBase*> GetAndPrepareAbilityTargets(TSubclassOf<UGameplayAbilityBase> AbilityClass, int32 AbilityIndex);

	// Accumulator to throttle streaming SetWorkAreaPosition updates
	UPROPERTY(Transient)
	float WorkAreaStreamAccumulator = 0.f;


	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void SetWorkAreaPosition(AWorkArea* DraggedArea, FTransform NewActorTransform);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void MoveWorkArea_Local(float DeltaSeconds);

	/** While dragging: flashes the area when AWorkArea::IsPlacementAllowed says no (feedback only). */
	void ShowWorkAreaPlacementHookFeedback();

	void UpdateExtensionWorkAreaPosition(class AWorkArea* DraggedWorkArea, class ABuildingBase* Unit, float DeltaSeconds);

	void GetSnappedExtensionTransform(class ABuildingBase* Unit, const FVector& MouseLocation, FVector& OutLocation, FRotator& OutRotation, TSubclassOf<class AWorkArea> ExtensionArea = nullptr);
	
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void Server_FinalizeWorkAreaPosition(AWorkArea* DraggedArea, FTransform NewActorTransform, AUnitBase* UnitBase);

	UFUNCTION(NetMulticast, Reliable, Category = RTSUnitTemplate)
	void Multicast_ApplyWorkAreaPosition(AWorkArea* DraggedArea, FTransform NewActorTransform, AUnitBase* UnitBase);

	// Update WorkArea location on client, used for clients with same TeamId on drop
	UFUNCTION(Client, Reliable, Category = RTSUnitTemplate)
	void Client_UpdateWorkAreaPosition(AWorkArea* DraggedArea, FTransform NewActorTransform, AUnitBase* UnitBase);

	// Helper to compute a grounded location so the mesh bottom rests on the ground
	FVector ComputeGroundedLocation(AWorkArea* DraggedArea, const FVector& DesiredLocation) const;

	// Helper to broadcast WorkArea position update to all team members
	void BroadcastWorkAreaPositionToTeam(AWorkArea* DraggedArea, const FTransform& FinalTransform, AUnitBase* UnitBase);

	// Internal helpers to simplify MoveWorkArea_Local logic (non-UFUNCTION)
	bool TraceMouseToGround(FVector& OutMouseGround, FHitResult& OutHit) const;

	/**
	 * Placement preview (visual only): fills OutMask (Cells x Cells, row = world Y, column = world X, first
	 * cell at GridOrigin) with 1 where the dragged area's actor location may stand and 0 where one of the
	 * rules of DropWorkAreaForUnit forbids it - footprint overlap with buildings and work areas, No-Build
	 * zones, resource spacing, converter/stock spacing, beacon range. The navmesh is left to the caller
	 * (cached per cell). Only what the local player can see or knows counts as an obstacle, so the grid
	 * does not reveal buildings hidden in the fog. bOutResourceOnly: the area may only stand on a free
	 * resource place; those are the only free cells.
	 * Extension areas (Initiator = the selected unit that drags them): a cell stands for the CURSOR - it is
	 * green when releasing the mouse there drops the extension where GetSnappedExtensionTransform puts it:
	 * navmesh, ground height against the host, footprint, wall span. bOutNavIncluded: the mask already
	 * contains the navmesh test, the caller must not apply its per-cell cache. Returns false when no grid
	 * applies (extension without host). Changes nothing.
	 */
	bool ComputeBuildPlacementMask(const AWorkArea* DraggedWorkArea, const AUnitBase* Initiator, const FVector2D& GridOrigin,
		int32 Cells, float CellSize, TArray<uint8>& OutMask, bool& bOutResourceOnly, bool& bOutNavIncluded) const;

	/**
	 * Player cliff rule, shared by DropWorkAreaForUnit and the placement grid. OutBoundsOffset = bounds centre
	 * minus actor location, OutReach = half size of the tested rectangle (footprint + PlayerCliffClearance),
	 * OutObstacles = footprints (+ BuildCliffObstacleMargin) whose navmesh gaps are not cliffs.
	 * Returns false when the rule does not apply to this area (off, extension, resource-bound).
	 */
	bool GetBuildCliffRule(const AWorkArea* DraggedWorkArea, FVector2D& OutBoundsOffset, FVector2D& OutReach,
		TArray<FBox2D>& OutObstacles) const;

	/** Player cliff rule at the area's current location (navmesh queries on the BuildCliffCellSize lattice). */
	bool IsTooCloseToBuildCliff(const AWorkArea* DraggedWorkArea) const;

	/** Diagnostics: a number key that triggered nothing (see ActivateKeyboardAbilitiesOnMultipleUnits). */
	void LogHotkeyNoEffect(EGASAbilityInputID InputID, TSubclassOf<UGameplayAbilityBase> AbilityClass) const;

	/** Extension branch of ComputeBuildPlacementMask: cells are cursor positions, see there. */
	bool ComputeExtensionPlacementMask(AWorkArea* Dragged, const AUnitBase* Initiator, const FVector2D& GridOrigin,
		int32 Cells, float CellSize, TArray<uint8>& OutMask, bool& bOutNavIncluded) const;

	/** Local red/green grid and offset arrow while dragging a build area. Created only on the local controller. */
	UPROPERTY(VisibleInstanceOnly, BlueprintReadOnly, Transient, Category = "RTS|Building")
	TObjectPtr<UBuildPlacementPreviewComponent> BuildPlacementPreview;

	/** Show the placement preview (grid + offset arrow) for the local player. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|Building")
	bool bShowBuildPlacementPreview = true;

	/** Class of the placement preview (subclass it to change colours, cell size or the material). None = UBuildPlacementPreviewComponent. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|Building")
	TSubclassOf<UBuildPlacementPreviewComponent> BuildPlacementPreviewClass;

	/** Pulls a point vertically down onto the landscape. Returns false if there is no landscape
	 *  under the point - then the caller keeps the original hit. */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	bool SnapPointToLandscape(FVector InPoint, FVector& OutPoint, ECollisionChannel Channel = ECC_Visibility) const;

	/** Mouse ray directly against the LANDSCAPE. Unlike TraceMouseToGround no single hit and
	 *  no navmesh projection: both make the point stick to units or fail. */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	bool TraceMouseToLandscape(FVector& OutPoint, FHitResult& OutHit, ECollisionChannel Channel = ECC_Visibility) const;

	/**
	 * Intersection of the mouse ray with the horizontal plane at height PlaneZ.
	 *
	 * For everything that should not follow the terrain height - e.g. the dragged formation line.
	 */
	bool TraceMouseToHorizontalPlane(float PlaneZ, FVector& OutPoint) const;
	bool MaintainOrReleaseCurrentSnap(AWorkArea* DraggedWorkArea, const FVector& MouseGround, bool bHit);
	bool TrySnapViaOverlap(AWorkArea* DraggedWorkArea, const FVector& MouseGround, const FHitResult& HitResult);
	bool TrySnapViaProximity(AWorkArea* DraggedWorkArea, const FVector& MouseGround);
	void MoveDraggedAreaFreely(AWorkArea* DraggedWorkArea, const FVector& MouseGround, const FHitResult& HitResult);
	bool MoveWorkArea_Local_Simplified(float DeltaSeconds);
	void PerformWorkAreaDistanceResolution(AWorkArea* DraggedWorkArea, bool bWorkAreaIsSnapped);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	AActor* CheckForSnapOverlap(AWorkArea* DraggedActor, const FVector& TestLocation);
		
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SnapToActor(AWorkArea* DraggedActor, AActor* OtherActor, UStaticMeshComponent* OtherMesh);
	

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SetWorkArea(FTransform AreaTransform);
	
	// Local, client-side variant used by Tick; mirrors WorkArea distance/pushback behavior for AbilityIndicator
	void MoveAbilityIndicator_Local(float DeltaSeconds);
	void HandleAbilityIndicatorStart(TSubclassOf<AAbilityIndicator> IndicatorClass, AGASUnit* Unit);
	void HandleAbilityIndicatorEnd(AGASUnit* Unit = nullptr);

	// Client informs server about indicator overlap state so server can use it for authoritative logic
	UFUNCTION(Server, Reliable, Category = RTSUnitTemplate)
	void Server_SetIndicatorOverlap(class AAbilityIndicator* Indicator, bool bOverlapping);

	UPROPERTY(BlueprintReadWrite, Category = RTSUnitTemplate)
	float AbilityIndicatorBlinkTimer = 0.f;

	UFUNCTION(Server, Reliable, Category = RTSUnitTemplate)
	void SendWorkerToWork(AUnitBase* Worker);

	UFUNCTION(Server, Reliable, Category = RTSUnitTemplate)
	void SendWorkerToBase(AUnitBase* Worker);
	
	// Spawns the ConstructionUnit for an Extension WorkArea on the server
	UFUNCTION(Server, Reliable, Category = RTSUnitTemplate)
	void Server_SpawnExtensionConstructionUnit(AUnitBase* Unit, AWorkArea* WA);
	
	
	UFUNCTION(Server, Reliable, Category = RTSUnitTemplate)
	void DestroyDraggedArea(AWorkingUnitBase* Worker);
	
	UPROPERTY(BlueprintReadWrite, Category = RTSUnitTemplate)
	AUnitBase* CurrentDraggedUnitBase = nullptr;

	UPROPERTY(BlueprintReadWrite, Category = RTSUnitTemplate)
	AActor* CurrentDraggedGround;

	UPROPERTY(BlueprintReadWrite, Category = RTSUnitTemplate)
	AUnitSpawnPlatform* SpawnPlatform;
	
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void MoveDraggedUnit(float DeltaSeconds);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void DragUnitBase(AUnitBase* UnitToDrag);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void DropUnitBase();

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void DestroyWorkAreaOnServer(AWorkArea* WorkArea);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void DestroyWorkArea();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CancelAbilitiesIfNoBuilding(AUnitBase* Unit);

	UFUNCTION(Server, Reliable, Category = RTSUnitTemplate)
	void SendWorkerToResource(AWorkingUnitBase* Worker, AWorkArea* WorkArea);

	UFUNCTION(Server, Reliable, Category = RTSUnitTemplate)
	void SendWorkerToWorkArea(AWorkingUnitBase* Worker, AWorkArea* WorkArea);

	UFUNCTION(Server, Reliable, Category = RTSUnitTemplate)
	void LoadUnits(const TArray<AUnitBase*>& UnitsToLoad, AUnitBase* Transporter);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	bool CheckClickOnTransportUnit(FHitResult Hit_Pawn);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	bool CheckClickOnWorkArea(FHitResult Hit_Pawn);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void StopWorkOnSelectedUnit();

	/**
	 * True while this worker is on its way to a build site or building. Group orders issued by the AI
	 * must leave such a worker alone - it selects every worker it owns, so an unguarded group order
	 * cancels every construction in flight.
	 */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	bool IsWorkerCommittedToBuild(const AWorkingUnitBase* Worker) const;

	UFUNCTION(Server, Reliable, Category = RTSUnitTemplate)
	void StopWork(AWorkingUnitBase* Worker);


	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void SelectUnitsWithTag(FGameplayTag Tag, int TeamId);

	/** Selects every own combat unit: alive and selectable, no workers, buildings, construction sites or camera units.
	 * Bound to a button in the TaggedUnitSelector and to ERTSKeyAction::SelectAllCombat. */
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void SelectAllCombatUnits(int TeamId);

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void Server_AssignTagToSelectedUnits(FGameplayTag Tag, const TArray<AUnitBase*>& Units, int TeamId);
	
	UFUNCTION(Client, Reliable, Category = RTSUnitTemplate)
	void Client_UpdateHUDSelection(const TArray<AUnitBase*>& NewSelection, int TeamId);
	
	UFUNCTION(Client, Reliable, Category = RTSUnitTemplate)
	void Client_DeselectSingleUnit(AUnitBase* UnitToDeselect);

	void ClearMassStateTagsLocally(FMassEntityHandle Entity, struct FMassEntityManager& EntityManager);

	void BatchSetRotateToMouseTagLocally(const TArray<AUnitBase*>& Units, bool bAdd, bool bIsContinuous = false);

	UFUNCTION(Server, Reliable, Category = RTSUnitTemplate)
	void Server_BatchSetRotateToMouseTag(const TArray<AUnitBase*>& Units, bool bAdd, bool bIsContinuous = false);

	void BatchSetRunAnimationTagLocally(const TArray<AUnitBase*>& Units, float Duration, bool bAdd);

	UFUNCTION(Server, Reliable, Category = RTSUnitTemplate)
	void Server_BatchSetRunAnimationTag(const TArray<AUnitBase*>& Units, float Duration, bool bAdd);

	static void ApplyRunAnimationTag(FMassEntityManager& EntityManager, FMassEntityHandle Entity, float Duration, UnitData::EState State);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void AddToCurrentUnitWidgetIndex(int Add);

	// ---- Auto ability scroll -------------------------------------------------------------------
	// After the player fires an ability of a non-worker unit, the ability page moves on by itself to the
	// next unit group that still has a usable DefaultAbility - but only once EVERY DefaultAbility of the
	// shown group is on cooldown (or locked). Workers never trigger it and are never a target. The
	// mouse wheel keeps working and disarms it.

	/** Seconds after a player ability press during which the auto scroll may still happen (cast times). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float AutoAbilityScrollWindow = 6.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bAutoAbilityScroll = true;

	/** Called by the unit selector widget on its update tick: asks the server while armed. */
	void TickAutoAbilityScroll();

	void DisarmAutoAbilityScroll();

	UFUNCTION(Server, Reliable)
	void Server_RequestAutoAbilityScroll(const TArray<AUnitBase*>& Units, int32 CurrentIndex);

	UFUNCTION(Client, Reliable)
	void Client_ApplyAutoAbilityScroll(int32 TargetIndex, AUnitBase* FromUnit, AUnitBase* TargetUnit);

	/** Server: index of the unit the page should move to, or INDEX_NONE. */
	int32 FindAutoAbilityScrollTarget(const TArray<AUnitBase*>& Units, int32 CurrentIndex) const;

	/** Server: seconds left on the cooldown of AbilityClass on Unit (0 = ready or unit lacks it). */
	static float GetAbilityCooldownRemaining(AUnitBase* Unit, TSubclassOf<UGameplayAbilityBase> AbilityClass);

	/** Server: true when Unit could fire this DefaultAbility now (granted, unlocked, off cooldown). */
	static bool IsDefaultAbilityReady(AUnitBase* Unit, TSubclassOf<UGameplayAbilityBase> AbilityClass);

	float AutoAbilityScrollArmedUntil = -1.f;
	TWeakObjectPtr<AUnitBase> AutoAbilityScrollFrom;

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void CastEndsEvent(AUnitBase* UnitBase);
	
	// Squad selection RPCs for selecting full squad on client
	UFUNCTION(Server, Reliable, Category = RTSUnitTemplate)
	void Server_SelectUnitsFromSameSquad(AUnitBase* SelectedUnit);
	
	UFUNCTION(Client, Reliable, Category = RTSUnitTemplate)
	void Client_SelectUnitsFromSameSquad(const TArray<AUnitBase*>& Units);

	UPROPERTY(Replicated)
	FVector ReplicatedMouseLocation;

	UFUNCTION(Server, Unreliable, Category = RTSUnitTemplate)
	void Server_UpdateMouseLocation(FVector NewLocation);
	
	void UpdateMouseLocationWithThrottling(FVector NewLocation);

	UPROPERTY(Transient)
	float LastMouseRPCTime = 0.f;

	UPROPERTY(Transient)
	float LastDebugLogTime = 0.f;

	UPROPERTY(Transient)
	FVector LastSentMouseLocation = FVector::ZeroVector;

	TSet<EGASAbilityInputID> HeldAbilityInputs;
};
