// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AExtendedControllerBase: moving/positioning work areas and extensions, replication of the position (split from ExtendedControllerBase.cpp, 22.12.2026 - no logic change).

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


static TAutoConsoleVariable<float> CVarRTS_WallPreviewInterpSpeed(
	TEXT("rts.wallpreview.interpspeed"),
	// 0 is the accepted default (22.09.2026). It used to be 15 and was pulled to 0 via
	// DefaultEngine.ini - when the diagnostic CVars were removed, the delay would have
	// come back silently.
	0.f,
	TEXT("Wie schnell die Bauvorschau der Maus folgt. 0 = ohne Verzoegerung, hart unter dem ")
	TEXT("Zeiger. Kleiner = traeger und damit sichtbar versetzt."),
	ECVF_Default);

void AExtendedControllerBase::SetWorkAreaPosition_Implementation(AWorkArea* DraggedArea, FTransform NewActorTransform)
{
   if (!DraggedArea) return;
	
    UStaticMeshComponent* MeshComponent = DraggedArea->FindComponentByClass<UStaticMeshComponent>();
    if (!MeshComponent)
    {
        DraggedArea->SetActorTransform(NewActorTransform);
        return;
    }

    // 1) Apply transform (Location and Rotation)
    DraggedArea->SetActorTransform(NewActorTransform);
	
    // 2) Fetch the bounds again (now with correct world position and rotation)
    FBoxSphereBounds MeshBounds = MeshComponent->Bounds;
    // "half height" of the mesh (incl. scale & rotation, since in world coordinates)
    float HalfHeight = MeshBounds.BoxExtent.Z;

    // 3) LineTrace downward from slightly above the bottom of the mesh
    FVector MeshBottomWorld = MeshBounds.Origin - FVector(0.f, 0.f, HalfHeight);
    FVector TraceStart = MeshBottomWorld + FVector(0.f, 0.f, 1000.f);
    FVector TraceEnd   = MeshBottomWorld - FVector(0.f, 0.f, 100000.f);

    FHitResult HitResult;
    FCollisionQueryParams TraceParams(FName(TEXT("WorkAreaGroundTrace")), true, DraggedArea);
    //TraceParams.AddIgnoredActor(DraggedArea);
	for (TActorIterator<AWorkArea> It(GetWorld()); It; ++It)
	{
		TraceParams.AddIgnoredActor(*It);
	}

    {
        // Iteratively ignore non-landscape hits until we find Landscape or no hit
        FHitResult LocalHit;
        FCollisionQueryParams LocalParams = TraceParams;
        FVector LocalStart = TraceStart;
        FVector LocalEnd = TraceEnd;
        const int32 MaxTries = 8;
        int32 Tries = 0;
        bool bFoundLandscape = false;
        FVector AdjustedLocation = NewActorTransform.GetLocation();
        while (Tries < MaxTries && GetWorld()->LineTraceSingleByChannel(LocalHit, LocalStart, LocalEnd, ECC_Visibility, LocalParams))
        {
            if (RTSGround::IsGround(LocalHit.GetActor()))
            {
                // Set the new Z position so that MeshBottomWorld rests on the ground
                float DeltaZ = LocalHit.ImpactPoint.Z - MeshBottomWorld.Z;
                AdjustedLocation.Z += DeltaZ;
                bFoundLandscape = true;
                break;
            }
            LocalParams.AddIgnoredActor(LocalHit.GetActor());
            LocalStart = LocalHit.ImpactPoint - FVector(0.f, 0.f, 1.f);
            ++Tries;
        }
        if (bFoundLandscape)
        {
            DraggedArea->SetActorLocation(AdjustedLocation);
        }
        else
        {
        }
    }
	
	DraggedArea->ForceNetUpdate();
}

void AExtendedControllerBase::BroadcastWorkAreaPositionToTeam(AWorkArea* DraggedArea, const FTransform& FinalTransform, AUnitBase* UnitBase)
{
	if (!DraggedArea) return;
	
	UWorld* World = GetWorld();
	if (World)
	{
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			APlayerController* PC = It->Get();
			AExtendedControllerBase* ExtPC = Cast<AExtendedControllerBase>(PC);
			if (!ExtPC) continue;

			// Compare the controller's selectable team against the WorkArea's team
			if (ExtPC->SelectableTeamId == DraggedArea->TeamId)
			{
				ExtPC->Client_UpdateWorkAreaPosition(DraggedArea, FinalTransform, UnitBase);
			}
		}
	}
}

void AExtendedControllerBase::Server_FinalizeWorkAreaPosition_Implementation(AWorkArea* DraggedArea, FTransform NewActorTransform, AUnitBase* UnitBase)
{
	if (!DraggedArea) return;

	DraggedArea->AreaDropped = true;

	FTransform FinalTransform = NewActorTransform;

	if (!DraggedArea->IsExtensionArea)
	{
		// Compute grounded position on the server to ensure mesh bottom sits on ground
		FinalTransform.SetLocation(ComputeGroundedLocation(DraggedArea, NewActorTransform.GetLocation()));
	}
	
	// Only delay if both IsExtensionArea and InstantDrop are true
	if (DraggedArea->IsExtensionArea && DraggedArea->InstantDrop)
	{
		// Delay the client update by 1 second
		FTimerHandle TimerHandle;
		TWeakObjectPtr<AWorkArea> WeakDraggedArea = DraggedArea;
		TWeakObjectPtr<AUnitBase> WeakUnitBase = UnitBase;
		
		GetWorldTimerManager().SetTimer(TimerHandle, [this, WeakDraggedArea, FinalTransform, WeakUnitBase]()
		{
			if (!WeakDraggedArea.IsValid()) return;
			BroadcastWorkAreaPositionToTeam(WeakDraggedArea.Get(), FinalTransform, WeakUnitBase.Get());
		}, 1.0f, false);
	}
	else
	{
		// Execute immediately without delay
		BroadcastWorkAreaPositionToTeam(DraggedArea, FinalTransform, UnitBase);
	}
}

void AExtendedControllerBase::Multicast_ApplyWorkAreaPosition_Implementation(AWorkArea* DraggedArea, FTransform NewActorTransform, AUnitBase* UnitBase)
{
	if (!DraggedArea) return;

	DraggedArea->SetActorTransform(NewActorTransform);

	//UnitBase->ShowWorkAreaIfNoFog(DraggedArea);
}

void AExtendedControllerBase::Client_UpdateWorkAreaPosition_Implementation(AWorkArea* DraggedArea, FTransform NewActorTransform, AUnitBase* UnitBase)
{
	if (!DraggedArea || !UnitBase) return;
	DraggedArea->SetActorTransform(NewActorTransform);

	UnitBase->ShowWorkAreaIfNoFog_Implementation(DraggedArea);
	
}

bool AExtendedControllerBase::MoveWorkArea_Local_Simplified(float DeltaSeconds)
{
    // Distance-only implementation for dragging WorkArea; no overlap checks
    if (SelectedUnits.Num() == 0 || !SelectedUnits[0]) return true; // treat as handled
    AWorkArea* DraggedWorkArea = SelectedUnits[0]->CurrentDraggedWorkArea;
    if (!DraggedWorkArea) return true;

    SelectedUnits[0]->ShowWorkAreaIfNoFog_Implementation(DraggedWorkArea);

    FVector MouseGround; FHitResult HitResult;
    if (!TraceMouseToGround(MouseGround, HitResult)) return true;

    // Compute desired grounded location for the dragged area
    const FVector DesiredGrounded = ComputeGroundedLocation(DraggedWorkArea, MouseGround);

    // Beacon visual feedback: if this WorkArea needs a beacon and we are outside any beacon range, flash material
    if (DraggedWorkArea->NeedsBeacon)
    {
        UWorld* WorldCtx = GetWorld();
        if (WorldCtx && !ABuildingBase::IsLocationInBeaconRange(WorldCtx, DesiredGrounded))
        {
            DraggedWorkArea->TemporarilyChangeMaterial();
        }
    }

    // An area that stands ON a resource (CollectOnlyWithoutWorker) skips the side-by-side snapping and
    // the spacing pass below - both push it AWAY from resources. It sits on the free resource place of
    // its type nearest to the cursor - only one the player can see on screen; with none there it follows
    // the cursor and flashes, and the drop cancels it.
    if (DraggedWorkArea->bPlaceOnResource)
    {
        int32 ViewX = 0, ViewY = 0;
        GetViewportSize(ViewX, ViewY);
        auto IsOnScreen = [this, ViewX, ViewY](const AWorkArea* Place)
        {
            FVector2D Screen;
            return ProjectWorldLocationToScreen(Place->GetActorLocation(), Screen)
                && Screen.X >= 0.f && Screen.Y >= 0.f && Screen.X <= ViewX && Screen.Y <= ViewY;
        };
        if (AWorkArea* Place = AWorkArea::FindFreeResourcePlace(GetWorld(), MouseGround,
                DraggedWorkArea->RequiredResourceType, 0.f, DraggedWorkArea, IsOnScreen))
        {
            DraggedWorkArea->SetActorLocation(ComputeGroundedLocation(DraggedWorkArea, Place->GetActorLocation()));
            WorkAreaIsSnapped = true;
            CurrentSnapActor = Place;
        }
        else
        {
            DraggedWorkArea->SetActorLocation(DesiredGrounded);
            DraggedWorkArea->TemporarilyChangeMaterial();
            WorkAreaIsSnapped = false;
            CurrentSnapActor = nullptr;
        }
        return true;
    }

    // Persist last safe location per dragged area (function-local static state to avoid header changes)
    static TWeakObjectPtr<AWorkArea> LastAreaRef = nullptr;
    static FVector LastSafeLoc = FVector::ZeroVector;
    static bool bHasLastSafe = false;
    if (LastAreaRef.Get() != DraggedWorkArea)
    {
        LastAreaRef = DraggedWorkArea;
        bHasLastSafe = false;
    }

    // Get dragged extents (XY) using its mesh or bounds
    FVector DragCenter, DragExtent;
    if (!GetActorBoundsForSnap(DraggedWorkArea, DragCenter, DragExtent))
    {
        // Fallback: just place at desired grounded
        DraggedWorkArea->SetActorLocation(DesiredGrounded);
        WorkAreaIsSnapped = false;
        CurrentSnapActor = nullptr;
        LastSafeLoc = DesiredGrounded; bHasLastSafe = true;
        return true;
    }
    const float DragXY = FMath::Max(DragExtent.X, DragExtent.Y);

    // Scan close candidates: other WorkAreas and Buildings
    AActor* BestCandidate = nullptr;
    float BestDist = TNumericLimits<float>::Max();
    FVector BestOtherCenter(0,0,0); FVector BestOtherExtent(0,0,0);

    UWorld* World = GetWorld();
    if (!World)
    {
        DraggedWorkArea->SetActorLocation(DesiredGrounded);
        WorkAreaIsSnapped = false; CurrentSnapActor = nullptr;
        LastSafeLoc = DesiredGrounded; bHasLastSafe = true;
        return true;
    }

    auto ConsiderActor = [&](AActor* Candidate)
    {
        if (!Candidate || Candidate == DraggedWorkArea) return;
        FVector OtherCenter, OtherExtent;
        if (!GetActorBoundsForSnap(Candidate, OtherCenter, OtherExtent)) return;
        const float OtherXY = FMath::Max(OtherExtent.X, OtherExtent.Y);
        const float Threshold = DragXY + OtherXY; // no extra overlap margin here
        const float Dist2D = FVector::Dist2D(DesiredGrounded, OtherCenter);
        if (Dist2D < Threshold && Dist2D < BestDist)
        {
            BestDist = Dist2D;
            BestCandidate = Candidate;
            BestOtherCenter = OtherCenter; BestOtherExtent = OtherExtent;
        }
    };

    for (TActorIterator<AWorkArea> It(World); It; ++It)
    {
        ConsiderActor(*It);
    }
    for (TActorIterator<ABuildingBase> ItB(World); ItB; ++ItB)
    {
        ConsiderActor(*ItB);
    }

    // Helper: iterative push-away to satisfy distances vs all neighbors
    auto ResolveDistances = [&](FVector& InOutLocation, bool& bOutAllGood)
    {
        const int32 MaxIterations = 12;
        const float Padding = 1.0f; // small gap to avoid re-trigger
        const float MinStep = 0.1f;
        bOutAllGood = false;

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

        FVector WorkingLoc = InOutLocation;
        bool bSolved = false;
        for (int32 Iter = 0; Iter < MaxIterations; ++Iter)
        {
            // Place tentatively at working location
            DraggedWorkArea->SetActorLocation(WorkingLoc);

            FVector DragC, DragE;
            if (!GetActorBoundsForSnap(DraggedWorkArea, DragC, DragE))
            {
                break; // cannot evaluate; treat as failure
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
                float Required = FMath::Max(DragR + NR + SnapGap, ConverterStockSpacing(DraggedWorkArea, N, DragR, NR));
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
                bSolved = true;
                break;
            }

            if (AccumulatedPush.Size2D() < MinStep)
            {
                // no meaningful progress possible
                break;
            }

            WorkingLoc += FVector(AccumulatedPush.X, AccumulatedPush.Y, 0.f);
        }

        // Final placement for evaluation result
        DraggedWorkArea->SetActorLocation(WorkingLoc);
        // Confirm no violations remain
        if (!bSolved)
        {
            // one last check
            FVector DragC2, DragE2;
            if (GetActorBoundsForSnap(DraggedWorkArea, DragC2, DragE2))
            {
                const float DragR2 = FMath::Max(DragE2.X, DragE2.Y);
                bool bStillBad = false;
                for (AActor* N : Neighbors)
                {
                    if (!N) continue;
                    FVector NC, NE;
                    if (!GetActorBoundsForSnap(N, NC, NE)) continue;
                    const float NR = FMath::Max(NE.X, NE.Y);
                    float Required = FMath::Max(DragR2 + NR + SnapGap, ConverterStockSpacing(DraggedWorkArea, N, DragR2, NR));
                    Required = FMath::Max(Required, ResourceSpacing(DraggedWorkArea, N, DragR2, NR));
                    const float D = FVector::Dist2D(DragC2, NC);
                    if (D < Required)
                    {
                        bStillBad = true; break;
                    }
                }
                if (!bStillBad)
                {
                    bSolved = true;
                }
            }
        }

        bOutAllGood = bSolved;
        InOutLocation = WorkingLoc;
    };

    if (BestCandidate)
    {
        // Try to snap to the best candidate
        AActor* PrevSnap = CurrentSnapActor;
        CurrentSnapActor = BestCandidate;
        SnapToActor(DraggedWorkArea, BestCandidate, nullptr);
        WorkAreaIsSnapped = true;

        // After snapping, iteratively resolve distances to all neighbors
        bool bAllGood = false;
        FVector StartLoc = DraggedWorkArea->GetActorLocation();
        ResolveDistances(StartLoc, bAllGood);
        if (!bAllGood)
        {
            // Revert if we can
            if (bHasLastSafe)
            {
                DraggedWorkArea->SetActorLocation(LastSafeLoc);
            }
            WorkAreaIsSnapped = false;
            CurrentSnapActor = nullptr;
        }
        else
        {
            // Accept final resolved position and update last safe
            DraggedWorkArea->SetActorLocation(StartLoc);
            LastSafeLoc = StartLoc;
            bHasLastSafe = true;
        }

        return true;
    }

    // No candidate close -> free move, then resolve against neighbors
    {
        FVector Proposed = DesiredGrounded;
        DraggedWorkArea->SetActorLocation(Proposed);
        bool bAllGood = false;
        ResolveDistances(Proposed, bAllGood);
        if (!bAllGood)
        {
            if (bHasLastSafe)
            {
                DraggedWorkArea->SetActorLocation(LastSafeLoc);
            }
        }
        else
        {
            DraggedWorkArea->SetActorLocation(Proposed);
            LastSafeLoc = Proposed; bHasLastSafe = true;
        }
    }

    WorkAreaIsSnapped = false;
    CurrentSnapActor = nullptr;
    return true;
}

void AExtendedControllerBase::UpdateExtensionWorkAreaPosition(AWorkArea* DraggedWorkArea, ABuildingBase* Unit, float DeltaSeconds)
{
	if (!DraggedWorkArea || !Unit) return;

	Unit->ShowWorkAreaIfNoFog_Implementation(DraggedWorkArea);

	// ONE blocked state for area AND line (01.10.2026). Previously, height difference and
	// overlap only tinted the area, while the line depended solely on the path check - reported as
	// "the wall is green but the WorkArea is hidden" (blocked material).
	bool bPreviewLocked = false;
	auto LockPreview = [&bPreviewLocked, DraggedWorkArea]()
	{
		bPreviewLocked = true;
		DraggedWorkArea->TemporarilyChangeMaterial();
	};

	// 1. Stable Cursor Trace
	FVector PlacementTraceStart, TraceDir;
	if (!DeprojectMousePositionToWorld(PlacementTraceStart, TraceDir)) return;

	FVector PlacementTraceEnd = PlacementTraceStart + TraceDir * 100000.f;
	FCollisionQueryParams TraceParams(SCENE_QUERY_STAT(ExtensionPlacementTrace), true);
	TraceParams.AddIgnoredActor(Unit);
	TraceParams.AddIgnoredActor(DraggedWorkArea); // Prevent ghost from blocking its own trace

	FHitResult Hit;
	bool bHitOccurred = GetWorld()->LineTraceSingleByChannel(Hit, PlacementTraceStart, PlacementTraceEnd, ECC_Visibility, TraceParams);

	// Calculate a stable ground-plane projection at the initiator building's base level.
	// This prevents "jumps" in world position when the trace hits building tops vs. ground.
	FVector UnitCenter, UnitExtent(100.f, 100.f, 100.f);
	float PlaneZ = Unit->GetMassActorLocation().Z;
	if (GetActorBoundsForSnap(Unit, UnitCenter, UnitExtent))
	{
		PlaneZ = UnitCenter.Z - UnitExtent.Z;
	}

	// PULL THE REFERENCE PLANE TO THE TERRAIN UNDER THE CURSOR.
	//
	// The plane was fixed at the base height of the ORIGIN TOWER. That keeps the preview steady
	// when the mouse ray sometimes hits a building roof and sometimes the ground - but only as long as
	// the terrain under the cursor is at the same height as the tower.
	//
	// MEASURED on 22.09.2026 on Level_6_Survive: tower base 512.1, cursor on the lower
	// terrace at 190.2. The ray hits the too-high plane 1396 to 1792 uu TOO FAR
	// OUT - so the area is placed at a completely different spot and takes the ground
	// height there. The error is not capped; it grows with the height difference and with
	// the distance to the tower, which is why it goes unnoticed on small steps. It has nothing
	// to do with snapping - it sits before it.
	//
	// Solution without giving up the steadiness: the same plane projection, but the plane moves in two
	// to three rounds to the terrain height at the last hit point. On flat ground it stops
	// after the first round, at a step after the second.
	auto TerrainHeightAt = [&](const FVector& Point, float& OutZ) -> bool
	{
		FHitResult GroundTraceHit;
		FCollisionQueryParams GroundTraceParams(SCENE_QUERY_STAT(ExtensionPlaneGround), true);
		GroundTraceParams.AddIgnoredActor(Unit);
		GroundTraceParams.AddIgnoredActor(DraggedWorkArea);
		const FVector FromPoint(Point.X, Point.Y, Point.Z + 5000.f);
		const FVector Bis(Point.X, Point.Y, Point.Z - 5000.f);

		// Buildings and building areas are not terrain - otherwise the roof jumping would return,
		// which the fixed plane was originally introduced to prevent.
		for (int32 AttemptIndex = 0; AttemptIndex < 8; ++AttemptIndex)
		{
			if (!GetWorld()->LineTraceSingleByChannel(GroundTraceHit, FromPoint, Bis, ECC_Visibility, GroundTraceParams))
			{
				return false;
			}
			AActor* HitResultData = GroundTraceHit.GetActor();
			if (HitResultData && (HitResultData->IsA(AWorkArea::StaticClass()) || GetBuildingBaseFromActor(HitResultData) != nullptr))
			{
				GroundTraceParams.AddIgnoredActor(HitResultData);
				continue;
			}
			OutZ = GroundTraceHit.Location.Z;
			return true;
		}
		return false;
	};

	// IF THE RAY HITS THE TERRAIN, THAT IS THE POINT. No plane, no iteration.
	//
	// MEASURED on 22.09.2026 in the Dev package: the plane iteration does NOT converge within one
	// frame. It starts each frame at the tower base height and had three rounds; across the step
	// from 512 to 190 that is not enough. Measured residual error in the first frame 368 uu in XY and
	// 278 in Z, then 245/183, 112/83, 7/5, 0/0 - it only settles over several FRAMES,
	// and until then the preview area visibly sits in the wrong place.
	//
	// The mouse ray is already traced above anyway. If it hits terrain, its hit is the
	// exact point under the cursor - no approximation and no convergence question. The plane remains
	// only for the case it was introduced for: the ray lands on a building
	// or a building area, where a jump between roof and ground would make the target jitter.
	bool bPointerOnTerrain = false;
	if (bHitOccurred)
	{
		const AActor* HitActorRef = Hit.GetActor();
		bPointerOnTerrain = !HitActorRef
			|| (!HitActorRef->IsA(AWorkArea::StaticClass())
			    && GetBuildingBaseFromActor(const_cast<AActor*>(HitActorRef)) == nullptr);
	}

	FVector StableMouseLocation = bHitOccurred ? Hit.Location : PlacementTraceEnd;
	if (bPointerOnTerrain)
	{
		PlaneZ = Hit.Location.Z;   // so that the diagnostics report the height actually used
	}
	// More rounds than before: where the plane is still needed, it should at least get there.
	else if (!FMath::IsNearlyZero(TraceDir.Z))
	{
		for (int32 Round = 0; Round < 8; ++Round)
		{
			const float t = (PlaneZ - PlacementTraceStart.Z) / TraceDir.Z;
			if (t <= 0.f)
			{
				break; // Plane lies behind the camera - the old point stays.
			}
			StableMouseLocation = PlacementTraceStart + TraceDir * t;

			float NewPlaneZ = PlaneZ;
			if (!TerrainHeightAt(StableMouseLocation, NewPlaneZ))
			{
				break; // No terrain found: stay with the base plane.
			}
			const bool bSettled = FMath::IsNearlyEqual(NewPlaneZ, PlaneZ, 1.f);
			PlaneZ = NewPlaneZ;
			if (bSettled)
			{
				// Intersect once more with the final plane, otherwise the point from
				// the second-to-last round would remain.
				const float tEnd = (PlaneZ - PlacementTraceStart.Z) / TraceDir.Z;
				if (tEnd > 0.f)
				{
					StableMouseLocation = PlacementTraceStart + TraceDir * tEnd;
				}
				break;
			}
		}
	}
	
	// Fallback for distance checks if no hit occurred
	if (!bHitOccurred) { Hit.Location = StableMouseLocation; }

	FVector TargetLoc;
	FRotator TargetRot;
	GetSnappedExtensionTransform(Unit, StableMouseLocation, TargetLoc, TargetRot, DraggedWorkArea->GetClass());

	// Where does the height come from in THIS frame?
	//
	// The reported bug latches: once the mouse has been on a lower landscape level,
	// the offset persists. A value recomputed every frame cannot do that - so one of
	// the sources carries state. The trace shows which one had won at the moment of latching.
	// FString instead of const TCHAR*, so the bottom-edge correction can APPEND instead of
	// overwriting. Previously it erased the actual source - a failed ground ray
	// therefore reported itself as "free path" and was indistinguishable from success in the log.

	// Rotation anwenden
	DraggedWorkArea->SetActorRotation(TargetRot);
	DraggedWorkArea->ServerMeshRotationBuilding = TargetRot;

	bool bFoundCompatible = false;
	ABuildingBase* TargetBuilding = nullptr;

	// Reach limit check helper
	FVector UnitCenterBounds, UnitExtentBounds(100.f, 100.f, 100.f);
	GetActorBoundsForSnap(Unit, UnitCenterBounds, UnitExtentBounds);
	float AbsX = Unit->ExtensionOffset.X + UnitExtentBounds.X;
	float AbsY = Unit->ExtensionOffset.Y + UnitExtentBounds.Y;
	{
		float SideDist[4];
		if (Unit->bExtensionAutoDistance && Unit->GetExtensionSideDistances(DraggedWorkArea->GetClass(), SideDist))
		{
			AbsX = FMath::Max(SideDist[0], SideDist[1]);
			AbsY = FMath::Max(SideDist[2], SideDist[3]);
		}
	}
	const float SnapBuffer = 200.f;

	auto IsWithinSnapReach = [&](ABuildingBase* Target) -> bool
	{
		if (!Target || !Unit) return false;
		const FVector UnitLoc = Unit->GetMassActorLocation();
		const FVector TargetLocPos = Target->GetMassActorLocation();
		const FVector2D Dir = FVector2D(TargetLocPos.X - UnitLoc.X, TargetLocPos.Y - UnitLoc.Y);
		const float ActualDist = Dir.Size();
		float MaxDist = 0.f;

		switch (Unit->ExtensionSnapMethod)
		{
			case EExtensionSnapMethod::Snap8Way:
			{
				float AngleRad = FMath::Atan2(Dir.Y, Dir.X);
				float AngleDeg = FMath::RadiansToDegrees(AngleRad);
				if (AngleDeg < 0) AngleDeg += 360.f;
				float SnappedAngle = FMath::RoundToFloat(AngleDeg / 45.f) * 45.f;
				if (SnappedAngle >= 360.f) SnappedAngle -= 360.f;
				float SnappedRad = FMath::DegreesToRadians(SnappedAngle);
				float CosA = FMath::Cos(SnappedRad);
				float SinA = FMath::Sin(SnappedRad);
				float TargetX = (FMath::Abs(CosA) > 0.1f) ? (FMath::Sign(CosA) * AbsX) : 0.f;
				float TargetY = (FMath::Abs(SinA) > 0.1f) ? (FMath::Sign(SinA) * AbsY) : 0.f;
				MaxDist = FVector2D(TargetX, TargetY).Size();
			}
			break;

			case EExtensionSnapMethod::Snap4Way:
			{
				if (FMath::Abs(Dir.X) >= FMath::Abs(Dir.Y)) MaxDist = AbsX;
				else MaxDist = AbsY;
			}
			break;

			case EExtensionSnapMethod::Snap2Way:
			case EExtensionSnapMethod::Snap1Way:
			{
				bool bIsXAxis = FMath::Abs(Unit->ExtensionOffset.X) >= FMath::Abs(Unit->ExtensionOffset.Y);
				MaxDist = bIsXAxis ? AbsX : AbsY;
			}
			break;

			case EExtensionSnapMethod::None:
			default:
				MaxDist = Unit->ExtensionOffset.Size();
				break;
		}

		return ActualDist <= (MaxDist + SnapBuffer);
	};

	if (Unit->ExtensionMovementAllowed)
	{
		const float Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.f;
		const float ReleaseDist = SnapReleaseDistance; // controller setting
		const float AcquireDist = FMath::Max(50.f, ReleaseDist * AcquireHysteresisFactor);

		// 1) Prefer to maintain the current snap target with hysteresis
		ABuildingBase* CurrentBB = Cast<ABuildingBase>(CurrentSnapActor);
		if (CurrentBB && (!IsValid(CurrentBB) || !IsCompatibleForEnergyWall(Unit, CurrentBB)))
		{
			CurrentSnapActor = nullptr;
			CurrentBB = nullptr;
			LastBeyondReleaseTime = -1.f;
		}

		if (CurrentBB)
		{
			if (!IsWithinSnapReach(CurrentBB))
			{
				CurrentSnapActor = nullptr;
				CurrentBB = nullptr;
				LastBeyondReleaseTime = -1.f;
			}
			else
			{
				// Distance to the FOOTPRINT of the target, not to its actor location (see RTSUnitGeometry).
				RTSUnitGeometry::FShapeSet TargetShapes;
				const float DistToCurrent = RTSUnitGeometry::BuildForUnit(CurrentBB, TargetShapes)
					? RTSUnitGeometry::DistanceToFootprint2D(TargetShapes, FVector2D(StableMouseLocation))
					: FVector::Dist2D(StableMouseLocation, CurrentBB->GetMassActorLocation());
				if (DistToCurrent <= ReleaseDist)
				{
					TargetBuilding = CurrentBB;
					bFoundCompatible = true;
					LastBeyondReleaseTime = -1.f; // we’re back inside the release radius
				}
				else
				{
					// Start/advance the unsnap grace timer; only unsnap if we’ve stayed beyond the radius long enough
					if (LastBeyondReleaseTime < 0.f) { LastBeyondReleaseTime = Now; }
					else if ((Now - LastBeyondReleaseTime) >= UnsnapGraceSeconds)
					{
						CurrentSnapActor = nullptr; // actually release
						LastBeyondReleaseTime = -1.f;
					}
				}
			}
		}

		// 2) If we don’t keep the current, try to acquire the best nearby compatible building
		if (!bFoundCompatible)
		{
			ABuildingBase* Best = nullptr; float BestD = TNumericLimits<float>::Max();

			// SNAPPING VIA THE GEOMETRY (01.10.2026, second pass).
			//
			// Previously candidates came only from the cursor ray (ECC_Visibility - buildings no longer
			// have collision there) or from the overlap of the dragged area with the
			// ACTOR boxes of the buildings. But the area is limited to the range of the host tower
			// and trails behind the mouse, and the actor box of an ISM building is not
			// necessarily where its visuals are - reported: "I never get a snap".
			//
			// Now the distance of the CURSOR to the footprint of each matching tower counts, measured with
			// the same geometry as hover and path check.
			const FVector2D Pointer(StableMouseLocation.X, StableMouseLocation.Y);
			for (TActorIterator<ABuildingBase> It(GetWorld()); It; ++It)
			{
				ABuildingBase* BB = *It;
				if (!IsValid(BB) || BB == Unit || !IsCompatibleForEnergyWall(Unit, BB) || !IsWithinSnapReach(BB))
				{
					continue;
				}
				RTSUnitGeometry::FShapeSet ShapeSet;
				const float D = RTSUnitGeometry::BuildForUnit(BB, ShapeSet)
					? RTSUnitGeometry::DistanceToFootprint2D(ShapeSet, Pointer)
					: FVector::Dist2D(StableMouseLocation, BB->GetMassActorLocation());
				if (D < BestD)
				{
					Best = BB; BestD = D;
				}
			}

			// c) Acquire only within tighter radius and respect snap cooldown for switching
			// Now measured to the footprint, not to the center: SnapDistance (edge) is enough, the
			// old center limit AcquireDist remains as a more generous upper bound.
			if (Best && BestD <= FMath::Max(SnapDistance, AcquireDist) && Now >= NextAllowedSnapTime)
			{
				TargetBuilding = Best;
				bFoundCompatible = true;
				CurrentSnapActor = Best;
				NextAllowedSnapTime = Now + SnapCooldownSeconds;
			}
		}
	}

	// Result of the geometric segment check, so section 7 can reuse it.
	bool bDistanceGeometricallyBlocked = false;

	// 2a. Is something on the SEGMENT of the future wall? Then it is impossible - preview red.
	//
	// EXTENDED 22.09.2026: the check previously ran ONLY with a snapped target tower. Dragging the
	// preview through a building without a snap went unnoticed - the log therefore showed 0 hits
	// while the wall could visibly be dragged through buildings. Now the segment from the host tower
	// to the current preview position is always checked; a snapped target tower only replaces
	// the end point.
	//
	// Collision-free via GatherBlockersByBounds - building collision is disabled, so a
	// ray or overlap would find nothing anymore. The search region is the box around the
	// connection, so only actors within reach of the nearest tower are touched anyway.
	if (Unit->ExtensionMovementAllowed)
	{
		const FVector SegmentsEnd = (bFoundCompatible && TargetBuilding)
			? TargetBuilding->GetActorLocation()
			: DraggedWorkArea->GetActorLocation();
		ABuildingBase* EndPointBuilding = (bFoundCompatible && TargetBuilding) ? TargetBuilding : nullptr;
		// Width of the WALL, not of the building area: the area is several hundred units wide,
		// the wall is not - with the area width every building next to the segment counted as blocking.
		const float SpanWidth = WallPathHalfWidth * 2.f;

		TArray<AActor*> Ignore;
		Ignore.Add(DraggedWorkArea);
		Ignore.Add(Unit);
		if (EndPointBuilding) { Ignore.Add(EndPointBuilding); }

		if (const AActor* Lock = FindBlockerAlongWallSpan(GetWorld(), Unit->GetMassActorLocation(),
		                                                    SegmentsEnd,
		                                                    SpanWidth, Ignore, Unit->GetClass(),
		                                                    WallSpanClearance))
		{
			bDistanceGeometricallyBlocked = true;
			LockPreview();

		}
	}

	// 2b. Feedback when the ground height difference prevents dropping.
	//
	// CORRECTION 22.09.2026: this previously used EnergyWallMaxHeightDifference - the wrong quantity.
	// That one decides whether two FINISHED buildings form a wall. What prevents dropping is
	// ExtensionGroundZThreshold in DropWorkAreaForUnit; if it is exceeded, the area is
	// destroyed and the ability cancelled. Because the red tint hung on the wrong quantity,
	// it did not appear while the player still could not place.
	//
	// Same computation as there: ground height under the origin building vs ground height under the
	// dragged area, with double tolerance when snapped.
	{
		FHitResult UnitHit, AreaHit;
		const FVector Up(0, 0, 1000.f), Down(0, 0, -2000.f);
		FCollisionQueryParams Params;
		Params.AddIgnoredActor(Unit);
		Params.AddIgnoredActor(DraggedWorkArea);

		float UnitGroundZ = Unit->GetMassActorLocation().Z;
		float AreaGroundZ = DraggedWorkArea->GetActorLocation().Z;

		if (GetWorld()->LineTraceSingleByChannel(UnitHit, Unit->GetMassActorLocation() + Up,
		                                         Unit->GetMassActorLocation() + Down, ECC_WorldStatic, Params))
		{
			UnitGroundZ = UnitHit.Location.Z;
		}
		if (GetWorld()->LineTraceSingleByChannel(AreaHit, DraggedWorkArea->GetActorLocation() + Up,
		                                         DraggedWorkArea->GetActorLocation() + Down, ECC_WorldStatic, Params))
		{
			AreaGroundZ = AreaHit.Location.Z;
		}

		const float Basis = GetEffectiveExtensionGroundZThreshold(Unit);
		const float Limit = bFoundCompatible ? (Basis * 2.f) : Basis;
		const float Difference = FMath::Abs(UnitGroundZ - AreaGroundZ);

		if (Difference > Limit)
		{
			LockPreview();

		}
	}

	// 3. Ground logic & Z correction (ONLY if NOT snapped to a building)
	if (!bFoundCompatible)
	{
		if (Unit->ExtensionGroundTrace)
		{
			const FVector TraceStart = TargetLoc + FVector(0, 0, 2000.f);
			const FVector TraceEnd   = TargetLoc - FVector(0, 0, 2000.f);
			FCollisionQueryParams Params(SCENE_QUERY_STAT(MoveExtensionAreaGround), true);
			Params.AddIgnoredActor(Unit);
			Params.AddIgnoredActor(DraggedWorkArea);
			
			
			FHitResult GroundHit;
			const int32 MaxTries = 10;
			bool bFoundValidGround = false;
			for (int32 Try = 0; Try < MaxTries; ++Try)
			{
				if (!GetWorld()->LineTraceSingleByChannel(GroundHit, TraceStart, TraceEnd, ECC_Visibility, Params)) break;
				
				AActor* HitActor = GroundHit.GetActor();
				if (HitActor && (HitActor->IsA(AWorkArea::StaticClass()) || GetBuildingBaseFromActor(HitActor) != nullptr))
				{
					Params.AddIgnoredActor(HitActor);
					continue;
				}
				bFoundValidGround = true;
				break;
			}
			
			if (bFoundValidGround)
			{
				TargetLoc.Z = GroundHit.Location.Z;
			}
			else
			{
				// SILENT FALLBACK REMOVED.
				//
				// There was NO else here. If the ground trace found nothing, TargetLoc.Z kept the value from
				// GetSnappedExtensionTransform - i.e. the TOWER'S MASS POSITION plus offset. On
				// a different terrain level that is off by the full step height, and the
				// bottom-edge correction below carried the error forward unchanged.
				//
				// MEASURED on 23.09.2026 in the Dev package over 6869 frames: in the free path only
				// 77.7 % of previews were correct, range -567 to +150. The snap path, which does not have this
				// fallback, was at 98.8 %. A race condition is ruled out -
				// 3575 different cursor positions each yielded exactly ONE result.
				//
				// The failure was also INVISIBLE: HoehenQuelle is overwritten further down by the
				// bottom-edge correction, so the log reported "free path" just like in the
				// success case. That is why the source is now fixed BEFORE the overwrite and there
				// is a dedicated line.
				//
				// As replacement the ground under the CURSOR: that is verified terrain (bHitOccurred)
				// and close by, while the tower height can be an entirely different level.
				// Save the discarded value BEFORE overwriting - otherwise the line
				// below reports the same value twice and the information is lost.
				const float DiscardedTowerHeight = TargetLoc.Z;

				TargetLoc.Z = Hit.Location.Z;

			}

			// Host height beats the ground - see ABuildingBase::bExtensionFollowsHostHeight.
			if (Unit->bExtensionFollowsHostHeight)
			{
				FVector HostCenter, HostExtent;
				if (GetActorBoundsForSnap(Unit, HostCenter, HostExtent))
				{
					TargetLoc.Z = HostCenter.Z - HostExtent.Z;
				}
			}
		}
		else
		{
			TargetLoc.Z += Unit->ExtensionOffset.Z + UnitExtentBounds.Z;
		}

		// Z correction for mesh ground clearance (only for ground placement)
		if (UStaticMeshComponent* MeshComp = DraggedWorkArea->FindComponentByClass<UStaticMeshComponent>())
		{
			const FBoxSphereBounds Bounds = MeshComp->CalcBounds(MeshComp->GetComponentTransform());
			const float BottomZ = Bounds.Origin.Z - Bounds.BoxExtent.Z;
			const float CurrentActorZ = DraggedWorkArea->GetActorLocation().Z;
			const float Clearance = 2.f;
			// Computes the new Z position so that the bottom edge of the mesh is at ground height + clearance
			//
			// SELF-REFERENCE: the new height is computed from the CURRENT actor height. Algebraically
			// CurrentActorZ cancels against BottomZ - BUT only as long as the bounds match the
			// current transform. If they don't, this step carries the error of the
			// previous state forward, and that is exactly what latching looks like.
			TargetLoc.Z = CurrentActorZ + ((TargetLoc.Z + Clearance) - BottomZ);
		}

		// 4. Overlap snap check (at the now corrected ground position)
		FVector PreOverlapCheckLoc = DraggedWorkArea->GetActorLocation();
		DraggedWorkArea->SetActorLocation(TargetLoc);
		DraggedWorkArea->UpdateOverlaps();

		// Via the geometry instead of registered overlap events: this way a
		// WorkArea between the towers is also detected (point 3) and it works without collision.
		TArray<AActor*> Overlaps;
		{
			FVector CheckCenter, CheckExtent;
			GetDraggedTestBox(DraggedWorkArea, TargetLoc, CheckCenter, CheckExtent);
			TArray<AActor*> Ignore; Ignore.Add(DraggedWorkArea);
			GatherBlockersByBounds(GetWorld(), CheckCenter, CheckExtent, Ignore, Overlaps);

		}
		
		// Priority 1: look for compatible buildings
		if (Unit->ExtensionMovementAllowed)
		{
			for (AActor* OA : Overlaps)
			{
				if (!OA || OA == Unit) continue;
				ABuildingBase* BB = GetBuildingBaseFromActor(OA);
				if (BB && IsCompatibleForEnergyWall(Unit, BB) && IsWithinSnapReach(BB))
				{
					TargetBuilding = BB;
					bFoundCompatible = true;
					break;
				}
			}
		}
		
		// Priority 2: visual feedback for blocking overlaps (when no snap was found)
		if (!bFoundCompatible)
		{
			for (AActor* OA : Overlaps)
			{
				if (!OA) continue;

				// Feedback on overlap with the initiator
				if (Unit->ExtensionMovementAllowed && OA == Unit)
				{
					LockPreview();
					break;
				}

				if (OA == Unit) continue;

				if (OA->IsA(AWorkArea::StaticClass()) || OA->IsA(ABuildingBase::StaticClass()))
				{
					LockPreview();
					break;
				}
			}
			// Reset the position for the following interpolation to avoid jumps
			DraggedWorkArea->SetActorLocation(PreOverlapCheckLoc);
		}
	}

	// 5. Finalization: when snapping, take over exactly the building position
	if (bFoundCompatible && TargetBuilding)
	{
		FVector BuildingLoc = TargetBuilding->GetMassActorLocation();
		TargetLoc.X = BuildingLoc.X;
		TargetLoc.Y = BuildingLoc.Y;

		// NO TILT OF THE WORKAREA. A building area lies on the ground - it takes over its
		// HEIGHT, not its slope.
		//
		// There used to be a pitch angle from the height difference to the target tower, so the preview
		// shows the same slope as the later wall. Two reasons why it is gone:
		//
		// 1. The rationale is obsolete. Since 22.09.2026 AEnergyWall only rotates in
		//    yaw; the slope is handled by the shear in the material. So the preview promised
		//    a tilt the wall no longer has at all.
		// 2. It did not stay in the preview. It went to ServerMeshRotationBuilding, and
		//    HandleSpawnBuildingRequest passes that as SpawnParameter.ServerMeshRotation with
		//    bOverrideServerMeshRotation=true to the finished building - a WallTower snapped across a
		//    slope was built CROOKED because of it.
		//
		// The yaw from GetSnappedExtensionTransform is already at line ~3134 and stays.

		bool bGroundSet = false;

		// Use a LineTrace to find the ground/floor at the snapped building's position
		if (Unit->ExtensionGroundTrace)
		{
			const FVector TraceStart = BuildingLoc + FVector(0.f, 0.f, 1000.f);
			const FVector TraceEnd   = BuildingLoc - FVector(0.f, 0.f, 2000.f);
			FHitResult GroundHit;
			FCollisionQueryParams Params(SCENE_QUERY_STAT(SnapGroundTrace), true);
			Params.AddIgnoredActor(Unit);
			Params.AddIgnoredActor(DraggedWorkArea);

			// Iteratively ignore buildings and work areas to hit the actual ground/static floor
			for (int32 Try = 0; Try < 5; ++Try)
			{
				// Try WorldStatic first (for floors/platforms), then Visibility (for Landscapes)
				if (!GetWorld()->LineTraceSingleByChannel(GroundHit, TraceStart, TraceEnd, ECC_WorldStatic, Params) &&
					!GetWorld()->LineTraceSingleByChannel(GroundHit, TraceStart, TraceEnd, ECC_Visibility, Params))
				{
					break;
				}

				AActor* HitActor = GroundHit.GetActor();
				if (HitActor && (HitActor->IsA(AWorkArea::StaticClass()) || GetBuildingBaseFromActor(HitActor)))
				{
					Params.AddIgnoredActor(HitActor);
					continue;
				}

				TargetLoc.Z = GroundHit.Location.Z;
				bGroundSet = true;
				break;
			}
		}

		if (!bGroundSet)
		{
			// Fallback: Adjust Z to the bottom of the target building's capsule (using helper)
			FVector TB_Center, TB_Extent;
			const bool bBoundsOk = GetActorBoundsForSnap(TargetBuilding, TB_Center, TB_Extent);
			if (bBoundsOk)
			{
				TargetLoc.Z = TB_Center.Z - TB_Extent.Z;
			}
			else
			{
				// If bounds fail, fall back to building center (pivot)
				TargetLoc.Z = BuildingLoc.Z;
			}

		}

		// Apply Z-Correction for WorkArea mesh bottom alignment
		if (UStaticMeshComponent* MeshComp = DraggedWorkArea->FindComponentByClass<UStaticMeshComponent>())
		{
			const FBoxSphereBounds Bounds = MeshComp->CalcBounds(MeshComp->GetComponentTransform());
			const float BottomZ = Bounds.Origin.Z - Bounds.BoxExtent.Z;
			const float CurrentActorZ = DraggedWorkArea->GetActorLocation().Z;
			const float Clearance = 2.f; // Match the clearance used in non-snapped logic
			TargetLoc.Z = CurrentActorZ + ((TargetLoc.Z + Clearance) - BottomZ);
		}
	}

	// 6. Final movement
	//
	// The branch taken is remembered: the diagnostics used to be ONLY in the soft branch
	// and were completely silent on hard snap. Two silent paths in a measuring tool are one
	// too many - then you can no longer tell whether nothing happened or nothing
	// was measured.
	const TCHAR* UsedBranch = TEXT("weich");
	float InterpSpeed = 0.f;

	if (bFoundCompatible || Unit->ExtensionSnapMethod == EExtensionSnapMethod::None)
	{
		// Hard snap without delay to the building or when no snap lag is wanted
		UsedBranch = bFoundCompatible ? TEXT("harter Snap an Gebaeude") : TEXT("Snap aus");
		DraggedWorkArea->SetActorLocation(TargetLoc);
	}
	else
	{
		// Soft interpolation ("lag") to the ground position.
		//
		// This is exactly where the reported offset arises: the preview area trails behind the mouse
		// instead of sitting under it. With a speed of 15 and fast
		// mouse movement it stays behind permanently. The speed is therefore adjustable via
		// rts.wallpreview.interpspeed; 0 turns the delay off entirely and places
		// the area hard under the cursor.
		InterpSpeed = CVarRTS_WallPreviewInterpSpeed.GetValueOnGameThread();
		FVector CurrentLoc = DraggedWorkArea->GetActorLocation();

		if (InterpSpeed <= 0.f)
		{
			DraggedWorkArea->SetActorLocation(TargetLoc);
		}
		else
		{
			DraggedWorkArea->SetActorLocation(FMath::VInterpTo(CurrentLoc, TargetLoc, DeltaSeconds, InterpSpeed));
		}

	}

	// FAILED THREE TIMES - DO NOT TRY AGAIN WITHOUT KNOWING WHY.
	//
	// Attempt 3 (22.09.2026): TILT the area instead of lifting it, so that at the tower it starts at
	// the tower's base height. Based on the assumption that the preview area is a long strip from
	// the tower to the mouse. WRONG: our own diagnostics say "mesh center 28 uu from the actor location",
	// so the area is compact and centered around its actor location. A rotation around the center
	// therefore lifts it by half the height difference instead of lifting only its near end -
	// tower above gives a floating area, tower below one stuck in the ground, and the
	// error grows with the height difference. Completely reverted.
	//
	// LESSON: before tilting an area, measure HOW LONG it is. The number was
	// in the log all along.
	//
	// ADDENDUM: attempt 3 had a second side effect that went unnoticed longer. As a safeguard
	// it set the RELATIVE rotation of the preview mesh to zero every frame - assuming the
	// initial state was exactly zero. But the Blueprint has an authored rotation there,
	// which was thereby continuously erased: the building area was rotated by 90 degrees while
	// the building created from it stood correctly (it takes ServerMeshRotationBuilding).
	// A "guard" that resets a value to an ASSUMED initial state is not a
	// guard but a silent overwrite.
	//
	// Attempt 1: lift the mesh. The bottom-edge correction read the lift in the next frame as
	// real mesh extent and lowered the actor by the same amount - the area sank instead of
	// rising.
	//
	// Attempt 2: lift the mesh and reset it at the start of each frame. That removed the feedback,
	// BUT the lift carried through into placement: placed towers floated in the
	// air, and the EnergyWall picked up the wrong connection.
	//
	// The preview area and what gets built are more tightly coupled than it looks from
	// outside. Whoever wants to separate them must first find out WHICH place carries the mesh pose into
	// placement - not rotate the mesh again.
	//
	// Earlier note: for a short time there was a lift of the preview mesh to
	// capsule center of the origin tower here. It has been REVERTED - it moved the area downward
	// at the TARGET end and thereby created a new problem instead of solving the old one.
	//
	// The reported bug sits at the START of the segment, not at the target: where the area
	// begins, it is shifted downward toward the building. A blanket lift of the whole
	// mesh does not address this case - it moves both ends equally.


	if (bFoundCompatible && TargetBuilding)
	{
		CurrentSnapActor = TargetBuilding;
		WorkAreaIsSnapped = true;
	}
	else
	{
		WorkAreaIsSnapped = false;
		if (!CurrentSnapActor)
		{
			LastBeyondReleaseTime = -1.f; // reset grace if we’re fully free
		}
	}

	if (DraggedWorkArea->InstantDrop && !DraggedWorkArea->AreaDropped)
	{
		if (HasAuthority())
		{
			DropWorkAreaForUnit(Unit, true, DropWorkAreaFailedSound);
		}
		else
		{
			Server_DropWorkAreaForUnit(Unit, true, DropWorkAreaFailedSound, DraggedWorkArea->GetActorTransform());
			DraggedWorkArea->AreaDropped = true;
		}
	}

	
	// 7. Path blocking check (LineTrace)
	if (Unit->ExtensionMovementAllowed)
	{
		FVector TraceStart, TraceEnd;
		float TraceZOffset = 0.f;
		// WallTrace now only provides the end points of the preview line. It is no good as a BLOCKER: the
		// visibility ray hit units, rocks and vegetation and turned the wall red although
		// no building was in the way. Blocking happens via the geometry (section 2a).
		WallTrace(Unit, DraggedWorkArea, TraceStart, TraceEnd, TraceZOffset, TargetBuilding);
		bool bPathBlocked = false;

		// THE GEOMETRIC CHECK MUST BE FACTORED IN HERE.
		//
		// WallTrace is a LineTrace on ECC_Visibility. Since building collision was
		// disabled it finds NOTHING anymore - so the line stayed green although the wall visibly
		// ran through a building. The segment check from section 2a works without collision
		// and had the hits all along; they just were not passed on to here.
		bPathBlocked = bPathBlocked || bDistanceGeometricallyBlocked;

		// Preview only: the WorkArea (new-tower) end sits at its GROUND pivot, so the wall/line ends at the
		// floor there, while the tower end sits at the tower's mid (center pivot). Lift the WorkArea end up
		// by the initiator tower's capsule half-height so it rises to the tower body instead of the ground.
		// Does NOT touch the path trace above, which has already run with the original endpoints.
		if (UCapsuleComponent* PreviewCapsule = Unit->FindComponentByClass<UCapsuleComponent>())
		{
			TraceEnd.Z += PreviewCapsule->GetScaledCapsuleHalfHeight();
		}

		// Visualization in the HUD via buffer
		if (AHUDBase* HUD = Cast<AHUDBase>(GetHUD()))
		{
			FColor LineColor = (bPathBlocked || bPreviewLocked) ? FColor::Red : FColor::Green;

			HUD->SetExtensionPreviewLine(TraceStart, TraceEnd, LineColor, TraceZOffset);
		}

		if (bPathBlocked)
		{
			LockPreview();
		}
	}
}

void AExtendedControllerBase::ShowWorkAreaPlacementHookFeedback()
{
	// Only feedback: a project rule (AWorkArea::IsPlacementAllowed) that says "no" flashes the area like
	// the built-in rules. Position, snapping and the drop itself are untouched; the drop asks again.
	if (!IsLocalController() || SelectedUnits.Num() == 0 || !SelectedUnits[0])
	{
		return;
	}
	AWorkArea* DraggedWorkArea = SelectedUnits[0]->CurrentDraggedWorkArea;
	if (!DraggedWorkArea || DraggedWorkArea->AreaDropped || DraggedWorkArea->PlannedBuilding || !DraggedWorkArea->TemporaryHighlightMaterial)
	{
		return;
	}
	FText Reason;
	if (!DraggedWorkArea->IsPlacementAllowed(Reason))
	{
		DraggedWorkArea->TemporarilyChangeMaterial();
	}
}

void AExtendedControllerBase::MoveWorkArea_Local(float DeltaSeconds)
{
    // Ensure we have a unit and a dragged work area
    if (SelectedUnits.Num() == 0 || !SelectedUnits[0])
    {
        return;
    }
    AWorkArea* DraggedWorkArea = SelectedUnits[0]->CurrentDraggedWorkArea;
    if (!DraggedWorkArea || DraggedWorkArea->AreaDropped)
    {
        return;
    }

    // Special handling for Extension Areas: mimic UExtensionAbility::UpdatePreviewFollow
    if (DraggedWorkArea->IsExtensionArea)
    {
        ABuildingBase* Unit = Cast<ABuildingBase>(SelectedUnits[0]);
        if (!Unit)
        {
            if (AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(SelectedUnits[0]))
            {
                Unit = Worker->Base;
            }
        }

        if (Unit)
        {
            UpdateExtensionWorkAreaPosition(DraggedWorkArea, Unit, DeltaSeconds);

            if (Unit->ExtensionSnapMethod == EExtensionSnapMethod::None && !DraggedWorkArea->AreaDropped)
            {
                if (HasAuthority())
                {
                    DropWorkAreaForUnit(SelectedUnits[0], WorkAreaIsSnapped, DropWorkAreaFailedSound);
                }
                else
                {
                    Server_DropWorkAreaForUnit(SelectedUnits[0], WorkAreaIsSnapped, DropWorkAreaFailedSound, DraggedWorkArea->GetActorTransform());
                    DraggedWorkArea->AreaDropped = true;
                }
            }
        }
        return;
    }

    // Non-extension areas: use simplified path first
    if (MoveWorkArea_Local_Simplified(DeltaSeconds))
    {
        return;
    }

    SelectedUnits[0]->ShowWorkAreaIfNoFog_Implementation(DraggedWorkArea);
	
    FVector MousePosition, MouseDirection;
    DeprojectMousePositionToWorld(MousePosition, MouseDirection);

    // Raycast from the mouse into the scene
    FVector Start = MousePosition;
    FVector End   = Start + MouseDirection * 1000000.f;

    FHitResult HitResult;
    FCollisionQueryParams CollisionParams;
    CollisionParams.bTraceComplex = true;
    //CollisionParams.AddIgnoredActor(DraggedWorkArea);

	// Ignore all actors of class AWorkArea
	for (TActorIterator<AWorkArea> It(GetWorld()); It; ++It)
	{
		CollisionParams.AddIgnoredActor(*It);
	}
	
	bool bHit = GetWorld()->LineTraceSingleByChannel(
		HitResult,
		Start,
		End,
		ECC_Visibility,
		CollisionParams
	);

	// Compute distance from the drag’s current location to the raycast hit, constrained to NavMesh
	UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(GetWorld());
	if (!bHit || !NavSys)
	{
		return; // no valid ground hit or nav system; freeze movement
	}
	FNavLocation NavLoc;
	const bool bOnNav = NavSys->ProjectPointToNavigation(HitResult.Location, NavLoc, FVector(100.f,100.f,300.f));
	if (!bOnNav)
	{
		return; // Mouse not over NavMesh: stop moving until it is
	}
	const FVector MouseGround = NavLoc.Location;
	// Beacon visual feedback in legacy path
	if (DraggedWorkArea->NeedsBeacon)
	{
		UWorld* WorldCtx = GetWorld();
		if (WorldCtx)
		{
			const FVector DesiredGrounded = ComputeGroundedLocation(DraggedWorkArea, MouseGround);
			if (!ABuildingBase::IsLocationInBeaconRange(WorldCtx, DesiredGrounded))
			{
				DraggedWorkArea->TemporarilyChangeMaterial();
			}
		}
	}
	float Distance = FVector::Dist(
		MouseGround,
		DraggedWorkArea->GetActorLocation()
	);

	// If currently snapped, keep updating snap while mouse stays within release distance; otherwise release
	if (CurrentSnapActor)
	{
		if (!IsValid(CurrentSnapActor))
		{
			CurrentSnapActor = nullptr;
			WorkAreaIsSnapped = false;
		}
  else if (bHit)
  {
      // Dynamic release threshold: half-extent(Dragged) + half-extent(Target) + 150, using MOUSE->TARGET distance
      FVector OtherCenter, OtherExtent;
      if (GetActorBoundsForSnap(CurrentSnapActor, OtherCenter, OtherExtent))
      {
          UStaticMeshComponent* DragMeshLocal = DraggedWorkArea->Mesh;
          const FBoxSphereBounds DragBoundsLocal = DragMeshLocal ? DragMeshLocal->CalcBounds(DragMeshLocal->GetComponentTransform()) : FBoxSphereBounds();
          const FVector DragExtentLocal = DragBoundsLocal.BoxExtent;

          const float DragXY = FMath::Max(DragExtentLocal.X, DragExtentLocal.Y);
          const float OtherXY = FMath::Max(OtherExtent.X, OtherExtent.Y);
          const float ReleaseThreshold = DragXY + OtherXY + 150.f;

          const float MouseToSnapTarget = FVector::Dist2D(MouseGround, OtherCenter);
          const float NowTime = (GetWorld() ? GetWorld()->GetTimeSeconds() : 0.f);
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
          }
          else
          {
              LastBeyondReleaseTime = -1.f;
              SnapToActor(DraggedWorkArea, CurrentSnapActor, nullptr);
              return;
          }
      }
      else
      {
          CurrentSnapActor = nullptr;
          WorkAreaIsSnapped = false;
      }
  }
	}

    //---------------------------------------
    // Get DraggedWorkArea bounding box info
    //---------------------------------------
	UStaticMeshComponent* DraggedMesh = DraggedWorkArea->Mesh;

	if (!DraggedMesh)
	{
		// If there's no mesh on the dragged work area, bail out or handle gracefully
		return;
	}
	FBoxSphereBounds DraggedBounds = DraggedMesh->CalcBounds(DraggedMesh->GetComponentTransform());
	FVector Extent = DraggedBounds.BoxExtent; // half-size

    // Decide how you want to incorporate the bounding box size into your 
    // check. For example, add the length of the bounding box’s diagonal 
    // to your snap threshold, or just the largest dimension, or X/Y extents, etc.
    // Here, we do a quick example adding the entire box extent size.
    float DraggedBoxExtentSize = Extent.Size() * 2.f; 
    // e.g. can consider just .X/.Y if ignoring Z

    // If the distance < SnapDistance + SnapGap + "some factor of the box size"
	//  + SnapGap + DraggedBoxExtentSize
    if (Distance < (SnapDistance + SnapGap + DraggedBoxExtentSize))
    {
        // Try to overlap to see if we’re near something we can snap to
        if (UStaticMeshComponent* Mesh = DraggedWorkArea->Mesh)
        {
            // Use the sphere radius as an overlap check
            FBoxSphereBounds MeshBounds = Mesh->CalcBounds(Mesh->GetComponentTransform());
            float OverlapRadius = MeshBounds.SphereRadius;

            TArray<AActor*> OverlappedActors;
            bool bAnyOverlap = UKismetSystemLibrary::SphereOverlapActors(
                this,
                HitResult.Location,
                OverlapRadius,
                TArray<TEnumAsByte<EObjectTypeQuery>>(),
                AActor::StaticClass(),
                TArray<AActor*>(),  // Actors to ignore
                OverlappedActors
            );

            if (bAnyOverlap && OverlappedActors.Num() > 0)
            {
                for (AActor* OverlappedActor : OverlappedActors)
                {
                    // Ignore if the overlapped actor is invalid 
                    // or the same as the dragged one
                    if (!OverlappedActor || OverlappedActor == DraggedWorkArea)
                    {
                        continue;
                    }

                    AWorkArea* OverlappedWorkArea = Cast<AWorkArea>(OverlappedActor);
                    ABuildingBase* OverlappedBuilding = Cast<ABuildingBase>(OverlappedActor);
                    if (OverlappedWorkArea || OverlappedBuilding)
                    {
                        // Gate by mouse distance using dynamic release threshold (sum half-XY extents + 150)
                        {
                            FVector TmpCenter, TmpExtent;
                            if (GetActorBoundsForSnap(OverlappedActor, TmpCenter, TmpExtent))
                            {
                                const float DragXY = FMath::Max(Extent.X, Extent.Y);
                                const float OtherXY = FMath::Max(TmpExtent.X, TmpExtent.Y);
                                const float ReleaseThreshold = DragXY + OtherXY + 150.f;
                                const float AcquireThreshold = ReleaseThreshold * FMath::Clamp(AcquireHysteresisFactor, 0.1f, 1.0f);
                                const float MouseToCandidate = FVector::Dist2D(MouseGround, TmpCenter);
                                if (MouseToCandidate > AcquireThreshold)
                                {
                                    continue;
                                }
                            }
                        }
						bool StopLoop = false;
                        UStaticMeshComponent* OverlappedMesh = nullptr;
                        if (OverlappedWorkArea)
                        {
                            OverlappedMesh = OverlappedWorkArea->Mesh;
                            if (OverlappedWorkArea->IsNoBuildZone)
                            {
                                DraggedWorkArea->TemporarilyChangeMaterial();
                                break;
                            }
                            else if (OverlappedWorkArea->Type == WorkAreaData::Primary ||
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

                        float XYDistance = FVector::Dist2D(
                            DraggedWorkArea->GetActorLocation(),
                            OverlappedActor->GetActorLocation()
                        );

                        float CombinedXYExtent = (Extent.X + OtherExtent.X +
                                                  Extent.Y + OtherExtent.Y) * 0.5f;

                        float SnapThreshold = SnapDistance + SnapGap + CombinedXYExtent;

                        if (XYDistance < SnapThreshold)
                        {
                            SnapToActor(DraggedWorkArea, OverlappedActor, OverlappedMesh);
                            return;
                        }
                    }
                }
            }
        }
    }
    //---------------------------------
    // If no snap from overlap, try a fallback proximity scan (works with ISMs without overlaps)
    //---------------------------------
    {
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
                // Visual feedback only; don't snap to no-build zones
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
                continue; // resources are not snap targets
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
                BestCandidateMesh = Candidate->Mesh; // may be null; SnapToActor can handle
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
                BestCandidateMesh = nullptr; // buildings may be ISM; let SnapToActor resolve bounds
                BestCandidateDist = XYDistance;
            }
        }

        if (BestCandidate)
        {
            SnapToActor(DraggedWorkArea, BestCandidate, BestCandidateMesh);
            return;
        }
    }

    //---------------------------------
    // If no snap, move the WorkArea
    //---------------------------------
    if (bHit && HitResult.GetActor() != nullptr) // && !bAnyOverlap
    {
        CurrentDraggedGround = HitResult.GetActor();

        FVector NewActorPosition = MouseGround;
        // Adjust Z if needed
        NewActorPosition.Z += DraggedAreaZOffset; 
        // Client-only preview move during drag with grounded Z
        FVector GroundedPos = ComputeGroundedLocation(DraggedWorkArea, NewActorPosition);

        // Enforce no-overlap during free movement, honoring SnapGap to all WorkAreas/Buildings
        if (UStaticMeshComponent* FreeMesh = DraggedWorkArea->Mesh)
        {
            const FBoxSphereBounds DragBounds = FreeMesh->CalcBounds(FreeMesh->GetComponentTransform());
            const FVector DragExtent = DragBounds.BoxExtent;
            const FVector DragCenter = DragBounds.Origin;
            const FVector CenterToActorOffset = DragCenter - DraggedWorkArea->GetActorLocation();

            // Strict no-overlap policy: if proposed position would overlap, do not move (freeze at previous location)
            {
                TArray<AActor*> Ignored;
                Ignored.Add(DraggedWorkArea);
                TArray<AActor*> Hits;

                const FVector InflatedExtent(DragExtent.X + SnapGap, DragExtent.Y + SnapGap, DragExtent.Z);
                // Build explicit object types for reliable overlap detection
                TArray<TEnumAsByte<EObjectTypeQuery>> ObjectTypes;
                ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECollisionChannel::ECC_WorldStatic));
                ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECollisionChannel::ECC_WorldDynamic));
                ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECollisionChannel::ECC_PhysicsBody));
                ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECollisionChannel::ECC_Pawn));

                // Use the prospective mesh center as overlap center
                const FVector TestCenter = FVector(GroundedPos.X + CenterToActorOffset.X, GroundedPos.Y + CenterToActorOffset.Y, GroundedPos.Z + CenterToActorOffset.Z);

                // Via the geometry instead of collision - see GatherBlockersByBounds.
                GatherBlockersByBounds(GetWorld(), TestCenter, InflatedExtent, Ignored, Hits);
                const bool bOverlap = Hits.Num() > 0;

                if (bOverlap)
                {
                    for (AActor* A : Hits)
                    {
                        if (!A || A == DraggedWorkArea) continue;
                        if (RTSGround::IsGround(A)) continue; // ignore ground
                        if (Cast<AWorkArea>(A) || Cast<ABuildingBase>(A))
                        {
                            // stop movement immediately; keep last safe position
                            GroundedPos = DraggedWorkArea->GetActorLocation();
                            break;
                        }
                    }
                }
            }
        }

        DraggedWorkArea->SetActorLocation(GroundedPos);

        WorkAreaIsSnapped = false;
    }
}


void AExtendedControllerBase::SetWorkArea(FTransform AreaTransform)
{
    // Sanity check that we have at least one "SelectedUnit"
    if (SelectedUnits.Num() == 0 || !SelectedUnits[0])
    {
        return;
    }

    AWorkArea* DraggedWorkArea = SelectedUnits[0]->CurrentDraggedWorkArea;
    if (!DraggedWorkArea)
    {
        return;
    }
	
	SelectedUnits[0]->ShowWorkAreaIfNoFog_Implementation(DraggedWorkArea);

    const FVector AreaLocation = AreaTransform.GetLocation();
    // Raycast from the mouse into the scene
    FVector Start = AreaLocation+FVector(0.f, 0.f, 1000.f);
    FVector End   = AreaLocation-FVector(0.f, 0.f, 1000.f);

    FHitResult HitResult;
    FCollisionQueryParams CollisionParams;
    CollisionParams.bTraceComplex = true;
    CollisionParams.AddIgnoredActor(DraggedWorkArea);

    bool bHit = GetWorld()->LineTraceSingleByChannel(
        HitResult,
        Start,
        End,
        ECC_Visibility,
        CollisionParams
    );

    // Compute distance from the drag’s current location to the raycast hit, constrained to NavMesh
    UNavigationSystemV1* NavSys2 = UNavigationSystemV1::GetCurrent(GetWorld());
    if (!bHit || !NavSys2)
    {
        return; // freeze when no valid ground hit or nav system not available
    }
    FNavLocation NavLoc2;
    const bool bOnNav2 = NavSys2->ProjectPointToNavigation(HitResult.Location, NavLoc2, FVector(100.f,100.f,300.f));
    if (!bOnNav2)
    {
        return; // mouse not over NavMesh: stop moving until it is
    }
    const FVector MouseGround = NavLoc2.Location;
    float Distance = FVector::Dist(
        MouseGround,
        DraggedWorkArea->GetActorLocation()
    );

    // If currently snapped, keep updating snap while mouse stays within release distance; otherwise release
    if (CurrentSnapActor)
    {
        if (!IsValid(CurrentSnapActor))
        {
            CurrentSnapActor = nullptr;
            WorkAreaIsSnapped = false;
        }
        else if (bHit)
        {
            // Dynamic release threshold: half-extent(Dragged) + half-extent(Target) + 150, using MOUSE->TARGET distance
            FVector OtherCenter, OtherExtent;
            if (GetActorBoundsForSnap(CurrentSnapActor, OtherCenter, OtherExtent))
            {
                UStaticMeshComponent* DragMeshLocal = DraggedWorkArea->Mesh;
                const FBoxSphereBounds DragBoundsLocal = DragMeshLocal ? DragMeshLocal->CalcBounds(DragMeshLocal->GetComponentTransform()) : FBoxSphereBounds();
                const FVector DragExtentLocal = DragBoundsLocal.BoxExtent;

                const float DragXY = FMath::Max(DragExtentLocal.X, DragExtentLocal.Y);
                const float OtherXY = FMath::Max(OtherExtent.X, OtherExtent.Y);
                const float ReleaseThreshold = DragXY + OtherXY + 150.f;

                const float MouseToSnapTarget = FVector::Dist2D(MouseGround, OtherCenter);
                if (MouseToSnapTarget > ReleaseThreshold)
                {
                    CurrentSnapActor = nullptr;
                    WorkAreaIsSnapped = false;
                }
                else
                {
                    SnapToActor(DraggedWorkArea, CurrentSnapActor, nullptr);
                    return;
                }
            }
            else
            {
                CurrentSnapActor = nullptr;
                WorkAreaIsSnapped = false;
            }
        }
    }

    //---------------------------------------
    // Get DraggedWorkArea bounding box info
    //---------------------------------------
	UStaticMeshComponent* DraggedMesh = DraggedWorkArea->Mesh;

	if (!DraggedMesh)
	{
		// If there's no mesh on the dragged work area, bail out or handle gracefully
		return;
	}
	FBoxSphereBounds DraggedBounds = DraggedMesh->CalcBounds(DraggedMesh->GetComponentTransform());
	FVector Extent = DraggedBounds.BoxExtent; // half-size

    // Decide how you want to incorporate the bounding box size into your 
    // check. For example, add the length of the bounding box’s diagonal 
    // to your snap threshold, or just the largest dimension, or X/Y extents, etc.
    // Here, we do a quick example adding the entire box extent size.
    float DraggedBoxExtentSize = Extent.Size() * 2.f; 
    // e.g. can consider just .X/.Y if ignoring Z

    // If the distance < SnapDistance + SnapGap + "some factor of the box size"
	//  + SnapGap + DraggedBoxExtentSize
    if (Distance < (SnapDistance + SnapGap + DraggedBoxExtentSize))
    {
        // Try to overlap to see if we’re near something we can snap to
        if (UStaticMeshComponent* Mesh = DraggedWorkArea->Mesh)
        {
            // Use the sphere radius as an overlap check
            FBoxSphereBounds MeshBounds = Mesh->CalcBounds(Mesh->GetComponentTransform());
            float OverlapRadius = MeshBounds.SphereRadius;

            TArray<AActor*> OverlappedActors;
            bool bAnyOverlap = UKismetSystemLibrary::SphereOverlapActors(
                this,
                HitResult.Location,
                OverlapRadius,
                TArray<TEnumAsByte<EObjectTypeQuery>>(),
                AActor::StaticClass(),
                TArray<AActor*>(),  // Actors to ignore
                OverlappedActors
            );

            if (bAnyOverlap && OverlappedActors.Num() > 0)
            {
                for (AActor* OverlappedActor : OverlappedActors)
                {
                    // Ignore if the overlapped actor is invalid 
                    // or the same as the dragged one
                    if (!OverlappedActor || OverlappedActor == DraggedWorkArea)
                    {
                        continue;
                    }

                    AWorkArea* OverlappedWorkArea = Cast<AWorkArea>(OverlappedActor);
                    ABuildingBase* OverlappedBuilding = Cast<ABuildingBase>(OverlappedActor);
                    if (OverlappedWorkArea || OverlappedBuilding)
                    {
                        // Gate by mouse distance using dynamic release threshold (sum half-XY extents + 150)
                        {
                            FVector TmpCenter, TmpExtent;
                            if (GetActorBoundsForSnap(OverlappedActor, TmpCenter, TmpExtent))
                            {
                                const FVector DraggedExtentLocal2 = DraggedBounds.BoxExtent;
                                const float DragXY = FMath::Max(Extent.X, Extent.Y);
                                const float OtherXY = FMath::Max(TmpExtent.X, TmpExtent.Y);
                                const float ReleaseThreshold = DragXY + OtherXY + 150.f;
                                const float MouseToCandidate = FVector::Dist2D(MouseGround, TmpCenter);
                                if (MouseToCandidate > ReleaseThreshold)
                                {
                                    continue;
                                }
                            }
                        }
                        UStaticMeshComponent* OverlappedMesh = nullptr;
                        if (OverlappedWorkArea)
                        {
                            OverlappedMesh = OverlappedWorkArea->Mesh;
                            if (OverlappedWorkArea->IsNoBuildZone)
                            {
                                DraggedWorkArea->TemporarilyChangeMaterial();
                                break;
                            }
                            else if (OverlappedWorkArea->Type == WorkAreaData::Primary ||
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

                        float XYDistance = FVector::Dist2D(
                            DraggedWorkArea->GetActorLocation(),
                            OverlappedActor->GetActorLocation()
                        );

                        float CombinedXYExtent = (Extent.X + OtherExtent.X +
                                                  Extent.Y + OtherExtent.Y) * 0.5f;

                        float SnapThreshold = SnapDistance + SnapGap + CombinedXYExtent;

                        if (XYDistance < SnapThreshold)
                        {
                            SnapToActor(DraggedWorkArea, OverlappedActor, OverlappedMesh);
                            return;
                        }
                    }
                }
            }
        }
    }
    //---------------------------------
    // If no snap from overlap, try a fallback proximity scan (works with ISMs without overlaps)
    //---------------------------------
    {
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
                // Visual feedback only; don't snap to no-build zones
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
                continue; // resources are not snap targets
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
                BestCandidateMesh = Candidate->Mesh; // may be null; SnapToActor can handle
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
                BestCandidateMesh = nullptr; // buildings may be ISM; let SnapToActor resolve bounds
                BestCandidateDist = XYDistance;
            }
        }

        if (BestCandidate)
        {
            SnapToActor(DraggedWorkArea, BestCandidate, BestCandidateMesh);
            return;
        }
    }

    //---------------------------------
    // If no snap, move the WorkArea
    //---------------------------------
    if (bHit && HitResult.GetActor() != nullptr) // && !bAnyOverlap
    {
        CurrentDraggedGround = HitResult.GetActor();

        FVector NewActorPosition = MouseGround;
        // Adjust Z if needed
        NewActorPosition.Z += DraggedAreaZOffset; 
        // Client-only preview move during drag with grounded Z
        const FVector GroundedPos2 = ComputeGroundedLocation(DraggedWorkArea, NewActorPosition);
        DraggedWorkArea->SetActorLocation(GroundedPos2);

        WorkAreaIsSnapped = false;
    }
}
