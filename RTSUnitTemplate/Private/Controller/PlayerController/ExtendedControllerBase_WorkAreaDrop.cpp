// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AExtendedControllerBase: placement masks, cliff rule, dropping/destroying work areas (split from ExtendedControllerBase.cpp, 22.12.2026 - no logic change).

#include "Controller/PlayerController/ExtendedControllerBase.h"
#include "Core/RTSLog.h"
#include "HAL/IConsoleManager.h"
#include "LandscapeProxy.h"
#include "System/RTSBeaconSubsystem.h"
#include "Controller/PlayerController/CameraControllerBase.h" // LUX-ANPASSUNG (16.08.2026): for the direct-control exception in FMassStopWhileAimingTag
#include "EngineUtils.h"
#include "GameplayTagsManager.h"
#include "Landscape.h"
#include "Core/RTSGround.h"
#include "MassSignalSubsystem.h"
#include "Characters/Camera/ExtendedCameraBase.h"
#include "AI/RLAgent.h"
#include "Characters/Unit/BuildingBase.h"
#include "Actors/EnergyWall.h"
#include "Actors/WorkArea.h"
#include "Actors/AbilityIndicator.h"
#include "Kismet/KismetSystemLibrary.h"
#include "GameModes/ResourceGameMode.h"
#include "Mass/Signals/MySignals.h"
#include "Mass/MassActorBindingComponent.h"
#include "Hud/HUDBase.h"
#include "GameModes/RTSGameModeBase.h"
#include "Characters/Unit/UnitBase.h"
#include "Characters/Unit/GASUnit.h"
#include "AbilitySystemComponent.h"
#include "GameplayAbilitySpec.h"
#include "GAS/GameplayAbilityBase.h"
#include "Components/PrimitiveComponent.h"
#include "Components/ChildActorComponent.h"
#include "Components/CapsuleComponent.h"
#include "Components/BoxComponent.h"
#include "NavigationSystem.h"
#include "NavigationData.h"   // FPathFindingQuery / IsPartial - only for the build-site diagnostics
#include "NavMesh/RecastNavMesh.h"
#include "NavAreas/NavArea_Default.h"
#include "Engine/EngineTypes.h"
#include "Kismet/GameplayStatics.h"
#include "Net/UnrealNetwork.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "GameFramework/PlayerState.h"
#include "Mass/UnitMassTag.h"
#include "MassEntitySubsystem.h"
#include "Mass/Abilities/CastingFallBackProcessor.h"
#include "MassCommandBuffer.h"
#include "MassCommonFragments.h"
#include "MassNavigationFragments.h"
#include "MassReplicationFragments.h"
#include "MassMovementFragments.h"
#include "MassActorSubsystem.h"
#include "Mass/MassUnitVisualFragments.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Actors/AIExpansionSite.h"
#include "System/UnitVisualManager.h"
#include "Core/UnitData.h"
#include "Components/BuildPlacementPreviewComponent.h"
#include "Core/RTSUnitUtils.h"
#include "Core/RTSUnitGeometry.h"
#include "ExtendedControllerPlacementHelpers.h"
using namespace RTSUnitUtils;
using namespace ExtendedControllerPlacement;


// THE LAST GATE before placing (12.11.2026, user report "in exceptional cases a build area could be placed on
// resources or other buildings"). The rules in DropWorkAreaForUnit do not cover each other: a snapped drop
// tolerates ANY overlap in EvaluatePlacement, the initial check measures only 35 % of the range when snapped,
// extensions don't go through EvaluatePlacement at all (resource places unchecked), and the correction search
// pushes the area up to 1000 away and rates it via the engine's overlap list. Here only geometry counts, the
// same for all paths: if the footprint is clearly inside a living building, another construction site or a
// resource place, nothing is placed. Edge contact (snap) stays allowed.
static const AActor* FindPlacementIntruder(UWorld* World, AWorkArea* Area, const ABuildingBase* Host, float Tolerance)
{
	FVector Center, Mass;
	if (!World || !Area || !GetActorBoundsForSnap(Area, Center, Mass))
	{
		return nullptr;
	}
	auto Stuck = [&](AActor* Other) -> bool
	{
		FVector OtherMidpoint, OtherBodyMass;
		if (!GetActorBoundsForSnap(Other, OtherMidpoint, OtherBodyMass))
		{
			return false;
		}
		const float X = (Mass.X + OtherBodyMass.X) - FMath::Abs(Center.X - OtherMidpoint.X);
		const float Y = (Mass.Y + OtherBodyMass.Y) - FMath::Abs(Center.Y - OtherMidpoint.Y);
		// The bounding boxes of rotated buildings are larger than the footprint - merely grazing their edge does
		// not mean being inside. It has to be at least a quarter of the smaller width.
		const float Smaller = FMath::Min(FMath::Min(Mass.X, Mass.Y), FMath::Min(OtherBodyMass.X, OtherBodyMass.Y));
		return FMath::Min(X, Y) > FMath::Max(Tolerance, 0.5f * Smaller);
	};
	for (TActorIterator<ABuildingBase> It(World); It; ++It)
	{
		ABuildingBase* Other = *It;
		if (!IsValid(Other) || IsDeadForPlacement(Other) || (Host && (Other == Host || Other == Host->Origin)))
		{
			continue;
		}
		if (Stuck(Other))
		{
			return Other;
		}
	}
	for (TActorIterator<AWorkArea> It(World); It; ++It)
	{
		AWorkArea* Other = *It;
		if (!IsValid(Other) || Other == Area || (Other->Type != WorkAreaData::BuildArea && !IsResourcePlace(Other)))
		{
			continue;
		}
		if (Stuck(Other))
		{
			return Other;
		}
	}
	return nullptr;
}

bool AExtendedControllerBase::GetBuildCliffRule(const AWorkArea* DraggedWorkArea, FVector2D& OutBoundsOffset,
	FVector2D& OutReach, TArray<FBox2D>& OutObstacles) const
{
	OutObstacles.Reset();
	AWorkArea* Dragged = const_cast<AWorkArea*>(DraggedWorkArea);
	UWorld* World = GetWorld();
	if (!Dragged || !World || PlayerCliffClearance <= 0.f || BuildCliffCellSize <= 0.f
		|| Dragged->IsExtensionArea || Dragged->bPlaceOnResource)
	{
		return false;
	}

	FVector DragC, DragE;
	if (!GetActorBoundsForSnap(Dragged, DragC, DragE))
	{
		DragC = Dragged->GetActorLocation();
		DragE = FVector(100.f);
	}
	OutBoundsOffset = FVector2D(DragC.X - Dragged->GetActorLocation().X, DragC.Y - Dragged->GetActorLocation().Y);
	OutReach = FVector2D(DragE.X + PlayerCliffClearance, DragE.Y + PlayerCliffClearance);

	// Buildings and work areas cut their own holes into the navmesh; building next to them stays allowed.
	auto AddObstacle = [&](AActor* Other)
	{
		FVector OC, OE;
		if (!GetActorBoundsForSnap(Other, OC, OE))
		{
			return;
		}
		const FVector2D Half(OE.X + BuildCliffObstacleMargin, OE.Y + BuildCliffObstacleMargin);
		OutObstacles.Add(FBox2D(FVector2D(OC.X, OC.Y) - Half, FVector2D(OC.X, OC.Y) + Half));
	};
	for (TActorIterator<ABuildingBase> It(World); It; ++It)
	{
		if (IsValid(*It))
		{
			AddObstacle(*It);
		}
	}
	for (TActorIterator<AWorkArea> It(World); It; ++It)
	{
		if (IsValid(*It) && *It != Dragged)
		{
			AddObstacle(*It);
		}
	}
	return true;
}

bool AExtendedControllerBase::IsTooCloseToBuildCliff(const AWorkArea* DraggedWorkArea) const
{
	FVector2D Offset, Reach;
	TArray<FBox2D> Obstacles;
	if (!GetBuildCliffRule(DraggedWorkArea, Offset, Reach, Obstacles))
	{
		return false;
	}
	UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(GetWorld());
	if (!NavSys)
	{
		return false;
	}

	// Same lattice and the same probe as the placement grid (UBuildPlacementPreviewComponent::ProbeNavigation):
	// every lattice point whose centre lies in footprint + clearance must be on the navmesh.
	const float S = BuildCliffCellSize;
	const FVector Loc = DraggedWorkArea->GetActorLocation();
	const FVector2D C(Loc.X + Offset.X, Loc.Y + Offset.Y);
	const int32 X0 = FMath::CeilToInt((C.X - Reach.X) / S - 0.5f);
	const int32 X1 = FMath::FloorToInt((C.X + Reach.X) / S - 0.5f);
	const int32 Y0 = FMath::CeilToInt((C.Y - Reach.Y) / S - 0.5f);
	const int32 Y1 = FMath::FloorToInt((C.Y + Reach.Y) / S - 0.5f);
	const FVector Extent(S * 0.5f, S * 0.5f, 1000.f);

	for (int32 Y = Y0; Y <= Y1; ++Y)
	{
		for (int32 X = X0; X <= X1; ++X)
		{
			const FVector2D P((X + 0.5f) * S, (Y + 0.5f) * S);
			bool bObstacle = false;
			for (const FBox2D& Box : Obstacles)
			{
				if (Box.IsInside(P))
				{
					bObstacle = true;
					break;
				}
			}
			if (bObstacle)
			{
				continue;
			}
			FNavLocation NavLoc;
			if (!NavSys->ProjectPointToNavigation(FVector(P.X, P.Y, Loc.Z), NavLoc, Extent))
			{
				return true;
			}
		}
	}
	return false;
}

bool AExtendedControllerBase::ComputeBuildPlacementMask(const AWorkArea* InDragged, const AUnitBase* Initiator,
	const FVector2D& GridOrigin, int32 Cells, float CellSize, TArray<uint8>& OutMask, bool& bOutResourceOnly,
	bool& bOutNavIncluded) const
{
	// Read-only mirror of the rules in DropWorkAreaForUnit for a HUMAN drop (the player cliff margin is applied by
	// UBuildPlacementPreviewComponent::UploadMask from its nav cache; the slope/cliff tests there are
	// agent-only). Obstacles are stamped into the mask instead of testing every cell against every actor:
	// cost = obstacles x cells they cover. Keep this in step with DropWorkAreaForUnit / EvaluatePlacement.
	bOutResourceOnly = false;
	bOutNavIncluded = false;
	AWorkArea* Dragged = const_cast<AWorkArea*>(InDragged);
	UWorld* World = GetWorld();
	if (!Dragged || !World || Cells <= 0 || CellSize <= 0.f)
	{
		return false;
	}

	const int32 Num = Cells * Cells;
	OutMask.SetNumUninitialized(Num);

	// Fog: only what the local player sees or has seen (IsVisibleEnemy keeps buildings once seen).
	const int32 LocalTeam = SelectableTeamId;
	auto IsKnownBuilding = [LocalTeam](const ABuildingBase* B)
	{
		return !B->EnableFog || B->IsMyTeam || B->IsVisibleEnemy || B->TeamId == LocalTeam;
	};
	auto IsKnownArea = [LocalTeam](const AWorkArea* A)
	{
		if (A->TeamId == LocalTeam || A->IsNoBuildZone || A->IsResourcePlace())
		{
			return true;
		}
		return A->Mesh && !A->Mesh->bHiddenInGame;
	};

	if (Dragged->IsExtensionArea)
	{
		return ComputeExtensionPlacementMask(Dragged, Initiator, GridOrigin, Cells, CellSize, OutMask, bOutNavIncluded);
	}

	// Cell (X, Y) has its centre at GridOrigin + (X + 0.5, Y + 0.5) * CellSize.
	auto CellRange = [&](float Min, float Max, float Orig, int32& OutA, int32& OutB)
	{
		OutA = FMath::Max(0, FMath::CeilToInt((Min - Orig) / CellSize - 0.5f));
		OutB = FMath::Min(Cells - 1, FMath::FloorToInt((Max - Orig) / CellSize - 0.5f));
	};
	auto StampBox = [&](const FVector2D& Centre, const FVector2D& Half, uint8 Value)
	{
		if (Half.X <= 0.f || Half.Y <= 0.f) return;
		int32 X0, X1, Y0, Y1;
		CellRange(Centre.X - Half.X, Centre.X + Half.X, GridOrigin.X, X0, X1);
		CellRange(Centre.Y - Half.Y, Centre.Y + Half.Y, GridOrigin.Y, Y0, Y1);
		if (X1 < X0) return;
		for (int32 Y = Y0; Y <= Y1; ++Y)
		{
			FMemory::Memset(OutMask.GetData() + Y * Cells + X0, Value, X1 - X0 + 1);
		}
	};
	auto StampCircle = [&](const FVector2D& Centre, float Radius, uint8 Value)
	{
		if (Radius <= 0.f) return;
		int32 X0, X1, Y0, Y1;
		CellRange(Centre.X - Radius, Centre.X + Radius, GridOrigin.X, X0, X1);
		CellRange(Centre.Y - Radius, Centre.Y + Radius, GridOrigin.Y, Y0, Y1);
		const float RadiusSq = Radius * Radius;
		for (int32 Y = Y0; Y <= Y1; ++Y)
		{
			const float DY = GridOrigin.Y + (Y + 0.5f) * CellSize - Centre.Y;
			for (int32 X = X0; X <= X1; ++X)
			{
				const float DX = GridOrigin.X + (X + 0.5f) * CellSize - Centre.X;
				if (DX * DX + DY * DY < RadiusSq)
				{
					OutMask[Y * Cells + X] = Value;
				}
			}
		}
	};

	// Resource-bound areas: only free places of the required type are green, nothing else applies
	// (DropWorkAreaForUnit puts the area on the place and skips the spacing rules).
	if (Dragged->bPlaceOnResource)
	{
		bOutResourceOnly = true;
		FMemory::Memset(OutMask.GetData(), 0, Num);
		FVector PlaceC, PlaceE;
		const float PlaceRadius = GetActorBoundsForSnap(Dragged, PlaceC, PlaceE)
			? FMath::Max(150.f, FMath::Max(PlaceE.X, PlaceE.Y)) : 150.f;
		for (TActorIterator<AWorkArea> It(World); It; ++It)
		{
			AWorkArea* Place = *It;
			if (!IsValid(Place) || !Place->IsResourcePlace() || ConvertToResourceType(Place->Type) != Dragged->RequiredResourceType
				|| Place->AvailableResourceAmount <= 0.f)
			{
				continue;
			}
			const bool bOccupiedByOther = Place->IsOccupiedByBuilding()
				&& !(Place->OccupyingBuildArea == Dragged && !IsValid(Place->OccupyingBuilding));
			if (!bOccupiedByOther)
			{
				StampCircle(FVector2D(Place->GetActorLocation()), PlaceRadius, 1);
			}
		}
		return true;
	}

	FMemory::Memset(OutMask.GetData(), 1, Num);

	FVector DragC, DragE;
	if (!GetActorBoundsForSnap(Dragged, DragC, DragE))
	{
		DragC = Dragged->GetActorLocation();
		DragE = FVector(100.f);
	}
	const float DragR = FMath::Max(DragE.X, DragE.Y);
	// The rules measure from the bounds centre, a cell stands for the actor location.
	const FVector2D BoundsOffset(DragC.X - Dragged->GetActorLocation().X, DragC.Y - Dragged->GetActorLocation().Y);
	const FVector2D Window0 = GridOrigin;
	const FVector2D Window1 = GridOrigin + FVector2D(Cells * CellSize);
	auto NearWindow = [&](const FVector& C, float Reach)
	{
		return C.X + Reach >= Window0.X && C.X - Reach <= Window1.X && C.Y + Reach >= Window0.Y && C.Y - Reach <= Window1.Y;
	};

	// Would GetOverlappingActors report Other against the dragged area at all (EvaluatePlacement)?
	const UPrimitiveComponent* DragPrim = Dragged->Mesh;
	auto CanOverlap = [DragPrim](AActor* Other)
	{
		if (!DragPrim)
		{
			return true;
		}
		for (UActorComponent* Comp : Other->GetComponents())
		{
			const UPrimitiveComponent* Prim = Cast<UPrimitiveComponent>(Comp);
			if (!Prim || !Prim->GetGenerateOverlapEvents() || !Prim->IsQueryCollisionEnabled())
			{
				continue;
			}
			if (Prim->GetCollisionResponseToChannel(DragPrim->GetCollisionObjectType()) == ECR_Ignore
				|| DragPrim->GetCollisionResponseToChannel(Prim->GetCollisionObjectType()) == ECR_Ignore)
			{
				continue;
			}
			return true;
		}
		return false;
	};

	// Footprints may not interpenetrate by more than PlacementOverlapTolerance on both axes
	// (RestBlocker in DropWorkAreaForUnit, overlap test in EvaluatePlacement).
	auto StampFootprint = [&](AActor* Other, float Tolerance)
	{
		FVector OC, OE;
		if (!GetActorBoundsForSnap(Other, OC, OE)) return;
		const FVector2D Half(DragE.X + OE.X - Tolerance, DragE.Y + OE.Y - Tolerance);
		if (!NearWindow(OC, FMath::Max(Half.X, Half.Y))) return;
		StampBox(FVector2D(OC.X, OC.Y) - BoundsOffset, Half, 0);
	};
	// Centre distance rules (resource spacing, converter/stock spacing).
	auto StampSpacing = [&](AActor* Other, bool bResource, bool bStock)
	{
		FVector OC, OE;
		if (!GetActorBoundsForSnap(Other, OC, OE)) return;
		const float OtherR = FMath::Max(OE.X, OE.Y);
		float Required = 0.f;
		if (bResource) Required = FMath::Max(Required, ResourceSpacing(Dragged, Other, DragR, OtherR));
		if (bStock) Required = FMath::Max(Required, ConverterStockSpacing(Dragged, Other, DragR, OtherR));
		Required -= PlacementSpacingTolerance;
		if (Required <= 0.f || !NearWindow(OC, Required)) return;
		StampCircle(FVector2D(OC.X, OC.Y) - BoundsOffset, Required, 0);
	};

	const bool bResourceRule = Dragged->DenyPlacementCloseToResources;
	const bool bStockRule = (Dragged->ConverterStockGap > 0.f || Dragged->StockCollectorGap > 0.f)
		&& PlacementBaseType(Dragged) != EBaseType::None;

	for (TActorIterator<ABuildingBase> It(World); It; ++It)
	{
		ABuildingBase* Building = *It;
		if (!IsValid(Building) || !IsKnownBuilding(Building))
		{
			continue;
		}
		if (!IsDeadForPlacement(Building))
		{
			StampFootprint(Building, PlacementOverlapTolerance);
		}
		if (bStockRule)
		{
			StampSpacing(Building, false, true);
		}
	}

	for (TActorIterator<AWorkArea> It(World); It; ++It)
	{
		AWorkArea* Other = *It;
		if (!IsValid(Other) || Other == Dragged || !IsKnownArea(Other))
		{
			continue;
		}
		if (Other->IsNoBuildZone)
		{
			// No-Build zones are strict: touching the edge already counts.
			FVector OC, OE;
			if (GetActorBoundsForSnap(Other, OC, OE))
			{
				StampBox(FVector2D(OC.X, OC.Y) - BoundsOffset, FVector2D(DragE.X + OE.X, DragE.Y + OE.Y), 0);
			}
			continue;
		}
		if (Other->Type == WorkAreaData::BuildArea || CanOverlap(Other))
		{
			StampFootprint(Other, PlacementOverlapTolerance);
		}
		const bool bIsResource = IsResourcePlace(Other);
		if ((bResourceRule && bIsResource) || bStockRule)
		{
			StampSpacing(Other, bResourceRule && bIsResource, bStockRule);
		}
	}

	if (Dragged->NeedsBeacon)
	{
		if (const URTSBeaconSubsystem* Beacons = World->GetSubsystem<URTSBeaconSubsystem>())
		{
			for (int32 Y = 0; Y < Cells; ++Y)
			{
				for (int32 X = 0; X < Cells; ++X)
				{
					uint8& Cell = OutMask[Y * Cells + X];
					if (Cell && !Beacons->IsLocationInBeaconRange(FVector(GridOrigin.X + (X + 0.5f) * CellSize,
						GridOrigin.Y + (Y + 0.5f) * CellSize, 0.f)))
					{
						Cell = 0;
					}
				}
			}
		}
		else
		{
			FMemory::Memset(OutMask.GetData(), 0, Num);
		}
	}

	return true;
}

bool AExtendedControllerBase::ComputeExtensionPlacementMask(AWorkArea* Dragged, const AUnitBase* Initiator,
	const FVector2D& GridOrigin, int32 Cells, float CellSize, TArray<uint8>& OutMask, bool& bOutNavIncluded) const
{
	// The host the extension snaps to - the same resolution as MoveWorkArea_Local.
	ABuildingBase* Host = Cast<ABuildingBase>(const_cast<AUnitBase*>(Initiator));
	if (!Host)
	{
		if (const AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(Initiator))
		{
			Host = Worker->Base;
		}
	}
	UWorld* World = GetWorld();
	if (!IsValid(Host) || !World)
	{
		return false;
	}
	bOutNavIncluded = true;

	const int32 LocalTeam = SelectableTeamId;
	auto IsKnownBuilding = [LocalTeam](const ABuildingBase* B)
	{
		return !B->EnableFog || B->IsMyTeam || B->IsVisibleEnemy || B->TeamId == LocalTeam;
	};

	// Everything per host and per pass is fetched once; per spot only arithmetic, one trace and one nav query.
	const FVector HostLoc = Host->GetMassActorLocation();
	FVector HostC, HostE;
	if (!GetActorBoundsForSnap(Host, HostC, HostE))
	{
		HostE = FVector(100.f);
	}
	float AbsX = Host->ExtensionOffset.X + HostE.X;
	float AbsY = Host->ExtensionOffset.Y + HostE.Y;
	float HostSideDist[4];
	const bool bHostSides = Host->bExtensionAutoDistance && Host->GetExtensionSideDistances(Dragged->GetClass(), HostSideDist);
	if (bHostSides)
	{
		AbsX = FMath::Max(HostSideDist[0], HostSideDist[1]);
		AbsY = FMath::Max(HostSideDist[2], HostSideDist[3]);
	}
	FVector DragC, DragE;
	if (!GetActorBoundsForSnap(Dragged, DragC, DragE))
	{
		DragE = FVector(100.f);
	}
	// Farthest any snapped spot can be from the host, plus the footprint - obstacles beyond do not matter.
	const float Reach = FVector2D(AbsX, AbsY).Size() + FMath::Max(DragE.X, DragE.Y) + 600.f;
	auto NearHost = [&](const FVector& C, float R)
	{
		return FVector2D::DistSquared(FVector2D(C.X, C.Y), FVector2D(HostLoc.X, HostLoc.Y)) <= FMath::Square(Reach + R);
	};

	// Ground under the host, measured like DropWorkAreaForUnit (corpses are not ground).
	FCollisionQueryParams TraceParams(SCENE_QUERY_STAT(BuildPreviewExtensionGround), false);
	TraceParams.AddIgnoredActor(Host);
	TraceParams.AddIgnoredActor(Dragged);
	for (TActorIterator<ABuildingBase> ItDead(World); ItDead; ++ItDead)
	{
		if (IsDeadForPlacement(*ItDead)) TraceParams.AddIgnoredActor(*ItDead);
	}
	auto GroundZAt = [&](const FVector& At, float Fallback)
	{
		FHitResult Hit;
		if (World->LineTraceSingleByChannel(Hit, At + FVector(0.f, 0.f, 1000.f), At - FVector(0.f, 0.f, 2000.f),
			ECC_WorldStatic, TraceParams))
		{
			return (float)Hit.Location.Z;
		}
		return Fallback;
	};
	const float HostGroundZ = GroundZAt(HostLoc, HostLoc.Z);
	const float ZThreshold = GetEffectiveExtensionGroundZThreshold(Host);
	const float CurrentYaw = Dragged->GetActorRotation().Yaw;
	const FVector2D BoundsOffset(DragC.X - Dragged->GetActorLocation().X, DragC.Y - Dragged->GetActorLocation().Y);

	UNavigationSystemV1* NavSys = FNavigationSystem::GetCurrent<UNavigationSystemV1>(World);
	const bool bHaveNav = NavSys && NavSys->GetDefaultNavDataInstance(FNavigationSystem::DontCreate);
	const FVector NavExtent(CellSize * 0.5f, CellSize * 0.5f, 1000.f);

	// Footprints for the FindPlacementIntruder test (host and its origin excluded, fog respected).
	struct FFootprint { FVector2D C; FVector2D E; };
	TArray<FFootprint> Footprints;
	for (TActorIterator<ABuildingBase> It(World); It; ++It)
	{
		ABuildingBase* Other = *It;
		if (!IsValid(Other) || IsDeadForPlacement(Other) || Other == Host || Other == Host->Origin || !IsKnownBuilding(Other))
		{
			continue;
		}
		FVector OC, OE;
		if (GetActorBoundsForSnap(Other, OC, OE) && NearHost(OC, FMath::Max(OE.X, OE.Y)))
		{
			Footprints.Add({ FVector2D(OC.X, OC.Y), FVector2D(OE.X, OE.Y) });
		}
	}
	for (TActorIterator<AWorkArea> It(World); It; ++It)
	{
		AWorkArea* Other = *It;
		if (!IsValid(Other) || Other == Dragged || (Other->Type != WorkAreaData::BuildArea && !IsResourcePlace(Other)))
		{
			continue;
		}
		if (Other->TeamId != LocalTeam && !IsResourcePlace(Other) && !(Other->Mesh && !Other->Mesh->bHiddenInGame))
		{
			continue;
		}
		FVector OC, OE;
		if (GetActorBoundsForSnap(Other, OC, OE) && NearHost(OC, FMath::Max(OE.X, OE.Y)))
		{
			Footprints.Add({ FVector2D(OC.X, OC.Y), FVector2D(OE.X, OE.Y) });
		}
	}
	auto Intrudes = [&](const FVector2D& Centre, const FVector2D& Half) -> bool
	{
		for (const FFootprint& F : Footprints)
		{
			const float X = (Half.X + F.E.X) - FMath::Abs(Centre.X - F.C.X);
			const float Y = (Half.Y + F.E.Y) - FMath::Abs(Centre.Y - F.C.Y);
			const float Smaller = FMath::Min(FMath::Min(Half.X, Half.Y), FMath::Min(F.E.X, F.E.Y));
			if (FMath::Min(X, Y) > FMath::Max(PlacementOverlapTolerance, 0.5f * Smaller))
			{
				return true;
			}
		}
		return false;
	};

	// Wall towers: the wall from the host to the spot may not run through a building (FindBlockerAlongWallSpan).
	TArray<WallSpan::FObstacle> WallObstacles;
	const float WallLimit = FMath::Max(0.f, WallPathHalfWidth + WallSpanClearance);
	if (Host->ExtensionMovementAllowed)
	{
		TArray<AActor*> SpanIgnore;
		SpanIgnore.Add(Dragged);
		SpanIgnore.Add(Host);
		WallSpan::Collect(World, SpanIgnore, Host->GetClass(), WallObstacles);
		WallObstacles.RemoveAllSwap([&](const WallSpan::FObstacle& O)
		{
			return !O.Shapes.bValid || !NearHost(O.Shapes.BroadStart, O.Shapes.BroadRadius);
		});
	}

	// A cell stands for the cursor. Every cursor cell maps to a snapped spot; the snap methods only reach a
	// few rays around the host, so the spots repeat - evaluate each spot cell once per pass.
	TMap<FIntPoint, uint8> SpotVerdict;
	const FVector2D WallStart(HostLoc.X, HostLoc.Y);
	for (int32 Y = 0; Y < Cells; ++Y)
	{
		for (int32 X = 0; X < Cells; ++X)
		{
			const FVector Cursor(GridOrigin.X + (X + 0.5f) * CellSize, GridOrigin.Y + (Y + 0.5f) * CellSize, HostGroundZ);
			FVector Spot;
			FRotator SpotRot;
			ComputeSnappedExtension(Host, HostLoc, AbsX, AbsY, Cursor, Spot, SpotRot, bHostSides ? HostSideDist : nullptr);
			const FIntPoint SpotCell(FMath::FloorToInt(Spot.X / CellSize), FMath::FloorToInt(Spot.Y / CellSize));
			if (const uint8* Known = SpotVerdict.Find(SpotCell))
			{
				OutMask[Y * Cells + X] = *Known;
				continue;
			}

			bool bFree = true;
			FVector Ground(Spot.X, Spot.Y, HostGroundZ);
			if (bHaveNav)
			{
				FNavLocation NavLoc;
				bFree = NavSys->ProjectPointToNavigation(Ground, NavLoc, NavExtent);
				if (bFree)
				{
					Ground.Z = NavLoc.Location.Z;
				}
			}
			if (bFree)
			{
				Ground.Z = GroundZAt(Ground, Ground.Z);
				bFree = FMath::Abs(HostGroundZ - Ground.Z) <= ZThreshold;
			}
			if (bFree)
			{
				const float YawDelta = FMath::Abs(FRotator::NormalizeAxis(SpotRot.Yaw - CurrentYaw));
				const bool bSwap = YawDelta > 45.f && YawDelta < 135.f;
				const FVector2D Half = bSwap ? FVector2D(DragE.Y, DragE.X) : FVector2D(DragE.X, DragE.Y);
				const FVector2D Off = bSwap ? FVector2D(BoundsOffset.Y, BoundsOffset.X) : BoundsOffset;
				bFree = !Intrudes(FVector2D(Spot.X, Spot.Y) + Off, Half);
			}
			if (bFree)
			{
				const FVector2D WallEnd(Ground.X, Ground.Y);
				for (const WallSpan::FObstacle& O : WallObstacles)
				{
					if (WallSpan::Hits(O.Shapes, WallStart, WallEnd, WallLimit))
					{
						bFree = false;
						break;
					}
				}
			}
			const uint8 Verdict = bFree ? 1 : 0;
			SpotVerdict.Add(SpotCell, Verdict);
			OutMask[Y * Cells + X] = Verdict;
		}
	}
	return true;
}

bool AExtendedControllerBase::DropWorkAreaForUnit(AUnitBase* UnitBase, bool bWorkAreaIsSnapped, USoundBase* InDropWorkAreaFailedSound)
{
	if (!UnitBase)
	{
		return false;
	}

	AWorkArea* DraggedWorkArea = UnitBase->CurrentDraggedWorkArea;

	if (!DraggedWorkArea)
	{
		return false;
	}

	// Back to the original material at the latest when dropping. The highlight is a
	// rejection signal WHILE dragging; it runs on a timer (HighlightDuration)
	// and without this it would still be shown after the drop - with a longer display time
	// that is exactly what gets noticed.
	DraggedWorkArea->RevertMaterial();

	if (DraggedWorkArea->PlannedBuilding == true)
	{
		return false;
	}

	if (DraggedWorkArea && DraggedWorkArea->PlannedBuilding == false)
	{
		// Project placement rules (AWorkArea::IsPlacementAllowed, default true = no effect). A "no"
		// is rejected exactly like the built-in rules further down.
		FText PlacementDeniedReason;
		if (!DraggedWorkArea->IsPlacementAllowed(PlacementDeniedReason))
		{
			return RejectWorkAreaDrop(UnitBase, DraggedWorkArea, InDropWorkAreaFailedSound);
		}

		const bool bIsExtensionArea = DraggedWorkArea->IsExtensionArea;

		// Defense areas belong at the FRONT of the base. The AI drops buildings under its camera, and the
		// camera sits back with the workers - measured, ThresherRoot/VenomCyst ended up ~2300 units
		// BEHIND the base centre while the rest of the base reached ~930 forward. Push them toward the
		// nearest ENEMY BASE (not AverageEnemyPosition: that unit centroid points into the middle when
		// enemies stand on two sides). Runs BEFORE the overlap guard so the pushed spot is the one checked.
		// Logged BEFORE the branch: the first attempt logged only inside the success path, so when the
		// push never happened there was no way to tell WHICH condition rejected it.
		// Fires on EVERY drop. Normally set to Verbose so that no game gets spammed -
		// temporarily raised to Warning for the ongoing measurement "AI builds in the middle of the map"
		// (29.09.2026), because the push is one of the three suspects. Back to Verbose afterwards.
		PushDefenseAreaTowardEnemy(UnitBase, DraggedWorkArea);


		// WALL CONNECTION FIRST (01.10.2026). A snapped area by design lies exactly on the
		// target tower - the overlap lock right below therefore treated the target tower as an
		// obstacle, pushed the area away or discarded it, and TryConnectEnergyWall then no
		// longer found a tower. Result: the snap "never worked".
		if (bIsExtensionArea && TryConnectEnergyWall(UnitBase, DraggedWorkArea, bWorkAreaIsSnapped))
		{
			return true;
		}

		// An area that must stand ON a resource place (CollectOnlyWithoutWorker). The client snapped the
		// ghost already; the server decides again from where the ghost was dropped - for the AI, which
		// drops wherever its camera is, this is the snap. Then none of the spacing rules below apply:
		// they all treat the resource underneath as an obstacle.
		const bool bResourceArea = !bIsExtensionArea && DraggedWorkArea->bPlaceOnResource;
		if (bResourceArea)
		{
			if (const TOptional<bool> Result = DropOnResourcePlace(UnitBase, DraggedWorkArea, InDropWorkAreaFailedSound))
			{
				return Result.GetValue();
			}
		}
		// A work area must NEVER come down on top of an existing building or another work area - not on
		// one's own team's, and least of all on an enemy's. Extension areas used to skip the whole rule
		// set below, which is how Singularian extensions ended up sitting on Xeno BroodHives; base areas
		// had no such check at all, which is how a Xeno BroodHive area landed on a Singularian DataCenter.
		// The single legitimate exception is an extension overlapping the building it attaches to.
		if (!bResourceArea)
		{
			if (const TOptional<bool> Result = CheckDropAgainstBuildings(UnitBase, DraggedWorkArea, bIsExtensionArea, bWorkAreaIsSnapped))
			{
				return Result.GetValue();
			}
		}

		// 1. Ensure grounded and resolve distances (move if colliding or too close to resources)
		if (bResourceArea)
		{
			// Checked and placed above: it stands on its resource place, which every rule below
			// would count as an obstacle.
		}
		else if (!bIsExtensionArea)
		{
			if (const TOptional<bool> Result = PlaceStandardWorkArea(UnitBase, DraggedWorkArea, bIsExtensionArea, bWorkAreaIsSnapped, InDropWorkAreaFailedSound))
			{
				return Result.GetValue();
			}
		}
		else
		{
			if (const TOptional<bool> Result = PlaceExtensionWorkArea(UnitBase, DraggedWorkArea, bWorkAreaIsSnapped, InDropWorkAreaFailedSound))
			{
				return Result.GetValue();
			}
		}
	
		if (!bResourceArea)
		{
			const ABuildingBase* HostActor = nullptr;
			if (bIsExtensionArea)
			{
				HostActor = Cast<ABuildingBase>(UnitBase);
				if (!HostActor)
				{
					if (const AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(UnitBase)) HostActor = Worker->Base;
				}
			}
			if (const AActor* Intruder = FindPlacementIntruder(GetWorld(), DraggedWorkArea, HostActor, PlacementOverlapTolerance))
			{
				return RejectWorkAreaDrop(UnitBase, DraggedWorkArea, InDropWorkAreaFailedSound);
			}
		}

		if (UnitBase->IsWorker)
		{
			if (const TOptional<bool> Result = DispatchWorkerToDroppedArea(UnitBase, DraggedWorkArea, bIsExtensionArea))
			{
				return Result.GetValue();
			}
		}

		if (UnitBase->CurrentDraggedWorkArea && UnitBase->CurrentDraggedWorkArea->IsExtensionArea)
		{
			Server_FinalizeWorkAreaPosition(UnitBase->CurrentDraggedWorkArea,
				UnitBase->CurrentDraggedWorkArea->GetActorTransform(), UnitBase);
			Server_SpawnExtensionConstructionUnit(UnitBase, UnitBase->CurrentDraggedWorkArea);
			// Wall-building towers don't block unconditionally: they may create up to MaxEnergyWalls
			// connections (finished walls plus running construction sites) at once.
			ABuildingBase* WallTower = Cast<ABuildingBase>(UnitBase);
			if (WallTower && WallTower->EnergyWallClass && WallTower->MaxEnergyWalls > 0)
			{
				WallTower->RefreshEnergyWallBuildAbility();
			}
			else
			{
				SetAbilityEnabledByKey(UnitBase, "ExtensionAbility", false);
			}
			return true;
		}

	}
	return false;
}

// The common rejection of a dropped work area: failure sound for the dropping player, area destroyed, the unit's
// build state cleared, its ability cancelled and the worker sent home. Returns true like the call sites did.
bool AExtendedControllerBase::RejectWorkAreaDrop(AUnitBase* UnitBase, AWorkArea* DraggedWorkArea, USoundBase* InDropWorkAreaFailedSound)
{
	if (InDropWorkAreaFailedSound)
	{
		Client_PlaySound2D(InDropWorkAreaFailedSound);
	}
	DraggedWorkArea->Destroy();
	UnitBase->BuildArea = nullptr;
	UnitBase->CurrentDraggedWorkArea = nullptr;
	CancelCurrentAbility(UnitBase);
	SendWorkerToBase(UnitBase);
	return true;
}

// Defense areas of the AI are pushed toward the nearest enemy base before any placement check (see body).
void AExtendedControllerBase::PushDefenseAreaTowardEnemy(AUnitBase* UnitBase, AWorkArea* DraggedWorkArea)
{
	UE_LOG(LogRTSController, Verbose, TEXT("[Defense] drop %s: isDefense=%d push=%.0f unit=%d bIsAi=%d vorher=(%.0f,%.0f)"),
	       *DraggedWorkArea->GetName(), DraggedWorkArea->bIsDefenseArea ? 1 : 0,
	       DefenseAreaForwardPush, UnitBase ? 1 : 0, bIsAi ? 1 : 0,
	       DraggedWorkArea->GetActorLocation().X, DraggedWorkArea->GetActorLocation().Y);

	// ONLY for the AI. The push fixes the error of the AI camera - a HUMAN, however, picks the
	// spot deliberately, and a 5000 unit offset towards the enemy base turns his click into
	// a different location. After that all checks run against THIS location: the
	// preview at the cursor reports green, the drop fails at the shifted spot and plays
	// the rejection sound. Exactly the two Xeno areas with bIsDefenseArea were affected
	// (ThresherRoot, VenomCyst); the other nine don't have the flag and could be placed.
	if (bIsAi && DraggedWorkArea->bIsDefenseArea && DefenseAreaForwardPush > 0.f && UnitBase)
	{
		const FVector From = DraggedWorkArea->GetActorLocation();
		const ABuildingBase* NearestEnemy = nullptr;
		double BestSq = TNumericLimits<double>::Max();
		for (TActorIterator<ABuildingBase> ItE(GetWorld()); ItE; ++ItE)
		{
			ABuildingBase* Enemy = *ItE;
			if (!IsValid(Enemy) || Enemy->TeamId == UnitBase->TeamId) continue;
			const double DistSq = FVector::DistSquared2D(From, Enemy->GetActorLocation());
			if (DistSq < BestSq) { BestSq = DistSq; NearestEnemy = Enemy; }
		}

		if (NearestEnemy)
		{
			const FVector Dir = (NearestEnemy->GetActorLocation() - From).GetSafeNormal2D();
			if (!Dir.IsNearlyZero())
			{
				if (UNavigationSystemV1* NavSys = FNavigationSystem::GetCurrent<UNavigationSystemV1>(GetWorld()))
				{
					FNavLocation Projected;
					if (NavSys->ProjectPointToNavigation(From + Dir * DefenseAreaForwardPush,
					                                     Projected, FVector(600.f, 600.f, 600.f)))
					{
						DraggedWorkArea->SetActorLocation(Projected.Location);
						UE_LOG(LogRTSController, Log, TEXT("[Defense] %s pushed %.0f toward %s."),
						       *DraggedWorkArea->GetName(), DefenseAreaForwardPush, *NearestEnemy->GetName());
					}
				}
			}
		}
	}
}

// Areas that must stand ON a resource place: snap to a free place or reject.
TOptional<bool> AExtendedControllerBase::DropOnResourcePlace(AUnitBase* UnitBase, AWorkArea* DraggedWorkArea, USoundBase* InDropWorkAreaFailedSound)
{
	// A player's ghost sits exactly on the place it snapped to (on screen only); not snapped = not on a
	// place = cancel. The AI drops anywhere and gets the nearest place.
	FVector PlaceSearchOrigin = DraggedWorkArea->GetActorLocation();
	float PlaceSearchRange = bIsAi ? 0.f : 150.f;
	if (bIsAi)
	{
		// The camera hover spot says nothing about where an extractor makes sense: with "nearest to the
		// drop" the AI would grab a deposit in the middle of the map (or one beside the enemy base), far
		// from any storing base its logistics units could haul to. Search around the own storing base
		// nearest to the worker instead, and only within AIExtractorMaxDistFromBase of it.
		const FVector WorkerLoc = UnitBase->GetMassActorLocation();
		double BestBaseSq = TNumericLimits<double>::Max();
		for (TActorIterator<ABuildingBase> ItStore(GetWorld()); ItStore; ++ItStore)
		{
			const ABuildingBase* Store = *ItStore;
			if (!IsValid(Store) || Store->TeamId != UnitBase->TeamId) continue;
			if (Store->BaseType != EBaseType::CollectAndStore && Store->BaseType != EBaseType::StoreOnly) continue;
			if (Store->GetUnitState() == UnitData::Dead) continue;
			const double DistSq = FVector::DistSquared2D(Store->GetActorLocation(), WorkerLoc);
			if (DistSq < BestBaseSq)
			{
				BestBaseSq = DistSq;
				PlaceSearchOrigin = Store->GetActorLocation();
				PlaceSearchRange = AIExtractorMaxDistFromBase;
			}
		}
	}
	AWorkArea* Place = AWorkArea::FindFreeResourcePlace(GetWorld(), PlaceSearchOrigin,
		DraggedWorkArea->RequiredResourceType, PlaceSearchRange, DraggedWorkArea);
	if (!Place)
	{
		return RejectWorkAreaDrop(UnitBase, DraggedWorkArea, InDropWorkAreaFailedSound);
	}
	DraggedWorkArea->SetActorLocation(ComputeGroundedLocation(DraggedWorkArea, Place->GetActorLocation()));
	DraggedWorkArea->SetTargetResourcePlace(Place);
	return {};
}

// A work area must never come down on top of an existing building or another work area (push away or reject).
TOptional<bool> AExtendedControllerBase::CheckDropAgainstBuildings(AUnitBase* UnitBase, AWorkArea* DraggedWorkArea, bool bIsExtensionArea, bool bWorkAreaIsSnapped)
{
	ABuildingBase* ParentBuilding = nullptr;
	if (bIsExtensionArea)
	{
		ParentBuilding = Cast<ABuildingBase>(UnitBase);
		if (!ParentBuilding)
		{
			if (AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(UnitBase)) ParentBuilding = Worker->Base;
		}
	}

	const FVector DropLoc = DraggedWorkArea->GetActorLocation();
	// Buildings get the generous reach (they occupy real footprint); work areas only need to be
	// kept from literally overlapping, otherwise dense resource fields would block all building.
	// 120 was far too small: a building's footprint is much larger than that, so an area dropped
	// ~200 units away passed the check and still sat visually on top of the building - reported
	// for enemy buildings and especially for extension sites. Use the building's own bounds when
	// available and never go below MinBuildingClearance.
	float BuildingReach = FMath::Max(MinBuildingClearance,
	                                 DraggedWorkArea->ResourcePlacementDistance * 0.5f);

	// A SNAP deliberately puts the area against a building - that is exactly its purpose.
	// The range check below measures against the full building extents, so it necessarily
	// triggers after a snap and the area was destroyed on drop. Once snapped, only a
	// REALLY extreme overlap may reject: the area in the middle of the footprint instead of
	// at its edge. Without a snap the check stays strict as before - the AI always calls in
	// here with bWorkAreaIsSnapped == false.
	const float SnapOverlapFactor = 0.35f;
	const float RangesFactor = bWorkAreaIsSnapped ? SnapOverlapFactor : 1.f;
	const AActor* Blocker = nullptr;

	for (TActorIterator<ABuildingBase> ItB(GetWorld()); ItB; ++ItB)
	{
		ABuildingBase* Other = *ItB;
		if (!IsValid(Other) || Other == ParentBuilding || IsDeadForPlacement(Other)) continue;

		// The building's real footprint beats any fixed radius: a BroodHive and a Tesla are not
		// the same size, and a single constant is wrong for one of them.
		FVector Origin, Extent;
		Other->GetActorBounds(true, Origin, Extent);

		// Sibling extensions of the same host get a tighter measure. They intentionally sit
		// close to the building, and MinBuildingClearance at 400 is larger than the distance
		// two extensions of the same building can have at all - a second one could therefore
		// no longer be placed, although it was completely free on the opposite side. But it
		// must not be waved through entirely either, or both end up on the same spot: the
		// sibling's actual extent counts.
		const bool bSiblings = ParentBuilding
			&& (Other->Origin == ParentBuilding || ParentBuilding->Origin == Other);

		const float Reach = bSiblings
			? FMath::Max(Extent.X, Extent.Y)
			: FMath::Max(BuildingReach, FMath::Max(Extent.X, Extent.Y));

		if (FVector::Dist2D(DropLoc, Other->GetActorLocation()) < Reach * RangesFactor) { Blocker = Other; break; }
	}

	if (!Blocker)
	{
		for (TActorIterator<AWorkArea> ItW(GetWorld()); ItW; ++ItW)
		{
			AWorkArea* Other = *ItW;
			if (!IsValid(Other) || Other == DraggedWorkArea) continue;
			// ONLY other BUILD areas block. Resource places are not obstacles - blocking against
			// them stopped the AI from building near resources at all (measured: Xeno pods fell
			// to 0-1 and the ratio dropped from 137% to 53%, with
			// "LarvalPod would sit on BP_WorkArea_ResourcePlace_Primary" in the log).
			if (Other->Type != WorkAreaData::BuildArea) continue;
			// Same rule for attaching to another BuildArea: after a snap only the
			// extreme overlap counts, otherwise snapping to areas would be just as unusable.
			// GEOMETRY instead of center distance.
			//
			// Previously there was a pure distance test against WorkAreaBlockRadius here, shrunk
			// to 35 % on snap. While dragging, however, GatherBlockersByBounds checks the real
			// extents - two methods that diverge. A WorkArea touching the build site but with its
			// center further away slipped through the drop grid and could be built over.
			// Now the same thing decides in both places.
			
			FVector OtherMidpoint, OtherHalfExtent;
			if (!GetActorBoundsForSnap(Other, OtherMidpoint, OtherHalfExtent))
			{
				if (FVector::Dist2D(DropLoc, Other->GetActorLocation()) < WorkAreaBlockRadius * RangesFactor) { Blocker = Other; break; }
				continue;
			}

			FVector OwnCenter, OwnExtent;
			const FVector DropLocation = DraggedWorkArea->GetActorLocation();
		GetDraggedTestBox(DraggedWorkArea, DropLocation, OwnCenter, OwnExtent);
			OwnExtent *= RangesFactor;

			// TOUCHING IS ALLOWED, only real overlap blocks.
			//
			// The first version already blocked on touching mesh boxes and was thereby STRICTER
			// than the old distance test, not just different - reported as "can't drop anymore at
			// the slightest height differences". Build sites may stand close together; that is what
			// PlacementOverlapTolerance is for, and both boxes are shrunk by exactly that amount
			// beforehand.
			const FVector Discount(PlacementOverlapTolerance, PlacementOverlapTolerance, 0.f);
			const FVector OwnTight = OwnExtent - Discount;
			const FVector OtherTight = OtherHalfExtent - Discount;
			if (OwnTight.X <= 0.f || OwnTight.Y <= 0.f || OtherTight.X <= 0.f || OtherTight.Y <= 0.f)
			{
				continue; // too small for a meaningful overlap check
			}

			if (FBox::BuildAABB(OwnCenter, OwnTight).Intersect(FBox::BuildAABB(OtherMidpoint, OtherTight)))
			{
				Blocker = Other;
				break;
			}
		}
	}

	if (Blocker)
	{
		// Previously the area was destroyed IMMEDIATELY here - and from the player's view that was the
		// wrong result. While dragging, the system hardly allows an impossible position anyway
		// (Snap and PerformWorkAreaDistanceResolution keep correcting), so a rejection exactly at the
		// moment of release is almost always a false alarm - the player then loses his build order,
		// although the area was visibly free.
		// Especially when attaching to an existing building: without an engaged snap the full
		// blocking range of MinBuildingClearance (400) applies, and that is larger than any
		// reasonable distance between two neighbouring build sites.
		//
		// Therefore: first push it free - exactly the resolution that runs further below anyway,
		// just in time -, then re-evaluate. The second evaluation measures the actual
		// penetration of the footprints instead of the flat value, because after pushing the area
		// by construction lies SnapGap next to its neighbour and would still fail the flat
		// value.
		const FVector PreviousLoc = DraggedWorkArea->GetActorLocation();
		PerformWorkAreaDistanceResolution(DraggedWorkArea, bWorkAreaIsSnapped);
		const FVector AfterLoc = DraggedWorkArea->GetActorLocation();

		const AActor* RestBlocker = nullptr;
		FVector OwnCenterPoint, EigenMass;
		if (GetActorBoundsForSnap(DraggedWorkArea, OwnCenterPoint, EigenMass))
		{
			// Only real interpenetration counts: both axes must overlap by more than the
			// tolerance. An edge contact is no reason to delete an order.
			auto StuckInterleaved = [&](AActor* ForeignActor) -> bool
			{
				FVector OtherCenterPoint, ForeignMass;
				if (!GetActorBoundsForSnap(ForeignActor, OtherCenterPoint, ForeignMass)) return false;
				const float PenetrationX = (EigenMass.X + ForeignMass.X) - FMath::Abs(OwnCenterPoint.X - OtherCenterPoint.X);
				const float PenetrationY = (EigenMass.Y + ForeignMass.Y) - FMath::Abs(OwnCenterPoint.Y - OtherCenterPoint.Y);
				return FMath::Min(PenetrationX, PenetrationY) > PlacementOverlapTolerance;
			};

			for (TActorIterator<ABuildingBase> ItB2(GetWorld()); ItB2 && !RestBlocker; ++ItB2)
			{
				ABuildingBase* Other2 = *ItB2;
				if (!IsValid(Other2) || Other2 == ParentBuilding || IsDeadForPlacement(Other2)) continue;
				if (StuckInterleaved(Other2)) RestBlocker = Other2;
			}
			for (TActorIterator<AWorkArea> ItW2(GetWorld()); ItW2 && !RestBlocker; ++ItW2)
			{
				AWorkArea* Other2 = *ItW2;
				if (!IsValid(Other2) || Other2 == DraggedWorkArea) continue;
				if (Other2->Type != WorkAreaData::BuildArea) continue;
				if (StuckInterleaved(Other2)) RestBlocker = Other2;
			}
		}


		if (RestBlocker)
		{
			DraggedWorkArea->Destroy();
			UnitBase->BuildArea = nullptr;
			UnitBase->CurrentDraggedWorkArea = nullptr;
			CancelCurrentAbility(UnitBase);
			return true;
		}
	}
	return {};
}

// Placement rules of normal (non-extension, non-resource) areas incl. the AI relocation search.
TOptional<bool> AExtendedControllerBase::PlaceStandardWorkArea(AUnitBase* UnitBase, AWorkArea* DraggedWorkArea, bool bIsExtensionArea, bool bWorkAreaIsSnapped, USoundBase* InDropWorkAreaFailedSound)
{
	// 2. Final check for valid placement.
	bool bIsOverlappingWithValidArea = false;
	bool bIsNoBuildZone = false;
	bool bTooCloseToResources = false;
	bool bTooCloseToStock = false;
	bool bNeedsBeaconOutOfRange = false;
	bool bOffNavMesh = false;
	bool bOnSlope = false;
	bool bTooCloseToCliff = false;
	ABuildingBase* InitiatingBuilding = Cast<ABuildingBase>(UnitBase);

	// Runs the full rule set against wherever the area currently sits. Returns true when the spot is
	// legal; the individual flags stay set so the rejection path can still say what was wrong.
	auto EvaluatePlacement = [&]() -> bool
	{
		bIsOverlappingWithValidArea = false;
		bIsNoBuildZone = false;
		bTooCloseToResources = false;
		bTooCloseToStock = false;
		bNeedsBeaconOutOfRange = false;
		bOffNavMesh = false;
		bOnSlope = false;
		bTooCloseToCliff = false;

		// The agent moves the area and validates it in the same breath, and the cached overlap set is
		// only refreshed when the engine gets around to it - so query it explicitly, otherwise the
		// check reads a stale (often empty) set and waves a stacked building through. A human drags
		// over many frames and already has an up-to-date set, so leave that path exactly as it was.
		if (bIsAi)
		{
			DraggedWorkArea->UpdateOverlaps(false);
		}

		TArray<AActor*> OverlappingActors;
		DraggedWorkArea->GetOverlappingActors(OverlappingActors);

		for (AActor* OverlappedActor : OverlappingActors)
		{
			if (bIsExtensionArea && InitiatingBuilding && OverlappedActor == InitiatingBuilding)
			{
				continue;
			}
			if (OverlappedActor && (OverlappedActor->IsA(AWorkArea::StaticClass()) || OverlappedActor->IsA(ABuildingBase::StaticClass())))
			{
				AWorkArea* NoBuildZone = Cast<AWorkArea>(OverlappedActor);
				if (NoBuildZone && NoBuildZone->IsNoBuildZone == true)
				{
					// No-build zones stay strict: there the edge already is the limit.
					bIsNoBuildZone = true;
				}
				else if (PlacementOverlapTolerance > 0.f && !bIsExtensionArea)
				{
					// A mere touch is not an overlap. GetOverlappingActors already reports a contact of
					// millimetres, and exactly that made placing a construction site right next to a
					// building fail although it was visibly free. So the actual penetration of the two
					// footprints in XY is measured - the smaller of the two axes decides, because only if
					// BOTH penetrate are the bodies inside each other.
					
					FVector OwnCenterPoint, EigenMass, OtherCenterPoint, ForeignMass;
					if (GetActorBoundsForSnap(DraggedWorkArea, OwnCenterPoint, EigenMass)
						&& GetActorBoundsForSnap(OverlappedActor, OtherCenterPoint, ForeignMass))
					{
						const float PenetrationX = (EigenMass.X + ForeignMass.X) - FMath::Abs(OwnCenterPoint.X - OtherCenterPoint.X);
						const float PenetrationY = (EigenMass.Y + ForeignMass.Y) - FMath::Abs(OwnCenterPoint.Y - OtherCenterPoint.Y);
						const float Penetration = FMath::Min(PenetrationX, PenetrationY);

						if (Penetration <= PlacementOverlapTolerance)
						{
							// Only edge contact - does not count as overlap.
							continue;
						}
					}
				}

				bIsOverlappingWithValidArea = true;
				// After resolution, we do NOT tolerate any overlap if not explicitly snapped
				if (!bWorkAreaIsSnapped) break;
			}
		}

		// THE SAME MEASUREMENT AS WHILE DRAGGING. Previously this used the distance of the actor centers, while
		// dragging (and in PerformWorkAreaDistanceResolution) the center of the mesh bounds was used to push
		// free. If mesh and actor origin are apart, the corrected position was valid for one calculation
		// and not for the other - the construction site was destroyed on release,
		// although the ghost was visibly at the corrected spot (31.10.2026).
		if (DraggedWorkArea->DenyPlacementCloseToResources)
		{
			FVector DragC, DragE;
			if (GetActorBoundsForSnap(DraggedWorkArea, DragC, DragE))
			{
				const float DragR = FMath::Max(DragE.X, DragE.Y);
				for (TActorIterator<AWorkArea> ItWA(GetWorld()); ItWA && !bTooCloseToResources; ++ItWA)
				{
					AWorkArea* ResWA = *ItWA;
					FVector RC, RE;
					if (!ResWA || ResWA == DraggedWorkArea || !IsResourcePlace(ResWA) || !GetActorBoundsForSnap(ResWA, RC, RE))
					{
						continue;
					}
					const float Required = ResourceSpacing(DraggedWorkArea, ResWA, DragR, FMath::Max(RE.X, RE.Y));
					bTooCloseToResources = Required > 0.f && FVector::Dist2D(DragC, RC) < Required - PlacementSpacingTolerance;
				}
			}
		}

		// Converter <-> storing base (ConverterStockGap) and stock <-> collecting place (StockCollectorGap).
		if ((DraggedWorkArea->ConverterStockGap > 0.f || DraggedWorkArea->StockCollectorGap > 0.f) && PlacementBaseType(DraggedWorkArea) != EBaseType::None)
		{
			FVector DragC, DragE;
			if (GetActorBoundsForSnap(DraggedWorkArea, DragC, DragE))
			{
				const float DragR = FMath::Max(DragE.X, DragE.Y);
				auto TooClose = [&](AActor* Other)
				{
					FVector OC, OE;
					if (!Other || Other == DraggedWorkArea || !GetActorBoundsForSnap(Other, OC, OE))
					{
						return false;
					}
					const float Required = ConverterStockSpacing(DraggedWorkArea, Other, DragR, FMath::Max(OE.X, OE.Y));
					return Required > 0.f && FVector::Dist2D(DragC, OC) < Required - PlacementSpacingTolerance;
				};
				for (TActorIterator<ABuildingBase> It(GetWorld()); It && !bTooCloseToStock; ++It)
				{
					bTooCloseToStock = TooClose(*It);
				}
				for (TActorIterator<AWorkArea> It(GetWorld()); It && !bTooCloseToStock; ++It)
				{
					bTooCloseToStock = TooClose(*It);
				}
			}
		}

		if (DraggedWorkArea->NeedsBeacon)
		{
			if (UWorld* WorldCtx = GetWorld())
			{
				const FVector Pos = DraggedWorkArea->GetActorLocation();
				bNeedsBeaconOutOfRange = !ABuildingBase::IsLocationInBeaconRange(WorldCtx, Pos);
			}
		}

		UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(GetWorld());
		if (NavSys)
		{
			FNavLocation NavLoc;
			if (!NavSys->ProjectPointToNavigation(DraggedWorkArea->GetActorLocation(), NavLoc, FVector(200.f, 200.f, 1000.f)))
			{
				bOffNavMesh = true;
			}
		}

		// Terrain quality, agent only. A player sees a slope or a cliff edge and moves the ghost; the
		// agent does not, and a building wedged onto a ramp or hard against a drop seals off the route
		// past it. Probe the ground around the footprint for height variation, and require the navmesh
		// to still reach a little beyond the footprint in every direction.
		if (bIsAi && !bOffNavMesh)
		{
			const FVector Centre = DraggedWorkArea->GetActorLocation();

			FVector AreaOrigin, AreaExtent;
			DraggedWorkArea->GetActorBounds(true, AreaOrigin, AreaExtent);
			const float Footprint = FMath::Max(FMath::Max(AreaExtent.X, AreaExtent.Y), 200.f);

			float MinGroundZ = TNumericLimits<float>::Max();
			float MaxGroundZ = TNumericLimits<float>::Lowest();

			for (int32 Step = 0; Step < 8; ++Step)
			{
				const float Angle = FMath::DegreesToRadians(45.f * Step);
				const FVector Dir(FMath::Cos(Angle), FMath::Sin(Angle), 0.f);

				FHitResult GroundHit;
				FCollisionQueryParams GroundParams;
				GroundParams.AddIgnoredActor(DraggedWorkArea);
				const FVector Probe = Centre + Dir * Footprint;
				if (GetWorld()->LineTraceSingleByChannel(GroundHit, Probe + FVector(0.f, 0.f, 2000.f),
					Probe - FVector(0.f, 0.f, 4000.f), ECC_Visibility, GroundParams))
				{
					MinGroundZ = FMath::Min(MinGroundZ, (float)GroundHit.ImpactPoint.Z);
					MaxGroundZ = FMath::Max(MaxGroundZ, (float)GroundHit.ImpactPoint.Z);
				}

				if (NavSys)
				{
					FNavLocation EdgeNav;
					const FVector Edge = Centre + Dir * (Footprint + AICliffClearance);
					if (!NavSys->ProjectPointToNavigation(Edge, EdgeNav, FVector(150.f, 150.f, 600.f)))
					{
						bTooCloseToCliff = true;
					}
				}
			}

			if (MaxGroundZ > MinGroundZ && (MaxGroundZ - MinGroundZ) > AIMaxGroundStep)
			{
				bOnSlope = true;
			}
		}

		// Player: keep a margin to cliff edges (the agent has its own test above). Mirrored in the grid.
		if (!bIsAi && !bOffNavMesh && IsTooCloseToBuildCliff(DraggedWorkArea))
		{
			bTooCloseToCliff = true;
		}

		return !((bIsOverlappingWithValidArea && !bWorkAreaIsSnapped) || bIsNoBuildZone
			|| bNeedsBeaconOutOfRange || bTooCloseToResources || bTooCloseToStock || bOffNavMesh
			|| bOnSlope || bTooCloseToCliff);
	};

	// Bound how many sites the agent may run at once. Without this every decision starts another
	// build, because the rules' unit caps only count FINISHED buildings - measured: 38 open sites,
	// 17 pods against a cap of 6, workers morphed down to 5 and the whole Primary income gone, so
	// no combat unit was ever affordable.
	if (bIsAi && AIMaxConcurrentBuildSites > 0)
	{
		// Count only sites somebody is ACTUALLY working on. Counting every planned site deadlocked
		// the agent: abandoned sites keep PlannedBuilding set with zero workers, so three of them
		// occupied the whole budget for good and no further order could ever be issued. A site with
		// no worker and no progress is not costing the team anything, so it must not block.
		int32 OpenSites = 0;
		for (TActorIterator<AWorkArea> ItWA(GetWorld()); ItWA; ++ItWA)
		{
			AWorkArea* Site = *ItWA;
			if (!IsValid(Site) || Site == DraggedWorkArea ||
				Site->Type != WorkAreaData::BuildArea || !Site->PlannedBuilding ||
				Site->TeamId != UnitBase->TeamId)
			{
				continue;
			}

			const bool bBeingWorked = Site->Workers.Num() > 0 || Site->CurrentBuildTime > 0.f ||
			                          Site->bConstructionUnitSpawned;
			if (bBeingWorked)
			{
				++OpenSites;
			}
		}

		if (OpenSites >= AIMaxConcurrentBuildSites)
		{
			// From Verbose to Warning: this was the ONLY destruction path in this function
			// without a visible message - and exactly it cost a whole evening on 18.08.
			// Of 32 fired pod rules only 20 turned into a build site; the 12 missing ones
			// died here, with the signature MaxWorkers=0 / Lifetime≈0s / Reason=Destroyed.
			// Nothing of this was visible in the logs, which is why rule evaluation,
			// ability activation, KeyTag carriers, displacement and drop rejection were checked
			// and ruled out one after another. Only a callstack in AWorkArea::EndPlay pointed
			// here. Which class gets discarded is now included - the cap
			// does not hit evenly, but whatever happens to be next.
			DraggedWorkArea->Destroy();
			UnitBase->BuildArea = nullptr;
			UnitBase->CurrentDraggedWorkArea = nullptr;
			CancelCurrentAbility(UnitBase);
			return true;
		}
	}

	DraggedWorkArea->SetActorLocation(ComputeGroundedLocation(DraggedWorkArea, DraggedWorkArea->GetActorLocation()));
	PerformWorkAreaDistanceResolution(DraggedWorkArea, bWorkAreaIsSnapped);

	bool bPlacementValid = EvaluatePlacement();

	// A main base must go through the marker logic EVERY time, not only as a rescue when the
	// first guess is illegal. While this ran as a fallback, any spot that happened to be legal
	// was kept - which is how bases ended up scattered 1200-3700 units from the sites that were
	// authored for them, even though the marker code itself worked.
	bool bForceAiRelocation = false;
	if (bIsAi && !bPlacementValid) bForceAiRelocation = true;
	if (bIsAi && DraggedWorkArea && DraggedWorkArea->BuildingClass)
	{
		if (const ABuildingBase* CheckCDO = DraggedWorkArea->BuildingClass->GetDefaultObject<ABuildingBase>())
		{
			if (CheckCDO->IsBase) bForceAiRelocation = true;
		}
	}

	// BASE BINDING (20.10.2026, user report "the Singularians build in the middle of the map").
	// Measured with the [Bauplatz] line: almost every drop went through as "KeineUmsetzung" - the
	// camera point was valid, so it stayed. But the camera drifts towards the enemy, and so
	// the buildings wandered step by step from 0.7k to 5.5k distance from their own base out of
	// the start base. Only "invalid" triggered a relocation. Now additionally: an
	// ordinary building must be within AIMaxBuildDistFromBase of an own base,
	// otherwise a new spot is searched around that base. Exempt: main bases (marker logic),
	// extractors (sit on deposits), defense (deliberately stands in front), extensions.
	const bool bBaseRangeApplies = bIsAi && AIMaxBuildDistFromBase > 0.f && DraggedWorkArea
		&& !DraggedWorkArea->bPlaceOnResource && !DraggedWorkArea->bIsDefenseArea && !DraggedWorkArea->IsExtensionArea;
	auto NearestOwnStoreBase = [this, UnitBase](const FVector& Loc, FVector* OutBaseLoc) -> float
	{
		double BestSq = TNumericLimits<double>::Max();
		for (TActorIterator<ABuildingBase> ItSB(GetWorld()); ItSB; ++ItSB)
		{
			const ABuildingBase* SB = *ItSB;
			if (!IsValid(SB) || SB->TeamId != UnitBase->TeamId || SB->BaseType != EBaseType::CollectAndStore) continue;
			if (SB->GetUnitState() == UnitData::Dead) continue;
			const double DistSq = FVector::DistSquared2D(SB->GetActorLocation(), Loc);
			if (DistSq < BestSq)
			{
				BestSq = DistSq;
				if (OutBaseLoc) *OutBaseLoc = SB->GetActorLocation();
			}
		}
		return BestSq == TNumericLimits<double>::Max() ? -1.f : FMath::Sqrt((float)BestSq);
	};
	if (bBaseRangeApplies && !bForceAiRelocation)
	{
		const float DistToBase = NearestOwnStoreBase(DraggedWorkArea->GetActorLocation(), nullptr);
		if (DistToBase > AIMaxBuildDistFromBase)
		{
			bForceAiRelocation = true;
		}
	}

	// Only for the [Bauplatz] diagnostics further below: the relocation block has its own
	// scope, its values are not reachable afterwards.
	FVector DiagDropOrigin  = DraggedWorkArea ? DraggedWorkArea->GetActorLocation() : FVector::ZeroVector;
	FVector DiagAnchor      = DiagDropOrigin;
	bool    bDiagUsedMarker = false;
	bool    bDiagMainBase   = false;
	bool    bDiagRelocated  = false;

	if (bForceAiRelocation)
	{
		// A human drags the ghost around until it turns valid. The agent only ever offers the single
		// spot its camera happens to hover over - usually inside its own base or next to a deposit -
		// so without a search almost every build attempt is thrown away. Walk outwards in rings and
		// take the first legal spot instead.
		//
		// Search around the nearest friendly building rather than the camera: buildings that need a
		// beacon are only legal near the team's own structures, and the agent's camera roams. Anchoring
		// the search to the base also stops it from smearing the base across the map.
		const FVector DropOrigin = DraggedWorkArea->GetActorLocation();
		FVector Origin = DropOrigin;

		// A main base is the building workers hand resources in at, so it belongs next to an
		// unclaimed deposit, not next to the base we already have. Everything else stays close to
		// existing structures (and inside beacon range).
		bool bIsMainBase = false;
		if (DraggedWorkArea->BuildingClass)
		{
			if (const ABuildingBase* BuildingCDO = DraggedWorkArea->BuildingClass->GetDefaultObject<ABuildingBase>())
			{
				bIsMainBase = BuildingCDO->IsBase;
			}
		}

		// Hand-placed markers win over any heuristic: an actor tagged "AIExpansionSite" says "put a
		// base exactly here", which is the only way to guarantee a spot that is both close to the
		// deposits and actually good ground. Falls back to the search below when a level has none.
		bool bUsedMarker = false;
		int32 ExpansionMarkerCount = 0;
		if (bIsMainBase)
		{
			TArray<AActor*> Markers;
			UGameplayStatics::GetAllActorsWithTag(GetWorld(), AAIExpansionSite::ExpansionSiteTag, Markers);

			// Only count sites that THIS team may use. The counter further below controls
			// the lock "all sites occupied"; if it counted foreign markers, a team with free
			// sites of its own would be blocked wrongly - and vice versa it would be allowed
			// to build on the enemy's sites.
			Markers.RemoveAll([this, UnitBase](const AActor* Marker)
			{
				return !AAIExpansionSite::IsTeamAllowedForActor(Marker, UnitBase->TeamId);
			});
			ExpansionMarkerCount = Markers.Num();

			const float ClaimedRadiusSq = ExpansionClaimedRadius * ExpansionClaimedRadius;
			double BestDistSq = TNumericLimits<double>::Max();

			UNavigationSystemV1* NavSys = FNavigationSystem::GetCurrent<UNavigationSystemV1>(GetWorld());

			for (AActor* Marker : Markers)
			{
				if (!IsValid(Marker)) continue;

				// Skip markers outside the navigation mesh.
				//
				// Measured on 19.08.: of three markers in Level_AITest_Xeno_AH two lie
				// OUTSIDE the only NavMeshBoundsVolume (X -12455..11945, Y -12034..12966) -
				// AIExpansionSite_Xeno_A at (13000,-9000) by 1055 in X, _B at (2500,-12500) by
				// 466 in Y. No path leads there, yet the AI still sent workers:
				// pathfinding fails (valid path object, zero points), is repeated every tick
				// - ~28500 failed requests per match - and the worker stands still at full
				// desired speed until the game ends.
				//
				// Deliberately NO balance change: these sites were never usable, they only
				// swallowed build orders and workers. If the level is fixed later (enlarge the
				// volume or pull the marker inside), the marker takes effect again by itself.
				if (NavSys)
				{
					FNavLocation ProjectedPoint;
					// Tolerance small in XY, large in Z: the height may differ (the markers are
					// at Z=172, the ground is at ~7), the LOCATION may not. With 500 in XY
					// AIExpansionSite_Xeno_B slipped through - the marker is 466 outside the
					// NavMeshBoundsVolume, so the projection still found mesh 466 away and
					// reported success. But the construction site appears at the marker, not at the
					// projected point, and there is still no path to it.
					if (!NavSys->ProjectPointToNavigation(Marker->GetActorLocation(), ProjectedPoint,
					                                      FVector(100.f, 100.f, 1000.f)))
					{
						UE_LOG(LogRTSController, Warning,
							TEXT("[Expansion] Marker '%s' bei (%.0f, %.0f) liegt nicht auf dem Navigationsnetz - uebersprungen"),
							*Marker->GetName(), Marker->GetActorLocation().X, Marker->GetActorLocation().Y);
						continue;
					}
				}

				double NearestBaseDistSq = TNumericLimits<double>::Max();
				for (TActorIterator<ABuildingBase> ItBD(GetWorld()); ItBD; ++ItBD)
				{
					ABuildingBase* Building = *ItBD;
					// NO team filter: a site is also occupied if a FOREIGN base stands there.
					// Before this was "Building->TeamId != UnitBase->TeamId", so each
					// faction saw only its own bases - Xeno and Singularians therefore built
					// on top of each other. The WorkArea loop next to it does not filter by
					// team either, so it was already correct.
					if (!IsValid(Building) || !Building->IsBase) continue;
					NearestBaseDistSq = FMath::Min(NearestBaseDistSq, (double)FVector::DistSquared2D(Building->GetActorLocation(), Marker->GetActorLocation()));
				}

				// A site is also taken while a base is still GOING UP there. Counting only finished
				// bases meant a marker stayed "free" for the whole build time, and the AI queued
				// another expansion onto it every cooldown - measured 8 bases on 4 markers.
				for (TActorIterator<AWorkArea> ItSite(GetWorld()); ItSite; ++ItSite)
				{
					AWorkArea* Site = *ItSite;
					if (!IsValid(Site) || Site == DraggedWorkArea) continue;
					if (Site->Type != WorkAreaData::BuildArea) continue;
					if (!Site->BuildingClass) continue;

					const ABuildingBase* SiteCDO = Site->BuildingClass->GetDefaultObject<ABuildingBase>();
					if (!SiteCDO || !SiteCDO->IsBase) continue;

					NearestBaseDistSq = FMath::Min(NearestBaseDistSq,
						(double)FVector::DistSquared2D(Site->GetActorLocation(), Marker->GetActorLocation()));
				}

				// Already taken by one of our bases.
				if (NearestBaseDistSq <= ClaimedRadiusSq) continue;

				// Nearest to home, so the AI expands outwards step by step instead of leaping across
				// the map to a site it cannot defend.
				const double DistSq = FVector::DistSquared2D(Marker->GetActorLocation(), DropOrigin);
				if (DistSq < BestDistSq)
				{
					BestDistSq = DistSq;
					Origin = Marker->GetActorLocation();
					bUsedMarker = true;
				}
			}
		}

		// Bases are created EXCLUSIVELY on hand-placed sites.
		//
		// Before this only applied if the level had markers at all; without markers the
		// deposit search below kicked in and the AI placed bases all over the map. Now
		// a marker released for this team is a precondition: no marker, no expansion.
		// The search below remains responsible for everything else that is not a base.
		// Without markers the deposit search only applies if explicitly allowed.
		// As soon as a level brings markers for this team, it stays strictly limited to them
		// in EVERY case - the switch only opens the marker-less case.
		const bool bExpansionSitesExhausted = bIsMainBase && !bUsedMarker
			&& (bRequireExpansionSiteMarkers || ExpansionMarkerCount > 0);
		if (bExpansionSitesExhausted)
		{
			UE_LOG(LogRTSController, Warning,
			       TEXT("[Expansion] Team %d bricht ab: %d freigegebene AIExpansionSite-Marker, keiner davon frei."),
			       UnitBase->TeamId, ExpansionMarkerCount);
		}

		if (bIsMainBase && !bUsedMarker && !bExpansionSitesExhausted)
		{
			// Take the CLOSEST deposit that no base of ours already covers. Picking the furthest one
			// instead sends the AI across the map, where the expansion is undefendable and the
			// workers walk forever; nearest-unclaimed keeps the economy compact while still opening
			// a new field rather than crowding the one we are already mining.
			const float ClaimedRadiusSq = ExpansionClaimedRadius * ExpansionClaimedRadius;
			double BestDistSq = TNumericLimits<double>::Max();

			for (TActorIterator<AWorkArea> ItWA(GetWorld()); ItWA; ++ItWA)
			{
				AWorkArea* ResWA = *ItWA;
				if (!IsValid(ResWA) || ResWA == DraggedWorkArea) continue;

				const WorkAreaData::WorkAreaType T = ResWA->Type;
				const bool bIsResourceType = (T == WorkAreaData::Primary || T == WorkAreaData::Secondary || T == WorkAreaData::Tertiary || T == WorkAreaData::Rare || T == WorkAreaData::Epic || T == WorkAreaData::Legendary);
				if (!bIsResourceType) continue;

				double NearestBaseDistSq = TNumericLimits<double>::Max();
				for (TActorIterator<ABuildingBase> ItBD(GetWorld()); ItBD; ++ItBD)
				{
					ABuildingBase* Building = *ItBD;
					// NO team filter: a site is also occupied if a FOREIGN base stands there.
					// Before this was "Building->TeamId != UnitBase->TeamId", so each
					// faction saw only its own bases - Xeno and Singularians therefore built
					// on top of each other. The WorkArea loop next to it does not filter by
					// team either, so it was already correct.
					if (!IsValid(Building) || !Building->IsBase) continue;
					NearestBaseDistSq = FMath::Min(NearestBaseDistSq, (double)FVector::DistSquared2D(Building->GetActorLocation(), ResWA->GetActorLocation()));
				}

				// Already served by one of our bases - no reason to put another one here.
				if (NearestBaseDistSq <= ClaimedRadiusSq) continue;

				if (NearestBaseDistSq < BestDistSq)
				{
					BestDistSq = NearestBaseDistSq;
					Origin = ResWA->GetActorLocation();
				}
			}
		}
		else if (!bIsMainBase)
		{
			// Note the !bIsMainBase: a plain "else" also caught the case where a marker HAD been
			// picked above, and promptly overwrote Origin with the nearest own building - so the
			// markers were read, then thrown away, and expansions kept landing next to home.
			double BestDistSq = TNumericLimits<double>::Max();
			for (TActorIterator<ABuildingBase> It(GetWorld()); It; ++It)
			{
				ABuildingBase* Building = *It;
				if (!IsValid(Building) || Building->TeamId != UnitBase->TeamId) continue;

				const double DistSq = FVector::DistSquared2D(Building->GetActorLocation(), DropOrigin);
				if (DistSq < BestDistSq)
				{
					BestDistSq = DistSq;
					Origin = Building->GetActorLocation();
				}
			}

			// The nearest arbitrary own building is a creeping anchor: if the last building already stands
			// at the edge, the anchor slides further out with every build. With base binding it is the
			// nearest own BASE.
			if (bBaseRangeApplies)
			{
				FVector StoreBaseLoc;
				if (NearestOwnStoreBase(DropOrigin, &StoreBaseLoc) >= 0.f)
				{
					Origin = StoreBaseLoc;
				}
			}
		}

		// A main base has to end up next to the deposit it is claiming, or its workers walk the whole
		// distance every trip. Start much closer and grow slowly; ordinary buildings can afford the
		// wider spacing that keeps a base from becoming a solid block.
		static const float BaseSearchRadii[] = { 350.f, 550.f, 800.f, 1100.f, 1500.f };
		static const float NormalSearchRadii[] = { 900.f, 1500.f, 2200.f, 3000.f, 4000.f };
		// A hand-placed site means "here". Searching 1500 units outwards from it is how bases
		// ended up scattered across the map even though a marker was picked - so when the anchor
		// IS a marker, allow only enough slack to dodge a rock, never enough to leave the spot.
		static const float MarkerSearchRadii[] = { 150.f, 250.f, 350.f, 350.f, 350.f };

		const float* SearchRadii = bUsedMarker ? MarkerSearchRadii
		                                       : (bIsMainBase ? BaseSearchRadii : NormalSearchRadii);

		if (bIsMainBase)
		{
			// Expansions were failing with nothing in the log to say where. Name the anchor that
			// was picked so a failed expansion can be told apart from one that never started.
			UE_LOG(LogRTSController, Warning, TEXT("[Expansion] team %d anchor=%s origin=%s (drop was %s)"),
			       UnitBase->TeamId, bUsedMarker ? TEXT("marker") : TEXT("deposit/fallback"),
			       *Origin.ToCompactString(), *DropOrigin.ToCompactString());
		}

		// Try the anchor itself before any ring. For a hand-placed marker this is the whole point -
		// the spot was chosen deliberately, and the smallest ring (350) would already push the base
		// off it. For the deposit fallback it is only a first guess that fails harmlessly (a base
		// on top of the deposit trips the too-close-to-resources check) and the rings take over.
		if (bExpansionSitesExhausted)
		{
			// Nothing to search: leaving bPlacementValid false makes the caller drop the ghost
			// instead of putting a base down off-marker.
			bPlacementValid = false;
		}
		else if (bUsedMarker)
		{
			// A hand-placed site is authoritative and is deliberately put NEXT TO a deposit -
			// which is exactly what the spacing pass and the too-close-to-resources check push a
			// base away from. Measured: the ghost was shoved 1076 units off the marker every
			// single time, so either the base landed somewhere else or nothing was built at all.
			// The designer already decided this spot is good, so drop it there and skip both.
			// Close is allowed, ON TOP is not.
			//
			// The free pass above was unrestricted so far, so also for a marker standing
			// in the middle of the deposit. Measured on 09.09.2026 in
			// Helix_Basin_KITraining_AH: all six markers are 190-255 uu from a
			// Primary deposit - the bases grew on it and buried it.
			//
			// Instead of discarding the marker, the base is only moved away as far as needed:
			// first the marker itself, then circles in 200 steps around it. The first
			// point that keeps MarkerMinResourceDistance wins - so the marker stays
			// decisive, but the deposit stays free.
			auto ResourceTooClose = [this](const FVector& BuildingLocation, float MinDistance) -> bool
			{
				if (MinDistance <= 0.f)
				{
					return false;
				}

				for (TActorIterator<AWorkArea> ItRes(GetWorld()); ItRes; ++ItRes)
				{
					const AWorkArea* ResWA = *ItRes;
					if (!IsValid(ResWA))
					{
						continue;
					}

					const WorkAreaData::WorkAreaType T = ResWA->Type;
					const bool bIsResourceArea = (T == WorkAreaData::Primary || T == WorkAreaData::Secondary
						|| T == WorkAreaData::Tertiary || T == WorkAreaData::Rare
						|| T == WorkAreaData::Epic || T == WorkAreaData::Legendary);

					if (bIsResourceArea && FVector::Dist2D(BuildingLocation, ResWA->GetActorLocation()) < MinDistance)
					{
						return true;
					}
				}
				return false;
			};

			FVector SlotLocation = ComputeGroundedLocation(DraggedWorkArea, Origin);
			float Withdrawn = 0.f;

			if (ResourceTooClose(SlotLocation, MarkerMinResourceDistance))
			{
				bool bWasFound = false;
				for (int32 RingIndex = 1; RingIndex <= 6 && !bWasFound; ++RingIndex)
				{
					const float Radius = 200.f * RingIndex;
					for (int32 StepDelta = 0; StepDelta < 8 && !bWasFound; ++StepDelta)
					{
						const float AngleValue = FMath::DegreesToRadians(45.f * StepDelta);
						const FVector CandidateEntry = Origin
							+ FVector(FMath::Cos(AngleValue) * Radius, FMath::Sin(AngleValue) * Radius, 0.f);
						const FVector GroundedPoint = ComputeGroundedLocation(DraggedWorkArea, CandidateEntry);

						if (!ResourceTooClose(GroundedPoint, MarkerMinResourceDistance))
						{
							SlotLocation = GroundedPoint;
							Withdrawn = Radius;
							bWasFound = true;
						}
					}
				}

				if (!bWasFound)
				{
					// Everything around is occupied: better build on the marker than not at all - that was the
					// state before this lock, and without a base the whole economy stalls.
					UE_LOG(LogRTSController, Warning,
						TEXT("[Expansion] Team %d: um den Marker herum ist kein Platz mit %.0f uu Abstand zu einem Vorkommen - baue trotzdem am Marker."),
						UnitBase->TeamId, MarkerMinResourceDistance);
				}
			}

			DraggedWorkArea->SetActorLocation(SlotLocation);
			bPlacementValid = true;
			UE_LOG(LogRTSController, Warning, TEXT("[Expansion] team %d placed on marker at %s (spacing pass skipped, %.0f uu vom Marker abgerueckt)."),
			       UnitBase->TeamId, *DraggedWorkArea->GetActorLocation().ToCompactString(), Withdrawn);
		}
		else
		{
		// User rule: ordinary buildings may only land on the HEIGHT/level of an already
		// standing own MainBase. Without it the AI puts construction sites on rocks and
		// plateaus cut off from the navmesh - measured in #110/#111, where workers stood
		// 330-481 units ABOVE the walkable ground and every pathfinding
		// failed. The MainBase itself is exempt: it defines the level in the first place.
		// Fallback: if there is no own base yet, the rule does not apply (otherwise the
		// AI could not start building at all).
		static constexpr float AiBuildHeightTolerance = 400.f;
		auto IsOnOwnBaseLevel = [this, UnitBase](const FVector& Loc, bool& bOutHadBase) -> bool
		{
			bOutHadBase = false;
			for (TActorIterator<ABuildingBase> ItLvl(GetWorld()); ItLvl; ++ItLvl)
			{
				ABuildingBase* Base = *ItLvl;
				if (!IsValid(Base) || !Base->IsBase || Base->TeamId != UnitBase->TeamId) continue;
				bOutHadBase = true;
				if (FMath::Abs(Loc.Z - Base->GetActorLocation().Z) <= AiBuildHeightTolerance)
				{
					return true;
				}
			}
			return false;
		};
		auto HeightRuleOk = [&](const FVector& Loc) -> bool
		{
			if (bIsMainBase) return true;
			if (bBaseRangeApplies)
			{
				const float DistToBase = NearestOwnStoreBase(Loc, nullptr);
				if (DistToBase > AIMaxBuildDistFromBase) return false;
			}
			bool bHadBase = false;
			const bool bOk = IsOnOwnBaseLevel(Loc, bHadBase);
			return bHadBase ? bOk : true;
		};

		DraggedWorkArea->SetActorLocation(ComputeGroundedLocation(DraggedWorkArea, Origin));
		PerformWorkAreaDistanceResolution(DraggedWorkArea, bWorkAreaIsSnapped);
		bPlacementValid = EvaluatePlacement() && HeightRuleOk(DraggedWorkArea->GetActorLocation());

		for (int32 RadiusIndex = 0; RadiusIndex < 5 && !bPlacementValid; ++RadiusIndex)
		{
			const float Radius = SearchRadii[RadiusIndex];
			for (int32 Step = 0; Step < 8 && !bPlacementValid; ++Step)
			{
				const float Angle = FMath::DegreesToRadians(45.f * Step);
				const FVector Candidate = Origin + FVector(FMath::Cos(Angle) * Radius, FMath::Sin(Angle) * Radius, 0.f);
				DraggedWorkArea->SetActorLocation(ComputeGroundedLocation(DraggedWorkArea, Candidate));
				PerformWorkAreaDistanceResolution(DraggedWorkArea, bWorkAreaIsSnapped);
				bPlacementValid = EvaluatePlacement() && HeightRuleOk(DraggedWorkArea->GetActorLocation());
			}
			if (bPlacementValid) break;
		}

		// Second attempt around the nearest beacon.
		//
		// The radius above revolves around the point the rule suggested. If the
		// area requires a beacon and there is none there, EVERY candidate is invalid - measured: the
		// Xeno production areas (LarvalPod, CarapacePod, TitanPod, AerialPod ...) were rejected
		// 15 times per match with "beacon required but out of range" and not a single one of these
		// buildings was ever created. Without production buildings the whole unit production is
		// locked, and the faction loses every match 0:100.
		//
		// Only for the AI and only if the area needs the beacon at all: the player
		// still gets the rejection, so the build rule remains for him.
		if (!bPlacementValid && DraggedWorkArea->NeedsBeacon)
		{
			if (URTSBeaconSubsystem* Beacons = GetWorld()->GetSubsystem<URTSBeaconSubsystem>())
			{
				FVector BeaconLoc = FVector::ZeroVector;
				float BeaconRange = 0.f;
				if (Beacons->GetNearestBeacon(Origin, BeaconLoc, BeaconRange))
				{
					// Stay within range, but don't put it in the middle of the beacon -
					// the building itself stands there.
					const float Inner = FMath::Max(200.f, BeaconRange * 0.45f);
					const float Outside = FMath::Max(Inner + 100.f, BeaconRange * 0.85f);
					const float BeaconRadii[2] = { Inner, Outside };

					for (int32 RingIndex = 0; RingIndex < 2 && !bPlacementValid; ++RingIndex)
					{
						for (int32 Step = 0; Step < 12 && !bPlacementValid; ++Step)
						{
							const float Angle = FMath::DegreesToRadians(30.f * Step);
							const FVector Candidate = BeaconLoc + FVector(
								FMath::Cos(Angle) * BeaconRadii[RingIndex],
								FMath::Sin(Angle) * BeaconRadii[RingIndex], 0.f);
							DraggedWorkArea->SetActorLocation(ComputeGroundedLocation(DraggedWorkArea, Candidate));
							PerformWorkAreaDistanceResolution(DraggedWorkArea, bWorkAreaIsSnapped);
							bPlacementValid = EvaluatePlacement() && HeightRuleOk(DraggedWorkArea->GetActorLocation());
						}
					}

					UE_LOG(LogRTSController, Warning,
						TEXT("[Bauwahl] Team=%d Beacon-Suche fuer %s um (%.0f, %.0f) R=%.0f -> %s"),
						UnitBase->TeamId, *GetNameSafe(DraggedWorkArea->GetClass()),
						BeaconLoc.X, BeaconLoc.Y, BeaconRange,
						bPlacementValid ? TEXT("Platz gefunden") : TEXT("nichts frei"));
				}
			}
		}
		}

		// Choosing the marker is not enough: PerformWorkAreaDistanceResolution runs after every
		// candidate and pushes the ghost clear of neighbours and deposits, which measured up to
		// 5900 units away from the marker it started on. A base that far off is not on the site
		// any more, so treat it as no placement at all.
		if (bUsedMarker && bPlacementValid)
		{
			const float DriftSq = FVector::DistSquared2D(DraggedWorkArea->GetActorLocation(), Origin);
			// The marker pass may push a base clear of the nearby deposit by up to MarkerMinResourceDistance
			// (it walks rings of 200 until the distance holds). A fixed 450 rejected every base that had
			// to move 600: on Helix_Basin_KITraining_AH all six markers sit 190-255 from a Primary place,
			// so NO expansion was ever built (measured 20.10.2026: "placed on marker ... 600 uu abgerueckt"
			// directly followed by "rejected: drifted 600" in every match, 0 hives / 0 DataCenters).
			const float MaxDrift = FMath::Max(450.f, MarkerMinResourceDistance + 250.f);
			if (DriftSq > MaxDrift * MaxDrift)
			{
				UE_LOG(LogRTSController, Warning, TEXT("[Expansion] team %d rejected: drifted %.0f from its marker."),
				       UnitBase->TeamId, FMath::Sqrt(DriftSq));
				bPlacementValid = false;
			}
		}

		if (bIsMainBase)
		{
			UE_LOG(LogRTSController, Warning, TEXT("[Expansion] team %d search %s at %s"),
			       UnitBase->TeamId, bPlacementValid ? TEXT("SUCCEEDED") : TEXT("FAILED"),
			       *DraggedWorkArea->GetActorLocation().ToCompactString());
		}

		// Pass values from this block outside so the [Bauplatz] line further
		// down still has them - DropOrigin/Origin/bUsedMarker are no longer visible there.
		DiagDropOrigin = DropOrigin;
		DiagAnchor     = Origin;
		bDiagUsedMarker = bUsedMarker;
		bDiagMainBase   = bIsMainBase;
		bDiagRelocated  = true;
	}

	// REACHABILITY - the check that was missing so far (user points 2 and 4).
	//
	// All checks above concern the BUILD SITE ITSELF: navmesh, slope,
	// cliff proximity, no-build zone, resource proximity, overlap. None of them asks whether the
	// worker can actually GET there. A site may lie on clean navmesh and
	// still be on an island that no path leads to.
	//
	// Measured on 2026-08-14 over a full run with the [BauplatzWeg] line:
	//   Singularians 30 build sites, all 30 fully reachable - not a single failure.
	//   Xeno         36 build sites, 11 of them WITHOUT ANY PATH and 1 only partial.
	// So a third of the Xeno build sites were unreachable from the start. The
	// existing checks caught none of it (3 rejections in the whole run).
	//
	// Only the total failure (no path at all) is rejected. Partial paths stay allowed:
	// a build site has collision, so the path regularly ends before it - that is the
	// normal case and not a fault (see the arrival correction in #106).
	if (bPlacementValid && bCheckBuildSiteReachability && DraggedWorkArea && UnitBase)
	{
		if (UWorld* ReachWorld = GetWorld())
		{
			if (UNavigationSystemV1* NavSys = FNavigationSystem::GetCurrent<UNavigationSystemV1>(ReachWorld))
			{
				if (const ANavigationData* NavData = NavSys->GetDefaultNavDataInstance())
				{
					const FVector FromPoint = UnitBase->GetMassActorLocation();
					const FVector After = DraggedWorkArea->GetActorLocation();
					FPathFindingQuery Query(nullptr, *NavData, FromPoint, After);
					Query.SetAllowPartialPaths(true);
					const FPathFindingResult ResultValue = NavSys->FindPathSync(Query, EPathFindingMode::Regular);

					if (!ResultValue.IsSuccessful() || !ResultValue.Path.IsValid())
					{
						bPlacementValid = false;
					}
				}
			}
		}
	}

	// DIAGNOSTICS (29.09.2026, user report "the Singularians build in the middle of the map"):
	// one line per AI drop, so the three possible causes can be told apart -
	// the anchor (marker vs. deposit vs. nearest own building), the
	// ring search (NormalSearchRadii up to 4000) and the defense push (5000). So far there
	// was only a line for main bases, ordinary buildings ran completely silently.
	// Measured is the path from the original drop point to the final position and the
	// distance to the nearest OWN base: if the AI really builds centrally, the second
	// value is large although an own base exists.
	if (bIsAi && DraggedWorkArea && UnitBase)
	{
		const FVector FinalState = DraggedWorkArea->GetActorLocation();
		double NearestOwnBaseSq = TNumericLimits<double>::Max();
		for (TActorIterator<ABuildingBase> ItDiag(GetWorld()); ItDiag; ++ItDiag)
		{
			ABuildingBase* OwnBase = *ItDiag;
			if (!IsValid(OwnBase) || !OwnBase->IsBase || OwnBase->TeamId != UnitBase->TeamId) continue;
			NearestOwnBaseSq = FMath::Min(NearestOwnBaseSq,
				(double)FVector::DistSquared2D(OwnBase->GetActorLocation(), FinalState));
		}
		const float ToBase = (NearestOwnBaseSq == TNumericLimits<double>::Max())
			? -1.f : FMath::Sqrt((float)NearestOwnBaseSq);

		const TCHAR* AnchorArt = !bDiagRelocated ? TEXT("KeineUmsetzung")
			: (bDiagUsedMarker ? TEXT("Marker")
			: (bDiagMainBase ? TEXT("Lagerstaette") : TEXT("EigenesGebaeude")));

	}

	// PLAYER: CORRECT INSTEAD OF DISCARD (31.10.2026). If the drop fails only due to distances -
	// too close to a resource, a deposit, a neighbour -, the area is moved to where
	// the rules are met and placed there. Previously the player lost the
	// build order if the mouse was too close to a resource on release, although the ghost
	// was already shown at the corrected spot. No-build zone and beacon remain hard reasons.
	if (!bPlacementValid && !bIsAi && !bIsNoBuildZone && !bNeedsBeaconOutOfRange)
	{
		const FVector Exit = DraggedWorkArea->GetActorLocation();
		for (int32 Passage = 0; Passage < 4 && !bPlacementValid; ++Passage)
		{
			PerformWorkAreaDistanceResolution(DraggedWorkArea, bWorkAreaIsSnapped);
			DraggedWorkArea->SetActorLocation(ComputeGroundedLocation(DraggedWorkArea, DraggedWorkArea->GetActorLocation()));
			bPlacementValid = EvaluatePlacement();
		}
		// If the area is stuck between several neighbours, search for the nearest free spot around.
		const FVector Pushed = DraggedWorkArea->GetActorLocation();
		static const float Radii[] = { 100.f, 200.f, 350.f, 500.f, 700.f, 1000.f };
		for (int32 R = 0; R < (int32)UE_ARRAY_COUNT(Radii) && !bPlacementValid; ++R)
		{
			for (int32 Step = 0; Step < 12 && !bPlacementValid; ++Step)
			{
				const float Angle = FMath::DegreesToRadians(30.f * Step);
				const FVector Probe = Pushed + FVector(FMath::Cos(Angle), FMath::Sin(Angle), 0.f) * Radii[R];
				DraggedWorkArea->SetActorLocation(ComputeGroundedLocation(DraggedWorkArea, Probe));
				bPlacementValid = EvaluatePlacement();
			}
		}
		if (!bPlacementValid)
		{
			DraggedWorkArea->SetActorLocation(Exit);
			EvaluatePlacement(); // Set flags for the messages below
		}
	}

	if (!bPlacementValid)
	{
		return RejectWorkAreaDrop(UnitBase, DraggedWorkArea, InDropWorkAreaFailedSound);
	}
	return {};
}

// Placement rules of extension areas: forced snap, overlap with the initiator, energy wall, wall span, height.
TOptional<bool> AExtendedControllerBase::PlaceExtensionWorkArea(AUnitBase* UnitBase, AWorkArea* DraggedWorkArea, bool bWorkAreaIsSnapped, USoundBase* InDropWorkAreaFailedSound)
{
	
	ABuildingBase* InitiatingBuilding = Cast<ABuildingBase>(UnitBase);
	if (!InitiatingBuilding)
	{
		if (AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(UnitBase))
		{
			InitiatingBuilding = Worker->Base;
		}
	}

	if (InitiatingBuilding)
	{
		const float SavedZ = DraggedWorkArea->GetActorLocation().Z;
		FVector SnappedLoc;
		FRotator SnappedRot;
		// Forced snap based on the current ghost position
		GetSnappedExtensionTransform(InitiatingBuilding, DraggedWorkArea->GetActorLocation(), SnappedLoc, SnappedRot, DraggedWorkArea->GetClass());
		
		SnappedLoc.Z = SavedZ; // Keep the ground height
		DraggedWorkArea->SetActorLocation(SnappedLoc);
		DraggedWorkArea->SetActorRotation(SnappedRot);
		DraggedWorkArea->ServerMeshRotationBuilding = SnappedRot;
	}

	// Abort on overlap with initiator
	if (InitiatingBuilding && InitiatingBuilding->ExtensionMovementAllowed)
	{
		TArray<AActor*> OverlappingActors;
		DraggedWorkArea->GetOverlappingActors(OverlappingActors);
		for (AActor* OA : OverlappingActors)
		{
			if (OA == InitiatingBuilding)
			{
				return RejectWorkAreaDrop(UnitBase, DraggedWorkArea, InDropWorkAreaFailedSound);
			}
		}
	}

	// The former path check via WallTrace (visibility ray) is removed: it also
	// blocked on units, rocks and vegetation. The wall span is checked below by
	// FindBlockerAlongWallSpan via the building geometry, connecting to a
	// target tower is checked by TryConnectEnergyWall itself.
	if (TryConnectEnergyWall(UnitBase, DraggedWorkArea, bWorkAreaIsSnapped))
	{
		return true;
	}

	// Height difference check for extensions
	FHitResult UnitHit, WAHit;
	FVector TraceStartOffset(0, 0, 1000.f);
	FVector TraceEndOffset(0, 0, -2000.f);
	FCollisionQueryParams TraceParams;
	TraceParams.AddIgnoredActor(UnitBase);
	TraceParams.AddIgnoredActor(DraggedWorkArea);
	// A corpse still standing on the spot would otherwise become the "ground" and fail the height check.
	for (TActorIterator<ABuildingBase> ItDead(GetWorld()); ItDead; ++ItDead)
	{
		if (IsDeadForPlacement(*ItDead)) TraceParams.AddIgnoredActor(*ItDead);
	}

	float UnitGroundZ = UnitBase->GetMassActorLocation().Z;
	float WAGroundZ = DraggedWorkArea->GetActorLocation().Z;

	if (GetWorld()->LineTraceSingleByChannel(UnitHit, UnitBase->GetMassActorLocation() + TraceStartOffset, UnitBase->GetMassActorLocation() + TraceEndOffset, ECC_WorldStatic, TraceParams))
	{
		UnitGroundZ = UnitHit.Location.Z;
	}

	if (GetWorld()->LineTraceSingleByChannel(WAHit, DraggedWorkArea->GetActorLocation() + TraceStartOffset, DraggedWorkArea->GetActorLocation() + TraceEndOffset, ECC_WorldStatic, TraceParams))
	{
		WAGroundZ = WAHit.Location.Z;
	}

	// CHECK THE WALL SPAN ON DROP TOO.
	//
	// The preview turned red, the tower could still be placed - the red
	// tint is purely visual, it prevents nothing. Reported on 22.09.2026.
	//
	// Collision-free, because building collision is disabled: the same helper as
	// while dragging, so display and rejection don't diverge again.
	if (ABuildingBase* HostTower = Cast<ABuildingBase>(UnitBase))
	{
		const FVector DropLocation = DraggedWorkArea->GetActorLocation();
		const float SpanWidth = WallPathHalfWidth * 2.f;

		TArray<AActor*> Ignore;
		Ignore.Add(DraggedWorkArea);
		Ignore.Add(HostTower);

		if (const AActor* Lock = FindBlockerAlongWallSpan(GetWorld(),
			HostTower->GetMassActorLocation(), DropLocation, SpanWidth, Ignore,
			HostTower->GetClass(), WallSpanClearance))
		{

			return RejectWorkAreaDrop(UnitBase, DraggedWorkArea, InDropWorkAreaFailedSound);
		}
	}

	// Use the same effective value as the red tint - see
	// GetEffectiveExtensionGroundZThreshold. Separate calculations diverged here once
	// before, with the result that the preview stayed green and the drop was still
	// discarded.
	const ABuildingBase* SourceBuilding = Cast<ABuildingBase>(UnitBase);
	float ZThreshold = GetEffectiveExtensionGroundZThreshold(SourceBuilding);
	if (bWorkAreaIsSnapped) { ZThreshold *= 2.f; }
	if (FMath::Abs(UnitGroundZ - WAGroundZ) > ZThreshold)
	{
		return RejectWorkAreaDrop(UnitBase, DraggedWorkArea, InDropWorkAreaFailedSound);
	}
	return {};
}

// The drop succeeded for a worker: finalize the area and send the worker (Shift = queue the next area).
TOptional<bool> AExtendedControllerBase::DispatchWorkerToDroppedArea(AUnitBase* UnitBase, AWorkArea* DraggedWorkArea, bool bIsExtensionArea)
{
	if (DropWorkAreaSound)
	{
		Client_PlaySound2D(DropWorkAreaSound);
	}

	// Capture the placement parameters BEFORE the worker is committed, so a Shift-chain
	// can re-arm an identical WorkArea (SpawnWorkAreaReplicated needs the same 7 params).
	TSubclassOf<AWorkArea> ChainWorkAreaClass         = DraggedWorkArea->GetClass();
	AWaypoint*             ChainWaypoint              = DraggedWorkArea->NextWaypoint;
	const FVector          ChainSpawnLocation         = DraggedWorkArea->GetActorLocation();
	const FBuildingCost    ChainConstructionCost      = DraggedWorkArea->ConstructionCost;
	const bool             ChainIsPaid                = DraggedWorkArea->IsPaid;
	TSubclassOf<AUnitBase> ChainConstructionUnitClass = DraggedWorkArea->ConstructionUnitClass;
	// Ghosts re-armed by a previous Shift-chain step do NOT dispatch the placing worker:
	// only the FIRST area of the chain sends the worker; the rest are auto-assigned.
	const bool             bChainedNoDispatch         = DraggedWorkArea->bSkipWorkerDispatchOnDrop;

	if (UnitBase->CurrentDraggedWorkArea)
	{
		Server_FinalizeWorkAreaPosition(UnitBase->CurrentDraggedWorkArea,
			UnitBase->CurrentDraggedWorkArea->GetActorTransform(), UnitBase);
	}

	if (bChainedNoDispatch)
	{
		// Shift-chain continuation: don't send THIS worker (it stays on the first area).
		// Enqueue the area into the build group with PlannedBuilding=false so the normal
		// ReachedBase -> HandleBaseArea -> SwitchBuildArea auto-assignment services it.
		// Mirror SendWorkerToWork's area commit + upfront pay (IsPaid areas charge at
		// placement; deferred !IsPaid areas charge at build start in HandleBuildArea).
		DraggedWorkArea->TeamId          = UnitBase->TeamId;
		DraggedWorkArea->PlannedBuilding = false; // keep claimable by SwitchBuildArea
		DraggedWorkArea->ControlTimer    = 0.f;
		DraggedWorkArea->AddAreaToGroup();
		if (AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(RTSGameMode))
		{
			if (DraggedWorkArea->IsPaid)
			{
				ResourceGameMode->ModifyResource(EResourceType::Primary,   UnitBase->TeamId, -DraggedWorkArea->ConstructionCost.PrimaryCost);
				ResourceGameMode->ModifyResource(EResourceType::Secondary, UnitBase->TeamId, -DraggedWorkArea->ConstructionCost.SecondaryCost);
				ResourceGameMode->ModifyResource(EResourceType::Tertiary,  UnitBase->TeamId, -DraggedWorkArea->ConstructionCost.TertiaryCost);
				ResourceGameMode->ModifyResource(EResourceType::Rare,      UnitBase->TeamId, -DraggedWorkArea->ConstructionCost.RareCost);
				ResourceGameMode->ModifyResource(EResourceType::Epic,      UnitBase->TeamId, -DraggedWorkArea->ConstructionCost.EpicCost);
				ResourceGameMode->ModifyResource(EResourceType::Legendary, UnitBase->TeamId, -DraggedWorkArea->ConstructionCost.LegendaryCost);
			}
		}
		UnitBase->CurrentDraggedWorkArea = nullptr;
	}
	else
	{
		SendWorkerToWork(UnitBase); // first area: dispatch worker, pay (if IsPaid), null CurrentDraggedWorkArea
	}

	// Shift-chain: immediately re-arm another WorkArea of the same type so the player can
	// keep placing. Stops when Shift is released or the team can no longer afford the next.
	// CurrentDraggedWorkArea is null here (cleared above), so SpawnWorkAreaReplicated spawns
	// a fresh ghost without destroying the placed area. The new ghost is flagged so its own
	// drop is treated as a chain continuation (worker not re-dispatched).
	if (IsShiftPressed && !bIsExtensionArea)
	{
		bool bCanAfford = true;
		if (ChainIsPaid)
		{
			if (AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(RTSGameMode))
			{
				bCanAfford = ResourceGameMode->CanAffordConstruction(ChainConstructionCost, UnitBase->TeamId);
			}
		}

		if (bCanAfford)
		{
			if (AWorkingUnitBase* WorkerUnit = Cast<AWorkingUnitBase>(UnitBase))
			{
				AWorkArea* NewGhost = WorkerUnit->SpawnWorkAreaReplicated(ChainWorkAreaClass, ChainWaypoint, ChainSpawnLocation,
					ChainConstructionCost, ChainIsPaid, ChainConstructionUnitClass, /*IsExtensionArea=*/false);
				if (NewGhost)
				{
					NewGhost->bSkipWorkerDispatchOnDrop = true;
				}
			}
		}
	}
	return true;
}


void AExtendedControllerBase::Server_DropWorkAreaForUnit_Implementation(AUnitBase* UnitBase, bool bWorkAreaIsSnapped, USoundBase* InDropWorkAreaFailedSound, FTransform ClientWorkAreaTransform)
{
	if (IsSpectatorController()) return; // Spectators may select, not command (IsSpectatorController).
	if (!UnitBase || !UnitBase->CurrentDraggedWorkArea || UnitBase->CurrentDraggedWorkArea->AreaDropped) return;
	
	UnitBase->CurrentDraggedWorkArea->SetActorTransform(ClientWorkAreaTransform);
	DropWorkAreaForUnit(UnitBase, bWorkAreaIsSnapped, InDropWorkAreaFailedSound);
}

void AExtendedControllerBase::DestroyWorkAreaOnServer_Implementation(AWorkArea* WorkArea)
{
	if (WorkArea) WorkArea->Destroy();;
}

void AExtendedControllerBase::DestroyWorkArea()
{
	// Use Hit (FHitResult) and GetHitResultUnderCursor
	// If you hit AWorkArea with WorkArea->Type == BuildArea
	// Destory the WorkArea
	
	 FHitResult HitResult;

	// Get the hit result under the cursor
	if (GetHitResultUnderCursor(ECC_Visibility, false, HitResult))
	{
		// Check if the hit actor is of type AWorkArea
		AWorkArea* WorkArea = Cast<AWorkArea>(HitResult.GetActor());

		if (WorkArea && WorkArea->Type == WorkAreaData::BuildArea && WorkArea->TeamId == SelectableTeamId) // Assuming EWorkAreaType is an enum with 'BuildArea'
		{
			// Destroy the WorkArea
			//WorkArea->Destroy();
			DestroyWorkAreaOnServer(WorkArea);
		}
	}
	
}

void AExtendedControllerBase::CancelAbilitiesIfNoBuilding(AUnitBase* Unit)
{

		if (Unit)
		{
			if (Unit->CurrentSnapshot.AbilityClass)
			{
				UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
				if (AbilityCDO && AbilityCDO->AbilityCanBeCanceled)
				{
					ABuildingBase* BuildingBase = Cast<ABuildingBase>(Unit);
					
					if (!BuildingBase || BuildingBase->CanMove)
					{
						if (AbilityCDO->AbilityIndicatorClass)
						{
							HandleAbilityIndicatorEnd(Unit);
						}
						CancelCurrentAbility(Unit);
					}
				}
			}
		}
}

void AExtendedControllerBase::DestroyDraggedArea_Implementation(AWorkingUnitBase* Worker)
{
	if(!Worker->CurrentDraggedWorkArea)
	{
		UE_LOG(LogRTSController, Error, TEXT("DraggedArea is null! Cannot Destroy."));
		return;
	}

	Worker->CurrentDraggedWorkArea->PlannedBuilding = true;
	Worker->CurrentDraggedWorkArea->ControlTimer = 0.f;
	Worker->CurrentDraggedWorkArea->RemoveAreaFromGroup();
	Worker->CurrentDraggedWorkArea->Destroy();
	Worker->CurrentDraggedWorkArea = nullptr;
	AUnitBase* Unit = Cast<AUnitBase>(Worker);
	
	if (Unit && Unit->IsWorker)
	{
		CancelCurrentAbility(Unit);
	}
}
