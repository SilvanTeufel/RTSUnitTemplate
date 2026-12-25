// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AHUDBase: drawing primitives (dashed/ribbon lines, discs, bars, walls) (split from HUDBase.cpp, 22.12.2026 - no logic change).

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



void AHUDBase::DrawDashedLine3D(const FVector& InStart, const FVector& InEnd, float DashLen, float GapLen, FColor Color, float Thickness, float ZOffset)
{
	FVector Start = InStart; Start.Z += ZOffset;
	FVector End = InEnd; End.Z += ZOffset;

	APlayerController* PC = GetOwningPlayerController();
	if (!PC || !Canvas) return;

	FVector2D ScreenStart, ScreenEnd;
	// Project only endpoints for maximum performance
	if (!PC->ProjectWorldLocationToScreen(Start, ScreenStart) || !PC->ProjectWorldLocationToScreen(End, ScreenEnd))
	{
		return;
	}

	const FVector2D Dir = (ScreenEnd - ScreenStart);
	const float TotalScreenLen = Dir.Size();
	if (TotalScreenLen <= KINDA_SMALL_NUMBER) return;

	// Conversion factor from 3D to screen (roughly for the dash length)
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
		// One instance per CLICK, not per indicator - see LastClickMID. A right click creates
		// one indicator per unit; with 510 units that was 510 material instances in
		// one frame and the largest single item of the measured click hitch.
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
