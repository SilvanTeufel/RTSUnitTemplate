// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Characters/Unit/UnitBase.h"
#include "ConstructionUnit.generated.h"

class AWorkArea;
class UPrimitiveComponent;
class USceneComponent;
class UInstancedStaticMeshComponent;

UCLASS()
class RTSUNITTEMPLATE_API AConstructionUnit : public AUnitBase
{
	GENERATED_BODY()
public:
	AConstructionUnit(const FObjectInitializer& ObjectInitializer);

	virtual void BeginPlay() override;
	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void SetCharacterVisibility(bool desiredVisibility) override;

	// The worker assigned to construct this site
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = Construction)
	AUnitBase* Worker = nullptr;

	// Whether to scale Z to match WorkArea bounds when spawned
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Construction)
	bool ScaleZ = false;

	/**
	 * Factor on the fit of the construction site (02.10.2026). The fit makes the construction site about
	 * twice as large as its building plot (x2 in BuildStateProcessor); 0.5 brings it to
	 * building size and keeps the size differences between buildings. Applies before
	 * Min/MaxConstructionScale.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Construction, meta = (ClampMin = "0.01"))
	float ConstructionScaleMultiplier = 1.f;

	/**
	 * Lower limit of the construction site scaling at construction start (actor scale per axis). The site
	 * is fitted to the WorkArea; without a limit it becomes tiny for small plots. 0 = off.
	 * Also affects the pulsing, which oscillates around this scale.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Construction, meta = (ClampMin = "0.0"))
	float MinConstructionScale = 0.f;

	/** Upper limit of the construction site scaling at construction start, against huge sites. 0 = off. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Construction, meta = (ClampMin = "0.0"))
	float MaxConstructionScale = 0.f;

	/**
	 * Applies MinConstructionScale/MaxConstructionScale - measured on the WIDTH (X/Y), the whole
	 * scale is then changed uniformly by the same factor.
	 *
	 * NOT per axis: with ScaleZ the height follows the building, for tall narrow buildings
	 * (ApexChamber: Z ~2) an axis clamp cut the height to the cap and squashed the
	 * construction site flat (02.10.2026).
	 */
	FVector ClampConstructionScale(const FVector& InScaleRaw) const
	{
		const FVector InScale = InScaleRaw * ConstructionScaleMultiplier;
		const float Width = FMath::Max(FMath::Abs(InScale.X), FMath::Abs(InScale.Y));
		if (Width <= KINDA_SMALL_NUMBER)
		{
			return InScale;
		}
		float GoalLocation = Width;
		if (MinConstructionScale > 0.f) GoalLocation = FMath::Max(GoalLocation, MinConstructionScale);
		if (MaxConstructionScale > 0.f) GoalLocation = FMath::Min(GoalLocation, MaxConstructionScale);
		return InScale * (GoalLocation / Width);
	}

	// Whether the work/build area for this construction site
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = Construction)
	AWorkArea* WorkArea = nullptr;

	/**
	 * What this site builds and where - copied from the WorkArea at spawn (SeedIndicatorFootprint) and replicated,
	 * so a selected site can hand the selection to its building even when the WorkArea is already gone or never
	 * reached this client (AControllerBase::RememberFinishedConstruction).
	 */
	UPROPERTY(Replicated, VisibleAnywhere, BlueprintReadOnly, Category = Construction)
	TSubclassOf<class ABuildingBase> SiteBuildingClass;

	UPROPERTY(Replicated, VisibleAnywhere, BlueprintReadOnly, Category = Construction)
	FVector SiteLocation = FVector::ZeroVector;

	/** SiteBuildingClass/SiteLocation, or the WorkArea's values for a site spawned without them. */
	UClass* GetSiteBuildingClass() const;
	FVector GetSiteLocation() const;

	// --- Selection-indicator footprint override (HUD-ONLY) ---
	// Seeded on the server at spawn (SeedIndicatorFootprint) from the finished building's
	// (WorkArea->BuildingClass) collision, so this construction site's HUD selection indicator
	// matches the building it will become. At Mass binding these feed ONLY the fragment's
	// IndicatorFootprintOverride (drawn by DrawAllSelectedUnitsIndicators) — gameplay
	// reach/hover keep using the site's own capsule/box. Replicated because the client's Mass
	// binding builds its fragment from the client-side actor. Box extents are X/Y half extents
	// in THIS site's local frame (already yaw-compensated against the building rotation).
	// Zero extent AND zero radius mean "no override".
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "Construction|Indicator")
	bool bIndicatorFootprintUseBox = false;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "Construction|Indicator")
	FVector IndicatorFootprintBoxExtent = FVector::ZeroVector;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "Construction|Indicator")
	float IndicatorFootprintCapsuleRadius = 0.f;

	// Fill the footprint override from the WorkArea's BuildingClass: the tagged "BoxCollision"
	// template (native CDO component or Blueprint SCS template, child-BP overrides resolved) or,
	// failing that, the building CDO's capsule radius + AdditionalCapsuleRadius — i.e. the same
	// values the finished building's own Mass binding will capture. Falls back to the WorkArea
	// mesh footprint when no BuildingClass collision is readable. Call on the server BEFORE
	// FinishSpawning (after the spawn transform is known) so the values ride in the initial
	// spawn bunch to clients.
	UFUNCTION(BlueprintCallable, Category = "Construction|Indicator")
	void SeedIndicatorFootprint(const AWorkArea* InWorkArea);

	/**
	 * Scales the WHOLE construction site to the footprint of the future building.
	 *
	 * SeedIndicatorFootprint only stores the footprint for the drawn indicator - the
	 * unit itself stayed as big as the builder drone. This scaling goes via the
	 * ACTOR, so everything derived from the capsule follows: hit area, hover,
	 * health bar, attack and repair range.
	 *
	 * MUST run BEFORE FinishSpawning so the value arrives at the clients in the first spawn packet
	 * and the Mass binding captures the already scaled capsule.
	 */
	void ApplyBuildingFootprintScale(const AWorkArea* InWorkArea);

	/** Off if a construction site is to keep its designed size. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bMatchBuildingFootprintScale = true;

	/** Limits against degenerate values in case a footprint or a capsule is absurdly small. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float MinBuildingFootprintScale = 0.5f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float MaxBuildingFootprintScale = 3.f;

	// Visual-only world bounds of a construction unit: mesh components (static / ISM with
	// instances / skeletal when the unit runs in skeletal mode). Excludes widgets, Niagara and
	// other non-mesh primitives whose asymmetric bounds used to skew the
	// GetComponentsBoundingBox-based centering. Returns an invalid box when no mesh bounds exist.
	//
	// InFrame (01.10.2026): optional reference frame. Without it (default) the
	// axis-aligned WORLD box comes out as before. With it every component is measured in this frame -
	// the hover passes actor location + actor rotation (scale 1) and thus gets the mesh box in the
	// actor frame, from which it can build a rotated box.
	static FBox ComputeVisualBounds(const AUnitBase* Unit, const FTransform* InFrame = nullptr);

	// Center a construction unit's visual bounds on AnchorXY — pass the WorkArea ACTOR location,
	// the same reference SpawnSingleUnit later uses for the finished building — and rest the
	// bounds bottom on GroundZ for non-flying units. Syncs the Mass transform afterwards.
	// Shared by the worker-build path (UnitStateProcessor) and the extension path
	// (ExtendedControllerBase) so both spawn flows center identically. NO-OP for DroneBehavior
	// sites: their unscaled, sim-driven visuals must not steer the pivot — they stay exactly
	// at the spawn location (the WA pivot). Centering a drone by its authored component
	// offsets displaced the pivot (and the HUD selection ring) sideways, worst on small areas.
	static void AlignConstructionToArea(AUnitBase* NewConstruction, const FVector& AnchorXY, float GroundZ);

	UPROPERTY(Replicated)
	FVector Rep_VE_OscillationOffsetA = FVector::ZeroVector;
	UPROPERTY(Replicated)
	FVector Rep_VE_OscillationOffsetB = FVector::ZeroVector;
	UPROPERTY(Replicated)
	float Rep_VE_OscillationCyclesPerSecond = 0.f;

	UPROPERTY(Replicated, EditAnywhere, BlueprintReadWrite, Category = "Construction|Drone")
	bool DroneBehavior = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Construction|Drone")
	FVector2D DroneOrbitRadius = FVector2D(300.f, 300.f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Construction|Drone")
	FVector DroneOrbitCenter = FVector::ZeroVector;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Construction|Drone")
	float DroneMeshSafetyBuffer = 150.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Construction|Drone")
	float DroneOrbitSpeed = 45.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Construction|Drone")
	float DroneRotationSpeed = 5.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Construction|Drone")
	float DroneInterpSpeed = 2.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Construction|Drone")
	float DroneAscentSpeed = 2000.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Construction|Drone")
	float DroneSpawnHeight = 1500.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Construction|Drone")
	float DroneSpawnPitch = 90.f;

	// Optional "DronePlane" projection ISM. When assigned (via SetDronePlaneISM) it follows the
	// drone as a rigid child — keeping its relative Blueprint offset — and is only shown during
	// the vertical-move stage (DroneStage == 3). Assign on EVERY machine (the reference is a local
	// component pointer, not replicated); the setter registers the visual on demand, so it is safe
	// from BeginPlay or the OnMassRegistrationFinished Blueprint event. Shows as None in the editor
	// — it is populated at runtime by SetDronePlaneISM.
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Construction|Drone")
	UInstancedStaticMeshComponent* DronePlaneISM = nullptr;

	// Register an additional ISM as the "DronePlane" projection: stores the reference, ensures the
	// component participates in the Mass visual system, and propagates it to the visual fragment.
	UFUNCTION(BlueprintCallable, Category = "Construction|Drone")
	void SetDronePlaneISM(UInstancedStaticMeshComponent* InISM);

	// When true, the DronePlane flickers irregularly while visible (during DroneStage == 3).
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Construction|Drone")
	bool bDronePlaneFlicker = true;

	// Multiplier on the flicker frequency; higher = faster flicker. 0 = no flicker (always on).
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Construction|Drone", meta = (ClampMin = "0.0"))
	float DronePlaneFlickerSpeed = 1.0f;

	// Upper bound on the uniform scale factor the DronePlane may reach when fitting the WorkArea.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Construction|Drone", meta = (ClampMin = "0.1"))
	float MaxDronePlaneScale = 10.0f;

	UPROPERTY()
	int32 Rep_DroneStage = 0;

	UPROPERTY()
	float Rep_DroneTargetAngle = 0.f;

	UPROPERTY()
	float Rep_DroneTargetHeight = 0.f;

	UPROPERTY()
	float BuildingMaxHeight = 300.f;

	// Optional override for which component to animate (if null we try to auto-detect a mesh; fallback to RootComponent/Actor)
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Construction|Anim")
	UPrimitiveComponent* VisualComponentOverride = nullptr;

	// Defaults for rotation animation
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Construction|Anim")
	FVector DefaultRotateAxis = FVector(0.f, 0.f, 1.f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Construction|Anim")
	float DefaultRotateDegreesPerSecond = 90.f;

 // Defaults for oscillation animation (relative local offsets)
 UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Construction|Anim")
 FVector DefaultOscOffsetA = FVector(0.f, 0.f, 0.f);

 UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Construction|Anim")
 FVector DefaultOscOffsetB = FVector(0.f, 0.f, 50.f);

 UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Construction|Anim")
 bool SetOffsetsDueToWorkAreaBounds = false;
	
 UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Construction|Anim")
 float DefaultOscillationCyclesPerSecond = 1.0f;

 // Pulsating scale configuration (applied multiplicatively on top of base scale from WorkArea fit)
 UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Construction|Pulsate")
 bool bPulsateScaleDuringBuild = false;

 UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Construction|Pulsate")
 FVector PulsateMinMultiplier = FVector(0.9f, 0.9f, 0.9f);

 UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Construction|Pulsate")
 FVector PulsateMaxMultiplier = FVector(1.1f, 1.1f, 1.1f);

 UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Construction|Pulsate")
 float PulsateTimeMinToMax = 0.75f; // seconds from Min to Max

 // Start rotating the visual around an axis at DegreesPerSecond for Duration seconds (multicast to clients)
 UFUNCTION(NetMulticast, Reliable, BlueprintCallable, Category = Construction)
 void MulticastStartRotateVisual(const FVector& Axis, float DegreesPerSecond, float Duration);

 // Move the visual back-and-forth between two local offsets for Duration seconds (multicast to clients)
 UFUNCTION(NetMulticast, Reliable, BlueprintCallable, Category = Construction)
 void MulticastStartOscillateVisual(const FVector& LocalOffsetA, const FVector& LocalOffsetB, float CyclesPerSecond, float Duration);

 // Continuously pulsate actor/component scale around captured base (multicast to clients)
 UFUNCTION(NetMulticast, Reliable, BlueprintCallable, Category = "Construction|Pulsate")
 void MulticastPulsateScale(const FVector& MinMultiplier, const FVector& MaxMultiplier, float TimeMinToMax, bool bEnable);
	
 // Query if the pulsating scale is currently active on this client
 UFUNCTION(BlueprintCallable, BlueprintPure, Category = "Construction|Pulsate")
 bool IsPulsatingScaleActive() const { return (Rep_VE_ActiveEffects & (1 << 0)) != 0; }

 // Utility: immediately mark this construction site as dead, zero its health, and hide it
 UFUNCTION(BlueprintCallable, Category = Construction)
 void KillConstructionUnit();

 // Server RPC backing for KillConstructionUnit
 UFUNCTION(Server, Reliable)
 void Server_KillConstructionUnit();

	protected:
	// Resolve which component we will animate
	UPrimitiveComponent* ResolveVisualComponent() const;
};
