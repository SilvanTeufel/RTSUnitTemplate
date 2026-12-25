// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// ACustomControllerBase: formation line drag (split from CustomControllerBase.cpp, 22.12.2026 - no logic change).

#include "Controller/PlayerController/CustomControllerBase.h"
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
#include "Framework/Application/SlateApplication.h" // real modifier state for HealStaleModifierFlags
#include "Misc/App.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "HAL/FileManager.h"
#include "Widgets/UnitStatsTooltipWidget.h"
#include "Blueprint/WidgetLayoutLibrary.h"
#include "Blueprint/SlateBlueprintLibrary.h"
#include "Blueprint/GameViewportSubsystem.h"
#include "Widgets/TaggedUnitSelector.h"


// ==============================================================================================
// Formation drag line
// ==============================================================================================

namespace
{
	/** Perpendicular distance from P to the segment AB, in the XY plane. */
	float PointSegmentDistance2D(const FVector& P, const FVector& A, const FVector& B)
	{
		const FVector2D PP(P.X, P.Y);
		const FVector2D AA(A.X, A.Y);
		const FVector2D BB(B.X, B.Y);
		const FVector2D AB = BB - AA;
		const float LenSq = AB.SizeSquared();
		if (LenSq <= KINDA_SMALL_NUMBER)
		{
			return FVector2D::Distance(PP, AA);
		}
		const float T = FMath::Clamp(FVector2D::DotProduct(PP - AA, AB) / LenSq, 0.f, 1.f);
		return FVector2D::Distance(PP, AA + AB * T);
	}

	/**
	 * Douglas-Peucker. Iterative with an explicit stack: the recursive form can nest once per input
	 * point, and the sample buffer can hold hundreds.
	 */
	void SimplifyPath2D(const TArray<FVector>& In, float Tolerance, TArray<FVector>& Out)
	{
		Out.Reset();
		const int32 Num = In.Num();
		if (Num == 0) return;
		if (Num <= 2 || Tolerance <= KINDA_SMALL_NUMBER)
		{
			Out = In;
			return;
		}

		TArray<bool> Keep;
		Keep.Init(false, Num);
		Keep[0] = true;
		Keep[Num - 1] = true;

		TArray<TPair<int32, int32>> Stack;
		Stack.Push(TPair<int32, int32>(0, Num - 1));

		while (Stack.Num() > 0)
		{
			const TPair<int32, int32> Range = Stack.Pop();
			const int32 First = Range.Key;
			const int32 Last = Range.Value;
			if (Last <= First + 1) continue;

			float MaxDist = 0.f;
			int32 MaxIndex = INDEX_NONE;
			for (int32 i = First + 1; i < Last; ++i)
			{
				const float D = PointSegmentDistance2D(In[i], In[First], In[Last]);
				if (D > MaxDist)
				{
					MaxDist = D;
					MaxIndex = i;
				}
			}

			if (MaxIndex != INDEX_NONE && MaxDist > Tolerance)
			{
				Keep[MaxIndex] = true;
				Stack.Push(TPair<int32, int32>(First, MaxIndex));
				Stack.Push(TPair<int32, int32>(MaxIndex, Last));
			}
		}

		Out.Reserve(Num);
		for (int32 i = 0; i < Num; ++i)
		{
			if (Keep[i]) Out.Add(In[i]);
		}
	}

	/** Total 2D length of a polyline. */
	float PathLength2D(const TArray<FVector>& Path)
	{
		float Total = 0.f;
		for (int32 i = 1; i < Path.Num(); ++i)
		{
			Total += FVector::Dist2D(Path[i - 1], Path[i]);
		}
		return Total;
	}
}

bool ACustomControllerBase::IsUnitEligibleForFormationLine(const AUnitBase* Unit) const
{
	if (!Unit || Unit == CameraUnitWithTag) return false;
	if (Unit->UnitState == UnitData::Dead) return false;
	if (!Unit->IsInitialized || !Unit->CanMove) return false;
	// Buildings and construction sites have no business being strung out on a line.
	if (Unit->bIsBuilding || Unit->bIsConstructionUnit) return false;
	if (!Unit->bIsMassUnit) return false;
	return true;
}

bool ACustomControllerBase::IsFormationLineDragValid() const
{
	if (!bFormationLineDragActive || !bFormationLineDragArmed || FormationLineDragUnits.Num() < 2)
	{
		return false;
	}
	if (FormationLinePath.Num() < 2)
	{
		return false;
	}

	// Arc length, not start-to-end distance: a tight curve or a hook can cover plenty of ground
	// while its endpoints sit close together, and that is still a deliberate gesture.
	return PathLength2D(FormationLinePath) >= FMath::Max(FormationLineDragThreshold, 1.f);
}

bool ACustomControllerBase::CanStartFormationLineDrag() const
{
	// A line through a single unit is just a move.
	if (SelectedUnits.Num() < 2) return false;

	// Shift queues waypoints and Alt cancels/destroys - both own the click already.
	if (IsShiftPressed || AltIsPressed) return false;

	// Tab overlay swallows the whole left-click path (LeftClickPressedMass early-outs on it).
	if (!CameraBase || CameraBase->TabToggled) return false;

	// Another mouse-driven mode is mid-gesture.
	if (CurrentDraggedAbilityIndicator || CurrentDraggedUnitBase) return false;
	if (SelectedUnits[0] && SelectedUnits[0]->CurrentDraggedWorkArea) return false;

	// Box-select rebuilds SelectedUnits every frame while it is running, so the count we would
	// distribute along the line is not stable.
	if (HUDBase && HUDBase->bSelectFriendly) return false;

	// Need at least two units that can actually be sent to a slot. A selection of buildings would
	// otherwise arm a drag, draw a full preview and then command nobody.
	int32 EligibleCount = 0;
	for (const AUnitBase* Unit : SelectedUnits)
	{
		if (IsUnitEligibleForFormationLine(Unit) && ++EligibleCount >= 2)
		{
			return true;
		}
	}

	return false;
}

void ACustomControllerBase::BeginFormationLineDrag(const FVector& StartWorld, bool bAttackMove, bool bFromRightMouse)
{
	if (StartWorld.ContainsNaN())
	{
		return;
	}

	// Pressing the other button mid-gesture must not hijack a live drag: that would silently move
	// its origin, flip move/attack-move and hand ownership to a button whose release the first
	// button's release then cannot match.
	if (bFormationLineDragActive)
	{
		return;
	}

	// Snapshot the group now. SelectedUnits can be rewritten before the release (box-select,
	// units dying, HUD re-selection) and the order must still go to the units the line was drawn
	// for. Weak pointers so a unit destroyed mid-drag simply drops out.
	FormationLineDragUnits.Reset();
	FormationLineDragUnits.Reserve(SelectedUnits.Num());
	for (AUnitBase* Unit : SelectedUnits)
	{
		if (Unit)
		{
			FormationLineDragUnits.Add(Unit);
		}
	}

	bFormationLineDragActive = true;
	// Hold time + screen distance start now; only once both are reached may a line be created.
	bFormationLineDragArmed = false;
	FormationLineDragStartTime = GetWorld() ? GetWorld()->GetRealTimeSeconds() : 0.0;
	{
		float MouseX = 0.f, MouseY = 0.f;
		GetMousePosition(MouseX, MouseY);
		FormationLineDragStartScreen = FVector2D(MouseX, MouseY);
	}
	FormationLinePlaneZ = StartWorld.Z;
	bFormationLineDragIsAttackMove = bAttackMove;
	bFormationLineDragFromRightMouse = bFromRightMouse;
	FormationLineStartWorld = StartWorld;
	// Until the mouse actually moves the path holds one point, so IsFormationLineDragValid stays
	// false and nothing is drawn or issued.
	FormationLineEndWorld = StartWorld;
	FormationLinePath.Reset();
	FormationLinePath.Add(StartWorld);
}

void ACustomControllerBase::UpdateFormationLineDrag(const FVector& CurrentWorld)
{
	if (!bFormationLineDragActive || CurrentWorld.ContainsNaN())
	{
		return;
	}

	// Armed only after hold time AND screen distance. Once armed it stays so - dragging back
	// to the start point does not turn the gesture back into a click (the world threshold handles that).
	if (!bFormationLineDragArmed)
	{
		const double HeldSeconds = GetWorld() ? GetWorld()->GetRealTimeSeconds() - FormationLineDragStartTime : 0.0;
		float MouseX = 0.f, MouseY = 0.f;
		const bool bHasMouse = GetMousePosition(MouseX, MouseY);
		const float PixelTravel = bHasMouse ? FVector2D::Distance(FVector2D(MouseX, MouseY), FormationLineDragStartScreen) : 0.f;
		bFormationLineDragArmed = HeldSeconds >= FormationLineHoldTime && PixelTravel >= FormationLineDragThresholdPixels;
	}

	FormationLineEndWorld = CurrentWorld;

	if (FormationLinePath.Num() == 0)
	{
		FormationLinePath.Add(CurrentWorld);
		return;
	}

	// Record a new sample only once the cursor has actually travelled, so a still hand does not
	// pack the buffer with duplicates.
	if (FVector::Dist2D(FormationLinePath.Last(), CurrentWorld) < FMath::Max(FormationPathSampleDistance, 1.f))
	{
		return;
	}

	const int32 MaxSamples = FMath::Clamp(FormationPathMaxSamples, 8, 2048);
	if (FormationLinePath.Num() >= MaxSamples)
	{
		// Drop every other interior sample instead of refusing to grow: the stroke keeps its full
		// extent at half the resolution, rather than freezing partway through the drag.
		TArray<FVector> Decimated;
		Decimated.Reserve(FormationLinePath.Num() / 2 + 2);
		Decimated.Add(FormationLinePath[0]);
		for (int32 i = 1; i < FormationLinePath.Num() - 1; i += 2)
		{
			Decimated.Add(FormationLinePath[i]);
		}
		Decimated.Add(FormationLinePath.Last());
		FormationLinePath = MoveTemp(Decimated);
	}

	FormationLinePath.Add(CurrentWorld);
}

void ACustomControllerBase::CancelFormationLineDrag()
{
	bFormationLineDragActive = false;
	bFormationLineDragIsAttackMove = false;
	bFormationLineDragFromRightMouse = false;
	FormationLineDragUnits.Reset();
	FormationLinePath.Reset();

	if (HUDBase)
	{
		HUDBase->ClearFormationLine();
	}
}

void ACustomControllerBase::GetEffectiveFormationPath(int32 NumUnits, float MaxUnitRadius, TArray<FVector>& OutPath) const
{
	// Flatten out the hand wobble so a roughly straight drag collapses to a clean two-point line,
	// while a deliberate curve keeps its shape.
	SimplifyPath2D(FormationLinePath, FMath::Max(FormationPathSimplifyTolerance, 0.f), OutPath);

	for (FVector& P : OutPath)
	{
		P.Z = 0.f;
	}

	if (OutPath.Num() < 2 || !bFormationLineEnforceMinSpacing || NumUnits < 2)
	{
		return;
	}

	const float BaseLength = PathLength2D(OutPath);
	if (BaseLength <= KINDA_SMALL_NUMBER)
	{
		return;
	}

	// Two neighbours need (r_a + r_b + GridSpacing) between them. Size from the widest unit so no
	// pair can end up too tight regardless of who lands where.
	const float MaxRadius = (MaxUnitRadius > 0.f) ? MaxUnitRadius : 50.f;
	const float MinStep = 2.f * MaxRadius + GridSpacing;

	// Clamped, otherwise a large selection on a short drag would fling the outer units off the map.
	// Past the clamp units simply stand closer together and Mass avoidance copes.
	const float MaxLength = FMath::Max(FormationLineMaxLength, BaseLength);

	const TArray<FVector> BasePath = OutPath;
	float Required = FMath::Min(MinStep * static_cast<float>(NumUnits - 1), MaxLength);

	// Slots are spaced evenly along the ARC, but two neighbours overlap based on their straight-line
	// distance, and on a curve the chord is shorter than the arc. So requiring arc == MinStep*(N-1)
	// is not enough: measure the real chord gap and stretch until it clears, or until the clamp.
	// Converges in one or two rounds for any reasonable stroke.
	for (int32 Attempt = 0; Attempt < 4; ++Attempt)
	{
		OutPath = BasePath;

		const float Extra = FMath::Max(Required - BaseLength, 0.f) * 0.5f;
		if (Extra > KINDA_SMALL_NUMBER)
		{
			// Grow at BOTH ends along their terminal tangents. On a straight path this is exactly
			// "widen about the midpoint"; on a curve it extends the curve instead of distorting it.
			const FVector FrontDir = (BasePath[0] - BasePath[1]).GetSafeNormal2D();
			const FVector BackDir = (BasePath.Last() - BasePath[BasePath.Num() - 2]).GetSafeNormal2D();
			if (!FrontDir.IsNearlyZero())
			{
				OutPath.Insert(BasePath[0] + FrontDir * Extra, 0);
			}
			if (!BackDir.IsNearlyZero())
			{
				OutPath.Add(BasePath.Last() + BackDir * Extra);
			}
		}

		if (Required >= MaxLength - KINDA_SMALL_NUMBER)
		{
			return; // at the clamp; accept whatever spacing we get
		}

		const TArray<FVector> Slots = DistributeAlongPath(OutPath, NumUnits);
		if (Slots.Num() < 2)
		{
			return;
		}

		float MinChord = TNumericLimits<float>::Max();
		for (int32 i = 1; i < Slots.Num(); ++i)
		{
			MinChord = FMath::Min(MinChord, FVector::Dist2D(Slots[i - 1], Slots[i]));
		}

		if (MinChord >= MinStep - 1.f || MinChord <= KINDA_SMALL_NUMBER)
		{
			return;
		}

		Required = FMath::Min(Required * (MinStep / MinChord), MaxLength);
	}
}

bool ACustomControllerBase::BuildFormationLineOrder(TArray<AUnitBase*>& OutUnits, TArray<FVector>& OutPath, TArray<FVector>& OutSlots) const
{
	OutUnits.Reset();
	OutPath.Reset();
	OutSlots.Reset();

	// Only units that can really be sent to a slot get one - otherwise buildings and dead units
	// silently consume positions and leave gaps in a line advertised as evenly spaced.
	float MaxRadius = 0.f;
	for (const TWeakObjectPtr<AUnitBase>& WeakUnit : FormationLineDragUnits)
	{
		AUnitBase* Unit = WeakUnit.Get();
		if (!IsUnitEligibleForFormationLine(Unit)) continue;
		OutUnits.Add(Unit);
		if (Unit->GetCapsuleComponent())
		{
			MaxRadius = FMath::Max(MaxRadius, Unit->GetCapsuleComponent()->GetScaledCapsuleRadius() * GridCapsuleMultiplier);
		}
	}

	if (OutUnits.Num() < 2)
	{
		return false;
	}

	GetEffectiveFormationPath(OutUnits.Num(), MaxRadius, OutPath);
	if (OutPath.Num() < 2)
	{
		return false;
	}

	// Order units along the path and hand out slots in the same order, so nobody crosses anybody
	// else's route - which is the whole point of drawing a line by hand.
	const FVector PathStart = OutPath[0];
	const FVector PathDir = (OutPath.Last() - PathStart).GetSafeNormal2D();
	OutUnits.Sort([this, PathDir, PathStart](const AUnitBase& A, const AUnitBase& B)
	{
		const float PA = FVector::DotProduct(GetUnitWorldLocation(&A) - PathStart, PathDir);
		const float PB = FVector::DotProduct(GetUnitWorldLocation(&B) - PathStart, PathDir);
		if (FMath::IsNearlyEqual(PA, PB))
		{
			// Ties would otherwise depend on selection order, which is not stable across frames.
			return A.GetName() < B.GetName();
		}
		return PA < PB;
	});

	OutSlots = DistributeAlongPath(OutPath, OutUnits.Num());

	// The line lies on a horizontal plane; but for the move order every slot needs
	// a sensible height. Only the Z component comes from the navigation mesh, X and Y stay exactly
	// as drawn - otherwise the terrain dependency would be back in here.
	if (const UNavigationSystemV1* NavSys = FNavigationSystem::GetCurrent<UNavigationSystemV1>(GetWorld()))
	{
		for (FVector& SlotLocation : OutSlots)
		{
			FNavLocation ProjectedPoint;
			if (NavSys->ProjectPointToNavigation(SlotLocation, ProjectedPoint, FVector(150.f, 150.f, 5000.f)))
			{
				SlotLocation.Z = ProjectedPoint.Location.Z;
			}
		}
	}

	return OutSlots.Num() == OutUnits.Num();
}

TArray<FVector> ACustomControllerBase::ComputeFormationLinePoints(const TArray<AUnitBase*>& Units) const
{
	const int32 NumUnits = Units.Num();
	if (NumUnits == 0)
	{
		return TArray<FVector>();
	}

	float MaxRadius = 0.f;
	for (const AUnitBase* Unit : Units)
	{
		if (Unit && Unit->GetCapsuleComponent())
		{
			MaxRadius = FMath::Max(MaxRadius, Unit->GetCapsuleComponent()->GetScaledCapsuleRadius() * GridCapsuleMultiplier);
		}
	}

	TArray<FVector> Path;
	GetEffectiveFormationPath(NumUnits, MaxRadius, Path);
	if (Path.Num() < 2)
	{
		return TArray<FVector>();
	}

	return DistributeAlongPath(Path, NumUnits);
}

bool ACustomControllerBase::FinishFormationLineDrag(bool bFromRightMouse)
{
	if (!bFormationLineDragActive)
	{
		return false;
	}

	// Releasing the other button must not end this drag. It also must not cancel it: with
	// SwapAttackMove on, both gestures live on the right button while the left button is still
	// free to box-select, and a left release fires LeftClickReleasedMass every time.
	if (bFormationLineDragFromRightMouse != bFromRightMouse)
	{
		return false;
	}

	const bool bWasValid = IsFormationLineDragValid();
	const bool bAttackMove = bFormationLineDragIsAttackMove;

	if (!bWasValid)
	{
		CancelFormationLineDrag();
		return false;
	}

	// Exactly the same computation the HUD preview used this frame, so the units land on the
	// markers the player was looking at.
	TArray<AUnitBase*> OrderedUnits;
	TArray<FVector> EffectivePath;
	TArray<FVector> LinePoints;
	if (!BuildFormationLineOrder(OrderedUnits, EffectivePath, LinePoints))
	{
		CancelFormationLineDrag();
		return false;
	}

	// Ground-snap and drop anything that lands on a nav modifier, exactly like the normal paths do.
	TArray<AUnitBase*> TargetUnits;
	TArray<FVector> TargetLocs;
	TArray<float> TargetSpeeds;
	TargetUnits.Reserve(OrderedUnits.Num());
	TargetLocs.Reserve(OrderedUnits.Num());
	TargetSpeeds.Reserve(OrderedUnits.Num());

	for (int32 i = 0; i < OrderedUnits.Num(); ++i)
	{
		AUnitBase* Unit = OrderedUnits[i];
		// Re-check: a unit can die between the filter above and here is not possible in one frame,
		// but the weak pointer resolve above is the only thing guaranteeing non-null.
		if (!Unit) continue;

		bool bNavMod = false;
		const FVector Loc = TraceRunLocation(LinePoints[i], bNavMod);
		if (bNavMod) continue;

		TargetUnits.Add(Unit);
		TargetLocs.Add(Loc);
		TargetSpeeds.Add(Unit->Attributes ? Unit->Attributes->GetRunSpeed() : 300.f);
	}

	bFormationLineDragActive = false;
	bFormationLineDragIsAttackMove = false;
	bFormationLineDragFromRightMouse = false;
	FormationLineDragUnits.Reset();
	FormationLinePath.Reset();
	if (HUDBase)
	{
		HUDBase->ClearFormationLine();
	}

	if (TargetUnits.Num() == 0)
	{
		return false;
	}

	if (bAttackMove)
	{
		// Attack-move keeps its own server entry point (it also arms the units to engage en route).
		LeftClickAttackMass(TargetUnits, TargetLocs, true, nullptr);
		return true;
	}

	// Pre-validate on the commanding client so prediction and the server agree.
	//
	// Deliberately NOT AdjustBatchTargetsForNav: that helper is a whole-FORMATION re-solver. One
	// off-navmesh target makes it discard every point and rebuild the current GridFormationShape
	// around the centre, which would silently collapse the line into a blob whenever an endpoint
	// clipped a cliff or a building footprint. Project each point on its own instead.
	if (UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(GetWorld()))
	{
		for (FVector& Loc : TargetLocs)
		{
			FNavLocation NavLoc;
			if (NavSys->ProjectPointToNavigation(Loc, NavLoc, NavMeshProjectionExtent))
			{
				Loc = NavLoc.Location;
			}
		}
	}

	// Destination feedback for the order that actually executes. The press-time order already drew
	// indicators at the click point; without these the player would see circles where the units are
	// not going and none where they are.
	for (const FVector& Loc : TargetLocs)
	{
		DrawCircleAtLocation(GetWorld(), Loc, FColor::Green);
	}

	TArray<float> TargetRadii;
	TargetRadii.Reserve(TargetUnits.Num());
	for (AUnitBase* Unit : TargetUnits)
	{
		TargetRadii.Add(Unit->MovementAcceptanceRadius);
		SetUnitState_Replication(Unit, 1);
	}

	Server_Batch_CorrectSetUnitMoveTargets(GetWorld(), TargetUnits, TargetLocs, TargetSpeeds, TargetRadii, false, true, true, true);

	if (!HasAuthority())
	{
		if (UMassEntitySubsystem* MassSubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>())
		{
			FMassEntityManager& EntityManager = MassSubsystem->GetMutableEntityManager();
			TArray<FMassEntityHandle> FormationEntities;
			TArray<FVector> FormationTargets;
			for (int32 i = 0; i < TargetUnits.Num(); ++i)
			{
				const FMassEntityHandle Marching = ApplyMovePredictionToUnit(EntityManager, GetWorld(), TargetUnits[i], TargetLocs[i], TargetSpeeds[i], TargetRadii[i], false, true, true);
				if (Marching.IsSet())
				{
					FormationEntities.Add(Marching);
					FormationTargets.Add(TargetLocs[i]);
				}
			}
			ApplyFormationGroup(EntityManager, GetWorld(), FormationEntities, FormationTargets, TargetUnits.Num(), /*bRespectShift=*/true);
			EntityManager.FlushCommands();
		}
	}

	if (RunSound && (GetWorld()->GetTimeSeconds() - LastRunSoundTime >= RunSoundDelayTime))
	{
		UGameplayStatics::PlaySound2D(this, RunSound, GetSoundMultiplier());
		LastRunSoundTime = GetWorld()->GetTimeSeconds();
	}

	return true;
}
