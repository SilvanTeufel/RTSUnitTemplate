// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Components/CapsuleComponent.h"
#include "GameFramework/Actor.h"
#include "Materials/MaterialInterface.h"
#include "Components/StaticMeshComponent.h"

// Forward declarations for properties used below
class UMaterialInterface;
class UStaticMeshComponent;
class AGASUnit;

// NOTE: generated.h must remain the last include in this header
#include "AbilityIndicator.generated.h"

UCLASS()
class RTSUNITTEMPLATE_API AAbilityIndicator : public AActor
{
	GENERATED_BODY()
	
public: 
	// Sets default values for this actor's properties
	AAbilityIndicator();

protected:
	// Called when the game starts or when spawned
	virtual void BeginPlay() override;

public:
	// Called every frame
	virtual void Tick(float DeltaTime) override;

	// Sets the position of the indicator
	void SetIndicatorLocation(const FVector& NewLocation);

	/**
	 * Aim line for projectile abilities: a flat strip from the casting unit (first of AssociatedUnits) to the
	 * indicator, so the direction of the shot is obvious. Shown together with IndicatorMesh. AimLineMesh is laid
	 * along X (a 100 x 100 plane like /Engine/BasicShapes/Plane), stretched to the distance and AimLineWidth.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|AimLine")
	bool bShowAimLine = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|AimLine")
	UStaticMesh* AimLineMesh = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|AimLine")
	UMaterialInterface* AimLineMaterial = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|AimLine", meta = (ClampMin = "1"))
	float AimLineWidth = 60.f;

	/** Height above the indicator's ground point, against z-fighting with the terrain. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|AimLine")
	float AimLineHeight = 12.f;

	/** The line starts this far in front of the unit instead of in its middle. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|AimLine", meta = (ClampMin = "0"))
	float AimLineStartOffset = 60.f;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "RTSUnitTemplate|AimLine")
	UStaticMeshComponent* AimLine = nullptr;

	/** Lays AimLine from the casting unit to the indicator (called every tick). */
	void UpdateAimLine();

	/**
	 * For abilities that act around the caster (e.g. a frontal slash): IndicatorMesh stands on the casting unit
	 * instead of the mouse point and turns towards the mouse (yaw). The actor itself keeps following the mouse,
	 * so aiming and the click work as before. The mesh points along +X from its pivot.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Anchor")
	bool bAnchorMeshAtCaster = false;

	/** Height of the anchored mesh above the mouse point's ground height, against z-fighting. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Anchor")
	float AnchorHeight = 12.f;

	/** Places IndicatorMesh on the caster (called every tick). */
	void UpdateAnchoredMesh();

	UPROPERTY(BlueprintReadWrite, Category = "RTSUnitTemplate")
	int TeamId = 1;

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "RTSUnitTemplate")
	UStaticMeshComponent* IndicatorMesh;

	/** Only the LANDSCAPE counts as target surface: the marker is pulled vertically down from the hit point
	 *  onto the terrain instead of climbing onto units and buildings.
	 *
	 *  Deliberately HERE and not only on the ability: the marker is spawned locally, so its
	 *  settings are immediately available on the client. The ability only reaches the client
	 *  via CurrentSnapshot - until then the rule would be ineffective there. If the flag
	 *  here is false, the ability's setting still applies. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	bool bTargetLandscapeOnly = false;

	/** Channel for target search. Only effective if bTargetLandscapeOnly is set here. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	TEnumAsByte<ECollisionChannel> TraceChannel = ECC_Visibility;

	// If true, the controller will detect overlaps with WorkAreas and highlight this indicator
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	bool DetectOverlapWithWorkArea = false;

	// Cached original material of the indicator; set at BeginPlay if not assigned
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	UMaterialInterface* OriginalMaterial = nullptr;

	// Temporary highlight material used while overlapping a WorkArea
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	UMaterialInterface* TemporaryHighlightMaterial = nullptr;

	// True while the indicator is overlapping a NoBuildZone (controls highlight/validation)
	UPROPERTY(BlueprintReadWrite, Category = "RTSUnitTemplate")
	bool IsOverlappedWithNoBuildZone = false;

	// Placement constraint: when true, this indicator cannot be placed closer than ResourcePlacementDistance to any resource WorkArea
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	bool DenyPlacementCloseToResources = false;

	// Minimum center-to-center distance to resource WorkAreas when PlacementCloseToResources is enabled
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	float ResourcePlacementDistance = 1000.f;

	// If true, the indicator rotates to face from its owning unit/building toward the indicator location
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	bool RotatesToDirection = false;

	// If true, this indicator will ignore its owning unit/building in distance/overlap checks
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	bool bIgnoreHoldingUnitInDistanceCheck = true;

	UPROPERTY(BlueprintReadOnly, Category = "RTSUnitTemplate")
	TArray<AGASUnit*> AssociatedUnits;

private:
	// Root Scene Component
	UPROPERTY(VisibleAnywhere, Category = "RTSUnitTemplate")
	USceneComponent* SceneRoot;
	
};



