// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "BuildPlacementPreviewComponent.generated.h"

class AWorkArea;
class ADecalActor;
class UMaterialInterface;
class UMaterialInstanceDynamic;
class UTexture2D;
class AExtendedControllerBase;

/**
 * Local-only placement preview while the player drags a build area (AExtendedControllerBase,
 * SelectedUnits[0]->CurrentDraggedWorkArea):
 * - a red/green cell grid projected onto the ground around the cursor (one decal, one small mask
 *   texture) that shows where the area's centre may stand,
 * - an orange dashed arrow from the cursor to the area whenever snapping or the spacing rules have
 *   moved the area away from the cursor (drawn by AHUDBase from GetOffsetArrow).
 *
 * Purely visual: the placement rules stay in AExtendedControllerBase::DropWorkAreaForUnit, the grid
 * only reads them (AExtendedControllerBase::ComputeBuildPlacementMask).
 *
 * Runs only on the controller of the local player (listen-server host or client). Remote controllers on
 * the server, allies, enemies and AI never trigger it. Without a dragged area the tick returns at once.
 * Console: RTS.BuildGrid 0 switches grid and arrow off.
 */
UCLASS(ClassGroup = (RTS), Blueprintable, meta = (BlueprintSpawnableComponent))
class RTSUNITTEMPLATE_API UBuildPlacementPreviewComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	UBuildPlacementPreviewComponent();

	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;

	/** Show the red/green grid while dragging a build area. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|BuildPreview|Grid")
	bool bShowGrid = true;

	/** Deferred decal material: reads the mask texture "CellMask" and the grid parameters (see the plugin's M_BuildPlacementGrid). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|BuildPreview|Grid")
	TSoftObjectPtr<UMaterialInterface> GridMaterial;

	/** Edge length of one cell in world units. The grid is fixed in the world; it does not slide with the mouse. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|BuildPreview|Grid", meta = (ClampMin = "25.0"))
	float CellSize = 100.f;

	/** Cells per side around the cursor (the mask is GridCells x GridCells bytes). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|BuildPreview|Grid", meta = (ClampMin = "8", ClampMax = "128"))
	int32 GridCells = 64;

	/** Seconds between two re-evaluations of the rules (also when the grid moves by a cell). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|BuildPreview|Grid", meta = (ClampMin = "0.03"))
	float RefreshInterval = 0.15f;

	/** NavMesh projections per frame (results are cached per world cell for the rest of the drag). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|BuildPreview|Grid", meta = (ClampMin = "0"))
	int32 NavProbesPerTick = 256;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|BuildPreview|Grid")
	FLinearColor ValidColor = FLinearColor(0.10f, 0.95f, 0.30f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|BuildPreview|Grid")
	FLinearColor InvalidColor = FLinearColor(1.0f, 0.10f, 0.06f);

	/** Fill opacity of the cells; the grid lines are drawn somewhat stronger. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|BuildPreview|Grid", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float GridOpacity = 0.02f;

	/** Line width as a fraction of a cell. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|BuildPreview|Grid", meta = (ClampMin = "0.0", ClampMax = "0.5"))
	float LineWidth = 0.012f;

	/** Glow strength of the grid (emissive multiplier). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|BuildPreview|Grid", meta = (ClampMin = "0.0"))
	float EmissiveStrength = 0.03f;

	/** Projection depth of the decal (half height of the box). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|BuildPreview|Grid", meta = (ClampMin = "100.0"))
	float DecalDepth = 2500.f;

	/** Show the arrow from cursor to area when the area does not follow the cursor. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|BuildPreview|Arrow")
	bool bShowOffsetArrow = true;

	/** Ground distance cursor -> area above which the arrow appears. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|BuildPreview|Arrow", meta = (ClampMin = "0.0"))
	float ArrowMinDistance = 120.f;

	/** The arrow only disappears again below ArrowMinDistance - ArrowHysteresis (no flicker at the edge). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|BuildPreview|Arrow", meta = (ClampMin = "0.0"))
	float ArrowHysteresis = 40.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|BuildPreview|Arrow")
	FLinearColor ArrowColor = FLinearColor(1.0f, 0.45f, 0.0f, 1.0f);

	/** Dash and gap length in screen pixels. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|BuildPreview|Arrow", meta = (ClampMin = "1.0"))
	float ArrowDashLength = 14.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|BuildPreview|Arrow", meta = (ClampMin = "0.0"))
	float ArrowGapLength = 9.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|BuildPreview|Arrow", meta = (ClampMin = "0.5"))
	float ArrowThickness = 2.5f;

	/** Length of the arrow head in screen pixels. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTS|BuildPreview|Arrow", meta = (ClampMin = "2.0"))
	float ArrowHeadSize = 16.f;

	/** True while the arrow should be drawn; From = cursor on the ground, To = dragged area. */
	UFUNCTION(BlueprintPure, Category = "RTS|BuildPreview")
	bool GetOffsetArrow(FVector& OutFrom, FVector& OutTo) const;

	/** True while a build area of the local player is being dragged and the preview runs. */
	UFUNCTION(BlueprintPure, Category = "RTS|BuildPreview")
	bool IsPreviewActive() const { return bPreviewActive; }

private:
	void Deactivate();
	void HideGrid();
	bool EnsureGridResources();
	void UpdateGrid(AExtendedControllerBase* PC, AWorkArea* Area, class AUnitBase* Initiator, const FVector& MouseGround);
	bool ProbeNavigation(float GroundZ);
	void UploadMask();
	void PlaceDecal(float GroundZ);

	UPROPERTY(Transient)
	TObjectPtr<ADecalActor> GridDecal;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> GridMID;

	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> MaskTexture;

	/** Rule result of the current window (1 = allowed), without the navmesh. */
	TArray<uint8> RuleMask;

	/** Last uploaded pixels - an unchanged mask is not sent to the GPU again. */
	TArray<FColor> LastPixels;

	/** NavMesh result per world cell: 1 = on the navmesh, 0 = off. Cleared when the drag ends. */
	TMap<FIntPoint, uint8> NavCache;

	int32 TextureCells = 0;
	FIntPoint WindowMinCell = FIntPoint(TNumericLimits<int32>::Max(), 0);
	TWeakObjectPtr<AWorkArea> LastArea;
	double NextRefreshTime = 0.0;
	bool bResourceOnly = false;
	/** Player cliff rule of the controller (GetBuildCliffRule), refreshed with every rule pass. */
	bool bCliffRule = false;
	FVector2D CliffBoundsOffset = FVector2D::ZeroVector;
	FVector2D CliffReach = FVector2D::ZeroVector;
	TArray<FBox2D> CliffObstacles;
	/** The rule mask already holds the navmesh test (extension areas: cells are cursor positions). */
	bool bMaskHasNav = false;
	/** The last rule pass said: no grid for this area. */
	bool bNoGrid = false;
	bool bNavComplete = false;
	bool bMaskDirty = false;
	bool bGridShown = false;
	bool bPreviewActive = false;
	bool bMaterialMissingLogged = false;

	// Cost per drag, logged when it ends ("[BuildPreview] end: ...").
	int32 StatPasses = 0;
	double StatTotalMs = 0.0;
	double StatMaxMs = 0.0;
	int32 StatNavProbes = 0;
	int32 StatUploads = 0;

	bool bArrowActive = false;
	FVector ArrowFrom = FVector::ZeroVector;
	FVector ArrowTo = FVector::ZeroVector;
};
