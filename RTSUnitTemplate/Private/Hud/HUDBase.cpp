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

	// 1. Compute the projection basis (only 3 calls instead of 64!)
	FVector2D ScreenCenter, ScreenAxisX, ScreenAxisY;
	FVector ZOff(0, 0, 10.f);
	if (!PC->ProjectWorldLocationToScreen(Location + ZOff, ScreenCenter)) return;
    
	FRotator YawRot(0, Rotation.Yaw, 0);

	// CHECK return values - exactly here the long lines across the screen came from.
	//
	// WHAT FOR: the center can still be in front of the camera plane while an axis point is already
	// behind it. ProjectWorldLocationToScreen then returns false and leaves ScreenAxisX/Y
	// UNCHANGED - the caller so far calculated with them anyway. VecX/VecY thereby became
	// huge values and the selection ring turned into two strokes from the screen corner to the unit.
	// Reported as "green debug lines running from the top left to the units as soon as the
	// units have wandered out of the picture at the bottom left" - it was not debug code but this
	// ring. The error only occurred at the screen edge, so it was never noticed with a calm camera.
	const bool bAxisXOk = PC->ProjectWorldLocationToScreen(Location + ZOff + YawRot.RotateVector(FVector(RadiusX, 0, 0)), ScreenAxisX);
	const bool bAxisYOk = PC->ProjectWorldLocationToScreen(Location + ZOff + YawRot.RotateVector(FVector(0, RadiusY, 0)), ScreenAxisY);
	if (!bAxisXOk || !bAxisYOk)
	{
		return;
	}

	FVector2D VecX = ScreenAxisX - ScreenCenter;
	FVector2D VecY = ScreenAxisY - ScreenCenter;

	// Second bolt: even a SUCCESSFUL projection can deliver an absurdly
	// long axis vector at a grazing angle. A selection ring wider than the screen is
	// none - it is an artifact.
	int32 ScreenX = 0, ScreenY = 0;
	PC->GetViewportSize(ScreenX, ScreenY);
	const float MaxAxis = FMath::Max(ScreenX, ScreenY) * 1.0f;
	if (MaxAxis > 0.f && (VecX.Size() > MaxAxis || VecY.Size() > MaxAxis))
	{
		return;
	}

	// --- OPTIMIZATION: size culling ---
	// Abort if the circle is smaller than a few pixels
	if (VecX.SizeSquared() < 16.f && VecY.SizeSquared() < 16.f) return;

	// Material selection: the SAME shape/occlusion/rotation geometry below is emitted as a
	// material-textured band (accumulated into SelTris, drawn once) instead of flat lines. All
	// Style / Thickness / occlusion-fade settings are preserved; the material only skins it.
	const bool bUseSelMaterial = (Settings.SelectionMaterial != nullptr);
	// Write into the collection buffer if there is one - otherwise into an own array as before.
	TArray<FCanvasUVTri> LocalTris;
	TArray<FCanvasUVTri>& SelTris = OutBatch ? *OutBatch : LocalTris;
	const float SelHalfThick = Settings.Thickness * 0.5f;

	// 2. Occlusion preparation
	float CamAngleRad = 0.f;
	bool bOcclusionActive = Settings.bEnableOcclusion && !bDisableOcclusionOverride;
	if (bOcclusionActive) {
		FVector DirToCam = (PC->PlayerCameraManager->GetCameraLocation() - Location).GetSafeNormal2D();
		CamAngleRad = FMath::Atan2(DirToCam.Y, DirToCam.X);
	}

	// Force a higher segment count for rotating styles for smooth fading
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

	// --- OPTIMIZATION: iterative trigonometry preparation ---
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
			const float FadeZone = FMath::DegreesToRadians(30.0f); // 30 degree transition zone
            
			if (Diff > MaxOccl) AlphaMult = 0.0f;
			else if (Diff > MaxOccl - FadeZone) {
				float T = 1.0f - (Diff - (MaxOccl - FadeZone)) / FadeZone;
				AlphaMult *= (T * T);
			}
		}

		// 4. Clipping fade for partial circle (exponential)
		if (Settings.Style == ESelectionIndicatorStyle::RotatingPartialCircle) {
			float Deg = FMath::Fmod(FMath::RadiansToDegrees(i * AngleStep), 360.0f);
			if (Deg > 240.0f) AlphaMult = 0.0f;
			else if (Deg > 200.0f) {
				float T = 1.0f - (Deg - 200.0f) / 40.0f;
				AlphaMult *= (T * T);
			}
		}

		// 5. Screen-space calculation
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

		// 6. Draw with averaged alpha/thickness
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

		// --- OPTIMIZATION: compute the next cos/sin via rotation matrix ---
		float NextCos = CosCurrent * CosStep - SinCurrent * SinStep;
		float NextSin = SinCurrent * CosStep + CosCurrent * SinStep;
		CosCurrent = NextCos;
		SinCurrent = NextSin;
	}

	// One batched material draw for the whole ring/octagon/arc (shared proxy -> batches across units).
	// With a collection buffer the caller draws after the loop - see OutBatch in the header.
	if (bUseSelMaterial && !OutBatch && SelTris.Num() > 0)
	{
		FCanvasTriangleItem SelItem(SelTris, (const FTexture*)nullptr);
		SelItem.MaterialRenderProxy = Settings.SelectionMaterial->GetRenderProxy();
		SelItem.BlendMode = SE_BLEND_Translucent;
		Canvas->DrawItem(SelItem);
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

		// Size culling / clamping based on the longer axis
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
			
			// Gap calculation based on screen-space radius (roughly averaged)
			float AvgRadius = (EX.Size() + EY.Size()) * 0.5f;
			float ScaledGapSpace = Settings.SegmentSpace * Settings.Scale * 2.0f;
			float GapAngle = (AvgRadius > 0.f) ? (ScaledGapSpace / AvgRadius) : 0.f;
			GapAngle = FMath::Clamp(GapAngle, 0.035f, SegAngle * 0.4f);
			const float DrawAngle = SegAngle - GapAngle;

			// Background arc (and outline)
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

			// Filled segments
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
			// For the shield arc we calculate the radius multiplier based on the screen thickness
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
