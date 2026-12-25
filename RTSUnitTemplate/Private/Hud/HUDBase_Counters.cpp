// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AHUDBase: resource/logistics/summon counts, damage numbers (split from HUDBase.cpp, 22.12.2026 - no logic change).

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
		// Sinks immediately
		DisplayedPct = ActualPct;
	}
	else if (ActualPct > DisplayedPct)
	{
		if (Settings.Segments > 0)
		{
			float OneSegmentPct = 1.0f / (float)Settings.Segments;
			float Threshold = OneSegmentPct * Settings.SegmentRefillThreshold;

			// Next segment boundary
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
			// Continuous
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

	// The same emergency brake as before in the widget: from MaxUnitCount units on the numbers
	// are omitted instead of sacrificing the frame rate.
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

	// The curves are DELIBERATELY taken over line by line from UDamageIndicator - size,
	// colour and opacity must not change, only the way there.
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

		// Rising and sideways drift - the old actor did the same per tick.
		FVector WorldPos = Entry.StartLocation;
		WorldPos.Z += UDamageNumberSubsystem::RisePerSecond * Age;
		WorldPos.X += Entry.DriftPerSecond.X * Age;
		WorldPos.Y += Entry.DriftPerSecond.Y * Age;

		// Numbers behind the camera would land mirrored on the screen.
		const FVector ScreenPos = Canvas->Project(WorldPos);
		if (ScreenPos.Z <= 0.f)
		{
			continue;
		}

		const float ClampedDamage = FMath::Clamp(Entry.Damage, MinDamage, MaxDamage);
		const float Alpha = (ClampedDamage - MinDamage) / (MaxDamage - MinDamage);

		const float TextSize = MinTextSize + (MaxTextSize - MinTextSize) * Alpha;

		// Colour: HSV interpolation with the offset, exactly like UDamageIndicator::CalculateTextColor.
		const float ColorAlpha = FMath::Clamp(Alpha + Entry.ColorOffset, 0.f, 1.f);
		FLinearColor Color = FLinearColor::LerpUsingHSV(Entry.LowColor, Entry.HighColor, ColorAlpha);

		// Fade out in the last third of the lifetime.
		//
		// The old widget subtracted 0.01 every half second - i.e. a whole 4 % over a 2 s lifetime.
		// So the number disappeared abruptly instead of fading. Standard in ARPGs
		// (Diablo 4 and relatives) is a visible fade-out at the end.
		const float FadeStart = UDamageNumberSubsystem::MaxLifeSeconds * 0.6f;
		const float Fade = (Age <= FadeStart)
			? 1.f
			: 1.f - ((Age - FadeStart) / (UDamageNumberSubsystem::MaxLifeSeconds - FadeStart));
		Color.A = FMath::Clamp(Fade, 0.f, 1.f);

		FNumberFormattingOptions Opts;
		Opts.SetMaximumFractionalDigits(0);
		const FText Label = FText::AsNumber(Entry.Damage, &Opts);

		// Short size pulse on appearance - the "hit" that damage numbers in ARPGs
		// have. Without it the number looks as if it had already been there.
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

		// Dark outline. Without it a light number disappears over light ground and a
		// dark one over dark - exactly why every damage number in ARPGs has it.
		TextItem.bOutlined = true;
		TextItem.OutlineColor = FLinearColor(0.f, 0.f, 0.f, Color.A * 0.85f);

		Canvas->DrawItem(TextItem);
	}
}
