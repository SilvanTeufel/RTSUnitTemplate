// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AHUDBase: waypoint, movement, formation and placement lines (split from HUDBase.cpp, 22.12.2026 - no logic change).

#include "Hud/HUDBase.h"
#include "Components/BuildPlacementPreviewComponent.h"
#include "Controller/PlayerController/ExtendedControllerBase.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "CollisionQueryParams.h"
#include "Blueprint/UserWidget.h"
#include "DrawDebugHelpers.h"
#include "Components/CapsuleComponent.h"
#include "Components/WidgetSwitcher.h"
#include "Kismet/GameplayStatics.h"
#include "GeometryCollection/GeometryCollectionSimulationTypes.h"
#include "Net/UnrealNetwork.h"
#include "CanvasItem.h"
#include "System/DamageNumberSubsystem.h"
#include "Engine/Font.h"
#include "Engine/Texture2D.h"
#include "TextureResource.h"
#include "GameModes/RTSGameModeBase.h"
#include "Engine/Canvas.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Components/SkeletalMeshComponent.h"
#include "MassEntitySubsystem.h"
#include "Mass/UnitMassTag.h"
#include "Mass/MassUnitVisualFragments.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Core/CollisionUtils.h"
#include "Components/BoxComponent.h"
#include "GAS/AttributeSetBase.h"
#include "Characters/Unit/HealingUnit.h"
#include "Elements/Actor/ActorElementData.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "GameModes/RTSGameModeBase.h"
#include "Characters/Unit/BuildingBase.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "Actors/WorkArea.h"
#include "Actors/FogActor.h"   // resource worker counts must not read through the fog
#include "Actors/Waypoint.h"
#include "Mass/FollowedUnitMarkerProcessor.h"


FVector AHUDBase::ResolveBuildingWaypointOrigin(const AUnitBase* Unit, const ABuildingBase* Config, bool bAllowSocket) const
{
	if (!IsValid(Unit))
	{
		return FVector::ZeroVector;
	}

	// Mass position instead of actor position: the actor lags by up to 0.5 s under throttling.
	const FVector ActorLoc = Unit->GetMassActorLocation();
	const FRotator ActorRot = Unit->GetMassActorRotation();

	// No config source -> HUD global default in the unit's actor frame.
	if (!Config)
	{
		return ActorLoc + ActorRot.RotateVector(WPLineDefaultOriginOffset);
	}

	// 1) Socket path (finished buildings only). GetMesh() is the unit's OWN mesh, so the socket
	//    location comes back already in world space at the correct instance.
	if (bAllowSocket && Config->WaypointLineOriginSocket != NAME_None)
	{
		if (const USkeletalMeshComponent* MeshComp = Unit->GetMesh())
		{
			if (MeshComp->DoesSocketExist(Config->WaypointLineOriginSocket))
			{
				return MeshComp->GetSocketLocation(Config->WaypointLineOriginSocket);
			}
		}
		// Socket named but unresolved (e.g. ISM-only building) -> fall through to offset.
	}

	// 2) Offset path. Per-building offset wins when authored; otherwise HUD global default.
	const FVector LocalOffset = Config->WaypointLineOriginOffset.IsNearlyZero()
		? WPLineDefaultOriginOffset
		: Config->WaypointLineOriginOffset;

	return ActorLoc + ActorRot.RotateVector(LocalOffset);
}

void AHUDBase::DrawSelectedBuildingWaypointLinks()
{

	if (SelectedUnits.Num() == 0)
	{
		return;
	}

	UWorld* World = GetWorld();
	APlayerController* PC = GetOwningPlayerController();
	if (!World || !PC)
	{
		return;
	}

	for (AUnitBase* Unit : SelectedUnits)
	{
		if (!IsValid(Unit)) continue;

		// Frustum culling: building in view?
		FVector2D Dummy;
		if (!PC->ProjectWorldLocationToScreen(Unit->GetMassActorLocation(), Dummy)) continue;

		// Draw the rally line for finished buildings (HasWaypoint) and for construction sites
		// whose finished building has HasWaypoint (the rally the site carries until handoff).
		// WaypointConfig carries the origin/target offset + socket settings; for a construction
		// site that config is the finished building's CDO (its own mesh is not the final mesh).
		bool bDrawWaypoint = false;
		const ABuildingBase* WaypointConfig = nullptr;
		bool bAllowSocketOrigin = false;

		if (const ABuildingBase* Building = Cast<ABuildingBase>(Unit))
		{
			bDrawWaypoint       = Building->HasWaypoint;
			WaypointConfig      = Building;
			bAllowSocketOrigin  = true;
		}
		else if (Unit->bIsConstructionUnit)
		{
			if (const AConstructionUnit* Site = Cast<AConstructionUnit>(Unit))
			{
				if (Site->WorkArea && Site->WorkArea->BuildingClass)
				{
					if (const ABuildingBase* BuildingCDO = Site->WorkArea->BuildingClass->GetDefaultObject<ABuildingBase>())
					{
						bDrawWaypoint       = BuildingCDO->HasWaypoint;
						WaypointConfig      = BuildingCDO;
						bAllowSocketOrigin  = false; // CDO mesh is not in-world / not the site mesh
					}
				}
			}
		}
		if (!bDrawWaypoint)
		{
			continue;
		}

		AWaypoint* WP = Unit->NextWaypoint;
		if (!IsValid(WP) || WP->IsHidden())
		{
			continue;
		}

		// Designer-controlled origin (socket or local offset) instead of the raw actor pivot.
		const FVector Start = ResolveBuildingWaypointOrigin(Unit, WaypointConfig, bAllowSocketOrigin);

		// Optional symmetric target offset on the waypoint end (default zero = legacy).
		FVector End = WP->GetActorLocation();
		if (WaypointConfig && !WaypointConfig->WaypointLineTargetOffset.IsNearlyZero())
		{
			End += WP->GetActorRotation().RotateVector(WaypointConfig->WaypointLineTargetOffset);
		}

		// Trace to see if the line clips through the landscape
		// We use an offset to avoid hitting the ground immediately at the start/end points
		const FVector TraceEnd = End + FVector(0.f, 0.f, WPLineZOffset);

		FCollisionQueryParams Params;
		Params.AddIgnoredActor(Unit);
		Params.AddIgnoredActor(WP);

		TArray<FVector> Points;
		Points.Add(Start);

		FVector CurrentTraceStart = Start + FVector(0.f, 0.f, WPLineZOffset);

		for (int32 i = 0; i < WPLineMaxIterations; ++i)
		{
			FHitResult Hit;
			if (World->LineTraceSingleByChannel(Hit, CurrentTraceStart, TraceEnd, ECC_WorldStatic, Params))
			{
				// If we hit something, add a midpoint above the hit location
				const FVector MidPoint = Hit.Location + FVector(0.f, 0.f, WPLineCollisionZOffset);
				Points.Add(MidPoint);
				
				// Update next trace start point
				CurrentTraceStart = MidPoint + FVector(0.f, 0.f, WPLineZOffset);
			}
			else
			{
				break;
			}
		}

		Points.Add(End);

		// Draw all segments
		if (WPLineMaterial)
		{
			DrawRibbonLine3D(Points, WPLineMaterial, FLinearColor(WPLineColor), WPLineRibbonWidth, WPLineZOffset);
		}
		else
		{
			for (int32 i = 0; i < Points.Num() - 1; ++i)
			{
				DrawDashedLine3D(Points[i], Points[i + 1], WPLineDashLen, WPLineGapLen, WPLineColor, WPLineThickness, WPLineZOffset);
			}
		}
	}
}

void AHUDBase::DrawSelectedUnitsMovementLines()
{

	if (SelectedUnits.Num() == 0)
	{
		return;
	}

	UWorld* World = GetWorld();
	APlayerController* PC = GetOwningPlayerController();
	if (!World || !PC)
	{
		return;
	}

	// Compute group center
	FVector Sum = FVector::ZeroVector;
	int32 Count = 0;
	for (AUnitBase* Unit : SelectedUnits)
	{
		if (IsValid(Unit))
		{
			Sum += Unit->GetMassActorLocation();
			++Count;
		}
	}
	if (Count <= 0)
	{
		return;
	}
	const FVector GroupCenter = Sum / float(Count);

	// Frustum culling: center in view?
	FVector2D Dummy;
	if (!PC->ProjectWorldLocationToScreen(GroupCenter, Dummy))
	{
		return;
	}

	UMassEntitySubsystem* MassSubsystem = World->GetSubsystem<UMassEntitySubsystem>();
	if (!MassSubsystem)
	{
		return;
	}
	FMassEntityManager& EntityManager = MassSubsystem->GetMutableEntityManager();

	const FMassUnitPathFragment* FoundPath = nullptr;

	for (AUnitBase* Unit : SelectedUnits)
	{
		if (!IsValid(Unit) || !Unit->bIsMassUnit) continue;
		const FMassEntityHandle Handle = Unit->MassActorBindingComponent ? Unit->MassActorBindingComponent->GetMassEntityHandle() : FMassEntityHandle();
		if (!EntityManager.IsEntityValid(Handle)) continue;
		const FMassUnitPathFragment* PathFrag = EntityManager.GetFragmentDataPtr<FMassUnitPathFragment>(Handle);
		if (PathFrag && PathFrag->Waypoints.Num() > PathFrag->CurrentIndex)
		{
			FoundPath = PathFrag;
			break;
		}
	}

	if (!FoundPath)
	{
		return;
	}

	TArray<FVector> Points;
	Points.Reserve(FoundPath->Waypoints.Num() - FoundPath->CurrentIndex + 1);
	Points.Add(GroupCenter);
	for (int32 i = FoundPath->CurrentIndex; i < FoundPath->Waypoints.Num(); ++i)
	{
		Points.Add(FoundPath->Waypoints[i]);
	}

	const FColor LineColor = FoundPath->bAttackMoveDuringPath ? UnitWPLineColorAttackMove : UnitWPLineColorMove;

	if (UnitWPLineMaterial)
	{
		DrawRibbonLine3D(Points, UnitWPLineMaterial, FLinearColor(LineColor), UnitWPLineRibbonWidth, UnitWPLineZOffset);
	}
	else
	{
		for (int32 i = 0; i < Points.Num() - 1; ++i)
		{
			DrawDashedLine3D(Points[i], Points[i + 1], UnitWPLineDashLen, UnitWPLineGapLen, LineColor, UnitWPLineThickness, UnitWPLineZOffset);
		}
	}
}

void AHUDBase::SetExtensionPreviewLine(FVector Start, FVector End, FColor Color, float HeightOffset)
{
	ExtensionPreviewLine.Start = Start;
	ExtensionPreviewLine.End = End;
	ExtensionPreviewLine.Color = Color;
	ExtensionPreviewLine.HeightOffset = HeightOffset;
	ExtensionPreviewLine.bIsActive = true;
}

void AHUDBase::DrawFollowedLeaders()
{
	const UWorld* World = GetWorld();
	const TArray<FFollowedLeaderMark>& Marks = UFollowedUnitMarkerProcessor::GetMarks(World);
	if (Marks.Num() == 0 || !Canvas)
	{
		return;
	}
	const float Thickness = GetDefault<UFollowedUnitMarkerProcessor>()->LineThickness;
	const float MarkerZOffset = GetDefault<UFollowedUnitMarkerProcessor>()->MarkerZOffset;
	const float T = World->GetTimeSeconds();
	constexpr int32 Segments = 40;
	for (const FFollowedLeaderMark& Mark : Marks)
	{
		const AUnitBase* Unit = Mark.Unit.Get();
		if (!Unit)
		{
			continue;
		}
		float CapsuleRadius = 0.f, HalfHeight = 0.f;
		Unit->GetSimpleCollisionCylinder(CapsuleRadius, HalfHeight);
		FVector Centre = Unit->GetMassActorLocation() - FVector(0.f, 0.f, HalfHeight);
		// Lower than the capsule bottom (reported 10.12.2026: "a bit lower"; measured: the capsule bottom of ground
		// units is already at ground height, so a plain offset is what moves it down on screen).
		Centre.Z += MarkerZOffset;
		const float R = Mark.Radius;
		auto ToScreen = [this](const FVector& P, FVector2D& Out)
		{
			const FVector S = Project(P, true);
			Out = FVector2D(S.X, S.Y);
			return S.Z > 0.f;
		};
		// Ring
		FVector2D Prev;
		bool bPrev = ToScreen(Centre + FVector(R, 0.f, 0.f), Prev);
		for (int32 i = 1; i <= Segments; ++i)
		{
			const float A = 2.f * PI * i / Segments;
			FVector2D Cur;
			const bool bCur = ToScreen(Centre + FVector(FMath::Cos(A) * R, FMath::Sin(A) * R, 0.f), Cur);
			if (bPrev && bCur)
			{
				DrawLine(Prev.X, Prev.Y, Cur.X, Cur.Y, Mark.Colour, Thickness);
			}
			Prev = Cur;
			bPrev = bCur;
		}
		// Three chevrons outside the ring, turning slowly and nudging inwards: "these units follow this one".
		const float Nudge = 0.06f * R * (0.5f + 0.5f * FMath::Sin(T * 3.f));
		for (int32 k = 0; k < 3; ++k)
		{
			const float A = T * 0.6f + k * 2.f * PI / 3.f;
			const FVector Dir(FMath::Cos(A), FMath::Sin(A), 0.f);
			const FVector Side(-Dir.Y, Dir.X, 0.f);
			const FVector Tip = Centre + Dir * (R * 1.08f - Nudge);
			const FVector Back = Centre + Dir * (R * 1.3f - Nudge);
			FVector2D TipS, LeftS, RightS;
			if (ToScreen(Tip, TipS) && ToScreen(Back + Side * R * 0.14f, LeftS) && ToScreen(Back - Side * R * 0.14f, RightS))
			{
				DrawLine(TipS.X, TipS.Y, LeftS.X, LeftS.Y, Mark.Colour, Thickness);
				DrawLine(TipS.X, TipS.Y, RightS.X, RightS.Y, Mark.Colour, Thickness);
			}
		}
	}
}

void AHUDBase::DrawBuildPlacementArrow()
{
	const AExtendedControllerBase* PC = Cast<AExtendedControllerBase>(GetOwningPlayerController());
	const UBuildPlacementPreviewComponent* Preview = PC ? PC->BuildPlacementPreview.Get() : nullptr;
	FVector From, To;
	if (!Preview || !Canvas || !Preview->GetOffsetArrow(From, To))
	{
		return;
	}

	FVector2D S, E;
	if (!PC->ProjectWorldLocationToScreen(From, S) || !PC->ProjectWorldLocationToScreen(To, E))
	{
		return;
	}
	const FVector2D Delta = E - S;
	const float Len = Delta.Size();
	const float Head = Preview->ArrowHeadSize;
	if (Len < Head * 1.5f)
	{
		return;
	}
	const FVector2D Dir = Delta / Len;
	const FVector2D Side(-Dir.Y, Dir.X);
	const FVector2D HeadBase = E - Dir * Head;

	const FLinearColor Color = Preview->ArrowColor;
	const FLinearColor Shadow(0.f, 0.f, 0.f, 0.55f * Color.A);
	const float Thick = Preview->ArrowThickness;
	const float Dash = FMath::Max(1.f, Preview->ArrowDashLength);
	const float Gap = FMath::Max(0.f, Preview->ArrowGapLength);
	const float LineLen = Len - Head;

	// Dark under-stroke first so the line stays readable on bright sand.
	for (int32 Pass = 0; Pass < 2; ++Pass)
	{
		const FLinearColor& C = Pass == 0 ? Shadow : Color;
		const float T = Pass == 0 ? Thick + 2.f : Thick;
		int32 Guard = 0;
		for (float Pos = 0.f; Pos < LineLen && Guard < 512; Pos += Dash + Gap, ++Guard)
		{
			const FVector2D A = S + Dir * Pos;
			const FVector2D B = S + Dir * FMath::Min(Pos + Dash, LineLen);
			DrawLine(A.X, A.Y, B.X, B.Y, C, T);
		}

		const float Grow = Pass == 0 ? 1.5f : 0.f;
		const FVector2D Tip = E + Dir * Grow;
		const FVector2D L = HeadBase - Dir * Grow + Side * (Head * 0.55f + Grow);
		const FVector2D R = HeadBase - Dir * Grow - Side * (Head * 0.55f + Grow);
		FCanvasTriangleItem TriItem(Tip, L, R, GWhiteTexture);
		TriItem.SetColor(C);
		TriItem.BlendMode = SE_BLEND_Translucent;
		Canvas->DrawItem(TriItem);
	}
}

void AHUDBase::UpdateFormationPath(const TArray<FVector>& Path, const TArray<FVector>& SlotPositions)
{
	if (Path.Num() < 2)
	{
		ClearFormationLine();
		return;
	}

	// A failed ground trace can produce a NaN point; one is enough to poison the whole polyline.
	for (const FVector& P : Path)
	{
		if (P.ContainsNaN())
		{
			ClearFormationLine();
			return;
		}
	}

	bFormationLineActive = true;
	FormationPathPoints = Path;

	FormationSlotPositions.Reset();
	FormationSlotPositions.Reserve(SlotPositions.Num());
	for (const FVector& S : SlotPositions)
	{
		if (!S.ContainsNaN())
		{
			FormationSlotPositions.Add(S);
		}
	}
}

void AHUDBase::ClearFormationLine()
{
	bFormationLineActive = false;
	FormationPathPoints.Reset();
	FormationSlotPositions.Reset();
}

void AHUDBase::DrawFormationLinePreview()
{
	if (!bFormationLineActive) return;

	APlayerController* PC = GetOwningPlayerController();
	if (!PC || !Canvas) return;
	if (FormationPathPoints.Num() < 2) return;

	// Sanitize every value that reaches the dash math. These are BlueprintReadWrite, so the
	// ClampMin metadata only guards the details panel, not a runtime write.
	const float DashLen = FMath::IsFinite(FormationLineDashLen) ? FMath::Clamp(FormationLineDashLen, 1.f, 10000.f) : 26.f;
	const float GapLen = FMath::IsFinite(FormationLineGapLen) ? FMath::Clamp(FormationLineGapLen, 0.f, 10000.f) : 14.f;
	const float Thickness = FMath::IsFinite(FormationLineThickness) ? FMath::Clamp(FormationLineThickness, 0.1f, 100.f) : 2.f;
	const float ZOffset = FMath::IsFinite(FormationLineZOffset) ? FMath::Clamp(FormationLineZOffset, -1000.f, 1000.f) : 12.f;

	// Draw the stroke segment by segment, so a curved drag shows as a curve. Capped the same way
	// every other loop in this file is - the point array comes from gameplay code and a runaway
	// count here would mean thousands of Canvas draws per frame.
	const int32 MaxSegments = FMath::Clamp(FormationPathMaxSegments, 2, 1024);
	const int32 NumSegments = bDrawFormationPathLine
		? FMath::Min(FormationPathPoints.Num() - 1, MaxSegments)
		: 0;
	for (int32 i = 0; i < NumSegments; ++i)
	{
		const FVector& A = FormationPathPoints[i];
		const FVector& B = FormationPathPoints[i + 1];
		// Skip degenerate segments rather than feeding a zero-length line to the dash math.
		if (FVector::DistSquared2D(A, B) < 1.f) continue;
		// DrawDashedLine3D already carries the MaxSegments cap and the degenerate-period fallback.
		DrawDashedLine3D(A, B, DashLen, GapLen, FormationLineColor, Thickness, ZOffset);
	}

	// One marker per unit, at the exact position that unit will be sent to.
	const int32 MaxMarkers = FMath::Clamp(FormationMaxMarkers, 1, 256);
	const int32 NumMarkers = FMath::Clamp(FormationSlotPositions.Num(), 0, MaxMarkers);
	if (NumMarkers <= 0) return;

	const float MarkerRadius = FMath::IsFinite(FormationMarkerRadius) ? FMath::Clamp(FormationMarkerRadius, 1.f, 1000.f) : 26.f;

	for (int32 i = 0; i < NumMarkers; ++i)
	{
		FVector MarkerLoc = FormationSlotPositions[i];
		MarkerLoc.Z += ZOffset;
		// Segment count is clamped inside DrawProjectedCircle (3..256).
		DrawProjectedCircle(MarkerLoc, MarkerRadius, FormationLineColor, Thickness, 10, true);
	}
}
