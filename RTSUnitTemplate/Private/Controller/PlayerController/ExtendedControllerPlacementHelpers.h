// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

// File-local placement helpers of the extended controller, shared by its split .cpp files (22.12.2026, moved
// unchanged from ExtendedControllerBase.cpp; static -> inline so every .cpp may include them). Private header:
// include it after the engine/plugin headers the including .cpp already pulls in.

namespace ExtendedControllerPlacement
{
namespace Detail {}
using namespace Detail;

inline bool IsDeadForPlacement(const AActor* Actor)
{
	const AUnitBase* Unit = Cast<AUnitBase>(Actor);
	if (!Unit)
	{
		return false;
	}
	return Unit->GetUnitState() == UnitData::Dead
		|| (Unit->Attributes && Unit->Attributes->GetHealth() <= 0.f);
}

// Helper: compute snap center/extent for any actor (works with ISMs too)
// Forward declaration: GatherBlockersByBounds needs it but comes before it.
inline bool GetActorBoundsForSnap(AActor* Actor, FVector& OutCenter, FVector& OutExtent);

namespace Detail
{
	/** What a placed building, or the building of a build area, does with resources. */
	inline EBaseType PlacementBaseType(const AActor* Actor)
	{
		if (const ABuildingBase* Building = Cast<ABuildingBase>(Actor))
		{
			return Building->BaseType;
		}
		const AWorkArea* Area = Cast<AWorkArea>(Actor);
		const ABuildingBase* Cdo = Area && Area->BuildingClass ? Area->BuildingClass->GetDefaultObject<ABuildingBase>() : nullptr;
		return Cdo ? Cdo->BaseType : EBaseType::None;
	}

	/** A resource place (Primary..Legendary work area). */
	inline bool IsResourcePlace(const AActor* Actor)
	{
		const AWorkArea* Area = Cast<AWorkArea>(Actor);
		if (!Area)
		{
			return false;
		}
		const WorkAreaData::WorkAreaType T = Area->Type;
		return T == WorkAreaData::Primary || T == WorkAreaData::Secondary || T == WorkAreaData::Tertiary
			|| T == WorkAreaData::Rare || T == WorkAreaData::Epic || T == WorkAreaData::Legendary;
	}

	/**
	 * Half-width an actor occupies on the ground for the spacing rules below: the larger of its snap radius
	 * (WorkArea mesh / ISM bounds, building box or capsule) and the capsule of the building - for a build
	 * area the building it will become, whose capsule is often larger than the area's mesh.
	 */
	inline float PlacementFootprintRadius(const AActor* Actor, float SnapRadius)
	{
		const ABuildingBase* Bld = Cast<ABuildingBase>(Actor);
		if (!Bld)
		{
			const AWorkArea* Area = Cast<AWorkArea>(Actor);
			Bld = Area && Area->BuildingClass ? Area->BuildingClass->GetDefaultObject<ABuildingBase>() : nullptr;
		}
		float R = SnapRadius;
		if (const UCapsuleComponent* Capsule = Bld ? Bld->FindComponentByClass<UCapsuleComponent>() : nullptr)
		{
			float CapsuleR = Capsule->GetScaledCapsuleRadius();
			if (Bld->MassActorBindingComponent)
			{
				CapsuleR += Bld->MassActorBindingComponent->AdditionalCapsuleRadius;
			}
			R = FMath::Max(R, CapsuleR);
		}
		return R;
	}

	/**
	 * Centre distance the dragged area must keep from a resource place (DenyPlacementCloseToResources):
	 * AWorkArea::ResourcePlacementDistance between the two footprints. 0 = no rule.
	 */
	inline float ResourceSpacing(const AWorkArea* Dragged, const AActor* Neighbor, float DragR, float NeighborR)
	{
		if (!Dragged || !Dragged->DenyPlacementCloseToResources || Dragged->ResourcePlacementDistance <= 0.f || !IsResourcePlace(Neighbor))
		{
			return 0.f;
		}
		return PlacementFootprintRadius(Dragged, DragR) + PlacementFootprintRadius(Neighbor, NeighborR) + Dragged->ResourcePlacementDistance;
	}

	/**
	 * Centre distance the dragged area must keep from Neighbor because of a base-type rule (snap radii DragR /
	 * NeighborR, widened to the footprints by PlacementFootprintRadius); 0 = no rule:
	 * - a Converter and a storing base: AWorkArea::ConverterStockGap between the footprints,
	 * - a Store Only base (stock) and a collecting place - Collect Only base, extractor (Collect Only Without
	 *   Worker), resource place, or the build area of one: AWorkArea::StockCollectorGap.
	 */
	inline float ConverterStockSpacing(const AWorkArea* Dragged, const AActor* Neighbor, float DragR, float NeighborR)
	{
		if (!Dragged || !Neighbor)
		{
			return 0.f;
		}
		const EBaseType Own = PlacementBaseType(Dragged);
		const EBaseType Other = PlacementBaseType(Neighbor);
		DragR = PlacementFootprintRadius(Dragged, DragR);
		NeighborR = PlacementFootprintRadius(Neighbor, NeighborR);
		float Spacing = 0.f;
		if (Dragged->ConverterStockGap > 0.f)
		{
			auto IsStock = [](EBaseType T) { return T == EBaseType::StoreOnly || T == EBaseType::CollectAndStore; };
			if ((Own == EBaseType::Converter && IsStock(Other)) || (IsStock(Own) && Other == EBaseType::Converter))
			{
				Spacing = DragR + NeighborR + Dragged->ConverterStockGap;
			}
		}
		if (Dragged->StockCollectorGap > 0.f)
		{
			auto IsCollecting = [](const AActor* Actor, EBaseType T)
			{
				return T == EBaseType::CollectOnly || T == EBaseType::CollectOnlyWithoutWorker || IsResourcePlace(Actor);
			};
			if ((Own == EBaseType::StoreOnly && IsCollecting(Neighbor, Other)) || (Other == EBaseType::StoreOnly && IsCollecting(Dragged, Own)))
			{
				Spacing = FMath::Max(Spacing, DragR + NeighborR + Dragged->StockCollectorGap);
			}
		}
		return Spacing;
	}
}

/**
 * Finds WorkAreas and buildings whose extent intersects a test box - WITHOUT collision.
 *
 * Why not BoxOverlapActors: it queries the collision response. As soon as buildings have
 * CollisionProfile = NoCollision (exactly that is wanted), it no longer reports them -
 * snapping would be dead and WorkAreas could be placed inside buildings. This version reads
 * the GEOMETRY via GetActorBoundsForSnap instead, which does not depend on collision:
 * for WorkAreas it comes from the mesh, for buildings from capsule radius and height. A capsule
 * on NoCollision keeps its dimensions.
 *
 * Deliberately iterates only over AWorkArea and ABuildingBase instead of all actors: only these
 * two should block placement, and the loop runs every frame during a drag
 * operation. Landscape and scenery would be filtered out again right away anyway.
 */
/**
 * Test box of the dragged area at a desired position.
 *
 * GetOverlappingActors is no use here: it reads the REGISTERED overlap events, and those
 * require collision on BOTH sides plus enabled overlap events. Buildings fulfil
 * that, WorkAreas do not - exactly why a WorkArea between two towers was never detected,
 * while a building was. With NoCollision on buildings the rest would drop out too.
 */
// Forward declarations: FindBlockerAlongWallSpan needs both but comes before them.
inline void GatherBlockersByBounds(UWorld* World, const FVector& TestCenter, const FVector& TestExtent,
                                   const TArray<AActor*>& ActorsToIgnore, TArray<AActor*>& OutActors);

namespace WallSpan
{
	/** One obstacle of the wall span test: the actor and its footprint shapes. */
	struct FObstacle
	{
		const AActor* Actor = nullptr;
		RTSUnitGeometry::FShapeSet Shapes;
	};

	/** Does the wall A-B come closer than Grenze to the footprint? (cheap circle pre-filter first) */
	inline bool Hits(const RTSUnitGeometry::FShapeSet& ShapeSet, const FVector2D& A, const FVector2D& B, float Limit)
	{
		if (!ShapeSet.bValid)
		{
			return false;
		}
		const FVector2D Axis(ShapeSet.BroadStart.X, ShapeSet.BroadStart.Y);
		const FVector2D AB = B - A;
		const float Len2 = AB.SizeSquared();
		const float T = Len2 > KINDA_SMALL_NUMBER ? FMath::Clamp(FVector2D::DotProduct(Axis - A, AB) / Len2, 0.f, 1.f) : 0.f;
		if ((Axis - (A + AB * T)).Size() > ShapeSet.BroadRadius + Limit)
		{
			return false;
		}
		return RTSUnitGeometry::SegmentDistanceToFootprint2D(ShapeSet, A, B) <= Limit;
	}

	/** Everything that can block a wall: living buildings (not of the towers' own kind) and build areas. */
	inline void Collect(UWorld* World, const TArray<AActor*>& ActorsToIgnore, UClass* BuildTypeTheEndPoints, TArray<FObstacle>& Out)
	{
		for (TActorIterator<ABuildingBase> It(World); It; ++It)
		{
			ABuildingBase* CandidateEntry = *It;
			if (!IsValid(CandidateEntry) || ActorsToIgnore.Contains(CandidateEntry) || IsDeadForPlacement(CandidateEntry))
			{
				continue;
			}

			// OTHER TOWERS OF THE SAME KIND ARE NO BLOCKER (22.09.2026): WallTowers by design stand
			// in a row, a third tower between two is the normal case.
			if (BuildTypeTheEndPoints && CandidateEntry->GetClass() == BuildTypeTheEndPoints)
			{
				continue;
			}

			FObstacle Entry;
			Entry.Actor = CandidateEntry;
			if (RTSUnitGeometry::BuildForUnit(CandidateEntry, Entry.Shapes))
			{
				Out.Add(MoveTemp(Entry));
			}
		}

		// Only build sites block; resource spots are no obstacles - the same rule as
		// in the placement check, otherwise the AI could no longer build next to resources at all.
		for (TActorIterator<AWorkArea> It(World); It; ++It)
		{
			AWorkArea* PlacedArea = *It;
			if (!IsValid(PlacedArea) || ActorsToIgnore.Contains(PlacedArea) || PlacedArea->Type != WorkAreaData::BuildArea || !PlacedArea->Mesh)
			{
				continue;
			}
			const FBoxSphereBounds Bounds = PlacedArea->Mesh->Bounds;
			FObstacle Entry;
			Entry.Actor = PlacedArea;
			RTSUnitGeometry::FShapeSet& ShapeSet = Entry.Shapes;
			ShapeSet.bBox = true;
			ShapeSet.BoxCenter = Bounds.Origin;
			ShapeSet.BoxRotation = FQuat::Identity;
			ShapeSet.BoxExtent = Bounds.BoxExtent;
			ShapeSet.BroadStart = FVector(Bounds.Origin.X, Bounds.Origin.Y, Bounds.Origin.Z - Bounds.BoxExtent.Z);
			ShapeSet.BroadEnd = FVector(Bounds.Origin.X, Bounds.Origin.Y, Bounds.Origin.Z + Bounds.BoxExtent.Z);
			ShapeSet.BroadRadius = FVector2D(Bounds.BoxExtent.X, Bounds.BoxExtent.Y).Size();
			ShapeSet.bValid = true;
			Out.Add(MoveTemp(Entry));
		}
	}
}

/**
 * Is there something on the SPAN between two towers that blocks the energy wall?
 *
 * This check was missing completely. All previous tests only look around the dragged tower
 * or around the drop point - the wall itself spans hundreds of units in between,
 * and nobody saw what stood there. That is why a wall could be drawn through a WorkArea.
 *
 * That it seemed to work for BUILDINGS was a side effect: they are big enough to touch the
 * tower area itself and so fell into the existing point check. WorkAreas are
 * smaller and slipped through.
 *
 * A box over the connecting line is checked, half as wide as SpanWidth. Deliberately
 * axis-aligned and thus somewhat generous: an exact rotated box would be more accurate, but an
 * overly generous lockout is the more harmless error here than a wall going through a building.
 */
inline const AActor* FindBlockerAlongWallSpan(UWorld* World, const FVector& FromLocation, const FVector& ToLocation,
                                              float SpanWidth, const TArray<AActor*>& ActorsToIgnore,
                                              UClass* BuildTypeTheEndPoints, float MarginValue)
{
	if (!World)
	{
		return nullptr;
	}

	// SAME GEOMETRY AS HOVER AND SNAP (01.10.2026, second pass).
	//
	// Before: an axis-aligned coarse box, then a CIRCLE with the largest XY dimension of the
	// visible actor bounds as radius. For an elongated or rotated building this
	// circle is much larger than the footprint - the wall counted as blocked although it visibly
	// ran past it. In addition, the actor bounds of ISM buildings were not where their image is.
	//
	// Now: span against capsule, BoxCollision box and mesh box (RTSUnitGeometry), each as a
	// rotated footprint, anchored at the Mass entity. Width = wall width, not area width.
	// The obstacle list is shared with the placement preview (WallSpan::Collect), which tests many spans at once.
	const FVector2D A(FromLocation.X, FromLocation.Y);
	const FVector2D B(ToLocation.X, ToLocation.Y);
	const float Limit = FMath::Max(0.f, SpanWidth * 0.5f + MarginValue);

	TArray<WallSpan::FObstacle> Obstacles;
	WallSpan::Collect(World, ActorsToIgnore, BuildTypeTheEndPoints, Obstacles);
	for (const WallSpan::FObstacle& Obstacle : Obstacles)
	{
		if (WallSpan::Hits(Obstacle.Shapes, A, B, Limit))
		{
			return Obstacle.Actor;
		}
	}
	return nullptr;
}

inline void GetDraggedTestBox(AWorkArea* Dragged, const FVector& AtLocation, FVector& OutCenter, FVector& OutExtent)
{
	OutCenter = AtLocation;
	OutExtent = FVector(50.f, 50.f, 50.f);
	if (!Dragged || !Dragged->Mesh)
	{
		return;
	}

	const FBoxSphereBounds B = Dragged->Mesh->CalcBounds(Dragged->Mesh->GetComponentTransform());
	// The mesh center can lie next to the actor point; the offset moves along.
	OutCenter = AtLocation + (B.Origin - Dragged->GetActorLocation());
	OutExtent = B.BoxExtent;
}

inline void GatherBlockersByBounds(UWorld* World, const FVector& TestCenter, const FVector& TestExtent,
                                   const TArray<AActor*>& ActorsToIgnore, TArray<AActor*>& OutActors)
{
	OutActors.Reset();
	if (!World)
	{
		return;
	}

	const FBox TestBox = FBox::BuildAABB(TestCenter, TestExtent);

	auto Check = [&](AActor* CandidateEntry)
	{
		if (!IsValid(CandidateEntry) || ActorsToIgnore.Contains(CandidateEntry) || IsDeadForPlacement(CandidateEntry))
		{
			return;
		}

		FVector Center, HalfExtent;
		if (!GetActorBoundsForSnap(CandidateEntry, Center, HalfExtent))
		{
			return;
		}

		if (TestBox.Intersect(FBox::BuildAABB(Center, HalfExtent)))
		{
			OutActors.Add(CandidateEntry);
		}
	};

	for (TActorIterator<AWorkArea> It(World); It; ++It)
	{
		Check(*It);
	}
	for (TActorIterator<ABuildingBase> It(World); It; ++It)
	{
		Check(*It);
	}
}

inline bool GetActorBoundsForSnap(AActor* Actor, FVector& OutCenter, FVector& OutExtent)
{
	if (!Actor)
	{
		return false;
	}

	// Prefer explicit mesh on WorkArea
	if (AWorkArea* WA = Cast<AWorkArea>(Actor))
	{
		if (WA->Mesh)
		{
			const FBoxSphereBounds B = WA->Mesh->CalcBounds(WA->Mesh->GetComponentTransform());
			OutCenter = B.Origin;
			OutExtent = B.BoxExtent;
			return true;
		}
	}

	// For buildings: approximate footprint as a square using the capsule radius (radius*2 side length)
	if (ABuildingBase* Bld = Cast<ABuildingBase>(Actor))
	{
		// MEASURE AT THE MASS ENTITY, NOT AT THE ACTOR (01.10.2026). For ISM buildings the
		// actor is not necessarily where the image is; capsule and box are therefore shifted by the offset
		// between actor and Mass anchor (RTSUnitGeometry::GetUnitAnchor).
		FVector MassOffset = FVector::ZeroVector;
		FVector MassAnchor;
		if (RTSUnitGeometry::GetUnitAnchor(Bld, MassAnchor))
		{
			MassOffset = MassAnchor - Bld->GetActorLocation();
		}

		// A BOX BEATS THE CAPSULE.
		//
		// The capsule radius is a rough substitute and for elongated or large buildings clearly
		// TOO SMALL - the wall span then visibly ran through a building without the check
		// finding anything. Whoever brings a box (component of type UBoxComponent or with the tag
		// "BoxCollision") thereby supplies the more honest measure; the capsule stays the fallback.
		for (UActorComponent* ComponentRef : Bld->GetComponents())
		{
			UBoxComponent* Box = Cast<UBoxComponent>(ComponentRef);
			if (!Box) continue;
			// The same box as hover and Mass fragment, not just any (trigger boxes or the like).
			if (Bld->BoxCollisionComponent && Box != Bld->BoxCollisionComponent) continue;

			OutCenter = Box->GetComponentLocation() + MassOffset;
			OutExtent = Box->GetScaledBoxExtent();
			return true;
		}

		if (UCapsuleComponent* Capsule = Bld->FindComponentByClass<UCapsuleComponent>())
		{
			float R = Capsule->GetScaledCapsuleRadius();
			if (Bld->MassActorBindingComponent)
			{
				R += Bld->MassActorBindingComponent->AdditionalCapsuleRadius;
			}
			OutCenter = Bld->GetActorLocation() + MassOffset;
			// Use radius for XY half-extents; keep Z from capsule half-height
			OutExtent.X = R;
			OutExtent.Y = R;
			OutExtent.Z = Capsule->GetScaledCapsuleHalfHeight();
			return true;
		}
	}

	// Otherwise, fall back to aggregate component bounds (works for ISM as well)
	const FBox CompBox = Actor->GetComponentsBoundingBox(/*bNonColliding=*/true);
	OutCenter = CompBox.GetCenter();
	OutExtent = CompBox.GetExtent();
	return true;
}


// ------------------------------------------------------------------------------------------

// The snap math of GetSnappedExtensionTransform with the host's location and bounds passed in, so the
// placement preview can evaluate thousands of cursor cells without fetching the bounds for each one.
inline void ComputeSnappedExtension(const ABuildingBase* Unit, const FVector& UnitLoc, float AbsX, float AbsY,
	const FVector& MouseLocation, FVector& OutLocation, FRotator& OutRotation, const float* SideDist = nullptr,
	float MirrorSideOffsetY = 0.f);

// Sideways mesh offset (ISM relative Y) of the extension an area builds - for ABuildingBase::bExtensionMirrorSideOffset.
inline float ExtensionMeshSideOffset(TSubclassOf<AWorkArea> ExtensionArea)
{
	const AWorkArea* AreaCDO = ExtensionArea ? ExtensionArea->GetDefaultObject<AWorkArea>() : nullptr;
	const AMassUnitBase* Ext = AreaCDO && AreaCDO->BuildingClass ? Cast<AMassUnitBase>(AreaCDO->BuildingClass->GetDefaultObject()) : nullptr;
	return Ext && Ext->ISMComponent ? static_cast<float>(Ext->ISMComponent->GetRelativeLocation().Y) : 0.f;
}

inline void ComputeSnappedExtension(const ABuildingBase* Unit, const FVector& UnitLoc, float AbsX, float AbsY,
	const FVector& MouseLocation, FVector& OutLocation, FRotator& OutRotation, const float* SideDist,
	float MirrorSideOffsetY)
{
    // Per side (+X, -X, +Y, -Y) when the host computes it from the meshes, else the one value per axis.
    auto DistX = [&](float Sign) { return SideDist ? (Sign >= 0.f ? SideDist[0] : SideDist[1]) : AbsX; };
    auto DistY = [&](float Sign) { return SideDist ? (Sign >= 0.f ? SideDist[2] : SideDist[3]) : AbsY; };
    FVector2D Delta2D(MouseLocation.X - UnitLoc.X, MouseLocation.Y - UnitLoc.Y);
    const float MouseDist = Delta2D.Size();

    float DesiredYaw = 0.f;
    FVector Offset(0.f, 0.f, 0.f);

    switch (Unit->ExtensionSnapMethod)
    {
        case EExtensionSnapMethod::Snap8Way:
            // 8-way (45°) logic
            {
                float AngleDeg = FMath::RadiansToDegrees(FMath::Atan2(Delta2D.Y, Delta2D.X));
                if (AngleDeg < 0) AngleDeg += 360.f;
                float SnappedAngle = FMath::RoundToFloat(AngleDeg / 45.f) * 45.f;
                DesiredYaw = (SnappedAngle >= 360.f) ? 0.f : SnappedAngle;
                
                float SnappedRad = FMath::DegreesToRadians(DesiredYaw);
                float CosA = FMath::Cos(SnappedRad), SinA = FMath::Sin(SnappedRad);
                float TargetX = (FMath::Abs(CosA) > 0.1f) ? (FMath::Sign(CosA) * DistX(CosA)) : 0.f;
                float TargetY = (FMath::Abs(SinA) > 0.1f) ? (FMath::Sign(SinA) * DistY(SinA)) : 0.f;

                float Dist = Unit->ExtensionMovementAllowed ? FMath::Min(MouseDist, FVector2D(TargetX, TargetY).Size()) : FVector2D(TargetX, TargetY).Size();
                Offset = FVector(CosA * Dist, SinA * Dist, 0.f);
            }
            break;

        case EExtensionSnapMethod::Snap4Way:
            // 4-way (90°) logic
            if (FMath::Abs(Delta2D.X) >= FMath::Abs(Delta2D.Y)) {
                float SignX = (Delta2D.X >= 0.f) ? 1.f : -1.f;
                Offset.X = SignX * (Unit->ExtensionMovementAllowed ? FMath::Min(FMath::Abs(Delta2D.X), DistX(SignX)) : DistX(SignX));
                DesiredYaw = (SignX > 0.f) ? 0.f : 180.f;
            } else {
                float SignY = (Delta2D.Y >= 0.f) ? 1.f : -1.f;
                Offset.Y = SignY * (Unit->ExtensionMovementAllowed ? FMath::Min(FMath::Abs(Delta2D.Y), DistY(SignY)) : DistY(SignY));
                DesiredYaw = (SignY > 0.f) ? 90.f : 270.f;
            }
            break;

        case EExtensionSnapMethod::Snap2Way:
        case EExtensionSnapMethod::Snap1Way:
            // Axis snap based on the dominant ExtensionOffset
            {
                bool bIsXAxis = FMath::Abs(Unit->ExtensionOffset.X) >= FMath::Abs(Unit->ExtensionOffset.Y);
                if (bIsXAxis) {
                    float SignX = (Unit->ExtensionSnapMethod == EExtensionSnapMethod::Snap1Way) 
                        ? FMath::Sign(Unit->ExtensionOffset.X) 
                        : ((Delta2D.X >= 0.f) ? 1.f : -1.f);
                    if (SignX == 0.f) SignX = 1.f;
                    Offset.X = SignX * (Unit->ExtensionMovementAllowed ? FMath::Min(FMath::Abs(Delta2D.X), DistX(SignX)) : DistX(SignX));
                    DesiredYaw = (SignX > 0.f) ? 0.f : 180.f;
                } else {
                    float SignY = (Unit->ExtensionSnapMethod == EExtensionSnapMethod::Snap1Way) 
                        ? FMath::Sign(Unit->ExtensionOffset.Y) 
                        : ((Delta2D.Y >= 0.f) ? 1.f : -1.f);
                    if (SignY == 0.f) SignY = 1.f;
                    Offset.Y = SignY * (Unit->ExtensionMovementAllowed ? FMath::Min(FMath::Abs(Delta2D.Y), DistY(SignY)) : DistY(SignY));
                    DesiredYaw = (SignY > 0.f) ? 90.f : 270.f;
                }
            }
            break;

        case EExtensionSnapMethod::None:
        default:
            Offset = Unit->ExtensionOffset;
            DesiredYaw = 0.f;
            break;
    }

    // ExtensionRotationOffset applies in BOTH paths.
    //
    // So far it was only applied in the worker path (WorkingUnitBase.cpp, "DesiredYaw +=
    // Unit->ExtensionRotationOffset"), not here in the player path. The build area dragged by the player
    // was therefore rotated by exactly this offset, while the building created from it
    // stood correctly - its rotation runs via the worker path.
    DesiredYaw += Unit->ExtensionRotationOffset;

    OutLocation = UnitLoc + Offset;
    OutRotation = FRotator(0.f, DesiredYaw, 0.f);

    // bExtensionMirrorSideOffset: on the turned sides (-X, -Y) the mesh's sideways offset would point the other way -
    // move the extension back by twice that offset, so it lies in the same world direction on both sides.
    if (!FMath::IsNearlyZero(MirrorSideOffsetY))
    {
        const float Side = FRotator::NormalizeAxis(DesiredYaw - Unit->ExtensionRotationOffset);
        const bool bTurnedSide = FMath::Abs(Side) > 135.f || (Side < -45.f && Side > -135.f);
        if (bTurnedSide)
        {
            OutLocation -= OutRotation.RotateVector(FVector::RightVector) * (2.f * MirrorSideOffsetY);
        }
    }
}
}
