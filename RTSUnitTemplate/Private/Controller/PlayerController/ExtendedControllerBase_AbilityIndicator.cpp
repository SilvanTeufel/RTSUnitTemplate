// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AExtendedControllerBase: ability indicator placement (split from ExtendedControllerBase.cpp, 22.12.2026 - no logic change).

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


void AExtendedControllerBase::Server_ClearAbilityIndicator_Implementation()
{
	while (AbilityIndicatorRefCount > 0)
	{
		HandleAbilityIndicatorEnd();
	}
}

void AExtendedControllerBase::HandleAbilityIndicatorStart(TSubclassOf<AAbilityIndicator> IndicatorClass, AGASUnit* Unit)
{
	if (!IndicatorClass) return;

	if (AbilityIndicatorRefCount == 0)
	{
		FActorSpawnParameters SpawnParams;
		SpawnParams.Owner = this;
		SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

		CurrentDraggedAbilityIndicator = GetWorld()->SpawnActor<AAbilityIndicator>(IndicatorClass, FVector::ZeroVector, FRotator::ZeroRotator, SpawnParams);
		if (CurrentDraggedAbilityIndicator)
		{
			CurrentDraggedAbilityIndicator->SetActorHiddenInGame(false);
		}
		else
		{
		}
	}

	if (Unit && CurrentDraggedAbilityIndicator)
	{
		if (!CurrentDraggedAbilityIndicator->AssociatedUnits.Contains(Unit))
		{
			CurrentDraggedAbilityIndicator->AssociatedUnits.Add(Unit);
			AbilityIndicatorRefCount++;
		}
	}
	else if (!Unit)
	{
		// Fallback for when no unit is provided (legacy behavior or special cases)
		AbilityIndicatorRefCount++;
	}
}

void AExtendedControllerBase::HandleAbilityIndicatorEnd(AGASUnit* Unit)
{
	
	if (CurrentDraggedAbilityIndicator && CurrentDraggedAbilityIndicator->AssociatedUnits.Contains(Unit))
	{
		CurrentDraggedAbilityIndicator->AssociatedUnits.Remove(Unit);
		AbilityIndicatorRefCount--;
	}
	else
	{
		// Fallback for when no unit is provided, unit is not in array, or indicator is null
		AbilityIndicatorRefCount--;
	}

	if (AbilityIndicatorRefCount <= 0)
	{
		if (CurrentDraggedAbilityIndicator)
		{
			CurrentDraggedAbilityIndicator->Destroy();
			CurrentDraggedAbilityIndicator = nullptr;
		}
		AbilityIndicatorRefCount = 0;
	}
}

void AExtendedControllerBase::MoveAbilityIndicator_Local(float DeltaSeconds)
{
    // Follow-mouse and snap/pushback like WorkArea, but only when DetectOverlapWithWorkArea is enabled
    if (!CurrentDraggedAbilityIndicator)
    {
        return;
    }

    // The settings must be fixed BEFORE the trace: with bTargetLandscapeOnly TraceMouseToGround must not
    // run at all. It takes the first hit (the building roof) and
    // projects it onto the navmesh - if that fails, the function bails out here with return and
    // the marker stays where it was. That is exactly what looked as if it stuck to the DataCenter.
    bool bLandscapeOnly = CurrentDraggedAbilityIndicator->bTargetLandscapeOnly;
    ECollisionChannel MarkerChannel = CurrentDraggedAbilityIndicator->TraceChannel.GetValue();
    if (!bLandscapeOnly)
    {
        for (const AUnitBase* Unit : SelectedUnits)
        {
            if (!Unit || !Unit->CurrentSnapshot.AbilityClass) continue;
            if (const UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>())
            {
                bLandscapeOnly = AbilityCDO->bTargetLandscapeOnly;
                MarkerChannel = AbilityCDO->IndicatorTraceChannel.GetValue();
                break;
            }
        }
    }

    FVector MouseGround;
    FHitResult HitResult;
    bool bHit = false;

    if (IsLocalController())
    {
        bHit = bLandscapeOnly
            ? TraceMouseToLandscape(MouseGround, HitResult, MarkerChannel)
            : TraceMouseToGround(MouseGround, HitResult);
        if (!bHit)
        {
            return;
        }
    }
    else
    {
        MouseGround = ReplicatedMouseLocation;
        bHit = true; 
    }
    
    UWorld* World = GetWorld();
    if (!World)
    {
        return;
    }

    // Fetch the settings of the RUNNING ability once. They must apply all the way down:
    // the later ground traces shoot downward from MouseGround.Z + 2000 and would otherwise lift the
    // marker back onto the roof of the unit the mouse is over.

    // Consolidated Range Check: If ANY selected unit is out of range, blink
    bool bAnyOutOfRange = false;
    for (AUnitBase* Unit : SelectedUnits)
    {
        if (!Unit) continue;
        
        float AbilityRange = 0.f;
        if (Unit->CurrentSnapshot.AbilityClass)
        {
            if (UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>())
            {
                AbilityRange = AbilityCDO->Range;
            }
        }

        if (AbilityRange > 0.f)
        {
            const float Distance = FVector::Dist(MouseGround, Unit->GetMassActorLocation());
            if (Distance > AbilityRange)
            {
                bAnyOutOfRange = true;
                break;
            }
        }
    }

    // Blink Logic
    if (bAnyOutOfRange)
    {
        AbilityIndicatorBlinkTimer += DeltaSeconds;
        if (AbilityIndicatorBlinkTimer > 0.25f)
        {
            AbilityIndicatorBlinkTimer = 0.0f;
            CurrentDraggedAbilityIndicator->SetActorHiddenInGame(!CurrentDraggedAbilityIndicator->IsHidden());
        }
    }
    else
    {
        CurrentDraggedAbilityIndicator->SetActorHiddenInGame(false);
    }

    AAbilityIndicator* CurrentIndicator = CurrentDraggedAbilityIndicator;

    // Helper: apply optional rotation to face from reference unit (the first one) to indicator location (yaw only)
    auto ApplyRotationIfNeeded = [&](AAbilityIndicator* Indicator)
    {
        if (!Indicator || !Indicator->RotatesToDirection || SelectedUnits.Num() == 0 || !SelectedUnits[0]) return;
        const FVector From = SelectedUnits[0]->GetActorLocation();
        FVector To = Indicator->GetActorLocation();
        FVector Dir = To - From; Dir.Z = 0.f;
        if (!Dir.IsNearlyZero(1e-3f))
        {
            FRotator Rot = Dir.Rotation();
            Rot.Pitch = 0.f; Rot.Roll = 0.f;
            Indicator->SetActorRotation(Rot);
        }
    };

        // Handle range check for first unit (simplified as representative)
        if (SelectedUnits.Num() > 0 && SelectedUnits[0])
        {
            AUnitBase* Unit = SelectedUnits[0];
            const FVector ALocation = Unit->GetMassActorLocation();
            const float Distance = FVector::Dist(MouseGround, ALocation);
            if (Unit->CurrentSnapshot.AbilityClass)
            {
                if (UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>())
                {
                    if (AbilityCDO->Range != 0.f && Distance > AbilityCDO->Range)
                    {
                        // Blinking already handled above by bAnyOutOfRange
                    }
                }
            }
        }

        // If DetectOverlapWithWorkArea is disabled OR mesh is missing, just follow mouse (grounded)
        if (!CurrentIndicator->DetectOverlapWithWorkArea || !CurrentIndicator->IndicatorMesh)
        {
            // Ground to landscape keeping mesh bottom on ground
            const FBoxSphereBounds MeshBounds = CurrentIndicator->IndicatorMesh ? CurrentIndicator->IndicatorMesh->CalcBounds(CurrentIndicator->IndicatorMesh->GetComponentTransform()) : FBoxSphereBounds(CurrentIndicator->GetActorLocation(), FVector::ZeroVector, 0.f);
            const float HalfH = MeshBounds.BoxExtent.Z;
            const float BottomZ = MeshBounds.Origin.Z - HalfH;
            // An anchored mesh stands on the caster, not under the actor - its height says nothing about the mouse point.
            const float OffsetActorToBottom = CurrentIndicator->bAnchorMeshAtCaster ? 0.f : BottomZ - CurrentIndicator->GetActorLocation().Z;
            FHitResult GroundHit;
            FCollisionQueryParams Params(FName(TEXT("AbilityIndicator_MouseFollowGround")), true, CurrentIndicator);
            Params.AddIgnoredActor(CurrentIndicator);
            // is set after the resource push based on FinalLoc
            FVector TraceStart, TraceEnd;
            FVector FinalLoc = MouseGround;

            // Minimum distance to resources. The check was so far ONLY in the snap branch and was
            // additionally tied to DetectOverlapWithWorkArea - turning the branch off (because
            // it glues the marker to buildings) removed it without replacement. Here it is only pushed away in X/Y,
            // the height is freshly taken from the ground afterwards anyway.
            if (CurrentIndicator->DenyPlacementCloseToResources && CurrentIndicator->ResourcePlacementDistance > 0.f)
            {
                for (int32 Round = 0; Round < 8; ++Round)
                {
                    FVector Thrust = FVector::ZeroVector;
                    bool bInjured = false;
                    for (TActorIterator<AWorkArea> It(World); It; ++It)
                    {
                        AWorkArea* WA = *It;
                        if (!WA) continue;
                        const WorkAreaData::WorkAreaType T = WA->Type;
                        const bool bIsResourceArea = (T == WorkAreaData::Primary || T == WorkAreaData::Secondary
                            || T == WorkAreaData::Tertiary || T == WorkAreaData::Rare
                            || T == WorkAreaData::Epic || T == WorkAreaData::Legendary);
                        if (!bIsResourceArea) continue;

                        const FVector Res = WA->GetActorLocation();
                        const float D = FVector::Dist2D(FinalLoc, Res);
                        if (D < CurrentIndicator->ResourcePlacementDistance)
                        {
                            bInjured = true;
                            FVector DirectionVec = FinalLoc - Res;
                            DirectionVec.Z = 0.f;
                            if (DirectionVec.IsNearlyZero(1e-3f)) DirectionVec = FVector(1.f, 0.f, 0.f);
                            DirectionVec.Normalize();
                            Thrust += DirectionVec * (CurrentIndicator->ResourcePlacementDistance - D + 1.f);
                        }
                    }
                    if (!bInjured) break;
                    FinalLoc += FVector(Thrust.X, Thrust.Y, 0.f);
                }
            }

            FVector GroundOnly;
            if (bLandscapeOnly && SnapPointToLandscape(FinalLoc, GroundOnly, MarkerChannel))
            {
                // Only the landscape counts: the single trace below would get stuck on the first unit
                // standing between the start point and the ground.
                FinalLoc.Z = GroundOnly.Z - OffsetActorToBottom;
            }
            else
            {
                TraceStart = FVector(FinalLoc.X, FinalLoc.Y, FinalLoc.Z + 2000.f);
                TraceEnd   = FVector(FinalLoc.X, FinalLoc.Y, FinalLoc.Z - 10000.f);
                if (World->LineTraceSingleByChannel(GroundHit, TraceStart, TraceEnd, MarkerChannel, Params))
                {
                    FinalLoc.Z = GroundHit.ImpactPoint.Z - OffsetActorToBottom;
                }
            }
            CurrentIndicator->SetActorLocation(FinalLoc);
            ApplyRotationIfNeeded(CurrentIndicator);
            return;
        }

        // Distance-only logic with recursive pushback (including SnapGap), same as WorkArea
        auto GroundToLandscape = [&](const FVector& InLoc)
        {
            FVector Grounded = InLoc;
            const FBoxSphereBounds MeshBoundsNow = CurrentIndicator->IndicatorMesh->CalcBounds(CurrentIndicator->IndicatorMesh->GetComponentTransform());
            const float HalfH = MeshBoundsNow.BoxExtent.Z;
            const float BottomZ = MeshBoundsNow.Origin.Z - HalfH;
            // An anchored mesh stands on the caster, not under the actor - its height says nothing about the mouse point.
            const float OffsetActorToBottom = CurrentIndicator->bAnchorMeshAtCaster ? 0.f : BottomZ - CurrentIndicator->GetActorLocation().Z;
            FHitResult GroundHit;
            FCollisionQueryParams Params(FName(TEXT("AbilityIndicator_GroundTrace")), true, CurrentIndicator);
            Params.AddIgnoredActor(CurrentIndicator);
            const FVector TraceStart(InLoc.X, InLoc.Y, InLoc.Z + 2000.f);
            const FVector TraceEnd  (InLoc.X, InLoc.Y, InLoc.Z - 10000.f);
            FVector GroundOnly;
            if (bLandscapeOnly && SnapPointToLandscape(InLoc, GroundOnly, MarkerChannel))
            {
                Grounded.Z = GroundOnly.Z - OffsetActorToBottom;
            }
            else if (World->LineTraceSingleByChannel(GroundHit, TraceStart, TraceEnd, MarkerChannel, Params))
            {
                Grounded.Z = GroundHit.ImpactPoint.Z - OffsetActorToBottom;
            }
            return Grounded;
        };

        FVector DesiredGrounded = GroundToLandscape(MouseGround);

        // Last safe position per-indicator
        static TWeakObjectPtr<AAbilityIndicator> LastIndRef = nullptr;
        static FVector LastSafeLoc = FVector::ZeroVector;
        static bool bHasLastSafe = false;
        if (LastIndRef.Get() != CurrentIndicator)
        {
            LastIndRef = CurrentIndicator;
            bHasLastSafe = false;
        }

        // Drag extents
        const FBoxSphereBounds DragBounds = CurrentIndicator->IndicatorMesh->CalcBounds(CurrentIndicator->IndicatorMesh->GetComponentTransform());
        const FVector DragExtent = DragBounds.BoxExtent;
        const float DragXY = FMath::Max(DragExtent.X, DragExtent.Y);

        // Pick best candidate
        AActor* BestCandidate = nullptr;
        float BestDist = TNumericLimits<float>::Max();
        auto ConsiderActor = [&](AActor* Candidate)
        {
            if (!Candidate || Candidate == CurrentIndicator) return;
            // Do not consider the owner units/buildings as a blocking/snap target
            if (CurrentIndicator->bIgnoreHoldingUnitInDistanceCheck)
            {
                for (AUnitBase* U : SelectedUnits)
                {
                    if (Candidate == U) return;
                    if (ABuildingBase* OwnerBuilding = Cast<ABuildingBase>(U)) { if (Candidate == OwnerBuilding) return; }
                }
            }
            FVector OtherCenter, OtherExtent;
            if (!GetActorBoundsForSnap(Candidate, OtherCenter, OtherExtent)) return;
            const float OtherXY = FMath::Max(OtherExtent.X, OtherExtent.Y);
            const float Threshold = DragXY + OtherXY;
            const float D = FVector::Dist2D(DesiredGrounded, OtherCenter);
            if (D < Threshold && D < BestDist)
            {
                BestDist = D; BestCandidate = Candidate;
            }
        };
        for (TActorIterator<AWorkArea> ItWA(World); ItWA; ++ItWA) { ConsiderActor(*ItWA); }
        for (TActorIterator<ABuildingBase> ItBD(World); ItBD; ++ItBD) { ConsiderActor(*ItBD); }

        auto ComputeSnapForIndicator = [&](AActor* OtherActor, FVector& OutLoc)
        {
            if (!OtherActor) return false;
            const FBoxSphereBounds DragNow = CurrentIndicator->IndicatorMesh->CalcBounds(CurrentIndicator->IndicatorMesh->GetComponentTransform());
            const FVector DragCenter = DragNow.Origin;
            const FVector DragExt = DragNow.BoxExtent;
            const FVector CenterToActorOffset = DragCenter - CurrentIndicator->GetActorLocation();
            FVector OtherCenter, OtherExt;
            if (!GetActorBoundsForSnap(OtherActor, OtherCenter, OtherExt)) return false;
            float EffectiveGap = SnapGap;
            if (ABuildingBase* TargetBuilding = Cast<ABuildingBase>(OtherActor))
            {
                EffectiveGap = FMath::Max(0.f, SnapGap + TargetBuilding->SnapGapAdjustment);
                if (UCapsuleComponent* Capsule = TargetBuilding->FindComponentByClass<UCapsuleComponent>())
                {
                    float R = Capsule->GetScaledCapsuleRadius();
                    if (TargetBuilding->MassActorBindingComponent)
                    {
                        R += TargetBuilding->MassActorBindingComponent->AdditionalCapsuleRadius;
                    }
                    OtherExt.X = R; OtherExt.Y = R;
                    OtherCenter = TargetBuilding->GetMassActorLocation();
                }
            }
            const FVector2D ToTarget(MouseGround.X - OtherCenter.X, MouseGround.Y - OtherCenter.Y);
            FVector NewCenter = DragCenter;
            if (FMath::Abs(ToTarget.X) >= FMath::Abs(ToTarget.Y))
            {
                const float Sign = (ToTarget.X >= 0.f) ? 1.f : -1.f;
                NewCenter.X = OtherCenter.X + Sign * (OtherExt.X + DragExt.X + EffectiveGap);
                NewCenter.Y = OtherCenter.Y;
            }
            else
            {
                const float Sign = (ToTarget.Y >= 0.f) ? 1.f : -1.f;
                NewCenter.Y = OtherCenter.Y + Sign * (OtherExt.Y + DragExt.Y + EffectiveGap);
                NewCenter.X = OtherCenter.X;
            }
            OutLoc = GroundToLandscape(NewCenter - CenterToActorOffset);
            return true;
        };

        auto ResolveDistances = [&](FVector& InOutLoc, bool& bOutAllGood)
        {
            const int32 MaxIterations = 12;
            const float Padding = 1.0f;
            const float MinStep = 0.1f;
            bOutAllGood = false;
            TArray<AActor*> Neighbors;
            for (TActorIterator<AWorkArea> ItWA2(World); ItWA2; ++ItWA2) { if (*ItWA2) Neighbors.Add(*ItWA2); }
            for (TActorIterator<ABuildingBase> ItBD2(World); ItBD2; ++ItBD2) { if (*ItBD2) Neighbors.Add(*ItBD2); }
            FVector Working = InOutLoc;
            bool bSolved = false;
            for (int32 Iter=0; Iter<MaxIterations; ++Iter)
            {
                CurrentIndicator->SetActorLocation(Working);
                const FBoxSphereBounds DragNow = CurrentIndicator->IndicatorMesh->CalcBounds(CurrentIndicator->IndicatorMesh->GetComponentTransform());
                const FVector DragExtNow = DragNow.BoxExtent;
                const float DragR = FMath::Max(DragExtNow.X, DragExtNow.Y);
                bool bAnyViolation = false;
                FVector Accum = FVector::ZeroVector;
                for (AActor* N : Neighbors)
                {
                    if (!N) continue;
                    // Do not be blocked by the owning units/buildings
                    if (CurrentIndicator->bIgnoreHoldingUnitInDistanceCheck)
                    {
                        bool bIsSelected = false;
                        for (AUnitBase* U : SelectedUnits)
                        {
                            if (N == U) { bIsSelected = true; break; }
                            if (ABuildingBase* OwnerBuilding = Cast<ABuildingBase>(U)) { if (N == OwnerBuilding) { bIsSelected = true; break; } }
                        }
                        if (bIsSelected) continue;
                    }
                    FVector NC, NE; if (!GetActorBoundsForSnap(N, NC, NE)) continue;
                    const float NR = FMath::Max(NE.X, NE.Y);
                    float Required = DragR + NR + SnapGap;
                    if (CurrentIndicator->DetectOverlapWithWorkArea && CurrentIndicator->DenyPlacementCloseToResources)
                    {
                        if (AWorkArea* NeighborWA = Cast<AWorkArea>(N))
                        {
                            const WorkAreaData::WorkAreaType T = NeighborWA->Type;
                            const bool bIsResourceType = (T == WorkAreaData::Primary || T == WorkAreaData::Secondary || T == WorkAreaData::Tertiary || T == WorkAreaData::Rare || T == WorkAreaData::Epic || T == WorkAreaData::Legendary);
                            if (bIsResourceType)
                            {
                                Required = FMath::Max(Required, CurrentIndicator->ResourcePlacementDistance);
                            }
                        }
                    }
                    const float D = FVector::Dist2D(DragNow.Origin, NC);
                    if (D < Required)
                    {
                        bAnyViolation = true;
                        FVector Dir = (DragNow.Origin - NC); Dir.Z = 0.f;
                        if (Dir.IsNearlyZero(1e-3f)) Dir = FVector(1,0,0);
                        Dir.Normalize();
                        const float Push = (Required - D) + Padding;
                        Accum += Dir * Push;
                    }
                }
                if (!bAnyViolation) { bSolved = true; break; }
                if (Accum.Size2D() < MinStep) break;
                Working += FVector(Accum.X, Accum.Y, 0.f);
            }
            CurrentIndicator->SetActorLocation(Working);
            if (!bSolved)
            {
                const FBoxSphereBounds DragNow = CurrentIndicator->IndicatorMesh->CalcBounds(CurrentIndicator->IndicatorMesh->GetComponentTransform());
                const FVector DragExtNow = DragNow.BoxExtent;
                const float DragR = FMath::Max(DragExtNow.X, DragExtNow.Y);
                bool bStillBad = false;
                for (AActor* N : Neighbors)
                {
                    if (!N) continue;
                    // Do not be blocked by the owning units/buildings
                    if (CurrentIndicator->bIgnoreHoldingUnitInDistanceCheck)
                    {
                        bool bIsSelected = false;
                        for (AUnitBase* U : SelectedUnits)
                        {
                            if (N == U) { bIsSelected = true; break; }
                            if (ABuildingBase* OwnerBuilding = Cast<ABuildingBase>(U)) { if (N == OwnerBuilding) { bIsSelected = true; break; } }
                        }
                        if (bIsSelected) continue;
                    }
                    FVector NC, NE; if (!GetActorBoundsForSnap(N, NC, NE)) continue;
                    const float NR = FMath::Max(NE.X, NE.Y);
                    const float Required = DragR + NR + SnapGap;
                    const float D = FVector::Dist2D(DragNow.Origin, NC);
                    if (D < Required) { bStillBad = true; break; }
                }
                if (!bStillBad) bSolved = true;
            }
            bOutAllGood = bSolved;
            InOutLoc = Working;
        };

        if (BestCandidate)
        {
            FVector SnapLoc;
            if (ComputeSnapForIndicator(BestCandidate, SnapLoc))
            {
                CurrentIndicator->SetActorLocation(SnapLoc);
                bool bAllGood = false; FVector Corrected = SnapLoc; ResolveDistances(Corrected, bAllGood);
                if (!bAllGood)
                {
                    if (bHasLastSafe) { CurrentIndicator->SetActorLocation(LastSafeLoc); ApplyRotationIfNeeded(CurrentIndicator); }
                    WorkAreaIsSnapped = false; CurrentSnapActor = nullptr;
                }
                else
                {
                    CurrentIndicator->SetActorLocation(Corrected);
                    ApplyRotationIfNeeded(CurrentIndicator);
                    LastSafeLoc = Corrected; bHasLastSafe = true; WorkAreaIsSnapped = true; CurrentSnapActor = BestCandidate;
                }
                return;
            }
        }

        // No snap -> free move then resolve
        {
            FVector Proposed = DesiredGrounded;
            CurrentIndicator->SetActorLocation(Proposed);
            bool bAllGood = false; ResolveDistances(Proposed, bAllGood);
            if (!bAllGood)
            {
                if (bHasLastSafe) { CurrentIndicator->SetActorLocation(LastSafeLoc); ApplyRotationIfNeeded(CurrentIndicator); }
                WorkAreaIsSnapped = false; CurrentSnapActor = nullptr;
            }
            else
            {
                CurrentIndicator->SetActorLocation(Proposed);
                ApplyRotationIfNeeded(CurrentIndicator);
                LastSafeLoc = Proposed; bHasLastSafe = true; WorkAreaIsSnapped = false; CurrentSnapActor = nullptr;
            }
        }
}

// Server RPC to mirror ability indicator overlap state from client to server
void AExtendedControllerBase::Server_SetIndicatorOverlap_Implementation(AAbilityIndicator* Indicator, bool bOverlapping)
{
	if (!Indicator)
	{
		return;
	}
	Indicator->IsOverlappedWithNoBuildZone = bOverlapping;
}
