// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Components/BuildPlacementPreviewComponent.h"

#include "Actors/WorkArea.h"
#include "Characters/Unit/UnitBase.h"
#include "Controller/PlayerController/ExtendedControllerBase.h"
#include "Components/DecalComponent.h"
#include "Engine/DecalActor.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "NavigationSystem.h"
#include "RenderingThread.h"
#include "TextureResource.h"

static TAutoConsoleVariable<int32> CVarRTSBuildGrid(
	TEXT("RTS.BuildGrid"), 1,
	TEXT("Placement preview while dragging a build area: 1 = grid and offset arrow (default), 0 = off."),
	ECVF_Default);

#if !UE_BUILD_SHIPPING
static TAutoConsoleVariable<FString> CVarRTSBuildGridTestCursor(
	TEXT("RTS.BuildGrid.TestCursor"), TEXT(""),
	TEXT("Test aid, not in shipping builds: 'X Y Z' replaces the mouse ground point of the placement preview. Empty = mouse."),
	ECVF_Cheat);
#endif

namespace BuildPlacementPreview
{
	static const FName CellMaskParam(TEXT("CellMask"));
	static const FName GridOriginParam(TEXT("GridOrigin"));
	static const FName GridSizeParam(TEXT("GridSize"));
	static const FName CellSizeParam(TEXT("CellSize"));
	static const FName ValidColorParam(TEXT("ValidColor"));
	static const FName InvalidColorParam(TEXT("InvalidColor"));
	static const FName OpacityParam(TEXT("Opacity"));
	static const FName LineWidthParam(TEXT("LineWidth"));
	static const FName EmissiveStrengthParam(TEXT("EmissiveStrength"));
	static const FName CursorParam(TEXT("Cursor"));
	static const FName FadeRadiusParam(TEXT("FadeRadius"));

	/** Vertical reach of the navmesh probe (as in DropWorkAreaForUnit). The horizontal reach is half a cell:
	 *  the drop test reaches 200 sideways, which lets a cell on a cliff face find the navmesh at its top or
	 *  bottom edge and show green. Strict here, so cliffs and other gaps in the navmesh show red. */
	static constexpr float NavProjectHeight = 1000.f;

	/** Above this the cache is thrown away instead of growing for the whole match. */
	static constexpr int32 MaxNavCacheEntries = 250000;
}

UBuildPlacementPreviewComponent::UBuildPlacementPreviewComponent()
{
	PrimaryComponentTick.bCanEverTick = true;
	PrimaryComponentTick.bStartWithTickEnabled = true;
	// After the controller tick moved the dragged area for this frame.
	PrimaryComponentTick.TickGroup = TG_PostPhysics;
	SetIsReplicatedByDefault(false);

	GridMaterial = TSoftObjectPtr<UMaterialInterface>(FSoftObjectPath(
		TEXT("/RTSUnitTemplate/RTSUnitTemplate/Materials/BuildGrid/M_BuildPlacementGrid.M_BuildPlacementGrid")));
}

void UBuildPlacementPreviewComponent::BeginPlay()
{
	Super::BeginPlay();

	const APlayerController* PC = Cast<APlayerController>(GetOwner());
	if (!PC || !PC->IsLocalController() || GetNetMode() == NM_DedicatedServer)
	{
		// Remote controllers on the server never draw anything.
		SetComponentTickEnabled(false);
	}
}

void UBuildPlacementPreviewComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (IsValid(GridDecal))
	{
		GridDecal->Destroy();
	}
	GridDecal = nullptr;
	GridMID = nullptr;
	MaskTexture = nullptr;
	Super::EndPlay(EndPlayReason);
}

bool UBuildPlacementPreviewComponent::GetOffsetArrow(FVector& OutFrom, FVector& OutTo) const
{
	if (!bPreviewActive || !bArrowActive)
	{
		return false;
	}
	OutFrom = ArrowFrom;
	OutTo = ArrowTo;
	return true;
}

void UBuildPlacementPreviewComponent::HideGrid()
{
	if (bGridShown && IsValid(GridDecal))
	{
		GridDecal->SetActorHiddenInGame(true);
	}
	bGridShown = false;
}

void UBuildPlacementPreviewComponent::Deactivate()
{
	if (!bPreviewActive)
	{
		return;
	}
	bPreviewActive = false;
	bArrowActive = false;
	UE_LOG(LogTemp, Log, TEXT("[BuildPreview] end: %d rule passes, avg %.3f ms, max %.3f ms, %d nav probes, %d uploads"),
	       StatPasses, StatPasses > 0 ? StatTotalMs / StatPasses : 0.0, StatMaxMs, StatNavProbes, StatUploads);
	StatPasses = 0; StatTotalMs = 0.0; StatMaxMs = 0.0; StatNavProbes = 0; StatUploads = 0;
	HideGrid();
	LastArea.Reset();
	NavCache.Reset();
	WindowMinCell = FIntPoint(TNumericLimits<int32>::Max(), 0);
	bNavComplete = false;
}

void UBuildPlacementPreviewComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

	AExtendedControllerBase* PC = Cast<AExtendedControllerBase>(GetOwner());
	if (!PC || !PC->IsLocalController())
	{
		Deactivate();
		return;
	}

	// Only the local player's own drag: the first selected unit of THIS controller.
	AWorkArea* Area = nullptr;
	AUnitBase* Initiator = nullptr;
	if (PC->SelectedUnits.Num() > 0 && IsValid(PC->SelectedUnits[0]))
	{
		Initiator = PC->SelectedUnits[0];
		Area = Initiator->CurrentDraggedWorkArea;
	}
	if (!IsValid(Area) || Area->AreaDropped || CVarRTSBuildGrid.GetValueOnGameThread() == 0)
	{
		Deactivate();
		return;
	}

	FVector MouseGround;
	FHitResult Hit;
	bool bHaveCursor = PC->TraceMouseToGround(MouseGround, Hit);
#if !UE_BUILD_SHIPPING
	{
		TArray<FString> Parts;
		CVarRTSBuildGridTestCursor.GetValueOnGameThread().ParseIntoArrayWS(Parts);
		if (Parts.Num() >= 3)
		{
			MouseGround = FVector(FCString::Atof(*Parts[0]), FCString::Atof(*Parts[1]), FCString::Atof(*Parts[2]));
			bHaveCursor = true;
		}
	}
#endif
	if (!bHaveCursor)
	{
		// Cursor off the ground (e.g. over the sky at the map edge): keep the last state.
		return;
	}

	if (!bPreviewActive || LastArea.Get() != Area)
	{
		bPreviewActive = true;
		LastArea = Area;
		NavCache.Reset();
		WindowMinCell = FIntPoint(TNumericLimits<int32>::Max(), 0);
		NextRefreshTime = 0.0;
		bNavComplete = false;
		bNoGrid = false;
		UE_LOG(LogTemp, Log, TEXT("[BuildPreview] start %s (resourceOnly=%d, extension=%d, cells=%d x %.0f)"),
		       *Area->GetName(), Area->bPlaceOnResource ? 1 : 0, Area->IsExtensionArea ? 1 : 0, GridCells, CellSize);
	}

	// Arrow: snapping and the spacing rules move the area away from the cursor.
	{
		const FVector AreaLoc = Area->GetActorLocation();
		const float Dist = FVector::Dist2D(MouseGround, AreaLoc);
		const float Threshold = bArrowActive ? FMath::Max(0.f, ArrowMinDistance - ArrowHysteresis) : ArrowMinDistance;
		bArrowActive = bShowOffsetArrow && Dist > Threshold;
		ArrowFrom = MouseGround;
		ArrowTo = FVector(AreaLoc.X, AreaLoc.Y, MouseGround.Z);
	}

	if (bShowGrid)
	{
		UpdateGrid(PC, Area, Initiator, MouseGround);
	}
	else
	{
		HideGrid();
	}
}

bool UBuildPlacementPreviewComponent::EnsureGridResources()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return false;
	}

	const int32 Cells = FMath::Clamp(GridCells, 8, 128);
	if (!MaskTexture || TextureCells != Cells)
	{
		MaskTexture = UTexture2D::CreateTransient(Cells, Cells, PF_B8G8R8A8, TEXT("BuildPlacementMask"));
		if (!MaskTexture)
		{
			return false;
		}
		MaskTexture->Filter = TF_Nearest;
		MaskTexture->SRGB = true;
		MaskTexture->AddressX = TA_Clamp;
		MaskTexture->AddressY = TA_Clamp;
		MaskTexture->NeverStream = true;
		MaskTexture->UpdateResource();
		TextureCells = Cells;
		LastPixels.Reset();
		if (GridMID)
		{
			GridMID->SetTextureParameterValue(BuildPlacementPreview::CellMaskParam, MaskTexture);
		}
	}

	if (!GridMID)
	{
		UMaterialInterface* Base = GridMaterial.LoadSynchronous();
		if (!Base)
		{
			if (!bMaterialMissingLogged)
			{
				UE_LOG(LogTemp, Warning, TEXT("[BuildPreview] grid material missing (%s) - grid off, arrow stays."),
				       *GridMaterial.ToString());
				bMaterialMissingLogged = true;
			}
			return false;
		}
		GridMID = UMaterialInstanceDynamic::Create(Base, this);
		GridMID->SetTextureParameterValue(BuildPlacementPreview::CellMaskParam, MaskTexture);
	}

	if (!IsValid(GridDecal))
	{
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		Params.ObjectFlags |= RF_Transient;
		Params.Owner = GetOwner();
		GridDecal = World->SpawnActor<ADecalActor>(ADecalActor::StaticClass(), FTransform::Identity, Params);
		if (!GridDecal)
		{
			return false;
		}
		GridDecal->SetReplicates(false);
		GridDecal->SetActorEnableCollision(false);
		GridDecal->SetActorRotation(FRotator(-90.f, 0.f, 0.f));
		if (UDecalComponent* Decal = GridDecal->GetDecal())
		{
			Decal->SetDecalMaterial(GridMID);
			Decal->SetFadeScreenSize(0.f);
			Decal->SortOrder = 50;
		}
		GridDecal->SetActorHiddenInGame(true);
		bGridShown = false;
	}

	// Parameters that only change when somebody edits the component.
	GridMID->SetScalarParameterValue(BuildPlacementPreview::CellSizeParam, CellSize);
	GridMID->SetScalarParameterValue(BuildPlacementPreview::GridSizeParam, CellSize * TextureCells);
	GridMID->SetVectorParameterValue(BuildPlacementPreview::ValidColorParam, ValidColor);
	GridMID->SetVectorParameterValue(BuildPlacementPreview::InvalidColorParam, InvalidColor);
	GridMID->SetScalarParameterValue(BuildPlacementPreview::OpacityParam, GridOpacity);
	GridMID->SetScalarParameterValue(BuildPlacementPreview::LineWidthParam, LineWidth);
	GridMID->SetScalarParameterValue(BuildPlacementPreview::EmissiveStrengthParam, EmissiveStrength);
	GridMID->SetScalarParameterValue(BuildPlacementPreview::FadeRadiusParam, CellSize * TextureCells * 0.5f);
	return true;
}

void UBuildPlacementPreviewComponent::UpdateGrid(AExtendedControllerBase* PC, AWorkArea* Area, AUnitBase* Initiator, const FVector& MouseGround)
{
	if (!EnsureGridResources())
	{
		HideGrid();
		return;
	}

	const int32 Cells = TextureCells;
	const FIntPoint MouseCell(FMath::FloorToInt(MouseGround.X / CellSize), FMath::FloorToInt(MouseGround.Y / CellSize));
	const FIntPoint NewMin(MouseCell.X - Cells / 2, MouseCell.Y - Cells / 2);
	const bool bMoved = NewMin != WindowMinCell;
	const double Now = GetWorld()->GetTimeSeconds();

	if (bMoved || Now >= NextRefreshTime)
	{
		WindowMinCell = NewMin;
		NextRefreshTime = Now + RefreshInterval;
		if (bMoved)
		{
			bNavComplete = false;
		}

		const FVector2D Origin(WindowMinCell.X * CellSize, WindowMinCell.Y * CellSize);
		bool bOnlyOnResource = false;
		bool bNavIncluded = false;
		const double T0 = FPlatformTime::Seconds();
		const bool bHasGrid = PC->ComputeBuildPlacementMask(Area, Initiator, Origin, Cells, CellSize, RuleMask,
			bOnlyOnResource, bNavIncluded);
		const double Ms = (FPlatformTime::Seconds() - T0) * 1000.0;
		++StatPasses;
		StatTotalMs += Ms;
		StatMaxMs = FMath::Max(StatMaxMs, Ms);
		// Remembered until the next pass: between passes this function runs on and must not show the
		// decal again with a stale mask (that was the flicker on extension areas).
		bNoGrid = !bHasGrid;
		if (bHasGrid)
		{
			bResourceOnly = bOnlyOnResource;
			bMaskHasNav = bNavIncluded;
			bCliffRule = !bOnlyOnResource && !bNavIncluded
				&& PC->GetBuildCliffRule(Area, CliffBoundsOffset, CliffReach, CliffObstacles);
			bMaskDirty = true;
		}
	}

	if (bNoGrid)
	{
		// No grid for this area (e.g. an extension without host) - the arrow still runs.
		HideGrid();
		return;
	}

	if (!bResourceOnly && !bMaskHasNav && !bNavComplete && ProbeNavigation(MouseGround.Z))
	{
		bMaskDirty = true;
	}

	if (bMaskDirty)
	{
		UploadMask();
		PlaceDecal(MouseGround.Z);
		bMaskDirty = false;
	}

	GridMID->SetVectorParameterValue(BuildPlacementPreview::CursorParam, FLinearColor(MouseGround.X, MouseGround.Y, MouseGround.Z, 0.f));

	if (!bGridShown)
	{
		GridDecal->SetActorHiddenInGame(false);
		bGridShown = true;
	}
}

bool UBuildPlacementPreviewComponent::ProbeNavigation(float GroundZ)
{
	UNavigationSystemV1* NavSys = FNavigationSystem::GetCurrent<UNavigationSystemV1>(GetWorld());
	if (!NavSys || !NavSys->GetDefaultNavDataInstance(FNavigationSystem::DontCreate))
	{
		// No navmesh on this machine: the drop test cannot be predicted, leave the cells as they are.
		bNavComplete = true;
		return false;
	}

	if (NavCache.Num() > BuildPlacementPreview::MaxNavCacheEntries)
	{
		NavCache.Reset();
	}

	const int32 Cells = TextureCells;
	int32 Budget = NavProbesPerTick;
	bool bAnyNew = false;
	bool bBudgetLeft = true;

	auto Probe = [&](int32 X, int32 Y)
	{
		if (X < 0 || Y < 0 || X >= Cells || Y >= Cells)
		{
			return;
		}
		const FIntPoint WorldCell(WindowMinCell.X + X, WindowMinCell.Y + Y);
		if (NavCache.Contains(WorldCell))
		{
			return;
		}
		if (Budget <= 0)
		{
			bBudgetLeft = false;
			return;
		}
		const FVector P((WorldCell.X + 0.5f) * CellSize, (WorldCell.Y + 0.5f) * CellSize, GroundZ);
		FNavLocation NavLoc;
		const FVector Extent(CellSize * 0.5f, CellSize * 0.5f, BuildPlacementPreview::NavProjectHeight);
		const bool bOnNav = NavSys->ProjectPointToNavigation(P, NavLoc, Extent);
		NavCache.Add(WorldCell, bOnNav ? 1 : 0);
		--Budget;
		++StatNavProbes;
		bAnyNew = true;
	};

	// Ring by ring from the centre: the cells near the cursor matter most.
	const int32 Half = Cells / 2;
	for (int32 Ring = 0; Ring <= Half && bBudgetLeft; ++Ring)
	{
		if (Ring == 0)
		{
			Probe(Half, Half);
			continue;
		}
		for (int32 I = -Ring; I <= Ring; ++I)
		{
			Probe(Half + I, Half - Ring);
			Probe(Half + I, Half + Ring);
		}
		for (int32 I = -Ring + 1; I <= Ring - 1; ++I)
		{
			Probe(Half - Ring, Half + I);
			Probe(Half + Ring, Half + I);
		}
	}

	if (bBudgetLeft)
	{
		// Every cell of the window is known now.
		bNavComplete = true;
	}
	return bAnyNew;
}

void UBuildPlacementPreviewComponent::UploadMask()
{
	if (!MaskTexture || RuleMask.Num() != TextureCells * TextureCells)
	{
		return;
	}

	const int32 Cells = TextureCells;
	const int32 Num = Cells * Cells;
	TArray<FColor> Pixels;
	Pixels.SetNumUninitialized(Num);

	// Player cliff rule (AExtendedControllerBase::IsTooCloseToBuildCliff on the cell lattice): a cell is blocked
	// when any cell inside footprint + clearance is known to be off the navmesh and no building / work area
	// explains that gap. Summed-area table over these "edge" cells, so the window costs O(cells).
	TArray<int32> EdgeSum;
	int32 CliffX0 = 0, CliffX1 = -1, CliffY0 = 0, CliffY1 = -1;
	const bool bApplyCliff = bCliffRule && !bResourceOnly && !bMaskHasNav;
	const int32 SumW = Cells + 1;
	if (bApplyCliff)
	{
		const FVector2D WindowMin(WindowMinCell.X * CellSize, WindowMinCell.Y * CellSize);
		const FBox2D WindowBox(WindowMin, WindowMin + FVector2D(Cells * CellSize));
		TArray<FBox2D, TInlineAllocator<32>> Near;
		for (const FBox2D& Box : CliffObstacles)
		{
			if (Box.Intersect(WindowBox))
			{
				Near.Add(Box);
			}
		}
		EdgeSum.SetNumZeroed(SumW * SumW);
		for (int32 Y = 0; Y < Cells; ++Y)
		{
			for (int32 X = 0; X < Cells; ++X)
			{
				int32 Edge = 0;
				const uint8* Nav = NavCache.Find(FIntPoint(WindowMinCell.X + X, WindowMinCell.Y + Y));
				if (Nav && *Nav == 0)
				{
					Edge = 1;
					const FVector2D P(WindowMin.X + (X + 0.5f) * CellSize, WindowMin.Y + (Y + 0.5f) * CellSize);
					for (const FBox2D& Box : Near)
					{
						if (Box.IsInside(P))
						{
							Edge = 0;
							break;
						}
					}
				}
				EdgeSum[(Y + 1) * SumW + X + 1] = Edge + EdgeSum[Y * SumW + X + 1] + EdgeSum[(Y + 1) * SumW + X] - EdgeSum[Y * SumW + X];
			}
		}
		// A cell stands for the actor at its centre; the tested lattice range relative to it is constant.
		CliffX0 = FMath::CeilToInt((CliffBoundsOffset.X - CliffReach.X) / CellSize);
		CliffX1 = FMath::FloorToInt((CliffBoundsOffset.X + CliffReach.X) / CellSize);
		CliffY0 = FMath::CeilToInt((CliffBoundsOffset.Y - CliffReach.Y) / CellSize);
		CliffY1 = FMath::FloorToInt((CliffBoundsOffset.Y + CliffReach.Y) / CellSize);
	}
	auto NearCliff = [&](int32 X, int32 Y)
	{
		const int32 Ax = FMath::Clamp(X + CliffX0, 0, Cells), Bx = FMath::Clamp(X + CliffX1 + 1, 0, Cells);
		const int32 Ay = FMath::Clamp(Y + CliffY0, 0, Cells), By = FMath::Clamp(Y + CliffY1 + 1, 0, Cells);
		if (Bx <= Ax || By <= Ay)
		{
			return false;
		}
		return EdgeSum[By * SumW + Bx] - EdgeSum[Ay * SumW + Bx] - EdgeSum[By * SumW + Ax] + EdgeSum[Ay * SumW + Ax] > 0;
	};

	for (int32 Y = 0; Y < Cells; ++Y)
	{
		for (int32 X = 0; X < Cells; ++X)
		{
			const int32 Index = Y * Cells + X;
			bool bFree = RuleMask[Index] != 0;
			if (bFree && !bResourceOnly && !bMaskHasNav)
			{
				// Not probed yet counts as free until the probe says otherwise.
				if (const uint8* Nav = NavCache.Find(FIntPoint(WindowMinCell.X + X, WindowMinCell.Y + Y)))
				{
					bFree = *Nav != 0;
				}
				if (bFree && bApplyCliff && NearCliff(X, Y))
				{
					bFree = false;
				}
			}
			// R = blocked, G = free, B = dimmed (resource-bound areas: everything but the places is
			// blocked, a full-strength red sheet would drown the few green spots).
			Pixels[Index] = bFree ? FColor(0, 255, 0, 255) : FColor(255, 0, bResourceOnly ? 255 : 0, 255);
		}
	}

	if (Pixels == LastPixels)
	{
		return;
	}
	LastPixels = Pixels;

	uint8* Data = static_cast<uint8*>(FMemory::Malloc(Num * sizeof(FColor)));
	FMemory::Memcpy(Data, Pixels.GetData(), Num * sizeof(FColor));

	++StatUploads;
	FUpdateTextureRegion2D* Region = new FUpdateTextureRegion2D(0, 0, 0, 0, Cells, Cells);
	MaskTexture->UpdateTextureRegions(0, 1, Region, Cells * sizeof(FColor), sizeof(FColor), Data,
		[](uint8* SrcData, const FUpdateTextureRegion2D* Regions)
		{
			FMemory::Free(SrcData);
			delete Regions;
		});
}

void UBuildPlacementPreviewComponent::PlaceDecal(float GroundZ)
{
	if (!IsValid(GridDecal) || !GridMID)
	{
		return;
	}
	const float GridSize = CellSize * TextureCells;
	const FVector2D Origin(WindowMinCell.X * CellSize, WindowMinCell.Y * CellSize);
	GridMID->SetVectorParameterValue(BuildPlacementPreview::GridOriginParam, FLinearColor(Origin.X, Origin.Y, 0.f, 0.f));

	GridDecal->SetActorLocation(FVector(Origin.X + GridSize * 0.5f, Origin.Y + GridSize * 0.5f, GroundZ));
	if (UDecalComponent* Decal = GridDecal->GetDecal())
	{
		// X = projection axis (pointing down after the -90 pitch), Y/Z = the square on the ground.
		const FVector Wanted(DecalDepth, GridSize * 0.5f, GridSize * 0.5f);
		if (!Decal->DecalSize.Equals(Wanted))
		{
			Decal->DecalSize = Wanted;
			Decal->MarkRenderStateDirty();
		}
	}
}
