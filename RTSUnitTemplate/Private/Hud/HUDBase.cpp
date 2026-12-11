// Copyright 2022 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.


// HUDBase.h (Corresponding Header)
#include "Hud/HUDBase.h"
#include "Components/BuildPlacementPreviewComponent.h"
#include "Controller/PlayerController/ExtendedControllerBase.h"

// Engine Headers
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

// Project-Specific Headers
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


void AHUDBase::DrawDashedLine3D(const FVector& InStart, const FVector& InEnd, float DashLen, float GapLen, FColor Color, float Thickness, float ZOffset)
{
	FVector Start = InStart; Start.Z += ZOffset;
	FVector End = InEnd; End.Z += ZOffset;

	APlayerController* PC = GetOwningPlayerController();
	if (!PC || !Canvas) return;

	FVector2D ScreenStart, ScreenEnd;
	// Nur Endpunkte projizieren für maximale Performance
	if (!PC->ProjectWorldLocationToScreen(Start, ScreenStart) || !PC->ProjectWorldLocationToScreen(End, ScreenEnd))
	{
		return;
	}

	const FVector2D Dir = (ScreenEnd - ScreenStart);
	const float TotalScreenLen = Dir.Size();
	if (TotalScreenLen <= KINDA_SMALL_NUMBER) return;

	// Umrechnungsfaktor von 3D zu Screen (grob für die Dash-Länge)
	const float Total3DLen = FVector::Dist(Start, End);
	const float Scale = (Total3DLen > KINDA_SMALL_NUMBER) ? (TotalScreenLen / Total3DLen) : 1.f;

	const FVector2D StepDir = Dir / TotalScreenLen;
	const float ScreenDashLen = FMath::Max(1.f, FMath::IsFinite(DashLen) ? DashLen * Scale : 0.f);
	const float ScreenGapLen = FMath::Max(0.f, FMath::IsFinite(GapLen) ? GapLen * Scale : 0.f);
	const float Period = ScreenDashLen + ScreenGapLen; // ScreenDashLen >= 1px, so always advances

	float Traveled = 0.f;
	FLinearColor LineColor(Color);
	LineColor.A = (Color.A / 255.f);

	// Hard backstop on the segment count: an extreme projection (an endpoint near the
	// camera) can make TotalScreenLen huge while the period stays ~1px, which would
	// otherwise flood Canvas->DrawItem with thousands of items every frame.
	const int32 MaxSegments = FMath::Clamp(FMath::CeilToInt(TotalScreenLen / Period), 0, 4094) + 2;

	for (int32 i = 0; i < MaxSegments && Traveled < TotalScreenLen; ++i)
	{
		const float ThisDash = FMath::Min(ScreenDashLen, TotalScreenLen - Traveled);
		const FVector2D SegStart = ScreenStart + StepDir * Traveled;
		const FVector2D SegEnd = ScreenStart + StepDir * (Traveled + ThisDash);

		FCanvasLineItem LineItem(SegStart, SegEnd);
		LineItem.LineThickness = Thickness;
		LineItem.SetColor(LineColor);
		LineItem.BlendMode = SE_BLEND_Translucent;
		Canvas->DrawItem(LineItem);

		Traveled += Period;
	}
}

void AHUDBase::DrawDashedLine2D(const FVector2D& Start, const FVector2D& End, float DashLen, float GapLen, FLinearColor Color, float Thickness)
{
	if (!Canvas) return;

	const FVector2D Dir = (End - Start);
	const float TotalLen = Dir.Size();
	if (TotalLen <= KINDA_SMALL_NUMBER) return;

	// Sanitize inputs: a non-positive (or non-finite) dash+gap period would never
	// advance Traveled, turning the loop into an unbounded Canvas->DrawItem flood that
	// exhausts memory. NaN/Inf are routed into the solid-line fallback below.
	DashLen = FMath::IsFinite(DashLen) ? FMath::Max(0.f, DashLen) : 0.f;
	GapLen  = FMath::IsFinite(GapLen)  ? FMath::Max(0.f, GapLen)  : 0.f;
	const float Period = DashLen + GapLen;

	const FVector2D StepDir = Dir / TotalLen;

	// Degenerate pattern (no length to advance by): fall back to a solid line so the
	// border is still visible instead of either drawing nothing or hanging.
	if (Period <= KINDA_SMALL_NUMBER)
	{
		FCanvasLineItem LineItem(Start, End);
		LineItem.LineThickness = Thickness;
		LineItem.SetColor(Color);
		LineItem.BlendMode = SE_BLEND_Translucent;
		Canvas->DrawItem(LineItem);
		return;
	}

	// Hard backstop on the segment count so bad data can never blow up allocation.
	const int32 MaxSegments = FMath::Clamp(FMath::CeilToInt(TotalLen / Period), 0, 4094) + 2;

	float Traveled = 0.f;
	for (int32 i = 0; i < MaxSegments && Traveled < TotalLen; ++i)
	{
		const float ThisDash = FMath::Min(DashLen, TotalLen - Traveled);
		if (ThisDash > 0.f)
		{
			const FVector2D SegStart = Start + StepDir * Traveled;
			const FVector2D SegEnd = Start + StepDir * (Traveled + ThisDash);

			FCanvasLineItem LineItem(SegStart, SegEnd);
			LineItem.LineThickness = Thickness;
			LineItem.SetColor(Color);
			LineItem.BlendMode = SE_BLEND_Translucent;
			Canvas->DrawItem(LineItem);
		}

		Traveled += Period;
	}
}

void AHUDBase::DrawDashDottedLine2D(const FVector2D& Start, const FVector2D& End, float DashLen, float GapLen, FLinearColor Color, float Thickness)
{
	if (!Canvas) return;

	const FVector2D Dir = (End - Start);
	const float TotalLen = Dir.Size();
	if (TotalLen <= KINDA_SMALL_NUMBER) return;

	// Sanitize inputs: a non-positive (or non-finite) dash+dot+gap period would never
	// advance Traveled, turning the loop into an unbounded Canvas->DrawItem flood that
	// exhausts memory. NaN/Inf are routed into the solid-line fallback below.
	DashLen = FMath::IsFinite(DashLen) ? FMath::Max(0.f, DashLen) : 0.f;
	GapLen  = FMath::IsFinite(GapLen)  ? FMath::Max(0.f, GapLen)  : 0.f;
	const float DotLen = FMath::IsFinite(Thickness) ? FMath::Max(0.f, Thickness) : 0.f;
	const float Period = DashLen + DotLen + 2.f * GapLen;

	const FVector2D StepDir = Dir / TotalLen;

	// Degenerate pattern (no length to advance by): fall back to a solid line so the
	// border is still visible instead of either drawing nothing or hanging.
	if (Period <= KINDA_SMALL_NUMBER)
	{
		FCanvasLineItem LineItem(Start, End);
		LineItem.LineThickness = Thickness;
		LineItem.SetColor(Color);
		LineItem.BlendMode = SE_BLEND_Translucent;
		Canvas->DrawItem(LineItem);
		return;
	}

	// Hard backstop on the segment count so bad data can never blow up allocation.
	const int32 MaxSegments = FMath::Clamp(FMath::CeilToInt(TotalLen / Period), 0, 4094) + 2;

	float Traveled = 0.f;
	for (int32 i = 0; i < MaxSegments && Traveled < TotalLen; ++i)
	{
		// Dash
		const float ThisDash = FMath::Min(DashLen, TotalLen - Traveled);
		if (ThisDash > 0.f)
		{
			FCanvasLineItem LineItem(Start + StepDir * Traveled, Start + StepDir * (Traveled + ThisDash));
			LineItem.LineThickness = Thickness;
			LineItem.SetColor(Color);
			LineItem.BlendMode = SE_BLEND_Translucent;
			Canvas->DrawItem(LineItem);
			Traveled += ThisDash;
		}

		// Gap
		Traveled += GapLen;
		if (Traveled >= TotalLen) break;

		// Dot
		const float ThisDot = FMath::Min(DotLen, TotalLen - Traveled);
		if (ThisDot > 0.f)
		{
			FCanvasLineItem LineItem(Start + StepDir * Traveled, Start + StepDir * (Traveled + ThisDot));
			LineItem.LineThickness = Thickness;
			LineItem.SetColor(Color);
			LineItem.BlendMode = SE_BLEND_Translucent;
			Canvas->DrawItem(LineItem);
			Traveled += ThisDot;
		}

		// Gap
		Traveled += GapLen;
	}
}

void AHUDBase::AddClickIndicator(FVector Location, FColor Color, float LifeTime, float Radius, UMaterialInterface* MaterialOverride)
{
	FClickIndicator NewIndicator;
	NewIndicator.Location   = Location;
	NewIndicator.Color      = Color;

	const float Now         = GetWorld()->GetTimeSeconds();
	NewIndicator.StartTime  = Now;
	NewIndicator.ExpiryTime = Now + (LifeTime < 0.f ? ClickIndicatorLifeTime : LifeTime);
	NewIndicator.Radius     = (Radius   < 0.f ? ClickIndicatorRadius   : Radius);

	// Per-call override wins, else the HUD-wide default. Null => solid-ring fallback.
	UMaterialInterface* Mat = MaterialOverride ? MaterialOverride : ClickIndicatorMaterial.Get();
	if (Mat)
	{
		// Eine Instanz je KLICK, nicht je Indikator - siehe LastClickMID. Ein Rechtsklick legt
		// einen Indikator je Einheit an; bei 510 Einheiten waren das 510 Materialinstanzen in
		// einem Bild und der groesste Einzelposten des gemessenen Klick-Rucklers.
		const bool bMatchesLastClick =
			LastClickMID
			&& LastClickMaterial == Mat
			&& LastClickColor == Color
			&& FMath::IsNearlyEqual(LastClickRadius, NewIndicator.Radius)
			&& FMath::IsNearlyEqual(LastClickStartTime, NewIndicator.StartTime);

		if (bMatchesLastClick)
		{
			NewIndicator.MID = LastClickMID;
		}
		else
		{
			NewIndicator.MID = UMaterialInstanceDynamic::Create(Mat, this);
			if (NewIndicator.MID)
			{
				NewIndicator.MID->SetScalarParameterValue(ClickIndicatorProgressParamName, 0.f);
				NewIndicator.MID->SetScalarParameterValue(ClickIndicatorRadiusParamName, NewIndicator.Radius);
				NewIndicator.MID->SetVectorParameterValue(ClickIndicatorColorParamName, FLinearColor(Color));
			}

			LastClickMID = NewIndicator.MID;
			LastClickMaterial = Mat;
			LastClickColor = Color;
			LastClickRadius = NewIndicator.Radius;
			LastClickStartTime = NewIndicator.StartTime;
		}
	}

	ClickIndicators.Add(NewIndicator);
}

void AHUDBase::DrawProjectedCircle(const FVector& Location, float Radius, FColor Color, float Thickness, int32 InSegments, bool bDisableSizeCulling)
{
	APlayerController* PC = GetOwningPlayerController();
	if (!PC || !Canvas) return;

	FVector2D ScreenCenter, ScreenAxisX, ScreenAxisY;
	FVector ZOff(0, 0, 15.f);
	if (!PC->ProjectWorldLocationToScreen(Location + ZOff, ScreenCenter)) return;
    
	PC->ProjectWorldLocationToScreen(Location + ZOff + FVector(Radius, 0, 0), ScreenAxisX);
	PC->ProjectWorldLocationToScreen(Location + ZOff + FVector(0, Radius, 0), ScreenAxisY);

	FVector2D VecX = ScreenAxisX - ScreenCenter;
	FVector2D VecY = ScreenAxisY - ScreenCenter;

	// Size Culling
	if (!bDisableSizeCulling && VecX.SizeSquared() < 16.f && VecY.SizeSquared() < 16.f) return;

	const int32 Segments = FMath::Clamp((InSegments > 0) ? InSegments : 16, 3, 256);
	const float AngleStep = 2.0f * PI / Segments;
	
	float CosStep, SinStep;
	FMath::SinCos(&SinStep, &CosStep, AngleStep);
	
	float CosCurrent = 1.0f;
	float SinCurrent = 0.0f;

	FVector2D PrevPoint;
	bool bPrevValid = false;

	float ThicknessToUse = (Thickness < 0.f) ? ClickIndicatorThickness : Thickness;

	FLinearColor LineColor(Color);
	LineColor.A = (Color.A / 255.f);

	for (int32 i = 0; i <= Segments; i++)
	{
		FVector2D ScreenPoint = ScreenCenter + (CosCurrent * VecX) + (SinCurrent * VecY);

		if (bPrevValid)
		{
			FCanvasLineItem LineItem(PrevPoint, ScreenPoint);
			LineItem.LineThickness = ThicknessToUse;
			LineItem.SetColor(LineColor);
			LineItem.BlendMode = SE_BLEND_Translucent;
			Canvas->DrawItem(LineItem);
		}
		PrevPoint = ScreenPoint;
		bPrevValid = true;

		float NextCos = CosCurrent * CosStep - SinCurrent * SinStep;
		float NextSin = SinCurrent * CosStep + CosCurrent * SinStep;
		CosCurrent = NextCos;
		SinCurrent = NextSin;
	}
}

void AHUDBase::DrawMaterialDisc(const FClickIndicator& Indicator)
{
	APlayerController* PC = GetOwningPlayerController();
	if (!PC || !Canvas || !Indicator.MID) return;

	const float R = Indicator.Radius;
	const FVector Base = Indicator.Location + FVector(0, 0, 2.f); // tiny lift, mirrors DrawProjectedCircle's Z bias

	// Four ground-plane corners (XY quad) -> screen. Ground projection gives true camera foreshortening.
	FVector2D S00, S10, S11, S01;
	if (!PC->ProjectWorldLocationToScreen(Base + FVector(-R, -R, 0), S00)) return;
	if (!PC->ProjectWorldLocationToScreen(Base + FVector( R, -R, 0), S10)) return;
	if (!PC->ProjectWorldLocationToScreen(Base + FVector( R,  R, 0), S11)) return;
	if (!PC->ProjectWorldLocationToScreen(Base + FVector(-R,  R, 0), S01)) return;

	FCanvasUVTri Tri0;
	Tri0.V0_Pos = S00; Tri0.V0_UV = FVector2D(0, 0);
	Tri0.V1_Pos = S10; Tri0.V1_UV = FVector2D(1, 0);
	Tri0.V2_Pos = S11; Tri0.V2_UV = FVector2D(1, 1);
	Tri0.V0_Color = Tri0.V1_Color = Tri0.V2_Color = FLinearColor::White;

	FCanvasUVTri Tri1;
	Tri1.V0_Pos = S00; Tri1.V0_UV = FVector2D(0, 0);
	Tri1.V1_Pos = S11; Tri1.V1_UV = FVector2D(1, 1);
	Tri1.V2_Pos = S01; Tri1.V2_UV = FVector2D(0, 1);
	Tri1.V0_Color = Tri1.V1_Color = Tri1.V2_Color = FLinearColor::White;

	TArray<FCanvasUVTri> Tris;
	Tris.Reserve(2);
	Tris.Add(Tri0);
	Tris.Add(Tri1);

	Canvas->K2_DrawMaterialTriangle(Indicator.MID, Tris);
}

void AHUDBase::EmitRibbonStrip(const TArray<FVector2D>& Pts, const TArray<float>& CumU,
                               UMaterialInterface* Material, const FLinearColor& Color, float WidthPx)
{
	if (!Canvas || !Material || Pts.Num() < 2 || Pts.Num() != CumU.Num()) return;

	const int32 N   = Pts.Num();
	const float Half = FMath::Max(0.5f, WidthPx * 0.5f);

	// Rotate a screen-space direction 90 deg -> normal.
	auto Perp = [](const FVector2D& D) { return FVector2D(-D.Y, D.X); };

	// Per-vertex miter offset (already scaled by Half).
	TArray<FVector2D, TInlineAllocator<64>> Offset;
	Offset.SetNumUninitialized(N);
	for (int32 i = 0; i < N; ++i)
	{
		const FVector2D dPrev = (i > 0)     ? (Pts[i]   - Pts[i-1]).GetSafeNormal() : FVector2D::ZeroVector;
		const FVector2D dNext = (i < N - 1) ? (Pts[i+1] - Pts[i]  ).GetSafeNormal() : FVector2D::ZeroVector;
		const FVector2D nA = Perp(dPrev);
		const FVector2D nB = Perp(dNext);

		FVector2D M;
		float MiterScale = 1.f;
		if      (i == 0)     M = nB;                 // start cap
		else if (i == N - 1) M = nA;                 // end cap
		else
		{
			M = (nA + nB).GetSafeNormal();
			if (M.IsNearlyZero()) { M = nB; }        // ~180 deg fold -> just use one side
			else
			{
				const float Cos = FVector2D::DotProduct(M, nB);   // == cos(theta/2)
				MiterScale = (FMath::Abs(Cos) > KINDA_SMALL_NUMBER) ? (1.f / Cos) : 1.f;
				MiterScale = FMath::Clamp(MiterScale, 1.f, 4.f);  // clamp spikes at sharp corners
			}
		}
		Offset[i] = M * (Half * MiterScale);
	}

	RibbonScratch.Reset();
	RibbonScratch.Reserve((N - 1) * 2);
	for (int32 i = 0; i < N - 1; ++i)
	{
		const FVector2D L0 = Pts[i]   + Offset[i];
		const FVector2D R0 = Pts[i]   - Offset[i];
		const FVector2D L1 = Pts[i+1] + Offset[i+1];
		const FVector2D R1 = Pts[i+1] - Offset[i+1];
		const float U0 = CumU[i];
		const float U1 = CumU[i+1];

		// Tri A: L0 -> R0 -> R1  (consistent CCW; Canvas tri raster uses CM_None, so not culled)
		FCanvasUVTri A;
		A.V0_Pos = L0; A.V0_UV = FVector2D(U0, 0.f); A.V0_Color = Color;
		A.V1_Pos = R0; A.V1_UV = FVector2D(U0, 1.f); A.V1_Color = Color;
		A.V2_Pos = R1; A.V2_UV = FVector2D(U1, 1.f); A.V2_Color = Color;
		RibbonScratch.Add(A);

		// Tri B: L0 -> R1 -> L1
		FCanvasUVTri B;
		B.V0_Pos = L0; B.V0_UV = FVector2D(U0, 0.f); B.V0_Color = Color;
		B.V1_Pos = R1; B.V1_UV = FVector2D(U1, 1.f); B.V1_Color = Color;
		B.V2_Pos = L1; B.V2_UV = FVector2D(U1, 0.f); B.V2_Color = Color;
		RibbonScratch.Add(B);
	}

	if (RibbonScratch.Num() == 0) return;

	FCanvasTriangleItem TriItem(RibbonScratch, (const FTexture*)nullptr);
	TriItem.MaterialRenderProxy = Material->GetRenderProxy();  // FMaterialRenderProxy* -> const* OK
	TriItem.BlendMode = SE_BLEND_Translucent;                  // ignored on material path; harmless
	Canvas->DrawItem(TriItem);
}

void AHUDBase::DrawRibbonLine3D(const TArray<FVector>& WorldPoints, UMaterialInterface* Material,
                                const FLinearColor& Color, float WidthPx, float ZOffset)
{
	APlayerController* PC = GetOwningPlayerController();
	if (!PC || !Canvas || !Material || WorldPoints.Num() < 2) return;

	const bool  bWorldTiling = (RibbonTilingMode == ERibbonTilingMode::WorldSpace);
	const float SafeTiling   = (FMath::IsFinite(RibbonMaterialTiling) && RibbonMaterialTiling > 1.f)
	                           ? RibbonMaterialTiling : 64.f;

	TArray<FVector2D> Run;
	TArray<float>     RunU;
	Run.Reserve(WorldPoints.Num());
	RunU.Reserve(WorldPoints.Num());

	float     Accum   = 0.f;
	FVector2D PrevS   = FVector2D::ZeroVector;
	FVector   PrevW   = FVector::ZeroVector;
	bool      bHavePrev = false;

	auto FlushRun = [&]()
	{
		if (Run.Num() >= 2) EmitRibbonStrip(Run, RunU, Material, Color, WidthPx);
		Run.Reset(); RunU.Reset(); Accum = 0.f; bHavePrev = false;
	};

	const int32 MaxPts = FMath::Min(WorldPoints.Num(), FMath::Max(2, RibbonMaxPoints));
	for (int32 i = 0; i < MaxPts; ++i)
	{
		FVector W = WorldPoints[i]; W.Z += ZOffset;
		FVector2D S;
		// Break the run on any non-projectable (behind-camera) or non-finite point.
		if (!PC->ProjectWorldLocationToScreen(W, S) || S.ContainsNaN())
		{
			FlushRun();
			continue;
		}

		if (bHavePrev)
		{
			const float d = bWorldTiling ? FVector::Dist(PrevW, W)
			                             : FVector2D::Distance(PrevS, S);
			Accum += d / SafeTiling;
		}
		Run.Add(S);
		RunU.Add(Accum);
		PrevS = S; PrevW = W; bHavePrev = true;
	}
	FlushRun();
}

void AHUDBase::DrawRibbonLine2D(const TArray<FVector2D>& ScreenPoints, UMaterialInterface* Material,
                                const FLinearColor& Color, float WidthPx)
{
	if (!Canvas || !Material || ScreenPoints.Num() < 2) return;
	const float SafeTiling = (FMath::IsFinite(RibbonMaterialTiling) && RibbonMaterialTiling > 1.f)
	                         ? RibbonMaterialTiling : 64.f;

	const int32 N = FMath::Min(ScreenPoints.Num(), FMath::Max(2, RibbonMaxPoints));
	TArray<float> CumU; CumU.SetNumUninitialized(N);
	CumU[0] = 0.f;
	for (int32 i = 1; i < N; ++i)
		CumU[i] = CumU[i-1] + FVector2D::Distance(ScreenPoints[i-1], ScreenPoints[i]) / SafeTiling;

	TArray<FVector2D> Pts(ScreenPoints.GetData(), N);
	EmitRibbonStrip(Pts, CumU, Material, Color, WidthPx);
}

FVector AHUDBase::ResolveBuildingWaypointOrigin(const AUnitBase* Unit, const ABuildingBase* Config, bool bAllowSocket) const
{
	if (!IsValid(Unit))
	{
		return FVector::ZeroVector;
	}

	// Mass-Lage statt Aktorlage: der Aktor hinkt unter der Drosselung bis zu 0,5 s nach.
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

		// Frustum Culling: Gebäude im Bild?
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

	// Frustum Culling: Zentrum im Bild?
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

void AHUDBase::DrawMaterialBar(const FVector2D& Pos, const FVector2D& Size, float FillPct, const FLinearColor& FillColor, bool bVertical)
{
	if (!Canvas || !BarMaterial) return;

	// Fill fraction packed into vertex alpha, tint in rgb -> one shared material means all bars batch.
	FLinearColor C = FillColor;
	C.A = FMath::Clamp(FillPct, 0.f, 1.f);

	const FVector2D TL = Pos;
	const FVector2D TR = Pos + FVector2D(Size.X, 0.f);
	const FVector2D BR = Pos + FVector2D(Size.X, Size.Y);
	const FVector2D BL = Pos + FVector2D(0.f, Size.Y);

	// UV.x = position along the fill axis (0 = empty origin, 1 = full end); UV.y = across the bar (0..1).
	FVector2D UvTL, UvTR, UvBR, UvBL;
	if (!bVertical)
	{
		// Horizontal bar: fill left -> right.
		UvTL = FVector2D(0.f, 0.f); UvTR = FVector2D(1.f, 0.f);
		UvBR = FVector2D(1.f, 1.f); UvBL = FVector2D(0.f, 1.f);
	}
	else
	{
		// Vertical bracket: fill bottom(maxY) -> top(minY). Top verts = full end (1), bottom = empty (0).
		UvTL = FVector2D(1.f, 0.f); UvTR = FVector2D(1.f, 1.f);
		UvBR = FVector2D(0.f, 1.f); UvBL = FVector2D(0.f, 0.f);
	}

	FCanvasUVTri T0;
	T0.V0_Pos = TL; T0.V0_UV = UvTL; T0.V0_Color = C;
	T0.V1_Pos = TR; T0.V1_UV = UvTR; T0.V1_Color = C;
	T0.V2_Pos = BR; T0.V2_UV = UvBR; T0.V2_Color = C;

	FCanvasUVTri T1;
	T1.V0_Pos = TL; T1.V0_UV = UvTL; T1.V0_Color = C;
	T1.V1_Pos = BR; T1.V1_UV = UvBR; T1.V1_Color = C;
	T1.V2_Pos = BL; T1.V2_UV = UvBL; T1.V2_Color = C;

	TArray<FCanvasUVTri> Tris;
	Tris.Reserve(2);
	Tris.Add(T0);
	Tris.Add(T1);

	FCanvasTriangleItem TriItem(Tris, (const FTexture*)nullptr);
	TriItem.MaterialRenderProxy = BarMaterial->GetRenderProxy();
	TriItem.BlendMode = SE_BLEND_Translucent;
	Canvas->DrawItem(TriItem);
}

// Appends one material-textured band quad (2 tris) between two polyline points to Out.
// The band is centred on the P0->P1 line, half-width scaled per-vertex by alpha so it thins
// out on the occlusion fade exactly like the old thickness*alpha line did. Alpha is also
// folded into vertex-colour A so the material can fade it. UV.x runs along the strip (U0..U1),
// UV.y crosses the band (0 = inner edge, 1 = outer edge).
static void AppendBandQuad(TArray<FCanvasUVTri>& Out, const FVector2D& P0, const FVector2D& P1,
	float A0, float A1, float U0, float U1, float HalfThick, const FLinearColor& Tint)
{
	FVector2D Dir = P1 - P0;
	if (Dir.SizeSquared() < KINDA_SMALL_NUMBER) return;
	Dir.Normalize();
	const FVector2D N(-Dir.Y, Dir.X);
	const FVector2D O0 = N * (HalfThick * FMath::Max(A0, 0.05f));
	const FVector2D O1 = N * (HalfThick * FMath::Max(A1, 0.05f));

	FLinearColor C0 = Tint; C0.A *= A0;
	FLinearColor C1 = Tint; C1.A *= A1;

	const FVector2D P0i = P0 - O0, P0o = P0 + O0;
	const FVector2D P1i = P1 - O1, P1o = P1 + O1;

	FCanvasUVTri T0;
	T0.V0_Pos = P0i; T0.V0_UV = FVector2D(U0, 0.f); T0.V0_Color = C0;
	T0.V1_Pos = P1i; T0.V1_UV = FVector2D(U1, 0.f); T0.V1_Color = C1;
	T0.V2_Pos = P1o; T0.V2_UV = FVector2D(U1, 1.f); T0.V2_Color = C1;
	FCanvasUVTri T1;
	T1.V0_Pos = P0i; T1.V0_UV = FVector2D(U0, 0.f); T1.V0_Color = C0;
	T1.V1_Pos = P1o; T1.V1_UV = FVector2D(U1, 1.f); T1.V1_Color = C1;
	T1.V2_Pos = P0o; T1.V2_UV = FVector2D(U0, 1.f); T1.V2_Color = C0;
	Out.Add(T0);
	Out.Add(T1);
}

void AHUDBase::DrawSelectionIndicator(AUnitBase* Unit, const FVector& Location, float RadiusX, float RadiusY, const FRotator& Rotation, const FSelectionSettings& Settings, bool bDisableOcclusionOverride, int32 InSegments, TArray<FCanvasUVTri>* OutBatch)
{
	APlayerController* PC = GetOwningPlayerController();
	if (!PC || !PC->PlayerCameraManager || !Canvas) return;

	// 1. Projektions-Basis berechnen (Nur 3 Calls statt 64!)
	FVector2D ScreenCenter, ScreenAxisX, ScreenAxisY;
	FVector ZOff(0, 0, 10.f);
	if (!PC->ProjectWorldLocationToScreen(Location + ZOff, ScreenCenter)) return;
    
	FRotator YawRot(0, Rotation.Yaw, 0);

	// Rueckgabewerte PRUEFEN - genau hier entstanden die langen Linien quer ueber den Bildschirm.
	//
	// WOFUER: der Mittelpunkt kann noch vor der Kameraebene liegen, waehrend ein Achsenpunkt schon
	// dahinter liegt. ProjectWorldLocationToScreen liefert dann false und laesst ScreenAxisX/Y
	// UNVERAENDERT - der Aufrufer rechnete bisher trotzdem damit weiter. Aus VecX/VecY wurden
	// dadurch riesige Werte und aus dem Auswahlring zwei Striche von der Bildecke zur Einheit.
	// Gemeldet als "gruene Debuglinien, die von oben links zu den Einheiten laufen, sobald die
	// Einheiten unten links aus dem Bild gewandert sind" - es war kein Debug-Code, sondern dieser
	// Ring. Der Fehler trat nur am Bildrand auf, deshalb fiel er bei ruhiger Kamera nie auf.
	const bool bAchseXOk = PC->ProjectWorldLocationToScreen(Location + ZOff + YawRot.RotateVector(FVector(RadiusX, 0, 0)), ScreenAxisX);
	const bool bAchseYOk = PC->ProjectWorldLocationToScreen(Location + ZOff + YawRot.RotateVector(FVector(0, RadiusY, 0)), ScreenAxisY);
	if (!bAchseXOk || !bAchseYOk)
	{
		return;
	}

	FVector2D VecX = ScreenAxisX - ScreenCenter;
	FVector2D VecY = ScreenAxisY - ScreenCenter;

	// Zweiter Riegel: auch eine GELUNGENE Projektion kann bei streifendem Winkel einen absurd
	// langen Achsenvektor liefern. Ein Auswahlring, der breiter als der Bildschirm waere, ist
	// keiner - er ist ein Artefakt.
	int32 SchirmX = 0, SchirmY = 0;
	PC->GetViewportSize(SchirmX, SchirmY);
	const float MaxAchse = FMath::Max(SchirmX, SchirmY) * 1.0f;
	if (MaxAchse > 0.f && (VecX.Size() > MaxAchse || VecY.Size() > MaxAchse))
	{
		return;
	}

	// --- OPTIMIERUNG: Size Culling ---
	// Wenn der Kreis kleiner als ein paar Pixel ist, abbrechen
	if (VecX.SizeSquared() < 16.f && VecY.SizeSquared() < 16.f) return;

	// Material selection: the SAME shape/occlusion/rotation geometry below is emitted as a
	// material-textured band (accumulated into SelTris, drawn once) instead of flat lines. All
	// Style / Thickness / occlusion-fade settings are preserved; the material only skins it.
	const bool bUseSelMaterial = (Settings.SelectionMaterial != nullptr);
	// In den Sammelpuffer schreiben, wenn einer da ist - sonst in ein eigenes Array wie bisher.
	TArray<FCanvasUVTri> LocalTris;
	TArray<FCanvasUVTri>& SelTris = OutBatch ? *OutBatch : LocalTris;
	const float SelHalfThick = Settings.Thickness * 0.5f;

	// 2. Occlusion-Vorbereitung
	float CamAngleRad = 0.f;
	bool bOcclusionActive = Settings.bEnableOcclusion && !bDisableOcclusionOverride;
	if (bOcclusionActive) {
		FVector DirToCam = (PC->PlayerCameraManager->GetCameraLocation() - Location).GetSafeNormal2D();
		CamAngleRad = FMath::Atan2(DirToCam.Y, DirToCam.X);
	}

	// Höhere Segmentanzahl für rotierende Stile für weiches Fading erzwingen
	int32 Segments = FMath::Clamp((InSegments > 0) ? InSegments : 32, 3, 256);
	if (InSegments <= 0) {
		if (Settings.Style == ESelectionIndicatorStyle::RotatingPartialCircle || Settings.Style == ESelectionIndicatorStyle::RotatingOctagon)
			Segments = 64;
		else if (Settings.Style == ESelectionIndicatorStyle::Octagon)
			Segments = 8;
	}
    
	float AngleStep = 2.0f * PI / Segments;
	float RotOffset = (Settings.Style == ESelectionIndicatorStyle::RotatingPartialCircle || Settings.Style == ESelectionIndicatorStyle::RotatingOctagon) 
					  ? GetWorld()->GetTimeSeconds() * FMath::DegreesToRadians(Settings.RotatingSpeed) : 0.0f;

	// --- OPTIMIERUNG: Iterative Trigonometrie Vorbereitung ---
	float CosStep, SinStep;
	FMath::SinCos(&SinStep, &CosStep, AngleStep);
    
	float CosCurrent, SinCurrent;
	FMath::SinCos(&SinCurrent, &CosCurrent, RotOffset);

	FVector2D PrevPoint;
	float PrevAlphaMult = 0.f;
	bool bPrevValid = false;

	for (int32 i = 0; i <= Segments; i++) {
		float WorldAngle = (i * AngleStep) + RotOffset + FMath::DegreesToRadians(Rotation.Yaw);
		float AlphaMult = 1.0f;

		// 3. Occlusion Fade (Exponential)
		if (bOcclusionActive) {
			float Diff = FMath::Abs(FMath::UnwindRadians(WorldAngle - CamAngleRad));
			const float MaxOccl = FMath::DegreesToRadians(120.0f); 
			const float FadeZone = FMath::DegreesToRadians(30.0f); // 30 Grad Übergangszone
            
			if (Diff > MaxOccl) AlphaMult = 0.0f;
			else if (Diff > MaxOccl - FadeZone) {
				float T = 1.0f - (Diff - (MaxOccl - FadeZone)) / FadeZone;
				AlphaMult *= (T * T);
			}
		}

		// 4. Clipping Fade für Partial Circle (Exponential)
		if (Settings.Style == ESelectionIndicatorStyle::RotatingPartialCircle) {
			float Deg = FMath::Fmod(FMath::RadiansToDegrees(i * AngleStep), 360.0f);
			if (Deg > 240.0f) AlphaMult = 0.0f;
			else if (Deg > 200.0f) {
				float T = 1.0f - (Deg - 200.0f) / 40.0f;
				AlphaMult *= (T * T);
			}
		}

		// 5. Screen-Space Berechnung
		float CosA, SinA;
		if (Settings.Style == ESelectionIndicatorStyle::Octagon || Settings.Style == ESelectionIndicatorStyle::RotatingOctagon) {
			float OctStep = 2.0f * PI / 8.0f;
			int32 CornerIdx = FMath::FloorToInt((i * AngleStep) / OctStep);
			float A1 = CornerIdx * OctStep + RotOffset;
			float A2 = (CornerIdx + 1) * OctStep + RotOffset;
			float Alpha = ((i * AngleStep) + RotOffset - A1) / (A2 - A1);
			CosA = FMath::Lerp(FMath::Cos(A1), FMath::Cos(A2), Alpha);
			SinA = FMath::Lerp(FMath::Sin(A1), FMath::Sin(A2), Alpha);
		} else {
			CosA = CosCurrent;
			SinA = SinCurrent;
		}

		FVector2D ScreenPoint = ScreenCenter + (CosA * VecX) + (SinA * VecY);

		// 6. Zeichnen mit gemitteltem Alpha/Thickness
		if (bPrevValid && (AlphaMult > 0.001f || PrevAlphaMult > 0.001f)) {
			if (bUseSelMaterial)
			{
				// Same segment, emitted as a material band. Per-vertex alpha carries the occlusion
				// fade so the band thins + fades out cleanly, identical to the flat-line behaviour.
				const float U0 = (Segments > 0) ? (float)(i - 1) / (float)Segments : 0.f;
				const float U1 = (Segments > 0) ? (float)i / (float)Segments : 1.f;
				AppendBandQuad(SelTris, PrevPoint, ScreenPoint, PrevAlphaMult, AlphaMult, U0, U1, SelHalfThick, FLinearColor(Settings.Color));
			}
			else
			{
				float AvgAlpha = (AlphaMult + PrevAlphaMult) * 0.5f;
				FCanvasLineItem LineItem(PrevPoint, ScreenPoint);
				LineItem.LineThickness = Settings.Thickness * AvgAlpha;
				FLinearColor LineColor = Settings.Color;
				LineColor.A *= AvgAlpha;
				LineItem.SetColor(LineColor);
				LineItem.BlendMode = SE_BLEND_Translucent;
				Canvas->DrawItem(LineItem);
			}
		}

		PrevPoint = ScreenPoint;
		PrevAlphaMult = AlphaMult;
		bPrevValid = true;

		// --- OPTIMIERUNG: Berechne nächsten Cos/Sin über Rotation-Matrix ---
		float NextCos = CosCurrent * CosStep - SinCurrent * SinStep;
		float NextSin = SinCurrent * CosStep + CosCurrent * SinStep;
		CosCurrent = NextCos;
		SinCurrent = NextSin;
	}

	// One batched material draw for the whole ring/octagon/arc (shared proxy -> batches across units).
	// Mit Sammelpuffer zeichnet der Aufrufer nach der Schleife - siehe OutBatch im Header.
	if (bUseSelMaterial && !OutBatch && SelTris.Num() > 0)
	{
		FCanvasTriangleItem SelItem(SelTris, (const FTexture*)nullptr);
		SelItem.MaterialRenderProxy = Settings.SelectionMaterial->GetRenderProxy();
		SelItem.BlendMode = SE_BLEND_Translucent;
		Canvas->DrawItem(SelItem);
	}
}

void AHUDBase::DrawAllSelectedUnitsIndicators()
{

	if (!bEnableStandardSelection) return;

	UWorld* World = GetWorld();
	UMassEntitySubsystem* EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>();
	if (!EntitySubsystem) return;

	FMassEntityManager& EM = EntitySubsystem->GetMutableEntityManager();
	APlayerController* PC = GetOwningPlayerController();
	if (!PC || !PC->PlayerCameraManager || SelectedUnits.Num() == 0) return;

	// Bestimmung der Genauigkeit basierend auf der Anzahl der Einheiten
	int32 GlobalSegments = 64; // Höchste Genauigkeit (bis 25 Einheiten)
	const int32 SelectedCount = SelectedUnits.Num();
	if (SelectionVeryCoarseThreshold > 0 && SelectedCount > SelectionVeryCoarseThreshold)
	{
		GlobalSegments = 6;
	}
	else if (SelectionCoarseThreshold > 0 && SelectedCount > SelectionCoarseThreshold)
	{
		GlobalSegments = 8;
	}
	else if (SelectedCount > 50)
	{
		GlobalSegments = 12;
	}
	else if (SelectedCount > 25)
	{
		GlobalSegments = 32;   // Mittlere Genauigkeit (26 bis 50 Einheiten)
	}

	// Kameradaten EINMAL holen - siehe SelectionMaxDrawDistance im Header.
	const FVector CameraLocation = PC->PlayerCameraManager->GetCameraLocation();
	const FVector KameraBlick = PC->PlayerCameraManager->GetCameraRotation().Vector();
	const float MaxDistSquared = (SelectionMaxDrawDistance > 0.f)
		? SelectionMaxDrawDistance * SelectionMaxDrawDistance
		: TNumericLimits<float>::Max();

	// Puffer leeren, aber die Belegung behalten - siehe SelectionBatches im Header.
	for (auto& Paar : SelectionBatches)
	{
		Paar.Value.Reset();
	}

	for (int32 i = SelectedUnits.Num() - 1; i >= 0; --i)
	{
		AUnitBase* Unit = SelectedUnits[i];
		if (!IsValid(Unit)) { 
			SelectedUnits.RemoveAtSwap(i); 
			SelectedUnitsSet.Remove(Unit);
			continue; 
		}

		// 0a. Die Sichtbarkeit steht schon fest - UMassUnitVisibilityProcessor berechnet sie
		//     zentral fuer alle Einheiten (Unit->IsOnViewport). Sie hier noch einmal zu ermitteln
		//     waere doppelte Arbeit, und fuer eine Einheit ausserhalb des Bildes ist JEDE weitere
		//     Zeile verschwendet: Projektion, Fragmentzugriff, Segmentrechnung.
		//
		//     Nebenwirkung, die zugleich einen Fehler behebt: eine Einheit am Bildrand konnte einen
		//     ENTARTETEN Ring erzeugen. Ihr Mittelpunkt lag noch vor der Kameraebene, ein
		//     Achsenpunkt schon dahinter - die Projektion des Achsenpunktes schlug fehl, ihr
		//     Rueckgabewert wurde ignoriert, und aus dem Ring wurden lange Striche von der Bildecke
		//     zur Einheit. Gemeldet als "gruene Debuglinien", war aber dieser Ring.
		if (!Unit->IsOnViewport)
		{
			continue;
		}

		FVector DrawLocation = Unit->GetMassActorLocation();

		// 0b. Billige Vorabpruefung in WELTKOORDINATEN, bevor irgendetwas projiziert wird.
		//    Ein Skalarprodukt statt vier Projektionen - siehe SelectionMaxDrawDistance.
		const FVector ToUnit = DrawLocation - CameraLocation;
		if (ToUnit.SizeSquared() > MaxDistSquared) continue;          // zu weit weg
		if (FVector::DotProduct(ToUnit, KameraBlick) <= 0.f) continue;  // hinter der Kamera

		// 1. Frustum Culling (Grobe Prüfung ob Einheit im Bild)
		FVector2D ScreenPos;
		if (!PC->ProjectWorldLocationToScreen(DrawLocation, ScreenPos)) continue;

		FRotator UnitRotation = Unit->GetMassActorRotation();
		float FinalRadiusX = 60.f;
		float FinalRadiusY = 60.f;
		bool bIsFlying = false;

		// 1. Größe aus Fragment beziehen
		if (AMassUnitBase* MassUnit = Cast<AMassUnitBase>(Unit))
		{
			if (MassUnit->MassActorBindingComponent)
			{
				FMassEntityHandle Entity = MassUnit->MassActorBindingComponent->GetEntityHandle();
				if (EM.IsEntityValid(Entity))
				{
					if (const FMassAgentCharacteristicsFragment* Frag = EM.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(Entity))
					{
						bIsFlying = Frag->bIsFlying;
						// Auf Boden projizieren
						DrawLocation.Z = Frag->LastGroundLocation;

						// Construction sites: draw the FINISHED building's footprint (HUD-only
						// override seeded at spawn). Gameplay reach/hover keep using the unit's
						// own capsule/box below.
						if (Frag->IndicatorFootprintOverride.X > KINDA_SMALL_NUMBER &&
							Frag->IndicatorFootprintOverride.Y > KINDA_SMALL_NUMBER)
						{
							FinalRadiusX = Frag->IndicatorFootprintOverride.X;
							FinalRadiusY = Frag->IndicatorFootprintOverride.Y;
						}
						// Unterscheidung Box vs. Capsule
						else if (Frag->bUseBoxComponent)
						{
							FinalRadiusX = Frag->BoxExtent.X;
							FinalRadiusY = Frag->BoxExtent.Y;
						}
						else
						{
							FinalRadiusX = FinalRadiusY = Frag->CapsuleRadius;
						}
					}
				}
			}
		}

		FSelectionSettings EffectiveSettings;
		if (!Unit->CanMove) EffectiveSettings = BuildingSelectionSettings;
		else if (bIsFlying) EffectiveSettings = FlyingSelectionSettings;
		else EffectiveSettings = GroundSelectionSettings;

		TArray<FCanvasUVTri>* Puffer = nullptr;
		if (EffectiveSettings.SelectionMaterial)
		{
			Puffer = &SelectionBatches.FindOrAdd(EffectiveSettings.SelectionMaterial);
		}

		DrawSelectionIndicator(
			Unit,
			DrawLocation,
			FinalRadiusX * EffectiveSettings.SizeMultiplier,
			FinalRadiusY * EffectiveSettings.SizeMultiplier,
			UnitRotation,
			EffectiveSettings,
			bIsFlying,
			GlobalSegments,
			Puffer
		);
	}

	// EIN Zeichenauftrag je Material statt einem je Einheit.
	for (auto& Paar : SelectionBatches)
	{
		if (Paar.Value.Num() == 0 || !Paar.Key)
		{
			continue;
		}
		FCanvasTriangleItem SammelItem(Paar.Value, (const FTexture*)nullptr);
		SammelItem.MaterialRenderProxy = Paar.Key->GetRenderProxy();
		SammelItem.BlendMode = SE_BLEND_Translucent;
		Canvas->DrawItem(SammelItem);
	}
}

void AHUDBase::HandleSelectionRectangle()
{
	if (!bSelectFriendly) return;

	DeselectAllUnits();
	SelectedUnits.Empty();
	SelectedUnitsSet.Empty();
	CurrentPoint = GetMousePos2D();

	if (FMath::Abs(InitialPoint.X - CurrentPoint.X) >= 2)
	{
		// Zentrum und volle Größe berechnen
		FVector2D Center = (InitialPoint + CurrentPoint) * 0.5f;
		FVector2D FullSize = CurrentPoint - InitialPoint;

		// Skaliertes Rechteck berechnen
		FVector2D ScaledSize = FullSize * RectangleScaleSelectionFactor;
		FVector2D InitialSelectionPoint = Center - (ScaledSize * 0.5f);
		FVector2D CurrentSelectionPoint = Center + (ScaledSize * 0.5f);

		// 1. Zeichnen des Rechtecks (Nur das Selektions-Rechteck behalten)
		if (SelectionRectSettings.bDrawFill)
		{
			DrawRect(SelectionRectSettings.FillColor, InitialSelectionPoint.X, InitialSelectionPoint.Y,
				CurrentSelectionPoint.X - InitialSelectionPoint.X,
				CurrentSelectionPoint.Y - InitialSelectionPoint.Y);
		}

		if (SelectionRectSettings.bDrawBorder)
		{
			// Zeichne die 4 Linien des Rechtecks
			const FVector2D TopLeft = InitialSelectionPoint;
			const FVector2D TopRight(CurrentSelectionPoint.X, InitialSelectionPoint.Y);
			const FVector2D BottomRight = CurrentSelectionPoint;
			const FVector2D BottomLeft(InitialSelectionPoint.X, CurrentSelectionPoint.Y);

			if (SelectionRectSettings.BorderType == Line)
			{
				DrawLine(TopLeft.X, TopLeft.Y, TopRight.X, TopRight.Y, SelectionRectSettings.BorderColor, SelectionRectSettings.BorderThickness);
				DrawLine(TopRight.X, TopRight.Y, BottomRight.X, BottomRight.Y, SelectionRectSettings.BorderColor, SelectionRectSettings.BorderThickness);
				DrawLine(BottomRight.X, BottomRight.Y, BottomLeft.X, BottomLeft.Y, SelectionRectSettings.BorderColor, SelectionRectSettings.BorderThickness);
				DrawLine(BottomLeft.X, BottomLeft.Y, TopLeft.X, TopLeft.Y, SelectionRectSettings.BorderColor, SelectionRectSettings.BorderThickness);
			}
			else
			{
				float Dash = SelectionRectSettings.DashLength;
				float Gap = SelectionRectSettings.GapLength;

				if (SelectionRectSettings.BorderType == Dotted)
				{
					Dash = SelectionRectSettings.BorderThickness;
					Gap = SelectionRectSettings.GapLength;

					DrawDashedLine2D(TopLeft, TopRight, Dash, Gap, SelectionRectSettings.BorderColor, SelectionRectSettings.BorderThickness);
					DrawDashedLine2D(TopRight, BottomRight, Dash, Gap, SelectionRectSettings.BorderColor, SelectionRectSettings.BorderThickness);
					DrawDashedLine2D(BottomRight, BottomLeft, Dash, Gap, SelectionRectSettings.BorderColor, SelectionRectSettings.BorderThickness);
					DrawDashedLine2D(BottomLeft, TopLeft, Dash, Gap, SelectionRectSettings.BorderColor, SelectionRectSettings.BorderThickness);
				}
				else if (SelectionRectSettings.BorderType == DashDotted)
				{
					DrawDashDottedLine2D(TopLeft, TopRight, Dash, Gap, SelectionRectSettings.BorderColor, SelectionRectSettings.BorderThickness);
					DrawDashDottedLine2D(TopRight, BottomRight, Dash, Gap, SelectionRectSettings.BorderColor, SelectionRectSettings.BorderThickness);
					DrawDashDottedLine2D(BottomRight, BottomLeft, Dash, Gap, SelectionRectSettings.BorderColor, SelectionRectSettings.BorderThickness);
					DrawDashDottedLine2D(BottomLeft, TopLeft, Dash, Gap, SelectionRectSettings.BorderColor, SelectionRectSettings.BorderThickness);
				}
				else // Dashed
				{
					DrawDashedLine2D(TopLeft, TopRight, Dash, Gap, SelectionRectSettings.BorderColor, SelectionRectSettings.BorderThickness);
					DrawDashedLine2D(TopRight, BottomRight, Dash, Gap, SelectionRectSettings.BorderColor, SelectionRectSettings.BorderThickness);
					DrawDashedLine2D(BottomRight, BottomLeft, Dash, Gap, SelectionRectSettings.BorderColor, SelectionRectSettings.BorderThickness);
					DrawDashedLine2D(BottomLeft, TopLeft, Dash, Gap, SelectionRectSettings.BorderColor, SelectionRectSettings.BorderThickness);
				}
			}
		}

		// 2. Selektions-Logik
		TArray<AUnitBase*> NewUnitBases;
		GetActorsInSelectionRectangle<AUnitBase>(InitialSelectionPoint, CurrentSelectionPoint, NewUnitBases, false, false);

		ACameraControllerBase* Controller = Cast<ACameraControllerBase>(GetOwningPlayerController());
		const FVector2D SelectionRectMin(FMath::Min(InitialSelectionPoint.X, CurrentSelectionPoint.X), FMath::Min(InitialSelectionPoint.Y, CurrentSelectionPoint.Y));
		const FVector2D SelectionRectMax(FMath::Max(InitialSelectionPoint.X, CurrentSelectionPoint.X), FMath::Max(InitialSelectionPoint.Y, CurrentSelectionPoint.Y));

		for (AUnitBase* Unit : NewUnitBases) {
			if (!Unit) continue;
			//const ASpeakingUnit* SUnit = Cast<ASpeakingUnit>(Unit);
			if (Controller && Unit->CanBeSelected && !IsForeignCameraUnit(Unit) && Unit->bUseSkeletalMovement && (Unit->TeamId == Controller->SelectableTeamId || Controller->SelectableTeamId == 0)) //  && !SUnit
			{
				FVector2D ScreenLocation;
				if (Controller->ProjectWorldLocationToScreen(Unit->GetMassActorLocation(), ScreenLocation))
				{
					if (ScreenLocation.X >= SelectionRectMin.X && ScreenLocation.X <= SelectionRectMax.X &&
						ScreenLocation.Y >= SelectionRectMin.Y && ScreenLocation.Y <= SelectionRectMax.Y)
					{
						//if (Unit->GetOwner() == nullptr) Unit->SetOwner(Controller);
						Unit->SetSelected();
						SelectedUnits.Emplace(Unit);
						SelectedUnitsSet.Add(Unit);
						SelectUnitsFromSameSquad(Unit);
					}
				}
			}
		}

		NewUnitBases.Empty();
		if (Controller) Controller->AbilityArrayIndex = 0;
	}

	// Mass-Units/ISM Logik
	SelectISMUnitsInRectangle(InitialPoint, CurrentPoint);

	ApplySelectionRectangleFilter();
}

void AHUDBase::ApplySelectionRectangleFilter()
{
	if (SelectionRectangleFilter == ESelectionRectangleFilter::None || SelectedUnits.Num() < 2)
	{
		return;
	}

	auto IsStatic = [](const AUnitBase* Unit)
	{
		return Unit->IsA<ABuildingBase>() || Unit->IsA<AConstructionUnit>();
	};

	TFunction<bool(const AUnitBase*)> Keep;
	switch (SelectionRectangleFilter)
	{
	case ESelectionRectangleFilter::PreferMoveable:
	case ESelectionRectangleFilter::PreferStatic:
	{
		const bool bWantStatic = SelectionRectangleFilter == ESelectionRectangleFilter::PreferStatic;
		const bool bAnyWanted = SelectedUnits.ContainsByPredicate([&](const AUnitBase* U) { return U && IsStatic(U) == bWantStatic; });
		if (!bAnyWanted)
		{
			return;
		}
		Keep = [IsStatic, bWantStatic](const AUnitBase* U) { return IsStatic(U) == bWantStatic; };
		break;
	}
	case ESelectionRectangleFilter::PreferCombat:
	{
		auto IsCombat = [IsStatic](const AUnitBase* U) { return !IsStatic(U) && !U->IsWorker; };
		if (!SelectedUnits.ContainsByPredicate([&](const AUnitBase* U) { return U && IsCombat(U); }))
		{
			return;
		}
		Keep = IsCombat;
		break;
	}
	case ESelectionRectangleFilter::PreferMostCommonType:
	{
		TMap<UClass*, int32> Counts;
		UClass* BestClass = nullptr;
		int32 BestCount = 0;
		for (const AUnitBase* U : SelectedUnits)
		{
			if (!U) continue;
			const int32 Count = ++Counts.FindOrAdd(U->GetClass());
			if (Count > BestCount)
			{
				BestCount = Count;
				BestClass = U->GetClass();
			}
		}
		Keep = [BestClass](const AUnitBase* U) { return U->GetClass() == BestClass; };
		break;
	}
	default:
		return;
	}

	for (int32 i = SelectedUnits.Num() - 1; i >= 0; --i)
	{
		AUnitBase* Unit = SelectedUnits[i];
		if (Unit && Keep(Unit))
		{
			continue;
		}
		if (Unit)
		{
			Unit->SetDeselected();
			SelectedUnitsSet.Remove(Unit);
		}
		SelectedUnits.RemoveAt(i);
	}
}

void AHUDBase::DrawMaterialWall(const FVector& Start, const FVector& End, float Height, UMaterialInterface* Material, const FLinearColor& Color)
{
	APlayerController* PC = GetOwningPlayerController();
	if (!PC || !Canvas || !Material) return;

	const FVector Up(0.f, 0.f, FMath::Max(1.f, Height));

	// 4 world corners: bottom Start/End, then up to the top. Project all; bail if any is behind camera.
	FVector2D S0, S1, S2, S3;
	if (!PC->ProjectWorldLocationToScreen(Start,      S0)) return; // bottom A
	if (!PC->ProjectWorldLocationToScreen(End,        S1)) return; // bottom B
	if (!PC->ProjectWorldLocationToScreen(End + Up,   S2)) return; // top B
	if (!PC->ProjectWorldLocationToScreen(Start + Up, S3)) return; // top A
	if (S0.ContainsNaN() || S1.ContainsNaN() || S2.ContainsNaN() || S3.ContainsNaN()) return;

	FCanvasUVTri T0;
	T0.V0_Pos = S0; T0.V0_UV = FVector2D(0.f, 1.f); T0.V0_Color = Color;
	T0.V1_Pos = S1; T0.V1_UV = FVector2D(1.f, 1.f); T0.V1_Color = Color;
	T0.V2_Pos = S2; T0.V2_UV = FVector2D(1.f, 0.f); T0.V2_Color = Color;

	FCanvasUVTri T1;
	T1.V0_Pos = S0; T1.V0_UV = FVector2D(0.f, 1.f); T1.V0_Color = Color;
	T1.V1_Pos = S2; T1.V1_UV = FVector2D(1.f, 0.f); T1.V1_Color = Color;
	T1.V2_Pos = S3; T1.V2_UV = FVector2D(0.f, 0.f); T1.V2_Color = Color;

	TArray<FCanvasUVTri> Tris;
	Tris.Reserve(2);
	Tris.Add(T0);
	Tris.Add(T1);

	FCanvasTriangleItem TriItem(Tris, (const FTexture*)nullptr);
	TriItem.MaterialRenderProxy = Material->GetRenderProxy();
	TriItem.BlendMode = SE_BLEND_Translucent;
	Canvas->DrawItem(TriItem);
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

void AHUDBase::DrawHUD()
{
	Super::DrawHUD();

	DrawAllSelectedUnitsIndicators();
	DrawFollowedLeaders();
	DrawAllHealthBars();
	DrawAllResourceCounts();
	DrawLogisticsAmounts();
	DrawAutoSummonCounts();
	DrawDamageNumbers();

	if (ExtensionPreviewLine.bIsActive)
	{
		if (ExtensionWallMaterial)
		{
			// Translucent vertical "wall" between the two pillars, tinted by the validity color.
			// Drop the base below the pivots so the wall starts at the ground, not mid-height.
			const float WallH = (ExtensionWallHeight > 0.f) ? ExtensionWallHeight : (ExtensionPreviewLine.HeightOffset * 2.f);
			const FVector BaseDrop(0.f, 0.f, ExtensionWallBaseDrop);
			FLinearColor WallColor(ExtensionPreviewLine.Color);
			WallColor.A = ExtensionWallOpacity;
			DrawMaterialWall(ExtensionPreviewLine.Start - BaseDrop, ExtensionPreviewLine.End - BaseDrop, WallH, ExtensionWallMaterial, WallColor);
		}
		else if (ExtensionLineMaterial)
		{
			TArray<FVector> P = { ExtensionPreviewLine.Start, ExtensionPreviewLine.End };
			DrawRibbonLine3D(P, ExtensionLineMaterial, FLinearColor(ExtensionPreviewLine.Color), ExtensionLineRibbonWidth, 0.f);
		}
		else
		{
			DrawDashedLine3D(ExtensionPreviewLine.Start, ExtensionPreviewLine.End, ExtensionLineDashLen, ExtensionLineGapLen, ExtensionPreviewLine.Color, ExtensionLineThickness, 0.f);
			DrawDashedLine3D(ExtensionPreviewLine.Start, ExtensionPreviewLine.End, ExtensionLineDashLen, ExtensionLineGapLen, ExtensionPreviewLine.Color, ExtensionLineThickness, ExtensionPreviewLine.HeightOffset * 2.f);
		}
		ExtensionPreviewLine.bIsActive = false;
	}

	float CurrentTime = GetWorld()->GetTimeSeconds();
	for (int32 i = ClickIndicators.Num() - 1; i >= 0; --i)
	{
		FClickIndicator& CI = ClickIndicators[i];
		if (CurrentTime >= CI.ExpiryTime)
		{
			ClickIndicators.RemoveAtSwap(i);   // element (and its MID ref) drops -> MID becomes GC-eligible
			continue;
		}

		if (CI.MID)
		{
			// Feed a per-click 0..1 phase. SetScalarParameterValue is a no-op if the param is absent, so this is safe.
			const float Total = FMath::Max(CI.ExpiryTime - CI.StartTime, KINDA_SMALL_NUMBER);
			const float Age01 = FMath::Clamp((CurrentTime - CI.StartTime) / Total, 0.f, 1.f);
			CI.MID->SetScalarParameterValue(ClickIndicatorProgressParamName, Age01);
			DrawMaterialDisc(CI);
		}
		else
		{
			DrawProjectedCircle(CI.Location, CI.Radius, CI.Color, -1.f, -1, true);   // unchanged fallback
		}
	}

	// Draw dashed links between selected buildings and their waypoints each frame
	DrawSelectedBuildingWaypointLinks();
	DrawSelectedUnitsMovementLines();

	// Before HandleSelectionRectangle: that call can rebuild SelectedUnits (and empties it every
	// frame while bSelectFriendly is true), so anything reading the selection must run first.
	DrawFormationLinePreview();
	DrawBuildPlacementArrow();

	HandleSelectionRectangle();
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

void AHUDBase::SelectISMUnitsInRectangle(const FVector2D& RectMin, const FVector2D& RectMax)
{
    APlayerController* PC = GetOwningPlayerController();
    ACameraControllerBase* Controller = Cast<ACameraControllerBase>(PC);
    if (!Controller)
        return;

    // Iterate all MassUnitBase actors (which includes UnitBase)
	for (TActorIterator<AMassUnitBase> It(GetWorld()); It; ++It)
    {
        AMassUnitBase* Unit = *It;
        if (!Unit) continue;

        if (Controller->SelectableTeamId != 0 && Unit->TeamId != Controller->SelectableTeamId)
            continue;

        if (AUnitBase* UB = Cast<AUnitBase>(Unit))
        {
            if (!UB->CanBeSelected) continue;
            if (IsForeignCameraUnit(UB)) continue; // CameraUnit eines anderen Spielers
        }

        // Test each instance from VisualInstances in fragment
        // SKELETT-EINHEITEN HABEN KEINE ISM-INSTANZ - sie werden ueber ihre Lage erfasst.
        //
        // Frueher stand hier ein "if (bUseSkeletalMovement) continue;" und SKM-Einheiten wurden
        // stattdessen von GetActorsInSelectionRectangle erfasst. Das laeuft aber ueber
        // GetComponentsBoundingBox, und der Aufruf weiter oben uebergibt bIncludeNonColliding
        // = false - seit RTS.Units.NoCollision die Kapsel abschaltet, hat eine SKM-Einheit damit
        // keine Huelle mehr und fiel aus der Rahmenauswahl heraus. Per Linksklick ging sie
        // weiterhin, weil dort UMassUnitHoverProcessor greift, der rein geometrisch arbeitet.
        //
        // Statt die Engine-Huelle zu reparieren, macht dieser Zweig es wie der ISM-Zweig darunter:
        // Lage projizieren, gegen das Rechteck pruefen. Das braucht KEINE Kollision und ist damit
        // von jeder Kollisionseinstellung unabhaengig.
        if (Unit->bUseSkeletalMovement)
        {
            FVector2D SkmScreenLoc;
            if (!PC->ProjectWorldLocationToScreen(Unit->GetMassActorLocation(), SkmScreenLoc))
                continue;

            if (SkmScreenLoc.X >= FMath::Min(RectMin.X, RectMax.X) &&
                SkmScreenLoc.X <= FMath::Max(RectMin.X, RectMax.X) &&
                SkmScreenLoc.Y >= FMath::Min(RectMin.Y, RectMax.Y) &&
                SkmScreenLoc.Y <= FMath::Max(RectMin.Y, RectMax.Y))
            {
                if (AUnitBase* SkmUnit = Cast<AUnitBase>(Unit))
                {
                    if (!SelectedUnits.Contains(SkmUnit))
                    {
                        if (SkmUnit->GetOwner() == nullptr)
                        {
                            SkmUnit->SetOwner(Controller);
                        }
                        SkmUnit->SetSelected();
                        SelectedUnits.AddUnique(SkmUnit);
                        SelectedUnitsSet.Add(SkmUnit);
                        SelectUnitsFromSameSquad(SkmUnit);
                    }
                }
            }
            continue;
        }

        const FMassUnitVisualFragment* VisualFrag = Unit->GetVisualFragment();
        if (!VisualFrag) continue;

        for (const FMassUnitVisualInstance& VisualInst : VisualFrag->VisualInstances)
        {
            UInstancedStaticMeshComponent* ISM = VisualInst.TargetISM.Get();
            if (!ISM) continue;
            int32 Index = VisualInst.InstanceIndex;

        {
            FTransform Xform;
            ISM->GetInstanceTransform(Index, Xform, /*bWorldSpace=*/true);
            FVector WorldLoc = Xform.GetLocation();


            FVector2D ScreenLoc;
            if (!PC->ProjectWorldLocationToScreen(WorldLoc, ScreenLoc))
                continue;

            // Screen‑space AABB test
            if (ScreenLoc.X >= FMath::Min(RectMin.X, RectMax.X) &&
                ScreenLoc.X <= FMath::Max(RectMin.X, RectMax.X) &&
                ScreenLoc.Y >= FMath::Min(RectMin.Y, RectMax.Y) &&
                ScreenLoc.Y <= FMath::Max(RectMin.Y, RectMax.Y))
            {
                // Select this unit only if not already selected to reduce network traffic
                if (AUnitBase* UnitBase = Cast<AUnitBase>(Unit))
                {
                    if (!SelectedUnits.Contains(UnitBase))
                    {
                        if (UnitBase->GetOwner() == nullptr)
                        {
                            UnitBase->SetOwner(Controller);
                        }
                        UnitBase->SetSelected();
                        SelectedUnits.AddUnique(UnitBase);
                        SelectedUnitsSet.Add(UnitBase);
                        SelectUnitsFromSameSquad(UnitBase);
                    }
                }
                break;  // one hit is enough
            }
        }
    }
    }
}

void AHUDBase::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	ARTSGameModeBase* GameMode = Cast<ARTSGameModeBase>(GetWorld()->GetAuthGameMode());

	if(GameMode)
	{
		MoveUnitsThroughWayPoints(FriendlyUnits);
		IsSpeakingUnitClose(FriendlyUnits, GameMode->SpeakingUnits);
	}
}



void AHUDBase::BeginPlay()
{
	Super::BeginPlay();
	
	AddUnitsToArray();
}

void AHUDBase::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
}

void AHUDBase::SelectUnitsFromSameSquad(AUnitBase* SelectedUnit)
{
	if(!bSelectFullSquad || !SelectedUnit)
	{
		return;
	}

	APlayerController* PC = GetOwningPlayerController();
	if(ACameraControllerBase* CamPC = Cast<ACameraControllerBase>(PC))
	{
		CamPC->Server_SelectUnitsFromSameSquad(SelectedUnit);
	}
	else
	{
	}
}

void AHUDBase::AddUnitsToArray()
{
	if (!HasAuthority()) return; // On client, units register themselves
	
	ARTSGameModeBase* GameMode = Cast<ARTSGameModeBase>(GetWorld()->GetAuthGameMode());

	if(GameMode)
	for(int i = 0; i < GameMode->AllUnits.Num(); i++)
	{
		AUnitBase* Unit = Cast<AUnitBase>(GameMode->AllUnits[i]);
		RegisterUnit(Unit);
	}
}

void AHUDBase::RegisterUnit(AUnitBase* Unit)
{
	if (!Unit) return;

	// In RTS, we might not know the team immediately or it might change.
	// But for the sake of these arrays, we use the TeamId.
	// In the template TeamId > 0 is usually friendly, TeamId == 0 is enemy.
	if (Unit->TeamId > 0)
	{
		FriendlyUnits.AddUnique(Unit);
		EnemyUnitBases.Remove(Unit);
	}
	else
	{
		EnemyUnitBases.AddUnique(Unit);
		FriendlyUnits.Remove(Unit);
	}
}

void AHUDBase::UnregisterUnit(AUnitBase* Unit)
{
	if (!Unit) return;
	FriendlyUnits.Remove(Unit);
	EnemyUnitBases.Remove(Unit);
	SelectedUnits.Remove(Unit);
	SelectedUnitsSet.Remove(Unit);
}


FVector2D AHUDBase::GetMousePos2D()
{
	float PosX;
	float PosY;
	GetOwningPlayerController()->GetMousePosition(PosX, PosY);
	return FVector2D(PosX, PosY);
}

void AHUDBase::MoveUnitsThroughWayPoints(TArray <AUnitBase*> Units)
{
	for (int32 i = 0; i < Units.Num(); i++) {

		if(Units[i])
		if (Units[i]->RunLocationArray.Num()) {

			FVector ActorLocation = Units[i]->GetMassActorLocation();
			const float DistSq = FVector::DistSquared2D(ActorLocation, Units[i]->RunLocation);

			if (DistSq <= FMath::Square(Units[i]->MovementAcceptanceRadius)) { 
				if (Units[i]->RunLocationArrayIterator < Units[i]->RunLocationArray.Num()) {
					
					Units[i]->RunLocation = Units[i]->RunLocationArray[Units[i]->RunLocationArrayIterator];
					Units[i]->SetUnitState(UnitData::Run);
				}
				else {
					Units[i]->RunLocationArray.Empty();
					Units[i]->RunLocationArrayIterator = 0;
				}
				Units[i]->RunLocationArrayIterator++;
			}
		}


	}
}

void AHUDBase::IsSpeakingUnitClose(TArray <AUnitBase*> Units, TArray <ASpeakingUnit*> SpeakUnits)
{
	for (int32 i = 0; i < SpeakUnits.Num(); i++)
	{
	
		
		if(SpeakUnits[i]){
			bool FoundUnit = false;
			for (int32 u = 0; u < Units.Num(); u++) {

				const ASpeakingUnit* SUnit = Cast<ASpeakingUnit>(Units[u]);
				
				if(Units[u] && Units[u]->TeamId && !SUnit)
				{
					const FVector UnitLocation = Units[u]->GetMassActorLocation();
					const FVector SpeakingUnitLocation = SpeakUnits[i]->GetMassActorLocation();
					const float MinSpeakDistSq = FMath::Square(SpeakUnits[i]->MinSpeakDistance);
					const float DistSq = FVector::DistSquared2D(UnitLocation, SpeakingUnitLocation);
					
					if(DistSq < MinSpeakDistSq && SpeakUnits[i]->SpeechBubble && SpeakUnits[i]->SpeechBubble->WidgetIndex != 2)
					{
						SpeakUnits[i]->SpeechBubble->WidgetIndex = 1;
						SpeakUnits[i]->SpeechBubble->WidgetSwitcher->SetActiveWidgetIndex(1);
						FoundUnit = true;
					}else if(SpeakUnits[i]->SpeechBubble->WidgetIndex != 2 && !FoundUnit)
					{
						SpeakUnits[i]->SpeechBubble->WidgetIndex = 0;
						SpeakUnits[i]->SpeechBubble->WidgetSwitcher->SetActiveWidgetIndex(0);
					}
				}
			}
		}
	}
}

void AHUDBase::PatrolUnitsThroughWayPoints(TArray <AUnitBase*> Units)
{
	for (int32 i = 0; i < Units.Num(); i++) {

		if(Units[i])
		if (Units[i]->RunLocationArray.Num()) {

			FVector ActorLocation = Units[i]->GetMassActorLocation();
			const float DistSq = FVector::DistSquared2D(ActorLocation, Units[i]->RunLocation);

			if (DistSq <= FMath::Square(Units[i]->MovementAcceptanceRadius)) { // || DistanceY <= Units[i]->StopRunToleranceY 
				if (Units[i]->RunLocationArrayIterator < Units[i]->RunLocationArray.Num()) {
					
					Units[i]->RunLocation = Units[i]->RunLocationArray[Units[i]->RunLocationArrayIterator];
					Units[i]->SetUEPathfinding = true;
					Units[i]->SetUnitState(UnitData::Patrol);
				}
				else {
					Units[i]->RunLocationArray.Empty();
					Units[i]->RunLocationArrayIterator = 0;
				}
				Units[i]->RunLocationArrayIterator++;
			}
		}


	}
}

bool AHUDBase::IsForeignCameraUnit(const AUnitBase* Unit) const
{
	// Die Regel selbst steht auf dem Controller (AControllerBase::IsForeignCameraUnit) - dort
	// liegt die Zuweisung. Hier nur weiterreichen, damit alle Auswahlpfade dieselbe benutzen.
	const AControllerBase* PC = Cast<AControllerBase>(GetOwningPlayerController());
	return PC ? PC->IsForeignCameraUnit(Unit) : false;
}

void AHUDBase::SetUnitSelected(AUnitBase* Unit, bool bIsAi)
{
	// Fremde CameraUnit: Klick ignorieren statt die Auswahl zu leeren - sonst wuerde ein
	// Fehlklick die bestehende Auswahl mitnehmen.
	if (IsForeignCameraUnit(Unit))
	{
		return;
	}

	// ================================================================================================
	// LUX-ANPASSUNG (17.08.2026) - Zittern beim Casting: Auswahl NICHT neu aufbauen, wenn sie schon
	// genau so ist.
	//
	// GEMESSEN: waehrend eines Casts traegt der SERVER den Maus-Ziel-Tag, der CLIENT nicht
	// ([RotDiag] MausTag=0 bei SRV Zweig=2). Beide drehen dann nach verschiedenen Regeln - Client
	// zum Fahigkeitsziel, Server zur Maus - und lagen konstant 66 bzw. 111 Grad auseinander.
	//
	// Die Asymmetrie entsteht hier: AUnitBase::SetDeselected() entfernt FMassRotateToMouseTag
	// NUR LOKAL (ohne Server-RPC, anders als Batch_RemoveRotateToMouseTag darunter). Der
	// Faehigkeits-Pfad ruft SetUnitSelected bei jeder Aktivierung erneut auf
	// (ExtendedControllerBase::ActivateAbilitiesByIndex, Rueckfall auf CameraUnitWithTag) - die
	// Einheit wird also ab- und sofort wieder angewaehlt, und dabei geht dem Client der Tag
	// verloren, waehrend der Server ihn behaelt.
	//
	// Ist die gewuenschte Auswahl bereits genau diese eine Einheit, gibt es nichts abzuwaehlen.
	// Das ist kein Sonderfall fuer Lux, sondern spart in jedem Spiel unnoetiges Umschalten.
	// ================================================================================================
	if (IsValid(Unit) && SelectedUnits.Num() == 1 && SelectedUnits[0] == Unit)
	{
		return;
	}

	if (ACustomControllerBase* PC = Cast<ACustomControllerBase>(GetOwningPlayerController()))
	{
		PC->Batch_RemoveRotateToMouseTag();
	}

	// Deselect and prune any invalid pointers first
	for (int32 i = SelectedUnits.Num() - 1; i >= 0; --i)
	{
		AUnitBase* Sel = SelectedUnits.IsValidIndex(i) ? SelectedUnits[i] : nullptr;
		if (IsValid(Sel))
		{
			Sel->SetDeselected();
		}
		else
		{
			SelectedUnits.RemoveAtSwap(i);
			SelectedUnitsSet.Remove(Sel);
		}
	}

	SelectedUnits.Empty();
	SelectedUnitsSet.Empty();

	// Add and select the new unit if valid
	if (IsValid(Unit))
	{
		SelectedUnits.Add(Unit);
		SelectedUnitsSet.Add(Unit);
		if (!bIsAi) Unit->SetSelected();
		SelectUnitsFromSameSquad(Unit);
	}
}

void AHUDBase::DeselectAllUnits()
{
	if (ACustomControllerBase* PC = Cast<ACustomControllerBase>(GetOwningPlayerController()))
	{
		PC->Batch_RemoveRotateToMouseTag();
	}

	if (CharacterIsUnSelectable)
	{
		for (int32 i = SelectedUnits.Num() - 1; i >= 0; --i)
		{
			AUnitBase* Sel = SelectedUnits.IsValidIndex(i) ? SelectedUnits[i] : nullptr;
			if (IsValid(Sel))
			{
				Sel->SetDeselected();
			}
			else
			{
				SelectedUnits.RemoveAtSwap(i);
				SelectedUnitsSet.Remove(Sel);
			}
		}

		SelectedUnits.Empty();
		SelectedUnitsSet.Empty();
	}
}

bool AHUDBase::IsActorInsideRec(FVector InPoint, FVector CuPoint, FVector ALocation)
{	
	if(InPoint.X < ALocation.X && ALocation.X < CuPoint.X && InPoint.Y < ALocation.Y && ALocation.Y < CuPoint.Y) return true;
	if(InPoint.X > ALocation.X && ALocation.X > CuPoint.X && InPoint.Y > ALocation.Y && ALocation.Y > CuPoint.Y) return true;
	if(InPoint.X < ALocation.X && ALocation.X < CuPoint.X && InPoint.Y > ALocation.Y && ALocation.Y > CuPoint.Y) return true;
	if(InPoint.X > ALocation.X && ALocation.X > CuPoint.X && InPoint.Y < ALocation.Y && ALocation.Y < CuPoint.Y) return true;

	return false;
}

void AHUDBase::DrawAllHealthBars()
{

	if (!bEnableHealthBars || !Canvas) return;

	APlayerController* PC = GetOwningPlayerController();
	if (!PC || !PC->PlayerCameraManager) return;

	UWorld* World = GetWorld();
	UMassEntitySubsystem* EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>();
	FMassEntityManager* EM = EntitySubsystem ? &EntitySubsystem->GetMutableEntityManager() : nullptr;

	// 1. Predictive LOD basierend auf dem letzten Frame
	float SegmentScale = 1.f;
	if (LastFrameVisibleCount >= 50) SegmentScale = 0.25f;
	else if (LastFrameVisibleCount >= 25) SegmentScale = 0.5f;

	// 2. Kamera-Daten cachen
	const FVector RightV = PC->PlayerCameraManager->GetCameraRotation().RotateVector(FVector::RightVector);
	const FVector UpV = PC->PlayerCameraManager->GetCameraRotation().RotateVector(FVector::UpVector);
	int32 ViewX = 0, ViewY = 0;
	PC->GetViewportSize(ViewX, ViewY);

	int32 CurrentVisibleCount = 0;

	auto DrawBarsForArray = [&](const TArray<AUnitBase*>& Units) {
		for (int32 i = Units.Num() - 1; i >= 0; --i)
		{
			AUnitBase* Unit = Units[i];
			if (!IsValid(Unit) || !Unit->Attributes || Unit->Attributes->GetHealth() <= 0.f) continue;

			const bool bIsSelected = SelectedUnitsSet.Contains(Unit);

			// Early viewport check as requested
			if (!Unit->IsOnViewport) continue;

			// Sichtbarkeits-Check (Nur Team oder sichtbare Gegner mit kleiner Hysterese)
			const float CurrentTime = GetWorld()->GetTimeSeconds();
			const bool bVisible = Unit->IsMyTeam || Unit->IsVisibleEnemy || (CurrentTime - Unit->LastVisibleTime < 0.2f);

			// Allow selected units, or OWN-TEAM units under "show all", to bypass the visibility gate.
			// The permanent show-all must NOT reveal fogged/hidden ENEMY bars, so it is restricted to
			// this player's own team (Unit->IsMyTeam is computed local-player-relative by the Mass
			// visibility processor); enemies still require bVisible (revealed) or bIsSelected.
			if (!bVisible && !bIsSelected && !(bShowAllHealthBarsPermanent && Unit->IsMyTeam)) continue;

			// Einstellungs-Auswahl (Vorläufige Bestimmung)
			bool bIsBuilding = !Unit->CanMove;
			bool bIsFlying = Unit->IsFlying;
			float FinalRadiusX = 60.f;
			float FinalRadiusY = 60.f;
			float FinalRadiusZ = 60.f;
			float LastGroundLocationZ = Unit->GetMassActorLocation().Z;

			// Direkter Komponenten-Zugriff für Größe
			if (UBoxComponent* BoxComp = Unit->BoxCollisionComponent)
			{
				const FVector Extent = BoxComp->GetUnscaledBoxExtent();
				FinalRadiusX = Extent.X;
				FinalRadiusY = Extent.Y;
				FinalRadiusZ = Extent.Z;
			}
			else if (ACharacter* Character = Cast<ACharacter>(Unit))
			{
				FinalRadiusX = FinalRadiusY = Character->GetCapsuleComponent()->GetScaledCapsuleRadius();
				FinalRadiusZ = Character->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
			}

			if (EM)
			{
				if (AMassUnitBase* MassUnit = Cast<AMassUnitBase>(Unit))
				{
					if (MassUnit->MassActorBindingComponent)
					{
						FMassEntityHandle Entity = MassUnit->MassActorBindingComponent->GetEntityHandle();
						if (EM->IsEntityValid(Entity))
						{
							if (DoesEntityHaveTag(*EM, Entity, FMassStateDeadTag::StaticStruct())) continue;

							if (const FMassAgentCharacteristicsFragment* Frag = EM->GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(Entity))
							{
								bIsFlying = Frag->bIsFlying;
								LastGroundLocationZ = Frag->LastGroundLocation;
								if (Frag->bUseBoxComponent)
								{
									FinalRadiusX = Frag->BoxExtent.X;
									FinalRadiusY = Frag->BoxExtent.Y;
									FinalRadiusZ = Frag->BoxExtent.Z;
								}
								else
								{
									FinalRadiusX = FinalRadiusY = Frag->CapsuleRadius;
									FinalRadiusZ = Frag->CapsuleHeight * 0.5f;
								}
							}
						}
					}
				}
			}

			// BAUSTELLEN: die Leiste aus dem GEBAEUDE-Grundriss, nicht aus der Drohne.
			//
			// FinalRadius* kommt oben aus dem Mass-Fragment, also aus der eigenen Kollision der
			// Bauhelfer-Einheit. Die ist klein, waehrend die Baustelle den Platz des kuenftigen
			// Gebaeudes einnimmt - der Halbkreis sass deshalb sichtbar zu eng.
			//
			// AConstructionUnit::SeedIndicatorFootprint legt den Grundriss des fertigen Gebaeudes
			// bereits ab (getaggte Box, sonst Gebaeudekapsel, sonst die WorkArea-Flaeche), bisher
			// nur fuer den Auswahl-Indikator. BoxExtent/CapsuleRadius im Fragment bleiben bewusst
			// unangetastet: daran haengen Angriffs- und Reparaturreichweite (GetCombinedRadii) und
			// die Hover-Abfrage, die die Kollision der Baustelle selbst brauchen. Hier geht es nur
			// um die gezeichnete Leiste.
			if (Unit->bIsConstructionUnit)
			{
				if (const AConstructionUnit* Site = Cast<AConstructionUnit>(Unit))
				{
					if (Site->bIndicatorFootprintUseBox
						&& Site->IndicatorFootprintBoxExtent.X > KINDA_SMALL_NUMBER
						&& Site->IndicatorFootprintBoxExtent.Y > KINDA_SMALL_NUMBER)
					{
						FinalRadiusX = Site->IndicatorFootprintBoxExtent.X;
						FinalRadiusY = Site->IndicatorFootprintBoxExtent.Y;
					}
					else if (Site->IndicatorFootprintCapsuleRadius > KINDA_SMALL_NUMBER)
					{
						FinalRadiusX = FinalRadiusY = Site->IndicatorFootprintCapsuleRadius;
					}
				}
			}

			FHealthBarSettings EffectiveSettings;
			if (Unit->bIsConstructionUnit) EffectiveSettings = ConstructionHealthBarSettings;
			else if (bIsBuilding) EffectiveSettings = BuildingHealthBarSettings;
			else if (bIsFlying) EffectiveSettings = FlyingHealthBarSettings;
			else EffectiveSettings = GroundHealthBarSettings;

			// Under permanent "show all", draw own-team units always AND currently-revealed enemies
			// (Unit->IsVisibleEnemy is a client-local, per-frame FOW signal). Gate 1 above already culled
			// fogged enemies, so adding IsVisibleEnemy here makes an out-of-FOW enemy show a permanent bar
			// and re-hide when it re-enters the fog — without needing a damage/level popup.
			if (!(bShowAllHealthBarsPermanent && (Unit->IsMyTeam || Unit->IsVisibleEnemy)) && !Unit->OpenHealthWidget && !Unit->bShowLevelOnly && !(EffectiveSettings.bShowHealthbarOnSelected && bIsSelected)) continue;

			// 3. Einzige Projektion für diesen Frame
			FVector2D ScreenPos;
			FVector BaseLoc = Unit->GetMassActorLocation();
			if (EffectiveSettings.Style == EHealthBarStyle::SemiCircle)
			{
				BaseLoc.Z = LastGroundLocationZ;
			}
			BaseLoc.Z += EffectiveSettings.HeightOffset;

			if (!PC->ProjectWorldLocationToScreen(BaseLoc, ScreenPos)) continue;
			
			// Screen-Culling
			if (ScreenPos.X < 0.f || ScreenPos.X > (float)ViewX || ScreenPos.Y < 0.f || ScreenPos.Y > (float)ViewY) continue;

			CurrentVisibleCount++;

			// LOD anwenden
			int32 BaseSegments = EffectiveSettings.Segments;
			if (EffectiveSettings.Style == EHealthBarStyle::SemiCircle && BaseSegments <= 0) BaseSegments = 32;
			if (BaseSegments > 0)
			{
				// Clamp the upper bound too: an unclamped (e.g. Blueprint-set) Segments would
				// otherwise drive billions of per-unit, per-frame Canvas->DrawItem calls.
				EffectiveSettings.Segments = FMath::Clamp(FMath::FloorToInt(BaseSegments * SegmentScale), 4, 256);
			}

			float MaxRadius = FMath::Max(FinalRadiusX, FinalRadiusY);

			if (EffectiveSettings.Style == EHealthBarStyle::SemiCircle)
			{
				// Kreis parallel zum Boden: Welt-Basisvektoren verwenden
				FVector BasisX = FVector(1, 0, 0);
				FVector BasisY = FVector(0, 1, 0);

				DrawSemiCircleHealthBar(Unit, BaseLoc, ScreenPos, FinalRadiusX, FinalRadiusY, bIsFlying, EffectiveSettings, BasisX, BasisY);
			}
			else if (EffectiveSettings.Style == EHealthBarStyle::Stacked)
			{
				DrawStackedHealthBar(Unit, BaseLoc, ScreenPos, MaxRadius, EffectiveSettings, RightV);
			}
			else if (EffectiveSettings.Style == EHealthBarStyle::SideBrackets)
			{
				DrawSideBracketsHealthBar(Unit, BaseLoc, ScreenPos, FinalRadiusZ, MaxRadius, EffectiveSettings, RightV, UpV);
			}
		}
	};

	DrawBarsForArray(FriendlyUnits);
	DrawBarsForArray(EnemyUnitBases);

	LastFrameVisibleCount = CurrentVisibleCount;
}

void AHUDBase::DrawStackedHealthBar(AUnitBase* Unit, const FVector& BaseLoc, const FVector2D& ScreenPos, float WorldRadius, const FHealthBarSettings& Settings, const FVector& RightV)
{
	ALevelUnit* LevelUnit = Cast<ALevelUnit>(Unit);
	const bool bIsSelected = SelectedUnitsSet.Contains(Unit);

	if (LevelUnit && LevelUnit->bShowLevelOnly && !bShowAllHealthBarsPermanent && !(Settings.bShowHealthbarOnSelected && bIsSelected))
	{
		DrawLevelText(Unit, ScreenPos, Settings);
		return;
	}

	UAttributeSetBase* Attr = Unit->Attributes;
	float Health = Attr->GetHealth();
	float MaxHealth = Attr->GetMaxHealth();
	float Shield = Attr->GetShield();
	float MaxShield = Attr->GetMaxShield();
	float Mana = Attr->GetMana();
	float MaxMana = Attr->GetMaxMana();

	if (MaxHealth <= 0.f) return;

	float HealthPct = FMath::Clamp(Health / MaxHealth, 0.f, 1.f);
	float ShieldPct = (MaxShield > 0.f) ? FMath::Clamp(Shield / MaxShield, 0.f, 1.f) : 0.f;
	float ManaPct = (MaxMana > 0.f) ? FMath::Clamp(Mana / MaxMana, 0.f, 1.f) : 0.f;

	HealthPct = GetHysteresisPct(HealthPct, Unit->DisplayedHealthPct, Settings);
	ShieldPct = (MaxShield > 0.f) ? GetHysteresisPct(ShieldPct, Unit->DisplayedShieldPct, Settings) : 0.f;
	ManaPct = (MaxMana > 0.f) ? GetHysteresisPct(ManaPct, Unit->DisplayedManaPct, Settings) : 0.f;

	APlayerController* PC = GetOwningPlayerController();
	float ProjectedSize = 60.f;
	if (PC)
	{
		FVector2D Edge;
		// BaseLoc bereits mit HeightOffset
		if (PC->ProjectWorldLocationToScreen(BaseLoc + RightV * WorldRadius, Edge))
		{
			ProjectedSize = (Edge - ScreenPos).Size() * 2.0f;
		}
	}

	ProjectedSize = FMath::Clamp(ProjectedSize * Settings.Scale, Settings.MinScreenSize, Settings.MaxScreenSize);

	float Thickness = Settings.Thickness * Settings.Scale;
	float Outline = Settings.bShowOutline ? (Settings.OutlineThickness * Settings.Scale) : 0.f;

	auto DrawSegmentedBar = [&](FVector2D InPos, float Pct, FColor Color)
	{
		if (Settings.bShowOutline)
		{
			FCanvasTileItem OutlineItem(InPos - FVector2D(Outline, Outline), FVector2D(ProjectedSize + Outline * 2.f, Thickness + Outline * 2.f), FLinearColor(Settings.OutlineColor));
			OutlineItem.BlendMode = SE_BLEND_Translucent;
			Canvas->DrawItem(OutlineItem);
		}

		// Hintergrund der Bar (deckt das massive Outline innen ab)
		FCanvasTileItem BackgroundItem(InPos, FVector2D(ProjectedSize, Thickness), FLinearColor(Settings.BackgroundColor));
		BackgroundItem.BlendMode = SE_BLEND_Translucent;
		Canvas->DrawItem(BackgroundItem);

		// Shared-material fill. Outline + BG above are kept; the Segments look is preserved by
		// routing each filled segment tile through the material (Segments==0 -> one continuous quad).
		if (Settings.Segments > 0)
		{
			float TotalSize = ProjectedSize;
			float SegSize = TotalSize / Settings.Segments;
			int32 FilledSegs = FMath::CeilToInt(Settings.Segments * Pct);
			float ScaledSpace = Settings.SegmentSpace * Settings.Scale;

			for (int32 i = 0; i < FilledSegs; i++)
			{
				// Beim letzten Segment der Bar keinen Abstand nach rechts lassen
				float CurrentGap = (i < Settings.Segments - 1) ? ScaledSpace : 0.f;
				FVector2D SegPos = InPos + FVector2D(i * SegSize, 0);
				FVector2D SegDim = FVector2D(FMath::Max(1.0f, SegSize - CurrentGap), Thickness);

				if (BarMaterial)
				{
					DrawMaterialBar(SegPos, SegDim, 1.0f, FLinearColor(Color), false);
				}
				else
				{
					FCanvasTileItem SegItem(SegPos, SegDim, FLinearColor(Color));
					SegItem.BlendMode = SE_BLEND_Translucent;
					Canvas->DrawItem(SegItem);
				}
			}
		}
		else if (BarMaterial)
		{
			DrawMaterialBar(InPos, FVector2D(ProjectedSize, Thickness), Pct, FLinearColor(Color), false);
		}
		else
		{
			FVector2D FillDim = FVector2D(ProjectedSize * Pct, Thickness);
			FCanvasTileItem FillItem(InPos, FillDim, FLinearColor(Color));
			FillItem.BlendMode = SE_BLEND_Translucent;
			Canvas->DrawItem(FillItem);
		}
	};

	// Klassisch Horizontal übereinander
	FVector2D Pos = ScreenPos;
	Pos.X -= ProjectedSize * 0.5f;
	Pos.Y -= 60.f;

	if (MaxShield > 0.f)
	{
		DrawSegmentedBar(Pos, ShieldPct, Settings.ShieldColor);
		Pos.Y += Thickness + (Settings.BarPadding * Settings.Scale) + (Outline * 2.f);
	}
	DrawSegmentedBar(Pos, HealthPct, Settings.HealthColor);

	if (MaxMana > 0.f && !Settings.bDisableManaBar)
	{
		Pos.Y += Thickness + (Settings.BarPadding * Settings.Scale) + (Outline * 2.f);
		DrawSegmentedBar(Pos, ManaPct, Settings.ManaColor);
	}

	if (LevelUnit)
	{
		FVector2D LevelPos = ScreenPos;
		LevelPos.X -= (60.f * Settings.Scale) * 0.5f;
		LevelPos.Y -= 65.f * Settings.Scale;
		DrawLevelText(Unit, LevelPos, Settings);
	}
}

void AHUDBase::DrawSemiCircleHealthBar(AUnitBase* Unit, const FVector& BaseLoc, const FVector2D& ScreenPos, float RadiusX, float RadiusY, bool bIsFlying, const FHealthBarSettings& Settings, const FVector& RightV, const FVector& UpV)
{
	ALevelUnit* LevelUnit = Cast<ALevelUnit>(Unit);
	const bool bIsSelected = SelectedUnitsSet.Contains(Unit);

	if (LevelUnit && LevelUnit->bShowLevelOnly && !bShowAllHealthBarsPermanent && !(Settings.bShowHealthbarOnSelected && bIsSelected))
	{
		DrawLevelText(Unit, ScreenPos, Settings);
		return;
	}

	APlayerController* PC = GetOwningPlayerController();
	if (!PC || !Canvas) return;

	UAttributeSetBase* Attr = Unit->Attributes;
	float HealthPct = FMath::Clamp(Attr->GetHealth() / Attr->GetMaxHealth(), 0.f, 1.f);
	float MaxShield = Attr->GetMaxShield();
	float ShieldPct = (MaxShield > 0.f) ? FMath::Clamp(Attr->GetShield() / MaxShield, 0.f, 1.f) : 0.f;
	float MaxMana = Attr->GetMaxMana();
	float ManaPct = (MaxMana > 0.f) ? FMath::Clamp(Attr->GetMana() / MaxMana, 0.f, 1.f) : 0.f;

	HealthPct = GetHysteresisPct(HealthPct, Unit->DisplayedHealthPct, Settings);
	ShieldPct = (MaxShield > 0.f) ? GetHysteresisPct(ShieldPct, Unit->DisplayedShieldPct, Settings) : 0.f;
	ManaPct = (MaxMana > 0.f) ? GetHysteresisPct(ManaPct, Unit->DisplayedManaPct, Settings) : 0.f;

	float BaseRadiusX = RadiusX * Settings.RadiusMultiplier;
	float BaseRadiusY = RadiusY * Settings.RadiusMultiplier;
	float Thickness = Settings.Thickness * Settings.Scale;
	float Outline = Settings.bShowOutline ? (Settings.OutlineThickness * Settings.Scale) : 0.f;
	
	FVector Loc = BaseLoc;
	FVector ZOff(0, 0, 10.f);

	FVector2D Right2D, Up2D;
	if (PC->ProjectWorldLocationToScreen(Loc + ZOff + RightV * BaseRadiusX, Right2D) &&
		PC->ProjectWorldLocationToScreen(Loc + ZOff + UpV * BaseRadiusY, Up2D))
	{
		FVector2D VecX_Base = (Right2D - ScreenPos) * Settings.Scale;
		FVector2D VecY_Base = (Up2D - ScreenPos) * Settings.Scale;

		// Size Culling / Clamping basierend auf der längeren Achse
		float MaxProjSize = FMath::Max(VecX_Base.Size(), VecY_Base.Size());
		if (MaxProjSize < 1.f) return;

		float ClampedSize = FMath::Clamp(MaxProjSize, Settings.MinScreenSize * 0.5f, Settings.MaxScreenSize * 0.5f);
		float SizeScale = ClampedSize / MaxProjSize;
		VecX_Base *= SizeScale;
		VecY_Base *= SizeScale;

		const float CamAngleRad = Settings.bFaceCamera ?
			FMath::Atan2(PC->PlayerCameraManager->GetCameraLocation().Y - Loc.Y, PC->PlayerCameraManager->GetCameraLocation().X - Loc.X) : 0.f;
		const float StartAngleRad = FMath::DegreesToRadians(Settings.RotationOffset) + (Settings.bFaceCamera ? (CamAngleRad - PI * 0.5f) : 0.f);

		auto DrawArc2D = [&](float RadiusMult, float Pct, FColor Color)
		{
			FVector2D EX = VecX_Base * RadiusMult;
			FVector2D EY = VecY_Base * RadiusMult;

			int32 Segments = Settings.Segments > 0 ? Settings.Segments : 32;
			const float TotalAngle = PI;
			const float SegAngle = TotalAngle / (float)Segments;
			
			// Gap-Berechnung basierend auf Screen-Space Radius (grob gemittelt)
			float AvgRadius = (EX.Size() + EY.Size()) * 0.5f;
			float ScaledGapSpace = Settings.SegmentSpace * Settings.Scale * 2.0f;
			float GapAngle = (AvgRadius > 0.f) ? (ScaledGapSpace / AvgRadius) : 0.f;
			GapAngle = FMath::Clamp(GapAngle, 0.035f, SegAngle * 0.4f);
			const float DrawAngle = SegAngle - GapAngle;

			// Hintergrund-Bogen (und Outline)
			for (int32 s = 0; s < Segments; ++s)
			{
				const float A0 = StartAngleRad + s * SegAngle;
				const float CurrentAngle = (s < Segments - 1) ? DrawAngle : SegAngle;
				const float A1 = A0 + CurrentAngle;
				const FVector2D P0 = ScreenPos + EX * FMath::Cos(A0) + EY * FMath::Sin(A0);
				const FVector2D P1 = ScreenPos + EX * FMath::Cos(A1) + EY * FMath::Sin(A1);

				if (Settings.bShowOutline)
				{
					FCanvasLineItem OutlineItem(P0, P1);
					OutlineItem.LineThickness = Thickness + Outline * 2.f;
					OutlineItem.SetColor(FLinearColor(Settings.OutlineColor));
					Canvas->DrawItem(OutlineItem);
				}

				FCanvasLineItem BackgroundItem(P0, P1);
				BackgroundItem.LineThickness = Thickness;
				BackgroundItem.SetColor(FLinearColor(Settings.BackgroundColor));
				Canvas->DrawItem(BackgroundItem);
			}

			// Gefüllte Segmente
			int32 FilledSegs = FMath::CeilToInt(Segments * Pct);
			const bool bArcMaterial = (BarMaterial != nullptr);
			TArray<FCanvasUVTri> ArcTris;
			const float ArcHalfThick = Thickness * 0.5f;
			for (int32 s = 0; s < FilledSegs; ++s)
			{
				const float A0 = StartAngleRad + s * SegAngle;
				const float CurrentAngle = (s < Segments - 1) ? DrawAngle : SegAngle;
				const float A1 = A0 + CurrentAngle;
				const FVector2D P0 = ScreenPos + EX * FMath::Cos(A0) + EY * FMath::Sin(A0);
				const FVector2D P1 = ScreenPos + EX * FMath::Cos(A1) + EY * FMath::Sin(A1);

				if (bArcMaterial)
				{
					const float U0 = (Segments > 0) ? (float)s / (float)Segments : 0.f;
					const float U1 = (Segments > 0) ? (float)(s + 1) / (float)Segments : 1.f;
					AppendBandQuad(ArcTris, P0, P1, 1.f, 1.f, U0, U1, ArcHalfThick, FLinearColor(Color));
				}
				else
				{
					FCanvasLineItem LineItem(P0, P1);
					LineItem.LineThickness = Thickness;
					LineItem.SetColor(FLinearColor(Color));
					Canvas->DrawItem(LineItem);
				}
			}
			if (bArcMaterial && ArcTris.Num() > 0)
			{
				FCanvasTriangleItem ArcItem(ArcTris, (const FTexture*)nullptr);
				ArcItem.MaterialRenderProxy = BarMaterial->GetRenderProxy();
				ArcItem.BlendMode = SE_BLEND_Translucent;
				Canvas->DrawItem(ArcItem);
			}
		};

		if (MaxMana > 0.f && !Settings.bDisableManaBar)
		{
			float AvgRadius = (VecX_Base.Size() + VecY_Base.Size()) * 0.5f;
			float ManaRadiusOffset = Thickness + (Settings.BarPadding * Settings.Scale) + (Outline * 2.f);
			float ManaMult = (AvgRadius > 0.f) ? (AvgRadius - ManaRadiusOffset) / AvgRadius : 0.9f;
			DrawArc2D(ManaMult, ManaPct, Settings.ManaColor);
		}

		DrawArc2D(1.0f, HealthPct, Settings.HealthColor);
		if (MaxShield > 0.f)
		{
			// Für den Shield-Bogen berechnen wir den Radius-Multiplikator basierend auf der Screen-Dicke
			float AvgRadius = (VecX_Base.Size() + VecY_Base.Size()) * 0.5f;
			float ShieldRadiusOffset = Thickness + (Settings.BarPadding * Settings.Scale) + (Outline * 2.f);
			float ShieldMult = (AvgRadius > 0.f) ? (AvgRadius + ShieldRadiusOffset) / AvgRadius : 1.1f;
			
			DrawArc2D(ShieldMult, ShieldPct, Settings.ShieldColor);
		}

		if (LevelUnit)
		{
			DrawLevelText(Unit, ScreenPos, Settings);
		}
	}
}

void AHUDBase::DrawSideBracketsHealthBar(AUnitBase* Unit, const FVector& BaseLoc, const FVector2D& ScreenPos, float WorldRadius, float WorldWidthRadius, const FHealthBarSettings& Settings, const FVector& RightV, const FVector& UpV)
{
	ALevelUnit* LevelUnit = Cast<ALevelUnit>(Unit);
	const bool bIsSelected = SelectedUnitsSet.Contains(Unit);

	if (LevelUnit && LevelUnit->bShowLevelOnly && !bShowAllHealthBarsPermanent && !(Settings.bShowHealthbarOnSelected && bIsSelected))
	{
		DrawLevelText(Unit, ScreenPos, Settings);
		return;
	}

	UAttributeSetBase* Attr = Unit->Attributes;
	float HealthPct = FMath::Clamp(Attr->GetHealth() / Attr->GetMaxHealth(), 0.f, 1.f);
	float MaxShield = Attr->GetMaxShield();
	float ShieldPct = (MaxShield > 0.f) ? FMath::Clamp(Attr->GetShield() / MaxShield, 0.f, 1.f) : 0.f;
	float MaxMana = Attr->GetMaxMana();
	float ManaPct = (MaxMana > 0.f) ? FMath::Clamp(Attr->GetMana() / MaxMana, 0.f, 1.f) : 0.f;

	HealthPct = GetHysteresisPct(HealthPct, Unit->DisplayedHealthPct, Settings);
	ShieldPct = (MaxShield > 0.f) ? GetHysteresisPct(ShieldPct, Unit->DisplayedShieldPct, Settings) : 0.f;
	ManaPct = (MaxMana > 0.f) ? GetHysteresisPct(ManaPct, Unit->DisplayedManaPct, Settings) : 0.f;

	APlayerController* PC = GetOwningPlayerController();
	float WorldWidth = 40.f;
	float ProjectedHeight = 60.f;

	if (PC)
	{
		FVector2D EdgeWidth, EdgeHeight;
		FVector Loc = BaseLoc;
		
		if (PC->ProjectWorldLocationToScreen(Loc + RightV * WorldWidthRadius, EdgeWidth))
		{
			WorldWidth = (EdgeWidth - ScreenPos).Size() * Settings.Scale;
		}

		if (PC->ProjectWorldLocationToScreen(Loc + UpV * WorldRadius, EdgeHeight))
		{
			ProjectedHeight = (EdgeHeight - ScreenPos).Size() * 2.0f * Settings.Scale;
		}
	}

	ProjectedHeight = FMath::Clamp(ProjectedHeight, Settings.MinScreenSize, Settings.MaxScreenSize);
	WorldWidth = FMath::Max(WorldWidth, Settings.MinScreenSize * 0.5f);

	float BracketHeight = ProjectedHeight;
	float OffsetX = WorldWidth + (Settings.BarPadding * Settings.Scale);
	float Thickness = Settings.Thickness * Settings.Scale;
	float Outline = Settings.bShowOutline ? (Settings.OutlineThickness * Settings.Scale) : 0.f;

	auto DrawSegmentedBracket = [&](FVector2D Top, float Pct, FColor Color)
	{
		if (Settings.bShowOutline)
		{
			FCanvasTileItem OutlineItem(Top - FVector2D(Outline, Outline), FVector2D(Thickness + Outline * 2.f, BracketHeight + Outline * 2.f), FLinearColor(Settings.OutlineColor));
			OutlineItem.BlendMode = SE_BLEND_Translucent;
			Canvas->DrawItem(OutlineItem);
		}

		// Hintergrund
		FCanvasTileItem BackgroundItem(Top, FVector2D(Thickness, BracketHeight), FLinearColor(Settings.BackgroundColor));
		BackgroundItem.BlendMode = SE_BLEND_Translucent;
		Canvas->DrawItem(BackgroundItem);

		// Shared-material fill (vertical). Outline + BG above are kept; Segments look preserved.
		if (Settings.Segments > 0)
		{
			float SegHeight = BracketHeight / Settings.Segments;
			int32 FilledSegs = FMath::CeilToInt(Settings.Segments * Pct);
			float ScaledSpace = Settings.SegmentSpace * Settings.Scale;

			for (int32 i = 0; i < FilledSegs; i++)
			{
				// Beim untersten Segment (i=0) keinen Abstand nach unten lassen
				float CurrentGap = (i == 0) ? 0.f : ScaledSpace;
				FVector2D SegPos = Top + FVector2D(0, BracketHeight - (i + 1) * SegHeight);
				FVector2D SegDim = FVector2D(Thickness, FMath::Max(1.0f, SegHeight - CurrentGap));

				if (BarMaterial)
				{
					DrawMaterialBar(SegPos, SegDim, 1.0f, FLinearColor(Color), true);
				}
				else
				{
					FCanvasTileItem SegItem(SegPos, SegDim, FLinearColor(Color));
					SegItem.BlendMode = SE_BLEND_Translucent;
					Canvas->DrawItem(SegItem);
				}
			}
		}
		else if (BarMaterial)
		{
			DrawMaterialBar(Top, FVector2D(Thickness, BracketHeight), Pct, FLinearColor(Color), true);
		}
		else
		{
			// Fill von unten (Hintergrund wurde bereits gezeichnet)
			float FillHeight = BracketHeight * Pct;
			FCanvasTileItem FillItem(Top + FVector2D(0, BracketHeight - FillHeight), FVector2D(Thickness, FillHeight), FLinearColor(Color));
			FillItem.BlendMode = SE_BLEND_Translucent;
			Canvas->DrawItem(FillItem);
		}
	};

	// Links: Health [
	FVector2D L_Top(ScreenPos.X - OffsetX, ScreenPos.Y - BracketHeight * 0.5f);
	DrawSegmentedBracket(L_Top, HealthPct, Settings.HealthColor);

	// Rechts: Shield ]
	if (MaxShield > 0.f)
	{
		FVector2D R_Top(ScreenPos.X + OffsetX, ScreenPos.Y - BracketHeight * 0.5f);
		DrawSegmentedBracket(R_Top, ShieldPct, Settings.ShieldColor);
		
		if (MaxMana > 0.f && !Settings.bDisableManaBar)
		{
			float ManaOffsetX = OffsetX + Thickness + (Settings.BarPadding * Settings.Scale) + (Outline * 2.f);
			FVector2D R_ManaTop(ScreenPos.X + ManaOffsetX, ScreenPos.Y - BracketHeight * 0.5f);
			DrawSegmentedBracket(R_ManaTop, ManaPct, Settings.ManaColor);
		}
	}
	else if (MaxMana > 0.f && !Settings.bDisableManaBar)
	{
		FVector2D R_Top(ScreenPos.X + OffsetX, ScreenPos.Y - BracketHeight * 0.5f);
		DrawSegmentedBracket(R_Top, ManaPct, Settings.ManaColor);
	}

	if (LevelUnit)
	{
		DrawLevelText(Unit, ScreenPos + FVector2D(0, BracketHeight * 0.5f + 10.f * Settings.Scale), Settings);
	}
}

void AHUDBase::DrawLevelText(AUnitBase* Unit, const FVector2D& ScreenPos, const FHealthBarSettings& Settings)
{
	if (!Settings.bShowLevel || !LevelFont || !Unit) return;

	ALevelUnit* LevelUnit = Cast<ALevelUnit>(Unit);
	if (!LevelUnit) return;

	FString LevelStr = LevelUnit->CachedLevelString;
	if (LevelStr.IsEmpty())
	{
		LevelStr = FString::FromInt(LevelUnit->LevelData.CharacterLevel);
	}

	float FontScale = Settings.Scale * Settings.LevelTextScale;
	FVector2D FinalPos = ScreenPos + (Settings.LevelOffset * Settings.Scale);

	FCanvasTextItem TextItem(FinalPos, FText::FromString(LevelStr), LevelFont, Settings.LevelColor);
	TextItem.Scale = FVector2D(FontScale, FontScale);
	TextItem.bOutlined = true;
	TextItem.OutlineColor = FLinearColor::Black;
	TextItem.BlendMode = SE_BLEND_Translucent;

	Canvas->DrawItem(TextItem);
}

void AHUDBase::DrawAllResourceCounts()
{

	if (!bShowResourceWorkerCounts || !Canvas || !LevelFont) return;

	APlayerController* PC = GetOwningPlayerController();
	UWorld* World = GetWorld();
	if (!PC || !World) return;

	const FLinearColor Color(ResourceCountColor);
	const float FontScale = FMath::Max(0.1f, ResourceCountTextScale);

	// The counts are drawn straight onto the canvas, so nothing in the world hides them - they used
	// to report how busy an enemy's resource nodes were straight through the fog. Resolved once per
	// draw; IsWorldPositionRevealed answers "visible" when there is no mask, so a level without fog
	// keeps showing everything.
	AFogActor* Fog = nullptr;
	for (TActorIterator<AFogActor> FogIt(World); FogIt; ++FogIt)
	{
		Fog = *FogIt;
		if (const AControllerBase* LocalPC = Cast<AControllerBase>(PC))
		{
			if (Fog->TeamId == LocalPC->SelectableTeamId) break;
		}
	}

	for (TActorIterator<AWorkArea> It(World); It; ++It)
	{
		AWorkArea* Area = *It;
		if (!IsValid(Area)) continue;

		// Only resource nodes (Primary..Legendary).
		const WorkAreaData::WorkAreaType T = Area->Type;
		const bool bIsResource = (T == WorkAreaData::Primary || T == WorkAreaData::Secondary ||
			T == WorkAreaData::Tertiary || T == WorkAreaData::Rare || T == WorkAreaData::Epic ||
			T == WorkAreaData::Legendary);
		if (!bIsResource) continue;

		const int32 Max = Area->MaxWorkerCount;
		if (Max <= 0) continue; // unlimited / disabled -> draw nothing
		const int32 Shown = FMath::Clamp(Area->CurrentWorkers, 0, Max);
		if (Shown <= 0) continue; // "0/Max" -> draw nothing

		if (Fog && !Fog->IsWorldPositionRevealed(Area->GetActorLocation())) continue;

		FVector2D ScreenPos;
		const FVector WorldPos = Area->GetActorLocation() + FVector(0.f, 0.f, ResourceCountHeightOffset);
		if (!PC->ProjectWorldLocationToScreen(WorldPos, ScreenPos)) continue;

		const FString CountStr = FString::Printf(TEXT("%d/%d"), Shown, Max);
		FCanvasTextItem TextItem(ScreenPos, FText::FromString(CountStr), LevelFont, Color);
		TextItem.Scale = FVector2D(FontScale, FontScale);
		TextItem.bOutlined = true;
		TextItem.OutlineColor = FLinearColor::Black;
		TextItem.BlendMode = SE_BLEND_Translucent;
		TextItem.Position.X -= 10.f * FontScale; // rough horizontal centering over the node
		Canvas->DrawItem(TextItem);
	}
}

void AHUDBase::DrawLogisticsAmounts()
{
	if ((!bShowLogisticsStorage && !bShowLogisticsCargo) || !Canvas || !LevelFont) return;

	APlayerController* PC = GetOwningPlayerController();
	UWorld* World = GetWorld();
	const AControllerBase* LocalPC = Cast<AControllerBase>(PC);
	if (!PC || !World || !LocalPC) return;

	const int32 LocalTeam = LocalPC->SelectableTeamId;
	const float FontScale = FMath::Clamp(LogisticsTextScale, 0.1f, 10.f);

	auto DrawText = [&](const FVector& WorldPos, const FString& Text, const FColor& Color, float PixelOffsetY = 0.f)
	{
		FVector2D ScreenPos;
		if (!PC->ProjectWorldLocationToScreen(WorldPos, ScreenPos)) return;
		ScreenPos.Y += PixelOffsetY;

		FCanvasTextItem TextItem(ScreenPos, FText::FromString(Text), LevelFont, FLinearColor(Color));
		TextItem.Scale = FVector2D(FontScale, FontScale);
		TextItem.bOutlined = true;
		TextItem.OutlineColor = FLinearColor::Black;
		TextItem.BlendMode = SE_BLEND_Translucent;
		TextItem.Position.X -= 4.f * Text.Len() * FontScale; // rough horizontal centering
		Canvas->DrawItem(TextItem);
	};

	auto TypeColor = [this](EResourceType Type) -> FColor
	{
		const FColor* Found = LogisticsCargoResourceColors.Find(Type);
		return Found ? *Found : LogisticsCargoColor;
	};

	// Simplified resource icons drawn with canvas triangles (no texture assets):
	// Primary = green disc, Secondary = blue crystal, Tertiary = red gas cloud.
	auto DrawDisc = [this](const FVector2D& Center, float Radius, const FLinearColor& Color)
	{
		constexpr int32 Segments = 14;
		for (int32 Seg = 0; Seg < Segments; ++Seg)
		{
			const float A0 = 2.f * PI * Seg / Segments;
			const float A1 = 2.f * PI * (Seg + 1) / Segments;
			FCanvasTriangleItem Tri(Center, Center + FVector2D(FMath::Cos(A0), FMath::Sin(A0)) * Radius,
				Center + FVector2D(FMath::Cos(A1), FMath::Sin(A1)) * Radius, GWhiteTexture);
			Tri.SetColor(Color);
			Tri.BlendMode = SE_BLEND_Translucent;
			Canvas->DrawItem(Tri);
		}
	};
	auto DrawTri = [this](const FVector2D& A, const FVector2D& B, const FVector2D& C, const FLinearColor& Color)
	{
		FCanvasTriangleItem Tri(A, B, C, GWhiteTexture);
		Tri.SetColor(Color);
		Tri.BlendMode = SE_BLEND_Translucent;
		Canvas->DrawItem(Tri);
	};
	auto DrawResourceIcon = [&](const FVector2D& C, float R, EResourceType Type)
	{
		const FLinearColor Col(TypeColor(Type));
		const FLinearColor Dark(0.f, 0.f, 0.f, 1.f);
		switch (Type)
		{
		case EResourceType::Primary:
			DrawDisc(C, R * 1.25f, Dark);
			DrawDisc(C, R, Col);
			break;
		case EResourceType::Secondary:
		{
			const FVector2D Top = C + FVector2D(0.f, -R * 1.3f), Right = C + FVector2D(R * 0.85f, 0.f),
				Bottom = C + FVector2D(0.f, R * 1.3f), Left = C + FVector2D(-R * 0.85f, 0.f);
			const float O = 1.25f;
			DrawTri(C + (Top - C) * O, C + (Right - C) * O, C + (Left - C) * O, Dark);
			DrawTri(C + (Bottom - C) * O, C + (Right - C) * O, C + (Left - C) * O, Dark);
			DrawTri(Top, Right, Left, Col * 1.35f);
			DrawTri(Bottom, Right, Left, Col * 0.7f);
			break;
		}
		case EResourceType::Tertiary:
		{
			const FVector2D P0 = C + FVector2D(-R * 0.55f, R * 0.3f), P1 = C + FVector2D(R * 0.55f, R * 0.3f), P2 = C + FVector2D(0.f, -R * 0.35f);
			DrawDisc(P0, R * 0.75f, Dark); DrawDisc(P1, R * 0.75f, Dark); DrawDisc(P2, R * 0.85f, Dark);
			DrawDisc(P0, R * 0.6f, Col); DrawDisc(P1, R * 0.6f, Col); DrawDisc(P2, R * 0.7f, Col * 1.25f);
			break;
		}
		default:
			DrawDisc(C, R * 1.25f, Dark);
			DrawDisc(C, R, Col);
			break;
		}
	};
	// "<Prefix> [icon] <Text>" centred on the projected anchor, one line (same 8 px / char estimate as DrawText).
	auto DrawIconText = [&](const FVector& WorldPos, EResourceType Type, const FString& Text, const FColor& Color, float PixelOffsetY, const FString& Prefix)
	{
		FVector2D ScreenPos;
		if (!PC->ProjectWorldLocationToScreen(WorldPos, ScreenPos)) return;
		ScreenPos.Y += PixelOffsetY;

		const float CharW = 8.f * FontScale;
		const float Radius = 6.f * FontScale;
		const float Gap = 4.f * FontScale;
		const float PrefixW = Prefix.IsEmpty() ? 0.f : CharW * Prefix.Len() + Gap;
		const float Total = PrefixW + 2.f * Radius + Gap + CharW * Text.Len();
		float X = ScreenPos.X - Total * 0.5f;
		const float LineMidY = ScreenPos.Y + 7.f * FontScale;

		if (!Prefix.IsEmpty())
		{
			FCanvasTextItem PrefixItem(FVector2D(X, ScreenPos.Y), FText::FromString(Prefix), LevelFont, FLinearColor(Color));
			PrefixItem.Scale = FVector2D(FontScale, FontScale);
			PrefixItem.bOutlined = true;
			PrefixItem.OutlineColor = FLinearColor::Black;
			PrefixItem.BlendMode = SE_BLEND_Translucent;
			Canvas->DrawItem(PrefixItem);
			X += PrefixW;
		}
		DrawResourceIcon(FVector2D(X + Radius, LineMidY), Radius, Type);
		X += 2.f * Radius + Gap;
		FCanvasTextItem TextItem(FVector2D(X, ScreenPos.Y), FText::FromString(Text), LevelFont, FLinearColor(Color));
		TextItem.Scale = FVector2D(FontScale, FontScale);
		TextItem.bOutlined = true;
		TextItem.OutlineColor = FLinearColor::Black;
		TextItem.BlendMode = SE_BLEND_Translucent;
		Canvas->DrawItem(TextItem);
	};

	if (bShowLogisticsStorage)
	{
		for (TActorIterator<ABuildingBase> It(World); It; ++It)
		{
			const ABuildingBase* Base = *It;
			if (!IsValid(Base) || !Base->StoresLocally() || Base->TeamId != LocalTeam) continue;
			if (Base->GetUnitState() == UnitData::Dead) continue;

			const FVector Anchor = Base->TimerWidgetComp
				? Base->TimerWidgetComp->GetComponentLocation()
				: Base->GetActorLocation() + FVector(0.f, 0.f, LogisticsStorageHeightOffset);
			const float AnchorOffset = Base->TimerWidgetComp ? LogisticsStorageTimerPixelOffset * FontScale : 0.f;

			// Converter: input on the upper line, output below, each in its resource colour.
			if (Base->IsConverter())
			{
				const float Spacing = LogisticsConverterLineSpacing * FontScale;
				if (!Base->bHasConversion)
				{
					DrawText(Anchor, TEXT("No conversion"), LogisticsStorageColor, AnchorOffset - Spacing);
				}
				else
				{
					DrawIconText(Anchor, Base->ConversionInput, FString::Printf(TEXT("%d/%d"),
						FMath::FloorToInt(Base->ConversionInputStock), FMath::FloorToInt(Base->ConversionInputCapacity)),
						TypeColor(Base->ConversionInput), AnchorOffset - Spacing, FString());
				}
				const int32 Out = FMath::FloorToInt(Base->GetStoredResourceTotal());
				const FColor OutColor = Base->IsStorageFull() ? LogisticsStorageFullColor
					: (Base->bHasConversion ? TypeColor(Base->ConversionOutput) : LogisticsStorageColor);
				if (Base->bHasConversion)
				{
					DrawIconText(Anchor, Base->ConversionOutput, Base->StorageCapacity > 0.f
						? FString::Printf(TEXT("%d/%d"), Out, FMath::FloorToInt(Base->StorageCapacity))
						: FString::Printf(TEXT("%d"), Out), OutColor, AnchorOffset, TEXT("->"));
				}
				else
				{
					DrawText(Anchor, Base->StorageCapacity > 0.f
						? FString::Printf(TEXT("-> %d/%d"), Out, FMath::FloorToInt(Base->StorageCapacity))
						: FString::Printf(TEXT("-> %d"), Out), OutColor, AnchorOffset);
				}
				continue;
			}

			const int32 Stored = FMath::FloorToInt(Base->GetStoredResourceTotal());
			const FString Text = Base->StorageCapacity > 0.f
				? FString::Printf(TEXT("%d/%d"), Stored, FMath::FloorToInt(Base->StorageCapacity))
				: FString::Printf(TEXT("%d"), Stored);
			const FColor Color = Base->IsStorageFull() ? LogisticsStorageFullColor : LogisticsStorageColor;
			if (Base->TimerWidgetComp)
			{
				DrawText(Base->TimerWidgetComp->GetComponentLocation(), Text, Color, LogisticsStorageTimerPixelOffset * FontScale);
			}
			else
			{
				DrawText(Base->GetActorLocation() + FVector(0.f, 0.f, LogisticsStorageHeightOffset), Text, Color);
			}
		}
	}

	if (bShowLogisticsCargo)
	{
		for (TActorIterator<AUnitBase> It(World); It; ++It)
		{
			const AUnitBase* Unit = *It;
			if (!IsValid(Unit) || !Unit->IsLogisticsUnit() || Unit->TeamId != LocalTeam) continue;
			if (Unit->IsInsideTransport || Unit->GetUnitState() == UnitData::Dead) continue;

			const int32 Cargo = FMath::FloorToInt(Unit->GetLogisticsCargoTotal());
			if (Cargo <= 0) continue;

			// Colour of the resource type that makes up most of the load.
			int32 MainType = INDEX_NONE;
			for (int32 TypeIndex = 0; TypeIndex < Unit->LogisticsCargo.Num(); ++TypeIndex)
			{
				if (Unit->LogisticsCargo[TypeIndex] > 0.f
					&& (MainType == INDEX_NONE || Unit->LogisticsCargo[TypeIndex] > Unit->LogisticsCargo[MainType]))
				{
					MainType = TypeIndex;
				}
			}
			const FColor* MainTypeColor = MainType != INDEX_NONE
				? LogisticsCargoResourceColors.Find(static_cast<EResourceType>(MainType))
				: nullptr;

			// "<-" while carrying supply back that a Converter no longer wants.
			const bool bReturning = Unit->LogisticsJobState == ELogisticsJobState::Returning;
			DrawText(Unit->GetMassActorLocation() + FVector(0.f, 0.f, LogisticsCargoHeightOffset),
				FString::Printf(TEXT("%s%d/%d"), bReturning ? TEXT("<- ") : TEXT(""), Cargo, FMath::FloorToInt(Unit->LogisticsCapacity)),
				MainTypeColor ? *MainTypeColor : LogisticsCargoColor);
		}
	}

}

void AHUDBase::DrawAutoSummonCounts()
{
	if (!bShowAutoSummonCounts || !Canvas || !LevelFont) return;

	APlayerController* PC = GetOwningPlayerController();
	UWorld* World = GetWorld();
	const AControllerBase* LocalPC = Cast<AControllerBase>(PC);
	if (!PC || !World || !LocalPC) return;

	const int32 LocalTeam = LocalPC->SelectableTeamId;
	const float FontScale = FMath::Clamp(LogisticsTextScale, 0.1f, 10.f);
	const float Spacing = LogisticsConverterLineSpacing * FontScale;

	for (TActorIterator<AUnitBase> It(World); It; ++It)
	{
		const AUnitBase* Unit = *It;
		if (!IsValid(Unit) || Unit->AutoSummonMax <= 0 || Unit->TeamId != LocalTeam) continue;
		if (Unit->GetUnitState() == UnitData::Dead || Unit->IsInsideTransport) continue;

		// Same anchor as the store amount, one line above it (two above a Converter's pair).
		const ABuildingBase* Base = Cast<ABuildingBase>(Unit);
		const int32 LinesBelow = (bShowLogisticsStorage && Base && Base->StoresLocally()) ? (Base->IsConverter() ? 2 : 1) : 0;
		const FVector Anchor = Unit->TimerWidgetComp
			? Unit->TimerWidgetComp->GetComponentLocation()
			: Unit->GetActorLocation() + FVector(0.f, 0.f, LogisticsStorageHeightOffset);
		const float OffsetY = (Unit->TimerWidgetComp ? LogisticsStorageTimerPixelOffset * FontScale : 0.f) - Spacing * LinesBelow;

		FVector2D ScreenPos;
		if (!PC->ProjectWorldLocationToScreen(Anchor, ScreenPos)) continue;
		ScreenPos.Y += OffsetY;

		const bool bOn = Unit->bAutoSummonEnabled;
		const FLinearColor Color(bOn ? (Unit->bAutoSummonIsLogistics ? AutoSummonLogisticsColor : AutoSummonWorkerColor) : AutoSummonOffColor);
		const FString Text = FString::Printf(TEXT("%d/%d"), Unit->AutoSummonAlive, Unit->AutoSummonMax);
		const float IconSize = AutoSummonIconSize * FontScale;
		const float Gap = 3.f * FontScale;
		const float TextW = 8.f * FontScale * Text.Len();
		float X = ScreenPos.X - (IconSize + Gap + TextW) * 0.5f;
		const float LineMidY = ScreenPos.Y + 7.f * FontScale;

		if (Unit->AutoSummonIcon)
		{
			const FVector2D IconPos(X, LineMidY - IconSize * 0.5f);
			FCanvasTileItem Frame(IconPos - FVector2D(1.f, 1.f), GWhiteTexture, FVector2D(IconSize + 2.f, IconSize + 2.f), Color);
			Frame.BlendMode = SE_BLEND_Translucent;
			Canvas->DrawItem(Frame);
			FCanvasTileItem Icon(IconPos, Unit->AutoSummonIcon->GetResource(), FVector2D(IconSize, IconSize), bOn ? FLinearColor::White : FLinearColor(0.35f, 0.35f, 0.35f, 1.f));
			Icon.BlendMode = SE_BLEND_Translucent;
			Canvas->DrawItem(Icon);
			if (!bOn)
			{
				// Switched off: a red slash over the icon.
				FCanvasLineItem Slash(IconPos + FVector2D(1.f, IconSize - 1.f), IconPos + FVector2D(IconSize - 1.f, 1.f));
				Slash.SetColor(FLinearColor(1.f, 0.15f, 0.1f, 1.f));
				Slash.LineThickness = 2.f * FontScale;
				Canvas->DrawItem(Slash);
			}
			X += IconSize + Gap;
		}

		FCanvasTextItem TextItem(FVector2D(X, ScreenPos.Y), FText::FromString(Text), LevelFont, Color);
		TextItem.Scale = FVector2D(FontScale, FontScale);
		TextItem.bOutlined = true;
		TextItem.OutlineColor = FLinearColor::Black;
		TextItem.BlendMode = SE_BLEND_Translucent;
		Canvas->DrawItem(TextItem);
	}
}

float AHUDBase::GetHysteresisPct(float ActualPct, float& DisplayedPct, const FHealthBarSettings& Settings)
{
	if (DisplayedPct < 0.f)
	{
		DisplayedPct = ActualPct;
		return ActualPct;
	}

	if (ActualPct < DisplayedPct)
	{
		// Sinkt sofort
		DisplayedPct = ActualPct;
	}
	else if (ActualPct > DisplayedPct)
	{
		if (Settings.Segments > 0)
		{
			float OneSegmentPct = 1.0f / (float)Settings.Segments;
			float Threshold = OneSegmentPct * Settings.SegmentRefillThreshold;

			// Nächstes Segment Grenze
			float NextSegmentThreshold = FMath::CeilToFloat(DisplayedPct * (float)Settings.Segments) / (float)Settings.Segments;

			if (FMath::IsNearlyEqual(DisplayedPct, NextSegmentThreshold, 0.0001f))
			{
				NextSegmentThreshold += OneSegmentPct;
			}

			if (ActualPct >= NextSegmentThreshold + Threshold || ActualPct >= 1.0f)
			{
				DisplayedPct = ActualPct;
			}
		}
		else
		{
			// Kontinuierlich
			if (ActualPct >= DisplayedPct + 0.01f || ActualPct >= 1.0f)
			{
				DisplayedPct = ActualPct;
			}
		}
	}

	return DisplayedPct;
}

void AHUDBase::DrawDamageNumbers()
{
	UWorld* World = GetWorld();
	if (!World || !Canvas)
	{
		return;
	}

	UDamageNumberSubsystem* Numbers = World->GetSubsystem<UDamageNumberSubsystem>();
	if (!Numbers)
	{
		return;
	}

	// Dieselbe Notbremse wie vorher im Widget: ab MaxUnitCount Einheiten werden die Zahlen
	// weggelassen, statt die Bildrate zu opfern.
	if (const ARTSGameModeBase* RTSGameMode = Cast<ARTSGameModeBase>(World->GetAuthGameMode()))
	{
		if (RTSGameMode->AllUnits.Num() > DamageNumberMaxUnitCount)
		{
			return;
		}
	}

	APlayerController* PC = GetOwningPlayerController();
	if (!PC)
	{
		return;
	}

	// Die Kurven sind ABSICHTLICH Zeile fuer Zeile aus UDamageIndicator uebernommen - Groesse,
	// Farbe und Deckkraft muessen sich nicht aendern, nur der Weg dorthin.
	const float MinDamage = 1.f;
	const float MaxDamage = 100.f;
	const float MinTextSize = 24.f;
	const float MaxTextSize = 50.f;

	UFont* Font = DamageNumberFont ? DamageNumberFont.Get() : GEngine->GetLargeFont();
	if (!Font)
	{
		return;
	}

	const float Now = World->GetTimeSeconds();

	for (const FDamageNumberEntry& Entry : Numbers->GetEntries())
	{
		if (!Entry.bActive)
		{
			continue;
		}

		const float Age = Now - Entry.SpawnTime;
		if (Age < 0.f || Age > UDamageNumberSubsystem::MaxLifeSeconds)
		{
			continue;
		}

		// Steigen und seitliche Abdrift - der alte Aktor tat dasselbe je Tick.
		FVector WorldPos = Entry.StartLocation;
		WorldPos.Z += UDamageNumberSubsystem::RisePerSecond * Age;
		WorldPos.X += Entry.DriftPerSecond.X * Age;
		WorldPos.Y += Entry.DriftPerSecond.Y * Age;

		// Hinter der Kamera liegende Zahlen wuerden gespiegelt auf dem Schirm landen.
		const FVector ScreenPos = Canvas->Project(WorldPos);
		if (ScreenPos.Z <= 0.f)
		{
			continue;
		}

		const float ClampedDamage = FMath::Clamp(Entry.Damage, MinDamage, MaxDamage);
		const float Alpha = (ClampedDamage - MinDamage) / (MaxDamage - MinDamage);

		const float TextSize = MinTextSize + (MaxTextSize - MinTextSize) * Alpha;

		// Farbe: HSV-Interpolation mit dem Versatz, exakt wie UDamageIndicator::CalculateTextColor.
		const float ColorAlpha = FMath::Clamp(Alpha + Entry.ColorOffset, 0.f, 1.f);
		FLinearColor Color = FLinearColor::LerpUsingHSV(Entry.LowColor, Entry.HighColor, ColorAlpha);

		// Ausblenden im letzten Drittel der Lebenszeit.
		//
		// Das alte Widget nahm 0,01 je halber Sekunde ab - bei 2 s Lebensdauer also ganze 4 %.
		// Die Zahl verschwand damit schlagartig statt zu verklingen. Standard in ARPGs
		// (Diablo 4 und Verwandte) ist ein sichtbares Ausblenden zum Schluss.
		const float FadeStart = UDamageNumberSubsystem::MaxLifeSeconds * 0.6f;
		const float Fade = (Age <= FadeStart)
			? 1.f
			: 1.f - ((Age - FadeStart) / (UDamageNumberSubsystem::MaxLifeSeconds - FadeStart));
		Color.A = FMath::Clamp(Fade, 0.f, 1.f);

		FNumberFormattingOptions Opts;
		Opts.SetMaximumFractionalDigits(0);
		const FText Label = FText::AsNumber(Entry.Damage, &Opts);

		// Kurzer Groessen-Impuls beim Erscheinen - der "Anschlag", den Trefferzahlen in ARPGs
		// haben. Ohne ihn wirkt die Zahl, als sei sie schon da gewesen.
		const float PopDuration = 0.12f;
		const float Pop = (Age < PopDuration)
			? FMath::Lerp(1.25f, 1.f, Age / PopDuration)
			: 1.f;
		// A runtime-cached font is rasterised at its font info size and Scale only magnifies the finished glyph
		// bitmap - at LegacyFontSize 24 a 50 pt number with pop was a 2.6x upscale and looked pixelated (most of
		// all in big fights, where the high-damage numbers are the big ones). So the size goes into the font info
		// instead and the glyphs are rasterised at the size they are drawn. Whole points keep the glyph cache small.
		const float DrawSize = TextSize * Pop;
		const bool bRuntimeFont = Font->FontCacheType == EFontCacheType::Runtime;
		FCanvasTextItem TextItem(FVector2D(ScreenPos.X, ScreenPos.Y), Label, Font, Color);
		TextItem.bCentreX = true;
		TextItem.bCentreY = true;
		if (bRuntimeFont)
		{
			FSlateFontInfo SizedFont = Font->GetLegacySlateFontInfo();
			SizedFont.Size = FMath::Max(1.f, FMath::RoundToFloat(DrawSize));
			TextItem.SlateFontInfo = SizedFont;
		}
		else
		{
			const float FinalScale = DrawSize / Font->LegacyFontSize;
			TextItem.Scale = FVector2D(FinalScale, FinalScale);
		}
		TextItem.BlendMode = SE_BLEND_Translucent;

		// Dunkle Kontur. Ohne sie verschwindet eine helle Zahl ueber hellem Boden und eine
		// dunkle ueber dunklem - genau deshalb hat sie in ARPGs jede Trefferzahl.
		TextItem.bOutlined = true;
		TextItem.OutlineColor = FLinearColor(0.f, 0.f, 0.f, Color.A * 0.85f);

		Canvas->DrawItem(TextItem);
	}
}
