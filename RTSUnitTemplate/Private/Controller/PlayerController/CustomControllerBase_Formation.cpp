// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// ACustomControllerBase: formation slot math and assignment (Hungarian/greedy) (split from CustomControllerBase.cpp, 22.12.2026 - no logic change).

#include "Controller/PlayerController/CustomControllerBase.h"
#include "Core/RTSAssignmentSolver.h"
#include "Core/RTSLog.h"
#include "GameModes/RTSGameModeBase.h"
#include "System/AbilityTemplateSubsystem.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "EngineUtils.h"
#include "Landscape.h"
#include "Core/RTSGround.h"
#include "Characters/Camera/ExtendedCameraBase.h"
#include "AI/RLAgent.h"
#include "MassEntitySubsystem.h"     // Needed for FMassEntityManager, UMassEntitySubsystem
#include "MassNavigationFragments.h"
#include "ProfilingDebugging/CsvProfiler.h" // Needed for the engine's FMassMoveTargetFragment
#include "MassMovementFragments.h"  // Needed for EMassMovementAction, FMassVelocityFragment
#include "MassEntityManager.h"  // For FMassEntityManager::FlushCommands
#include "MassExecutor.h"          // Provides Defer() method context typically
#include "MassCommandBuffer.h"      // Needed for FMassDeferredSetCommand, AddFragmentInstance, PushCommand
#include "MassCommonFragments.h"
#include "Mass/UnitNavigationFragments.h"  // For FUnitNavigationPathFragment reset on client prediction
#include "Core/RTSUnitUtils.h"      // IsEntityUsable - guards the fragment access in RunUnitsAndSetWaypointsMass
#include "MassReplicationFragments.h" // For FMassNetworkIDFragment
#include "Mass/Replication/RTSWorldCacheSubsystem.h" // For MarkSkipMoveForNetID
#include "NavModifierVolume.h"
#include "Actors/FogActor.h"
#include "Engine/World.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/GameViewportClient.h" // UGameViewportClient, for the drag-release focus check
#include "UnrealClient.h"              // FViewport::HasFocus
#include "Mass/Signals/MySignals.h"
#include "Mass/UnitMassTag.h"
#include "Mass/Formation/UnitFormationSubsystem.h"
#include "Actors/MinimapActor.h"
#include "Actors/EffectArea.h"
#include "Characters/Unit/BuildingBase.h"
#include "NavigationSystem.h"
#include "NavFilters/NavigationQueryFilter.h"
#include "NavAreas/NavArea_Null.h"
#include "NavAreas/NavArea_Obstacle.h"
#include "NavMesh/RecastNavMesh.h"
#include "System/PlayerTeamSubsystem.h"
#include "System/LogisticsSubsystem.h"
#include "TimerManager.h"
#include "Templates/Function.h"
#include "GAS/GameplayAbilityBase.h"
#include "AbilitySystemComponent.h"
#include "Characters/Unit/UnitBase.h"
#include "Characters/Unit/SpeakingUnit.h"
#include "System/UnitVisualManager.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "GameplayTagContainer.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "Characters/Unit/GASUnit.h"
#include "Actors/WorkArea.h"
#include "GAS/AttributeSetBase.h"
#include "Blueprint/UserWidget.h"
#include "Framework/Application/SlateApplication.h" // actual modifier state for HealStaleModifierFlags
#include "Misc/App.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "HAL/FileManager.h"
#include "Widgets/UnitStatsTooltipWidget.h"
#include "Blueprint/WidgetLayoutLibrary.h"
#include "Blueprint/SlateBlueprintLibrary.h"
#include "Blueprint/GameViewportSubsystem.h"
#include "Widgets/TaggedUnitSelector.h"


// Helper to get a unit's world location (actor or ISM)
FVector ACustomControllerBase::GetUnitWorldLocation(const AUnitBase* Unit) const
{
    if (!Unit) return FVector::ZeroVector;

	return Unit->GetMassActorLocation();
}

namespace
{
    // Formation-local space for the directional shapes: +X points the way the group is heading,
    // +Y is to its right. A zero Forward means "leave it world-axis aligned".
    FVector OrientFormationOffset(const FVector& Local, const FVector& Forward)
    {
        if (Forward.IsNearlyZero())
        {
            return Local;
        }
        const FRotator YawOnly(0.f, Forward.Rotation().Yaw, 0.f);
        return YawOnly.RotateVector(Local);
    }

    // Concentric rings (bHalf = false) or concentric 180-degree arcs (bHalf = true), filled from
    // the centre outwards. Radii must be sorted descending: each ring is sized from the largest
    // unit still unplaced, which is the conservative choice against overlap.
    TArray<FVector> BuildRingFormationOffsets(const TArray<float>& Radii, float Spacing, bool bHalf, TArray<float>& OutCapacities)
    {
        const int32 NumUnits = Radii.Num();
        TArray<FVector> Local;
        Local.Reserve(NumUnits);
        OutCapacities.Reset();
        OutCapacities.Reserve(NumUnits);

        const float Sweep = bHalf ? PI : 2.f * PI;

        int32 Index = 0;
        float PrevRingRadius = 0.f;
        float PrevUnitRadius = 0.f;
        bool bFirstRing = true;

        while (Index < NumUnits)
        {
            const float UnitRadius = FMath::Max(Radii[Index], 1.f);

            // Ring N sits far enough out that its units clear ring N-1's units.
            const float RingRadius = bFirstRing ? 0.f : (PrevRingRadius + PrevUnitRadius + UnitRadius + Spacing);
            const float ArcStep = 2.f * UnitRadius + Spacing; // arc length one unit occupies

            int32 Capacity;
            if (RingRadius <= KINDA_SMALL_NUMBER)
            {
                Capacity = 1; // the centre point holds exactly one unit
            }
            else
            {
                // A closed ring wraps around, an open arc does not: K units on an arc only need
                // K-1 gaps, so it fits one more than a full ring of the same length.
                Capacity = FMath::FloorToInt((Sweep * RingRadius) / ArcStep) + (bHalf ? 1 : 0);
            }
            Capacity = FMath::Max(Capacity, 1);

            // A partly filled outermost ring stays spread over the whole sweep. We cannot pull it
            // inwards - RingRadius is the no-overlap constraint from the ring below it.
            const int32 Count = FMath::Min(Capacity, NumUnits - Index);

            for (int32 Slot = 0; Slot < Count; ++Slot)
            {
                float Angle;
                if (Count == 1)
                {
                    Angle = 0.f;
                }
                else if (bHalf)
                {
                    // Inclusive sweep, so the two arc ends land on the flat side of the half disc.
                    Angle = -Sweep * 0.5f + Sweep * (static_cast<float>(Slot) / static_cast<float>(Count - 1));
                }
                else
                {
                    // Exclusive, otherwise the first and last slot of a full ring would coincide.
                    Angle = Sweep * (static_cast<float>(Slot) / static_cast<float>(Count));
                }

                Local.Add(FVector(RingRadius * FMath::Cos(Angle), RingRadius * FMath::Sin(Angle), 0.f));
                // Every slot on this ring was spaced for UnitRadius. Radii arrives sorted
                // descending, so UnitRadius >= the radius of any unit at index >= Index, which
                // guarantees the identity assignment is always feasible for the solver.
                OutCapacities.Add(UnitRadius);
            }

            PrevRingRadius = RingRadius;
            PrevUnitRadius = UnitRadius;
            bFirstRing = false;
            Index += Count; // Count is always >= 1, so this terminates
        }

        return Local;
    }

    // Wedge with rows of 1, 2, 3, ... units, apex at local +X.
    TArray<FVector> BuildWedgeFormationOffsets(const TArray<float>& Radii, float Spacing, TArray<float>& OutCapacities)
    {
        const int32 NumUnits = Radii.Num();
        TArray<FVector> Local;
        Local.Reserve(NumUnits);
        OutCapacities.Reset();
        OutCapacities.Reserve(NumUnits);

        int32 Index = 0;
        int32 Row = 0;
        float Depth = 0.f; // distance behind the apex
        float PrevRowRadius = 0.f;

        while (Index < NumUnits)
        {
            const int32 Count = FMath::Min(Row + 1, NumUnits - Index);

            float RowRadius = 0.f;
            for (int32 Slot = 0; Slot < Count; ++Slot)
            {
                RowRadius = FMath::Max(RowRadius, Radii[Index + Slot]);
            }
            RowRadius = FMath::Max(RowRadius, 1.f);

            if (Row > 0)
            {
                Depth += PrevRowRadius + RowRadius + Spacing;
            }

            const float LateralStep = 2.f * RowRadius + Spacing;
            const float FirstLateral = -LateralStep * 0.5f * static_cast<float>(Count - 1);

            for (int32 Slot = 0; Slot < Count; ++Slot)
            {
                Local.Add(FVector(-Depth, FirstLateral + LateralStep * static_cast<float>(Slot), 0.f));
                OutCapacities.Add(RowRadius);
            }

            PrevRowRadius = RowRadius;
            Index += Count; // Count is always >= 1, so this terminates
            ++Row;
        }

        return Local;
    }

    // Shifts the layout so its centroid sits on the click point, matching how the grid path
    // subtracts its TrueCenter.
    void CenterFormationOffsets(TArray<FVector>& Local)
    {
        if (Local.Num() == 0)
        {
            return;
        }

        FVector Centroid = FVector::ZeroVector;
        for (const FVector& Offset : Local)
        {
            Centroid += Offset;
        }
        Centroid /= static_cast<float>(Local.Num());

        for (FVector& Offset : Local)
        {
            Offset -= Centroid;
        }
    }
}

FVector ACustomControllerBase::ComputeApproachDirection(const TArray<AUnitBase*>& Units, const FVector& TargetCenter) const
{
    FVector Centroid = FVector::ZeroVector;
    int32 Count = 0;
    for (const AUnitBase* Unit : Units)
    {
        if (!Unit) continue;
        Centroid += GetUnitWorldLocation(Unit);
        ++Count;
    }

    if (Count == 0)
    {
        return FVector::ForwardVector;
    }
    Centroid /= static_cast<float>(Count);

    FVector Direction = TargetCenter - Centroid;
    Direction.Z = 0.f;

    // Clicking on top of the group gives no usable heading. The offsets are stateless, so there is
    // no previous orientation to keep - fall back to world +X.
    return Direction.IsNearlyZero(1.f) ? FVector::ForwardVector : Direction.GetSafeNormal();
}

TArray<FVector> ACustomControllerBase::ComputeSlotOffsets(const TArray<AUnitBase*>& Units, float Spacing) const
{
    return ComputeSlotOffsetsDirectional(Units, Spacing, FVector::ZeroVector);
}

TArray<FVector> ACustomControllerBase::ComputeSlotOffsetsDirectional(const TArray<AUnitBase*>& Units, float Spacing, const FVector& Forward, TArray<float>* OutSlotCapacities) const
{
    if (OutSlotCapacities)
    {
        OutSlotCapacities->Reset();
    }

    int32 NumUnits = Units.Num();
    LastSlotIsAirLayer.Reset();
    if (NumUnits == 0) return TArray<FVector>();

    // Mixed group: two layers (ground grid + air grid), both centred on the target. Each layer is built from its own
    // units (sorted order kept), the slots are merged back at the units' original indices. Capacities are always
    // explicit here - the grid fallback in BuildCostMatrix only works for one regular grid.
    if (bLayerFlyersAboveGround)
    {
        TArray<int32> AirIdx, GroundIdx;
        TArray<AUnitBase*> AirUnits, GroundUnits;
        for (int32 i = 0; i < NumUnits; ++i)
        {
            AUnitBase* U = Units[i];
            if (U && U->IsFlying) { AirIdx.Add(i); AirUnits.Add(U); }
            else { GroundIdx.Add(i); GroundUnits.Add(U); }
        }
        if (AirIdx.Num() > 0 && GroundIdx.Num() > 0)
        {
            TArray<float> GroundCaps, AirCaps;
            const TArray<FVector> GroundOffsets = ComputeSlotOffsetsDirectional(GroundUnits, Spacing, Forward, &GroundCaps);
            const TArray<FVector> AirOffsets = ComputeSlotOffsetsDirectional(AirUnits, Spacing, Forward, &AirCaps);
            if (GroundCaps.Num() != GroundUnits.Num()) GroundCaps = ComputeGridSlotCapacities(GroundUnits);
            if (AirCaps.Num() != AirUnits.Num()) AirCaps = ComputeGridSlotCapacities(AirUnits);

            TArray<FVector> Merged; Merged.SetNum(NumUnits);
            TArray<float> MergedCaps; MergedCaps.SetNumZeroed(NumUnits);
            TArray<bool> IsAir; IsAir.Init(false, NumUnits);
            for (int32 k = 0; k < GroundIdx.Num(); ++k)
            {
                Merged[GroundIdx[k]] = GroundOffsets.IsValidIndex(k) ? GroundOffsets[k] : FVector::ZeroVector;
                MergedCaps[GroundIdx[k]] = GroundCaps.IsValidIndex(k) ? GroundCaps[k] : 1e6f;
            }
            for (int32 k = 0; k < AirIdx.Num(); ++k)
            {
                Merged[AirIdx[k]] = AirOffsets.IsValidIndex(k) ? AirOffsets[k] : FVector::ZeroVector;
                MergedCaps[AirIdx[k]] = AirCaps.IsValidIndex(k) ? AirCaps[k] : 1e6f;
                IsAir[AirIdx[k]] = true;
            }
            if (OutSlotCapacities)
            {
                *OutSlotCapacities = MergedCaps;
            }
            LastSlotIsAirLayer = IsAir; // after the sub calls (they reset it)
            return Merged;
        }
    }

	float ActualSpacing = (Spacing < 0.f) ? GridSpacing : Spacing;

    // 1. Collect radii for all units
    TArray<float> Radii;
    Radii.Reserve(NumUnits);
    for (const AUnitBase* Unit : Units)
    {
        float R = 50.0f; // Default fallback radius
        if (Unit && Unit->GetCapsuleComponent())
        {
            R = Unit->GetCapsuleComponent()->GetScaledCapsuleRadius()*GridCapsuleMultiplier;
        }
        Radii.Add(R);
    }

    // 1b. Ring- and wedge-based shapes do not use the row/column grid at all.
    if (!IsGridBasedFormationShape(GridFormationShape))
    {
        TArray<FVector> Local;
        TArray<float> Capacities;
        switch (GridFormationShape)
        {
        case EGridShape::Circle:
            Local = BuildRingFormationOffsets(Radii, ActualSpacing, /*bHalf=*/false, Capacities);
            break;
        case EGridShape::HalfCircle:
            Local = BuildRingFormationOffsets(Radii, ActualSpacing, /*bHalf=*/true, Capacities);
            break;
        case EGridShape::Triangle:
        default:
            Local = BuildWedgeFormationOffsets(Radii, ActualSpacing, Capacities);
            break;
        }

        CenterFormationOffsets(Local);
        for (FVector& Offset : Local)
        {
            Offset = OrientFormationOffset(Offset, Forward);
        }

        if (OutSlotCapacities)
        {
            // Radii here carry GridCapsuleMultiplier, but BuildCostMatrix compares against raw
            // capsule radii. Divide it back out so the two are on the same scale.
            const float InvMultiplier = 1.f / FMath::Max(GridCapsuleMultiplier, KINDA_SMALL_NUMBER);
            OutSlotCapacities->Reserve(Capacities.Num());
            for (float Capacity : Capacities)
            {
                OutSlotCapacities->Add(Capacity * InvMultiplier);
            }
        }
        return Local;
    }

    // 2. Determine grid dimensions
    int32 GridSize = ComputeGridSize(NumUnits);
    int32 NumRows = FMath::CeilToInt((float)NumUnits / (float)GridSize);

    // 3. Compute max radius per row and column to ensure no overlaps in a non-uniform grid
    TArray<float> MaxR_Col; MaxR_Col.Init(0.0f, GridSize);
    TArray<float> MaxR_Row; MaxR_Row.Init(0.0f, NumRows);

    for (int32 i = 0; i < NumUnits; ++i)
    {
        int32 Row = i / GridSize;
        int32 Col = i % GridSize;
        float R = Radii[i];
        MaxR_Col[Col] = FMath::Max(MaxR_Col[Col], R);
        MaxR_Row[Row] = FMath::Max(MaxR_Row[Row], R);
    }

    // 4. Calculate X and Y positions for each column and row
    TArray<float> XPositions; XPositions.Init(0.0f, GridSize);
    TArray<float> YPositions; YPositions.Init(0.0f, NumRows);

    // Start with first column/row at 0. Next positions are previous + radii + spacing
    for (int32 c = 1; c < GridSize; ++c)
    {
        XPositions[c] = XPositions[c - 1] + MaxR_Col[c - 1] + MaxR_Col[c] + ActualSpacing;
    }

    for (int32 r = 1; r < NumRows; ++r)
    {
        YPositions[r] = YPositions[r - 1] + MaxR_Row[r - 1] + MaxR_Row[r] + ActualSpacing;
    }

    // 5. Center the grid including unit widths
    float LeftEdge = XPositions[0] - MaxR_Col[0];
    float RightEdge = XPositions[GridSize - 1] + MaxR_Col[GridSize - 1];
    float TopEdge = YPositions[0] - MaxR_Row[0];
    float BottomEdge = YPositions[NumRows - 1] + MaxR_Row[NumRows - 1];
    // 6. Generate offsets
    // Staggered shifts every odd row sideways by half a column pitch. The columns are
    // non-uniform (they are sized from the widest unit in each), so use the average pitch.
    const float StaggerShift = (GridFormationShape == EGridShape::Staggered && GridSize > 1)
        ? ((XPositions[GridSize - 1] - XPositions[0]) / static_cast<float>(GridSize - 1)) * 0.5f
        : 0.f;

    // Fold half the shift into the centre. Only odd rows move right, so without this the whole
    // group's centroid would sit right of the point the player clicked.
    FVector TrueCenter((LeftEdge + RightEdge) * 0.5f + StaggerShift * 0.5f, (TopEdge + BottomEdge) * 0.5f, 0.0f);

    TArray<FVector> Offsets;
    Offsets.Reserve(NumUnits);
    for (int32 i = 0; i < NumUnits; ++i)
    {
        int32 Row = i / GridSize;
        int32 Col = i % GridSize;
        const float RowShift = (Row % 2 == 1) ? StaggerShift : 0.f;
        Offsets.Add(FVector(XPositions[Col] + RowShift, YPositions[Row], 0.f) - TrueCenter);
    }

    return Offsets;
}

TArray<TArray<float>> ACustomControllerBase::BuildCostMatrix(
    const TArray<AUnitBase*>& Units,
    const TArray<FVector>& SlotOffsets,
    const FVector& TargetCenter,
    const TArray<float>& SlotCapacities) const
{
    int32 N = Units.Num();
    if (N == 0) return TArray<TArray<float>>();

    // 1. Collect radii and identify slot capacities
    TArray<float> Radii;
    Radii.Reserve(N);
    for (const AUnitBase* Unit : Units)
    {
        float R = 50.0f;
        if (Unit && Unit->GetCapsuleComponent())
            R = Unit->GetCapsuleComponent()->GetScaledCapsuleRadius();
        Radii.Add(R);
    }

    int32 GridSize = ComputeGridSize(N);
    int32 NumRows = FMath::CeilToInt((float)N / (float)GridSize);

    TArray<float> MaxR_Col; MaxR_Col.Init(0.0f, GridSize);
    TArray<float> MaxR_Row; MaxR_Row.Init(0.0f, NumRows);

    for (int32 i = 0; i < N; ++i)
    {
        int32 Row = i / GridSize;
        int32 Col = i % GridSize;
        float R = Radii[i];
        MaxR_Col[Col] = FMath::Max(MaxR_Col[Col], R);
        MaxR_Row[Row] = FMath::Max(MaxR_Row[Row], R);
    }

    // 2. Build the matrix with penalties
    // A slot's capacity is the unit radius it was spaced for. The ring and wedge layouts report
    // that directly (SlotCapacities); the grid layout does not, so for it we re-derive the
    // capacity from the slot's row/column, which is only meaningful because grid slots really do
    // sit on a regular row/column lattice.
    const bool bHaveExplicitCapacities = (SlotCapacities.Num() == N);
    // Two formation layers (bLayerFlyersAboveGround): a unit only takes a slot of its own layer.
    const bool bLayered = (LastSlotIsAirLayer.Num() == N);

    TArray<TArray<float>> Cost;
    Cost.SetNum(N);
    for (int32 i = 0; i < N; ++i)
    {
        float UnitR = Radii[i];
        FVector UnitLoc = GetUnitWorldLocation(Units[i]);

        Cost[i].SetNum(N);
        for (int32 j = 0; j < N; ++j)
        {
            FVector SlotWorld = TargetCenter + (SlotOffsets.IsValidIndex(j) ? SlotOffsets[j] : FVector::ZeroVector);
            float DistSq = FVector::DistSquared(UnitLoc, SlotWorld);

            float Capacity;
            if (bHaveExplicitCapacities)
            {
                Capacity = SlotCapacities[j];
            }
            else
            {
                int32 Row = j / GridSize;
                int32 Col = j % GridSize;
                Capacity = FMath::Min(MaxR_Col[Col], MaxR_Row[Row]);
            }

            // If unit is too large for the slot's allocated space, add a massive penalty.
            // We use a small epsilon for float comparison.
            if (UnitR > Capacity + 0.1f)
            {
                Cost[i][j] = DistSq + 1e10f;
            }
            else
            {
                Cost[i][j] = DistSq;
            }
            if (bLayered && Units[i] && Units[i]->IsFlying != LastSlotIsAirLayer[j])
            {
                Cost[i][j] += 1e12f;
            }
        }
    }
    return Cost;
}

TArray<float> ACustomControllerBase::ComputeGridSlotCapacities(const TArray<AUnitBase*>& Units) const
{
    const int32 N = Units.Num();
    TArray<float> Caps;
    if (N == 0) return Caps;
    const int32 GridSize = ComputeGridSize(N);
    const int32 NumRows = FMath::CeilToInt((float)N / (float)GridSize);
    TArray<float> MaxR_Col; MaxR_Col.Init(0.0f, GridSize);
    TArray<float> MaxR_Row; MaxR_Row.Init(0.0f, NumRows);
    for (int32 i = 0; i < N; ++i)
    {
        const float R = (Units[i] && Units[i]->GetCapsuleComponent()) ? Units[i]->GetCapsuleComponent()->GetScaledCapsuleRadius() : 50.f;
        MaxR_Col[i % GridSize] = FMath::Max(MaxR_Col[i % GridSize], R);
        MaxR_Row[i / GridSize] = FMath::Max(MaxR_Row[i / GridSize], R);
    }
    Caps.SetNum(N);
    for (int32 j = 0; j < N; ++j)
    {
        Caps[j] = FMath::Min(MaxR_Col[j % GridSize], MaxR_Row[j / GridSize]);
    }
    return Caps;
}

void ACustomControllerBase::ForceFormationRecalculation()
{
    bForceFormationRecalculation = true;
}

bool ACustomControllerBase::ShouldRecalculateFormation() const
{
    if (bForceFormationRecalculation) return true;

    // The directional shapes bake the approach direction into their offsets. Caching them across
    // orders was safe while every shape was world-axis aligned, but now a second order in another
    // direction would reuse the FIRST order's orientation - a wedge sent north then south would
    // arrive pointing backwards.
    if (IsDirectionalFormationShape(GridFormationShape)) return true;

    if (SelectedUnits.Num() != LastFormationUnits.Num()) return true;
    TSet<TWeakObjectPtr<AUnitBase>> LastSet(LastFormationUnits);
    for (AUnitBase* U : SelectedUnits)
        if (!LastSet.Contains(U)) return true;
    return false;
}

void ACustomControllerBase::RecalculateFormation(const FVector& TargetCenter, float Spacing)
{
    int32 N = SelectedUnits.Num();
    if (N == 0) return;
    UnitFormationOffsets.Empty();
    LastFormationUnits.Empty();

    // 1. Sort a local copy of units by radius to ensure size-matched formation assignment
    TArray<AUnitBase*> SortedUnits = SelectedUnits;
    SortedUnits.Sort([](const AUnitBase& A, const AUnitBase& B) {
        float RA = 50.0f;
        if (A.GetCapsuleComponent()) RA = A.GetCapsuleComponent()->GetScaledCapsuleRadius();
        float RB = 50.0f;
        if (B.GetCapsuleComponent()) RB = B.GetCapsuleComponent()->GetScaledCapsuleRadius();
        return RA > RB;
    });

    // 2. Compute non-uniform offsets tailored for these units. The directional shapes are
    // oriented along the way the group is about to travel, so a wedge points at the destination
    // and a half circle bulges towards it instead of always facing world +X.
    TArray<float> SlotCapacities;
    auto Offsets = ComputeSlotOffsetsDirectional(SortedUnits, Spacing, ComputeApproachDirection(SortedUnits, TargetCenter), &SlotCapacities);

    // 3. Match units to slots. By including radius info in BuildCostMatrix, we ensure big units get big slots.
    auto Cost = BuildCostMatrix(SortedUnits, Offsets, TargetCenter, SlotCapacities);

    // See FormationHungarianMaxUnits: the optimal solution is cubic and was the entire click
    // stutter with large groups.
    const bool bUseGreedy = (FormationHungarianMaxUnits > 0 && N > FormationHungarianMaxUnits);
    auto Assign = bUseGreedy ? RTSAssignmentSolver::SolveGreedy(Cost) : RTSAssignmentSolver::SolveHungarian(Cost);

    for (int32 i = 0; i < N; ++i)
    {
        UnitFormationOffsets.Add(SortedUnits[i], Offsets[Assign[i]]);
        LastFormationUnits.Add(SortedUnits[i]);
    }
    bForceFormationRecalculation = false;
}

bool ACustomControllerBase::ValidateAndAdjustGridLocation(const TArray<AUnitBase*>& Units, FVector& InOutLocation, TArray<FVector>& OutOffsets, float& OutSpacing)
{
    UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(GetWorld());
    OutSpacing = GridSpacing;

    // Orientation for the directional shapes. It is derived from the selection's centroid, so it
    // does not depend on unit order and stays the same for the sorted copy built further down.
    // Grid shapes ignore it entirely.
    const FVector FormationForward = ComputeApproachDirection(Units, InOutLocation);

    // Pure flier group: don't move the target onto the navmesh (see AdjustBatchTargetsForNav).
    const bool bAllFly = Units.Num() > 0
        && !Units.ContainsByPredicate([](const AUnitBase* U) { return U && !U->IsFlying; });
    if (!NavSys || Units.Num() == 0 || bAllFly)
    {
        OutOffsets = ComputeSlotOffsetsDirectional(Units, OutSpacing, FormationForward);
        return true;
    }

    // 0. Ensure InOutLocation is not in a dirty area before we start
    FNavLocation CenterNav;
    if (NavSys->ProjectPointToNavigation(InOutLocation, CenterNav, FVector(1000.f, 1000.f, 1000.f)))
    {
        bool bCenterDirty = false;
        const ANavigationData* NavData = NavSys->GetNavDataForProps(FNavAgentProperties());
        if (const ARecastNavMesh* Recast = Cast<ARecastNavMesh>(NavData))
        {
            const uint32 PolyAreaID = Recast->GetPolyAreaID(CenterNav.NodeRef);
            const UClass* PolyAreaClass = Recast->GetAreaClass(PolyAreaID);
            bCenterDirty = PolyAreaClass && PolyAreaClass->IsChildOf(UNavArea_Obstacle::StaticClass());
        }

        if (bCenterDirty)
        {
            // Radial search for nearest non-dirty center
            static const float Radii[] = {200.f, 400.f, 800.f, 1600.f};
            static const int32 Slices = 12;
            bool bFoundCenter = false;
            for (float R : Radii)
            {
                for (int32 s = 0; s < Slices; ++s)
                {
                    const float Angle = (2 * PI) * (float(s) / float(Slices));
                    const FVector Candidate = InOutLocation + FVector(FMath::Cos(Angle), FMath::Sin(Angle), 0.f) * R;
                    FNavLocation CandNav;
                    if (NavSys->ProjectPointToNavigation(Candidate, CandNav, FVector(1000.f, 1000.f, 1000.f)))
                    {
                        if (const ARecastNavMesh* RM = Cast<ARecastNavMesh>(NavData))
                        {
                            const uint32 AID = RM->GetPolyAreaID(CandNav.NodeRef);
                            const UClass* AC = RM->GetAreaClass(AID);
                            if (!(AC && AC->IsChildOf(UNavArea_Obstacle::StaticClass())))
                            {
                                InOutLocation = CandNav.Location;
                                bFoundCenter = true;
                                break;
                            }
                        }
                    }
                }
                if (bFoundCenter) break;
            }
        }
        else
        {
            InOutLocation = CenterNav.Location;
        }
    }

    // 1. Consistency: Sort by radius to match RecalculateFormation using a stable sort
    TArray<AUnitBase*> LocalUnits = Units;
    LocalUnits.Sort([](const AUnitBase& A, const AUnitBase& B) {
        float RA = 50.0f;
        if (A.GetCapsuleComponent()) RA = A.GetCapsuleComponent()->GetScaledCapsuleRadius();
        float RB = 50.0f;
        if (B.GetCapsuleComponent()) RB = B.GetCapsuleComponent()->GetScaledCapsuleRadius();
        if (FMath::IsNearlyEqual(RA, RB)) return A.GetName() > B.GetName();
        return RA > RB;
    });

    const float SpacingSteps[] = { 1.0f, 0.7f, 0.4f, 0.1f };
    bool bFinalSuccess = false;

    for (float StepMult : SpacingSteps)
    {
        OutSpacing = GridSpacing * StepMult;
        
        // Try up to 5 times to shift the grid to a valid location at this spacing
        for (int32 Try = 0; Try < 5; ++Try)
        {
            OutOffsets = ComputeSlotOffsetsDirectional(LocalUnits, OutSpacing, FormationForward);
            bool bAllValid = true;
            FVector FirstFailedPointShift = FVector::ZeroVector;

            for (const FVector& Off : OutOffsets)
            {
                FVector TargetP = InOutLocation + Off;
                FNavLocation NavLoc;
                bool bOnNavMesh = NavSys->ProjectPointToNavigation(TargetP, NavLoc, NavMeshProjectionExtent);

            				bool bInDirtyArea = false;
            				if (bOnNavMesh)
            				{
            					const ANavigationData* NavData = NavSys->GetNavDataForProps(FNavAgentProperties());
            					if (const ARecastNavMesh* Recast = Cast<ARecastNavMesh>(NavData))
            					{
            						const uint32 PolyAreaID = Recast->GetPolyAreaID(NavLoc.NodeRef);
            						const UClass* PolyAreaClass = Recast->GetAreaClass(PolyAreaID);
            						bInDirtyArea = PolyAreaClass && PolyAreaClass->IsChildOf(UNavArea_Obstacle::StaticClass());
            					}
            				}

                if (!bOnNavMesh || bInDirtyArea)
                {
                    bAllValid = false;
                    // Find nearest nav location for THIS point to calculate a shift for the whole grid
                    if (NavSys->ProjectPointToNavigation(TargetP, NavLoc, FVector(1000.f, 1000.f, 1000.f)))
                    {
                        FirstFailedPointShift = NavLoc.Location - TargetP;
                    }
                    break; 
                }
            }

            if (bAllValid)
            {
                bFinalSuccess = true;
                break;
            }

            // If not all valid, shift InOutLocation based on the first point that failed
            if (!FirstFailedPointShift.IsNearlyZero())
            {
                InOutLocation += FirstFailedPointShift;
            }
            else
            {
                // Fallback: just project center again with wide extent
                if (NavSys->ProjectPointToNavigation(InOutLocation, CenterNav, FVector(1000.f, 1000.f, 1000.f)))
                {
                    InOutLocation = CenterNav.Location;
                }
            }
        }
        
        if (bFinalSuccess) break;
    }

    if (!bFinalSuccess)
    {
        // Final attempt: individually adjust each point that is still invalid
        OutOffsets = ComputeSlotOffsetsDirectional(LocalUnits, OutSpacing, FormationForward);
        for (int32 i = 0; i < OutOffsets.Num(); ++i)
        {
            FVector TargetP = InOutLocation + OutOffsets[i];
            FNavLocation NavLoc;
            if (NavSys->ProjectPointToNavigation(TargetP, NavLoc, FVector(1000.f, 1000.f, 1000.f)))
            {
                bool bDirty = false;
                const ANavigationData* NavData = NavSys->GetNavDataForProps(FNavAgentProperties());
                if (const ARecastNavMesh* Recast = Cast<ARecastNavMesh>(NavData))
                {
                    const uint32 PolyAreaID = Recast->GetPolyAreaID(NavLoc.NodeRef);
                    const UClass* PolyAreaClass = Recast->GetAreaClass(PolyAreaID);
                    bDirty = PolyAreaClass && PolyAreaClass->IsChildOf(UNavArea_Obstacle::StaticClass());
                }

                if (bDirty)
                {
                    // Snap to nearest non-dirty
                    static const float Radii[] = {150.f, 300.f, 600.f, 900.f};
                    static const int32 Slices = 12;
                    bool bFoundSafe = false;
                    for (float R : Radii)
                    {
                        for (int32 s = 0; s < Slices; ++s)
                        {
                            const float Angle = (2 * PI) * (float(s) / float(Slices));
                            const FVector Candidate = TargetP + FVector(FMath::Cos(Angle), FMath::Sin(Angle), 0.f) * R;
                            FNavLocation CandNav;
                            if (NavSys->ProjectPointToNavigation(Candidate, CandNav, FVector(1000.f, 1000.f, 1000.f)))
                            {
                                if (const ARecastNavMesh* RM = Cast<ARecastNavMesh>(NavData))
                                {
                                    const uint32 AID = RM->GetPolyAreaID(CandNav.NodeRef);
                                    const UClass* AC = RM->GetAreaClass(AID);
                                    if (!(AC && AC->IsChildOf(UNavArea_Obstacle::StaticClass())))
                                    {
                                        OutOffsets[i] = CandNav.Location - InOutLocation;
                                        bFoundSafe = true;
                                        break;
                                    }
                                }
                            }
                        }
                        if (bFoundSafe) break;
                    }
                    if (!bFoundSafe)
                    {
                        OutOffsets[i] = NavLoc.Location - InOutLocation; // Fallback to dirty projected point if no safe one found
                    }
                }
                else
                {
                    OutOffsets[i] = NavLoc.Location - InOutLocation;
                }
            }
            else
            {
                // If individual projection fails, fallback to the already-validated formation center
                OutOffsets[i] = FVector::ZeroVector; 
            }
        }
    }

    return true; 
}
