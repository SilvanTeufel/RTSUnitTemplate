// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AExtendedControllerBase: work-area snapping, ground/landscape traces, overlap resolution (split from ExtendedControllerBase.cpp, 22.12.2026 - no logic change).

#include "Controller/PlayerController/ExtendedControllerBase.h"
#include "Core/RTSLog.h"
#include "HAL/IConsoleManager.h"
#include "LandscapeProxy.h"
#include "System/RTSBeaconSubsystem.h"
#include "Controller/PlayerController/CameraControllerBase.h" // LUX-ANPASSUNG (16.08.2026): for the direct-control exception on FMassStopWhileAimingTag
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
#include "NavigationData.h"   // FPathFindingQuery / IsPartial - only for the building-site diagnostics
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


FVector AExtendedControllerBase::ComputeGroundedLocation(AWorkArea* DraggedArea, const FVector& DesiredLocation) const
{
	if (!DraggedArea) return DesiredLocation;

	UStaticMeshComponent* MeshComponent = DraggedArea->FindComponentByClass<UStaticMeshComponent>();
	if (!MeshComponent)
	{
		return DesiredLocation; // No mesh, use desired location as-is
	}

	// Use current bounds to understand bottom offset from actor location
	const FBoxSphereBounds MeshBounds = MeshComponent->CalcBounds(MeshComponent->GetComponentTransform());
	const float HalfHeight = MeshBounds.BoxExtent.Z;
	const float CurrentBottomZ = MeshBounds.Origin.Z - HalfHeight;
	const float OffsetActorToBottom = CurrentBottomZ - DraggedArea->GetActorLocation().Z; // how far below actor loc the mesh bottom currently is

	// Trace straight down from above the desired XY to find ground (Landscape only)
	const FVector TraceStart = FVector(DesiredLocation.X, DesiredLocation.Y, DesiredLocation.Z + 2000.f);
	const FVector TraceEnd   = FVector(DesiredLocation.X, DesiredLocation.Y, DesiredLocation.Z - 10000.f);

	FHitResult Hit;
	FVector Result = DesiredLocation;
	if (UWorld* World = DraggedArea->GetWorld())
	{
		FCollisionQueryParams Params(FName(TEXT("WorkArea_GroundTrace")), true, DraggedArea);
		// Ignore all WorkAreas so we hit world
		for (TActorIterator<AWorkArea> It(World); It; ++It)
		{
			Params.AddIgnoredActor(*It);
		}

		// Iteratively ignore non-landscape hits until we find Landscape or no hit
		const int32 MaxTries = 8;
		int32 Tries = 0;
		FCollisionQueryParams LocalParams = Params;
		FVector LocalStart = TraceStart;
		FVector LocalEnd = TraceEnd;
		FString LastHit = TEXT("nichts");
		while (Tries < MaxTries && World->LineTraceSingleByChannel(Hit, LocalStart, LocalEnd, ECC_Visibility, LocalParams))
		{
			if (RTSGround::IsGround(Hit.GetActor()))
			{
				Result.Z = Hit.ImpactPoint.Z - OffsetActorToBottom;
				return Result;
			}
			// Not a landscape: ignore and continue tracing further down from just below this hit
			LastHit = Hit.GetActor() ? Hit.GetActor()->GetClass()->GetName() : TEXT("<ohne Aktor>");
			LocalParams.AddIgnoredActor(Hit.GetActor());
			LocalStart = Hit.ImpactPoint - FVector(0.f, 0.f, 1.f);
			++Tries;
		}

		// FALLBACK: no landscape hit in MaxTries attempts.
		//
		// Previously DesiredLocation was returned unchanged here - so the
		// ACTOR LOCATION lands at the desired height instead of the mesh BOTTOM EDGE, and the mesh is stuck
		// in the ground by OffsetActorToBottom. That is exactly the reported "started too low": it
		// only happens when the ray fails, which is why the preview was usually right.
		// A ray fails here when eight non-landscape hits lie on top of each other -
		// PCG volumes intercept ECC_Visibility and are the known case for it.
		//
		// Now at least the same computation as on a hit is applied, just with the
		// desired height as ground. That is not as good as a real hit, but it puts the
		// bottom edge on the ground instead of the pivot.
		Result.Z = DesiredLocation.Z - OffsetActorToBottom;

	}
	return Result;
}


AActor* AExtendedControllerBase::CheckForSnapOverlap(AWorkArea* DraggedActor, const FVector& TestLocation)
{
	if (!DraggedActor) return nullptr;

	// Get the bounding box of DraggedActor’s mesh
	UStaticMeshComponent* DraggedMesh = DraggedActor->FindComponentByClass<UStaticMeshComponent>();
	if (!DraggedMesh) return nullptr;

	FBoxSphereBounds DraggedBounds = DraggedMesh->CalcBounds(DraggedMesh->GetComponentTransform());
	FVector Extent = DraggedBounds.BoxExtent; // half-size
	// We'll test with a BoxOverlap at the new position
	TArray<AActor*> OverlappedActors;

	// Via the geometry instead of collision - see GatherBlockersByBounds.
	GatherBlockersByBounds(GetWorld(), TestLocation, Extent, TArray<AActor*>(), OverlappedActors);
	const bool bAnyOverlap = OverlappedActors.Num() > 0;

	if (bAnyOverlap)
	{
		for (AActor* Overlapped : OverlappedActors)
		{
			if (!Overlapped || Overlapped == DraggedActor)
				continue;

			// If it’s a WorkArea or Building, it's a snap-relevant overlap
			if (Cast<AWorkArea>(Overlapped) || Cast<ABuildingBase>(Overlapped))
			{
				return Overlapped; // Return the first relevant overlap
			}
		}
	}

	return nullptr; // No relevant overlaps
}


void AExtendedControllerBase::SnapToActor(AWorkArea* DraggedActor, AActor* OtherActor, UStaticMeshComponent* OtherMesh)
{
    if (!DraggedActor || !OtherActor || DraggedActor == OtherActor)
        return;

    // Throttle initiating a new snap target to avoid flicker
    const float Now = (GetWorld() ? GetWorld()->GetTimeSeconds() : 0.f);
    const bool bTryingNewTarget = (CurrentSnapActor != OtherActor);
    if (bTryingNewTarget && Now < NextAllowedSnapTime)
    {
        return;
    }

    // 1) Get the dragged mesh
    UStaticMeshComponent* DraggedMesh = DraggedActor->Mesh;
    if (!DraggedMesh)
    {
        return;
    }

    // 2) Compute each actor's bounds in world space
    const FBoxSphereBounds DraggedBounds = DraggedMesh->CalcBounds(DraggedMesh->GetComponentTransform());
    const FVector DraggedCenter = DraggedBounds.Origin;
    const FVector DraggedExtent = DraggedBounds.BoxExtent; // half-size in X, Y, Z
    const FVector CenterToActorOffset = DraggedCenter - DraggedActor->GetActorLocation(); // place actor so mesh center lands where we compute

    FVector OtherCenter, OtherExtent;
    if (OtherMesh)
    {
        const FBoxSphereBounds OtherBounds = OtherMesh->CalcBounds(OtherMesh->GetComponentTransform());
        OtherCenter = OtherBounds.Origin;
        OtherExtent = OtherBounds.BoxExtent;
    }
    else
    {
        if (!GetActorBoundsForSnap(OtherActor, OtherCenter, OtherExtent))
        {
            return;
        }
    }

    // Determine effective gap (allow per-building adjustment)
    float EffectiveGap = SnapGap;
    ABuildingBase* TargetBuilding = Cast<ABuildingBase>(OtherActor);
    if (TargetBuilding)
    {
        EffectiveGap = FMath::Max(0.f, SnapGap + TargetBuilding->SnapGapAdjustment);

        // Treat the building like a cube with length/width = CapsuleRadius*2.
        // Use the capsule as the footprint when available and take actor location as center.
        if (UCapsuleComponent* Capsule = TargetBuilding->FindComponentByClass<UCapsuleComponent>())
        {
            float R = Capsule->GetScaledCapsuleRadius();
            if (TargetBuilding->MassActorBindingComponent)
            {
                R += TargetBuilding->MassActorBindingComponent->AdditionalCapsuleRadius;
            }
            OtherExtent.X = R;
            OtherExtent.Y = R;
            OtherCenter = TargetBuilding->GetMassActorLocation();
        }
    }

    // Prevent vertical/on-top stacking: compute a "too close" threshold based on target footprint
    float TooCloseThreshold = 0.f;
    {
        float CandidateRadius = FMath::Max(OtherExtent.X, OtherExtent.Y);
        if (TargetBuilding)
        {
            if (UCapsuleComponent* Capsule = TargetBuilding->FindComponentByClass<UCapsuleComponent>())
            {
                CandidateRadius = Capsule->GetScaledCapsuleRadius();
                if (TargetBuilding->MassActorBindingComponent)
                {
                    CandidateRadius += TargetBuilding->MassActorBindingComponent->AdditionalCapsuleRadius;
                }
            }
        }
        TooCloseThreshold = CandidateRadius * (2.f / 3.f);
    }

    // 3) Mouse reference on ground
    FVector Ref = DraggedActor->GetActorLocation();
    {
        FHitResult CursorHit;
        if (GetHitResultUnderCursor(ECC_Visibility, false, CursorHit))
        {
            Ref = CursorHit.Location;
        }
        else
        {
            // Fallback: deproject and trace to ground
            FVector MousePos, MouseDir;
            if (DeprojectMousePositionToWorld(MousePos, MouseDir))
            {
                const FVector TraceStart = MousePos;
                const FVector TraceEnd = TraceStart + MouseDir * 1000000.f;
                FCollisionQueryParams Params;
                for (TActorIterator<AWorkArea> It(GetWorld()); It; ++It)
                {
                    Params.AddIgnoredActor(*It);
                }
                FHitResult GroundHit;
                if (GetWorld() && GetWorld()->LineTraceSingleByChannel(GroundHit, TraceStart, TraceEnd, ECC_Visibility, Params))
                {
                    Ref = GroundHit.Location;
                }
            }
        }
    }

    // Constrain reference to NavMesh; if not on nav, do not move (freeze)
    if (UWorld* World = GetWorld())
    {
        if (UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(World))
        {
            FNavLocation NavLoc;
            if (NavSys->ProjectPointToNavigation(Ref, NavLoc, FVector(100.f,100.f,300.f)))
            {
                Ref = NavLoc.Location;
            }
            else
            {
                return; // cursor not over navmesh; stop snapping/moving
            }
        }
    }

    // 4) Dynamic release: based on MOUSE to TARGET center
    const float DragXY = FMath::Max(DraggedExtent.X, DraggedExtent.Y);
    const float OtherXY = FMath::Max(OtherExtent.X, OtherExtent.Y);
    const float ReleaseThreshold = DragXY + OtherXY + 150.f;
    const float MouseToTarget = FVector::Dist2D(Ref, OtherCenter);
    const float NowTime = (GetWorld() ? GetWorld()->GetTimeSeconds() : 0.f);

    // Debounced unsnap: require sustained time beyond release threshold
    if (MouseToTarget > ReleaseThreshold)
    {
        if (LastBeyondReleaseTime < 0.f)
        {
            LastBeyondReleaseTime = NowTime;
        }
        const float Elapsed = NowTime - LastBeyondReleaseTime;
        if (Elapsed >= UnsnapGraceSeconds)
        {
            if (CurrentSnapActor == OtherActor) { CurrentSnapActor = nullptr; }
            WorkAreaIsSnapped = false;
            LastBeyondReleaseTime = -1.f;
            // Immediately move dragged area to follow the cursor so it visually releases this frame
            FVector Desired = FVector(Ref.X, Ref.Y, DraggedActor->GetActorLocation().Z + DraggedAreaZOffset);
            const FVector GroundedFree = ComputeGroundedLocation(DraggedActor, Desired);
            DraggedActor->SetActorLocation(GroundedFree);
            return;
        }
        else
        {
            // Keep snapping while grace period not elapsed
            // Fall through to compute snap position
        }
    }
    else
    {
        // Back within threshold, reset timer
        LastBeyondReleaseTime = -1.f;
    }

    // If this is a new target, apply an acquire hysteresis (tighter threshold) to commit the snap
    const float AcquireThreshold = ReleaseThreshold * FMath::Clamp(AcquireHysteresisFactor, 0.1f, 1.0f);
    if (bTryingNewTarget && MouseToTarget > AcquireThreshold)
    {
        return;
    }

    // 5) Axis-aligned snapping (consistent gap, corrected for actor/center offset)
    FVector SnappedActorLocation = DraggedActor->GetActorLocation();

    const float XOffset = DraggedExtent.X + OtherExtent.X + EffectiveGap;
    const float YOffset = DraggedExtent.Y + OtherExtent.Y + EffectiveGap;

    const float dx = FMath::Abs(Ref.X - OtherCenter.X);
    const float dy = FMath::Abs(Ref.Y - OtherCenter.Y);

    FVector DesiredCenter = DraggedCenter; // start from current center
    if (dx < dy)
    {
        // Closer on X, keep same X to align columns
        DesiredCenter.X = OtherCenter.X;
        // Offset Y so they’re side-by-side, choose side from reference point
        const float SignY = (Ref.Y >= OtherCenter.Y) ? 1.f : -1.f;
        DesiredCenter.Y = OtherCenter.Y + SignY * YOffset;
    }
    else
    {
        // Closer on Y, keep same Y to align rows
        DesiredCenter.Y = OtherCenter.Y;
        // Offset X side from reference point
        const float SignX = (Ref.X >= OtherCenter.X) ? 1.f : -1.f;
        DesiredCenter.X = OtherCenter.X + SignX * XOffset;
    }

    // Convert desired center to actor location
    SnappedActorLocation.X = DesiredCenter.X - CenterToActorOffset.X;
    SnappedActorLocation.Y = DesiredCenter.Y - CenterToActorOffset.Y;

    // Safety: if the resulting center is still too close to the target center, push out along the dominant axis
    {
        const FVector ResultingCenter = FVector(
            SnappedActorLocation.X + CenterToActorOffset.X,
            SnappedActorLocation.Y + CenterToActorOffset.Y,
            0.f);
        const float CenterDist2D = FVector::Dist2D(ResultingCenter, FVector(OtherCenter.X, OtherCenter.Y, 0.f));
        if (CenterDist2D < TooCloseThreshold)
        {
            if (dx < dy)
            {
                // We aligned X to target; push along Y further
                const float SignY = (Ref.Y >= OtherCenter.Y) ? 1.f : -1.f;
                DesiredCenter.Y = OtherCenter.Y + SignY * (YOffset + (TooCloseThreshold - CenterDist2D));
            }
            else
            {
                // We aligned Y to target; push along X further
                const float SignX = (Ref.X >= OtherCenter.X) ? 1.f : -1.f;
                DesiredCenter.X = OtherCenter.X + SignX * (XOffset + (TooCloseThreshold - CenterDist2D));
            }
            SnappedActorLocation.X = DesiredCenter.X - CenterToActorOffset.X;
            SnappedActorLocation.Y = DesiredCenter.Y - CenterToActorOffset.Y;
        }
    }

    // Ensure snapped position lies on NavMesh; if not, do not move (freeze)
    if (UWorld* World = GetWorld())
    {
        if (UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(World))
        {
            FNavLocation NavLoc;
            if (NavSys->ProjectPointToNavigation(SnappedActorLocation, NavLoc, FVector(100.f,100.f,300.f)))
            {
                // Use projected XY from navmesh
                SnappedActorLocation.X = NavLoc.Location.X;
                SnappedActorLocation.Y = NavLoc.Location.Y;
            }
            else
            {
                return; // final snapped spot not on navmesh
            }
        }
    }

    const FVector GroundedSnap = ComputeGroundedLocation(DraggedActor, SnappedActorLocation);

    // ---- Validate collision BEFORE committing placement ----
    // Prepare arrays for overlap query
    TArray<AActor*> ActorsToIgnore;
    ActorsToIgnore.Add(DraggedActor);
    ActorsToIgnore.Add(OtherActor);

    TArray<AActor*> OverlappingActors;
    bool bWouldOverlap = false;

    // Perform box overlap at the prospective snapped position using the dragged actor's half-extents
    {
        // Inflate extents by SnapGap so we respect the required clearance in XY
        const FVector InflatedExtent(DraggedExtent.X + SnapGap, DraggedExtent.Y + SnapGap, DraggedExtent.Z);
        // Build explicit object type filters (WorldStatic, WorldDynamic, PhysicsBody, Pawn)
        TArray<TEnumAsByte<EObjectTypeQuery>> ObjectTypes;
        ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECollisionChannel::ECC_WorldStatic));
        ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECollisionChannel::ECC_WorldDynamic));
        ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECollisionChannel::ECC_PhysicsBody));
        ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECollisionChannel::ECC_Pawn));

        // Test around the prospective mesh center (actor location + center offset)
        const FVector ProspectiveCenter = GroundedSnap + CenterToActorOffset;

        // Via the geometry instead of collision - see GatherBlockersByBounds.
        GatherBlockersByBounds(GetWorld(), ProspectiveCenter, InflatedExtent, ActorsToIgnore, OverlappingActors);
        const bool bSuccess = OverlappingActors.Num() > 0;

        if (bSuccess)
        {
            for (AActor* Overlapped : OverlappingActors)
            {
                if (!Overlapped || Overlapped == DraggedActor || Overlapped == OtherActor || RTSGround::IsGround(Overlapped))
                {
                    continue;
                }
                if (Cast<AWorkArea>(Overlapped) || Cast<ABuildingBase>(Overlapped))
                {
                    bWouldOverlap = true;
                    break;
                }
            }
        }
    }

    if (!bWouldOverlap)
    {
        // Safe to place: commit the snapped location
        DraggedActor->SetActorLocation(GroundedSnap);
        WorkAreaIsSnapped = true;

        const bool bWasDifferentTarget = (CurrentSnapActor != OtherActor);
        CurrentSnapActor = OtherActor;
        if (bWasDifferentTarget)
        {
            const float NowLocal = (GetWorld() ? GetWorld()->GetTimeSeconds() : 0.f);
            NextAllowedSnapTime = NowLocal + FMath::Max(0.f, SnapCooldownSeconds);
        }
    }
    else
    {
        // Invalid snap: immediately unsnap and move to a free, grounded cursor position
        WorkAreaIsSnapped = false;
        if (CurrentSnapActor == OtherActor)
        {
            CurrentSnapActor = nullptr;
        }

        // Follow the cursor without snapping so we never leave the actor overlapping this frame
        FVector FreeDesired = FVector(Ref.X, Ref.Y, DraggedActor->GetActorLocation().Z + DraggedAreaZOffset);
        const FVector FreeGrounded = ComputeGroundedLocation(DraggedActor, FreeDesired);
        DraggedActor->SetActorLocation(FreeGrounded);
    }
}


// ---------------- Simplified helper implementations for MoveWorkArea_Local ----------------

bool AExtendedControllerBase::TraceMouseToGround(FVector& OutMouseGround, FHitResult& OutHit) const
{
    OutMouseGround = FVector::ZeroVector;

    FVector MousePosition, MouseDirection;
    if (!DeprojectMousePositionToWorld(MousePosition, MouseDirection))
    {
        return false;
    }

    const FVector Start = MousePosition;
    const FVector End = Start + MouseDirection * 1000000.f;

    FCollisionQueryParams Params(SCENE_QUERY_STAT(MoveWorkAreaTrace), true);
    Params.bTraceComplex = true;

    // Ignore all actors of class AWorkArea
    for (TActorIterator<AWorkArea> It(GetWorld()); It; ++It)
    {
        Params.AddIgnoredActor(*It);
    }

    if (!GetWorld()->LineTraceSingleByChannel(OutHit, Start, End, ECC_Visibility, Params))
    {
        return false;
    }

    if (UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(GetWorld()))
    {
        FNavLocation NavLoc;
        if (NavSys->ProjectPointToNavigation(OutHit.Location, NavLoc, FVector(100.f, 100.f, 300.f)))
        {
            OutMouseGround = NavLoc.Location;
            return true;
        }
    }

    return false;
}

bool AExtendedControllerBase::TraceMouseToLandscape(FVector& OutPoint, FHitResult& OutHit, ECollisionChannel Channel) const
{
	OutPoint = FVector::ZeroVector;
	UWorld* WorldPtr = GetWorld();
	if (!WorldPtr) return false;

	FVector MouseScreenPos, MouseWorldDirection;
	if (!DeprojectMousePositionToWorld(MouseScreenPos, MouseWorldDirection)) return false;

	FCollisionQueryParams Params(SCENE_QUERY_STAT(TraceMouseToLandscape), true);
	Params.bTraceComplex = true;
	for (TActorIterator<AWorkArea> It(WorldPtr); It; ++It) { Params.AddIgnoredActor(*It); }

	// Loop instead of LineTraceMultiByChannel: the multi stops at the FIRST blocking hit,
	// so the landscape behind it never appears in the list. Measured: Treffer=0 Getroffen=None
	// as soon as the cursor was over the building - and because the caller then returns early,
	// the marker stayed stuck on the building. So every non-landscape hit goes onto the
	// ignore list and the ray continues.
	const FVector SegmentEnd = MouseScreenPos + MouseWorldDirection * 1000000.f;
	for (int32 AttemptIndex = 0; AttemptIndex < 12; ++AttemptIndex)
	{
		FHitResult TraceHit;
		if (!WorldPtr->LineTraceSingleByChannel(TraceHit, MouseScreenPos, SegmentEnd, Channel, Params))
		{
			return false;
		}
		if (RTSGround::IsGround(TraceHit.GetActor()))
		{
			OutHit = TraceHit;
			OutPoint = TraceHit.Location;
			return true;
		}
		if (!TraceHit.GetActor())
		{
			return false;
		}
		Params.AddIgnoredActor(TraceHit.GetActor());
	}
	return false;
}

bool AExtendedControllerBase::SnapPointToLandscape(FVector InPoint, FVector& OutPoint, ECollisionChannel Channel) const
{
	OutPoint = InPoint;
	UWorld* WorldPtr = GetWorld();
	if (!WorldPtr)
	{
		return false;
	}

	// Vertically from above instead of along the mouse ray: if the cursor is over a
	// unit, the hit lies on ITS roof - the point below it is exactly the spot the
	// player means. Multiple hits, because units may still lie between start and ground.
	const FVector Start = InPoint + FVector(0.f, 0.f, 20000.f);
	const FVector SegmentEnd  = InPoint - FVector(0.f, 0.f, 50000.f);

	FCollisionQueryParams Params(SCENE_QUERY_STAT(SnapPointToLandscape), true);
	Params.bTraceComplex = true;

	// Same loop as in TraceMouseToLandscape - for the same reason: a multi trace ends at the
	// first blocker, and from above that is the unit's roof, not the ground beneath.
	for (int32 AttemptIndex = 0; AttemptIndex < 12; ++AttemptIndex)
	{
		FHitResult TraceHit;
		if (!WorldPtr->LineTraceSingleByChannel(TraceHit, Start, SegmentEnd, Channel, Params))
		{
			return false;
		}
		if (RTSGround::IsGround(TraceHit.GetActor()))
		{
			OutPoint = TraceHit.Location;
			return true;
		}
		if (!TraceHit.GetActor())
		{
			return false;
		}
		Params.AddIgnoredActor(TraceHit.GetActor());
	}

	return false;
}

bool AExtendedControllerBase::TraceMouseToHorizontalPlane(float PlaneZ, FVector& OutPoint) const
{
	// Intersection of the mouse ray with a HORIZONTAL plane instead of the terrain.
	//
	// TraceMouseToGround shoots against the landscape: on raised ground the ray hits
	// earlier, so the point drifts toward the camera. When dragging a formation over a
	// hill, the drawn line shifted with the terrain height. A fixed plane
	// keeps the XY position exactly where the mouse cursor is.
	FVector MouseWorldLocation, MouseWorldDirection;
	if (!DeprojectMousePositionToWorld(MouseWorldLocation, MouseWorldDirection))
	{
		return false;
	}

	// If the ray is (almost) parallel to the plane, there is no usable intersection.
	if (FMath::IsNearlyZero(MouseWorldDirection.Z, 1e-4f))
	{
		return false;
	}

	const float SegmentLength = (PlaneZ - MouseWorldLocation.Z) / MouseWorldDirection.Z;
	if (SegmentLength <= 0.f)
	{
		return false;
	}

	OutPoint = MouseWorldLocation + MouseWorldDirection * SegmentLength;
	return true;
}

bool AExtendedControllerBase::MaintainOrReleaseCurrentSnap(AWorkArea* DraggedWorkArea, const FVector& MouseGround, bool bHit)
{
    if (!CurrentSnapActor)
    {
        return false; // nothing to maintain
    }

    if (!IsValid(CurrentSnapActor))
    {
        CurrentSnapActor = nullptr;
        WorkAreaIsSnapped = false;
        return false;
    }

    if (!bHit)
    {
        return false;
    }

    FVector OtherCenter, OtherExtent;
    if (!GetActorBoundsForSnap(CurrentSnapActor, OtherCenter, OtherExtent))
    {
        CurrentSnapActor = nullptr;
        WorkAreaIsSnapped = false;
        return false;
    }

    const UStaticMeshComponent* DragMesh = DraggedWorkArea ? DraggedWorkArea->Mesh : nullptr;
    const FBoxSphereBounds DragBounds = DragMesh ? DragMesh->CalcBounds(DragMesh->GetComponentTransform()) : FBoxSphereBounds();
    const FVector DragExtent = DragBounds.BoxExtent;

    const float DragXY = FMath::Max(DragExtent.X, DragExtent.Y);
    const float OtherXY = FMath::Max(OtherExtent.X, OtherExtent.Y);
    const float ReleaseThreshold = DragXY + OtherXY + 150.f;

    const float MouseToSnapTarget = FVector::Dist2D(MouseGround, OtherCenter);
    const float NowTime = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.f;

    if (MouseToSnapTarget > ReleaseThreshold)
    {
        if (LastBeyondReleaseTime < 0.f)
        {
            LastBeyondReleaseTime = NowTime;
        }
        if ((NowTime - LastBeyondReleaseTime) >= UnsnapGraceSeconds)
        {
            CurrentSnapActor = nullptr;
            WorkAreaIsSnapped = false;
            LastBeyondReleaseTime = -1.f;
        }
        return false;
    }

    LastBeyondReleaseTime = -1.f;
    SnapToActor(DraggedWorkArea, CurrentSnapActor, nullptr);
    return true; // keep snapping this frame
}

bool AExtendedControllerBase::TrySnapViaOverlap(AWorkArea* DraggedWorkArea, const FVector& MouseGround, const FHitResult& HitResult)
{
    if (!DraggedWorkArea || !DraggedWorkArea->Mesh)
    {
        return false;
    }

    const FBoxSphereBounds DraggedBounds = DraggedWorkArea->Mesh->CalcBounds(DraggedWorkArea->Mesh->GetComponentTransform());
    const FVector Extent = DraggedBounds.BoxExtent;

    const float DraggedBoxExtentSize = Extent.Size() * 2.f;

    const float Distance = FVector::Dist(MouseGround, DraggedWorkArea->GetActorLocation());
    if (Distance >= (SnapDistance + SnapGap + DraggedBoxExtentSize))
    {
        return false;
    }

    const FBoxSphereBounds MeshBounds = DraggedWorkArea->Mesh->CalcBounds(DraggedWorkArea->Mesh->GetComponentTransform());
    const float OverlapRadius = MeshBounds.SphereRadius;

    TArray<AActor*> OverlappedActors;
    const bool bAnyOverlap = UKismetSystemLibrary::SphereOverlapActors(
        this,
        HitResult.Location,
        OverlapRadius,
        TArray<TEnumAsByte<EObjectTypeQuery>>(),
        AActor::StaticClass(),
        TArray<AActor*>(),
        OverlappedActors);

    if (!bAnyOverlap || OverlappedActors.Num() == 0)
    {
        return false;
    }

    for (AActor* OverlappedActor : OverlappedActors)
    {
        if (!OverlappedActor || OverlappedActor == DraggedWorkArea)
        {
            continue;
        }

        AWorkArea* OverlappedWorkArea = Cast<AWorkArea>(OverlappedActor);
        ABuildingBase* OverlappedBuilding = Cast<ABuildingBase>(OverlappedActor);
        if (!(OverlappedWorkArea || OverlappedBuilding))
        {
            continue;
        }

        // resource/no-build checks
        if (OverlappedWorkArea)
        {
            if (OverlappedWorkArea->IsNoBuildZone)
            {
                DraggedWorkArea->TemporarilyChangeMaterial();
                break;
            }
            if (OverlappedWorkArea->Type == WorkAreaData::Primary ||
                OverlappedWorkArea->Type == WorkAreaData::Secondary ||
                OverlappedWorkArea->Type == WorkAreaData::Tertiary ||
                OverlappedWorkArea->Type == WorkAreaData::Rare ||
                OverlappedWorkArea->Type == WorkAreaData::Epic ||
                OverlappedWorkArea->Type == WorkAreaData::Legendary)
            {
                break;
            }
        }

        FVector OtherCenter, OtherExtent;
        if (!GetActorBoundsForSnap(OverlappedActor, OtherCenter, OtherExtent))
        {
            continue;
        }

        const float DragXY = FMath::Max(Extent.X, Extent.Y);
        const float OtherXY = FMath::Max(OtherExtent.X, OtherExtent.Y);
        const float AcquireThreshold = (DragXY + OtherXY + 150.f) * FMath::Clamp(AcquireHysteresisFactor, 0.1f, 1.0f);
        const float MouseToCandidate = FVector::Dist2D(MouseGround, OtherCenter);
        if (MouseToCandidate > AcquireThreshold)
        {
            continue;
        }

        const float XYDistance = FVector::Dist2D(DraggedWorkArea->GetActorLocation(), OverlappedActor->GetActorLocation());
        const float CombinedXYExtent = (Extent.X + OtherExtent.X + Extent.Y + OtherExtent.Y) * 0.5f;
        const float SnapThreshold = SnapDistance + SnapGap + CombinedXYExtent;
        if (XYDistance < SnapThreshold)
        {
            UStaticMeshComponent* OverlappedMesh = OverlappedWorkArea ? OverlappedWorkArea->Mesh : nullptr;
            SnapToActor(DraggedWorkArea, OverlappedActor, OverlappedMesh);
            return true;
        }
    }

    return false;
}

bool AExtendedControllerBase::TrySnapViaProximity(AWorkArea* DraggedWorkArea, const FVector& MouseGround)
{
    if (!DraggedWorkArea || !DraggedWorkArea->Mesh)
    {
        return false;
    }

    const FBoxSphereBounds DraggedBounds = DraggedWorkArea->Mesh->CalcBounds(DraggedWorkArea->Mesh->GetComponentTransform());
    const FVector Extent = DraggedBounds.BoxExtent;

    AActor* BestCandidate = nullptr;
    UStaticMeshComponent* BestCandidateMesh = nullptr;
    float BestCandidateDist = TNumericLimits<float>::Max();

    // Scan WorkAreas
    for (TActorIterator<AWorkArea> It(GetWorld()); It; ++It)
    {
        AWorkArea* Candidate = *It;
        if (!Candidate || Candidate == DraggedWorkArea) continue;

        if (Candidate->IsNoBuildZone)
        {
            DraggedWorkArea->TemporarilyChangeMaterial();
            continue;
        }
        if (Candidate->Type == WorkAreaData::Primary ||
            Candidate->Type == WorkAreaData::Secondary ||
            Candidate->Type == WorkAreaData::Tertiary ||
            Candidate->Type == WorkAreaData::Rare ||
            Candidate->Type == WorkAreaData::Epic ||
            Candidate->Type == WorkAreaData::Legendary)
        {
            continue;
        }

        FVector OtherCenter, OtherExtent;
        if (!GetActorBoundsForSnap(Candidate, OtherCenter, OtherExtent))
            continue;

        const float XYDistance = FVector::Dist2D(DraggedWorkArea->GetActorLocation(), Candidate->GetActorLocation());
        const float CombinedXYExtent = (Extent.X + OtherExtent.X + Extent.Y + OtherExtent.Y) * 0.5f;
        const float SnapThreshold = SnapDistance + SnapGap + CombinedXYExtent;
        if (XYDistance < SnapThreshold && XYDistance < BestCandidateDist)
        {
            BestCandidate = Candidate;
            BestCandidateMesh = Candidate->Mesh;
            BestCandidateDist = XYDistance;
        }
    }

    // Scan Buildings
    for (TActorIterator<ABuildingBase> ItB(GetWorld()); ItB; ++ItB)
    {
        ABuildingBase* Candidate = *ItB;
        if (!Candidate) continue;

        FVector OtherCenter, OtherExtent;
        if (!GetActorBoundsForSnap(Candidate, OtherCenter, OtherExtent))
            continue;

        const float XYDistance = FVector::Dist2D(DraggedWorkArea->GetActorLocation(), Candidate->GetActorLocation());
        const float CombinedXYExtent = (Extent.X + OtherExtent.X + Extent.Y + OtherExtent.Y) * 0.5f;
        const float SnapThreshold = SnapDistance + SnapGap + CombinedXYExtent;
        if (XYDistance < SnapThreshold && XYDistance < BestCandidateDist)
        {
            BestCandidate = Candidate;
            BestCandidateMesh = nullptr;
            BestCandidateDist = XYDistance;
        }
    }

    if (BestCandidate)
    {
        SnapToActor(DraggedWorkArea, BestCandidate, BestCandidateMesh);
        return true;
    }

    return false;
}

void AExtendedControllerBase::MoveDraggedAreaFreely(AWorkArea* DraggedWorkArea, const FVector& MouseGround, const FHitResult& HitResult)
{
    if (!DraggedWorkArea)
    {
        return;
    }

    CurrentDraggedGround = HitResult.GetActor();

    FVector NewActorPosition = MouseGround;
    NewActorPosition.Z += DraggedAreaZOffset;

    FVector GroundedPos = ComputeGroundedLocation(DraggedWorkArea, NewActorPosition);

    if (UStaticMeshComponent* FreeMesh = DraggedWorkArea->Mesh)
    {
        const FBoxSphereBounds DragBounds = FreeMesh->CalcBounds(FreeMesh->GetComponentTransform());
        const FVector DragExtent = DragBounds.BoxExtent;
        const FVector DragCenter = DragBounds.Origin;
        const FVector CenterToActorOffset = DragCenter - DraggedWorkArea->GetActorLocation();

        TArray<AActor*> Ignored; Ignored.Add(DraggedWorkArea);
        TArray<AActor*> Hits;

        const FVector InflatedExtent(DragExtent.X + SnapGap, DragExtent.Y + SnapGap, DragExtent.Z);

        TArray<TEnumAsByte<EObjectTypeQuery>> ObjectTypes;
        ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECollisionChannel::ECC_WorldStatic));
        ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECollisionChannel::ECC_WorldDynamic));
        ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECollisionChannel::ECC_PhysicsBody));
        ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECollisionChannel::ECC_Pawn));

        const FVector TestCenter = FVector(GroundedPos.X + CenterToActorOffset.X, GroundedPos.Y + CenterToActorOffset.Y, GroundedPos.Z + CenterToActorOffset.Z);

        // Via the geometry instead of collision - see GatherBlockersByBounds.
        GatherBlockersByBounds(GetWorld(), TestCenter, InflatedExtent, Ignored, Hits);
        const bool bOverlap = Hits.Num() > 0;

        if (bOverlap)
        {
            for (AActor* A : Hits)
            {
                if (!A || A == DraggedWorkArea) continue;
                if (RTSGround::IsGround(A)) continue;
                if (Cast<AWorkArea>(A) || Cast<ABuildingBase>(A))
                {
                    GroundedPos = DraggedWorkArea->GetActorLocation();
                    break;
                }
            }
        }
    }

    DraggedWorkArea->SetActorLocation(GroundedPos);
    WorkAreaIsSnapped = false;
}

void AExtendedControllerBase::PerformWorkAreaDistanceResolution(AWorkArea* DraggedWorkArea, bool bWorkAreaIsSnapped)
{
    if (!DraggedWorkArea) return;

    const int32 MaxIterations = 12;
    const float Padding = 1.0f; // small gap to avoid re-trigger
    const float MinStep = 0.1f;
    UWorld* World = GetWorld();
    if (!World) return;

    // Build neighbor list once
    TArray<AActor*> Neighbors;
    for (TActorIterator<AWorkArea> ItWA(World); ItWA; ++ItWA)
    {
        if (*ItWA && *ItWA != DraggedWorkArea) Neighbors.Add(*ItWA);
    }
    for (TActorIterator<ABuildingBase> ItBD(World); ItBD; ++ItBD)
    {
        if (*ItBD) Neighbors.Add(*ItBD);
    }

    FVector WorkingLoc = DraggedWorkArea->GetActorLocation();
    for (int32 Iter = 0; Iter < MaxIterations; ++Iter)
    {
        DraggedWorkArea->SetActorLocation(WorkingLoc);

        FVector DragC, DragE;
        if (!GetActorBoundsForSnap(DraggedWorkArea, DragC, DragE))
        {
            break; // cannot evaluate
        }
        const float DragR = FMath::Max(DragE.X, DragE.Y);

        bool bAnyViolation = false;
        FVector AccumulatedPush = FVector::ZeroVector;

        for (AActor* N : Neighbors)
        {
            if (!N) continue;
            FVector NC, NE;
            if (!GetActorBoundsForSnap(N, NC, NE)) continue;
            const float NR = FMath::Max(NE.X, NE.Y);
            
            // Required distance: if snapped, we allow zero clearance; otherwise use SnapGap
            float Required = DragR + NR + (bWorkAreaIsSnapped ? 0.f : SnapGap);
            Required = FMath::Max(Required, ConverterStockSpacing(DraggedWorkArea, N, DragR, NR));

            // Resource distance (DenyPlacementCloseToResources): ResourcePlacementDistance between the footprints.
            Required = FMath::Max(Required, ResourceSpacing(DraggedWorkArea, N, DragR, NR));
            const float D = FVector::Dist2D(DragC, NC);
            if (D < Required)
            {
                bAnyViolation = true;
                FVector Dir = (DragC - NC);
                Dir.Z = 0.f;
                if (Dir.IsNearlyZero(1e-3f))
                {
                    Dir = FVector(1.f, 0.f, 0.f);
                }
                Dir.Normalize();
                const float Push = (Required - D) + Padding;
                AccumulatedPush += Dir * Push;
            }
        }

        if (!bAnyViolation)
        {
            break;
        }

        if (AccumulatedPush.Size2D() < MinStep)
        {
            break;
        }

        WorkingLoc += FVector(AccumulatedPush.X, AccumulatedPush.Y, 0.f);
    }

    DraggedWorkArea->SetActorLocation(WorkingLoc);
}

void AExtendedControllerBase::GetSnappedExtensionTransform(ABuildingBase* Unit, const FVector& MouseLocation, FVector& OutLocation, FRotator& OutRotation, TSubclassOf<AWorkArea> ExtensionArea)
{
    if (!Unit) return;
    const FVector UnitLoc = Unit->GetMassActorLocation();
    FVector UnitCenterBounds, UnitExtentBounds;
    GetActorBoundsForSnap(Unit, UnitCenterBounds, UnitExtentBounds);

    const float AbsX = Unit->ExtensionOffset.X + UnitExtentBounds.X;
    const float AbsY = Unit->ExtensionOffset.Y + UnitExtentBounds.Y;
    // bExtensionAutoDistance: distance per side from the real meshes (ABuildingBase::GetExtensionSideDistances).
    float SideDist[4];
    const bool bSides = Unit->bExtensionAutoDistance && Unit->GetExtensionSideDistances(ExtensionArea, SideDist);
    ComputeSnappedExtension(Unit, UnitLoc, AbsX, AbsY, MouseLocation, OutLocation, OutRotation, bSides ? SideDist : nullptr,
        Unit->bExtensionMirrorSideOffset ? ExtensionMeshSideOffset(ExtensionArea) : 0.f);
}
