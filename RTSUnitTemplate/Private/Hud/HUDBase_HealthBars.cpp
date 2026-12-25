// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AHUDBase: health bar drawing (split from HUDBase.cpp, 22.12.2026 - no logic change).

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


void AHUDBase::DrawAllHealthBars()
{

	if (!bEnableHealthBars || !Canvas) return;

	APlayerController* PC = GetOwningPlayerController();
	if (!PC || !PC->PlayerCameraManager) return;

	UWorld* World = GetWorld();
	UMassEntitySubsystem* EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>();
	FMassEntityManager* EM = EntitySubsystem ? &EntitySubsystem->GetMutableEntityManager() : nullptr;

	// 1. Predictive LOD based on the last frame
	float SegmentScale = 1.f;
	if (LastFrameVisibleCount >= 50) SegmentScale = 0.25f;
	else if (LastFrameVisibleCount >= 25) SegmentScale = 0.5f;

	// 2. Cache camera data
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
			// Cargo of a transporter/bunker is hidden - its bar would float at the stale unload position.
			if (Unit->IsInsideTransport) continue;

			const bool bIsSelected = SelectedUnitsSet.Contains(Unit);

			// Early viewport check as requested
			if (!Unit->IsOnViewport) continue;

			// Visibility check (only team or visible enemies with small hysteresis)
			const float CurrentTime = GetWorld()->GetTimeSeconds();
			const bool bVisible = Unit->IsMyTeam || Unit->IsVisibleEnemy || (CurrentTime - Unit->LastVisibleTime < 0.2f);

			// Allow selected units, or OWN-TEAM units under "show all", to bypass the visibility gate.
			// The permanent show-all must NOT reveal fogged/hidden ENEMY bars, so it is restricted to
			// this player's own team (Unit->IsMyTeam is computed local-player-relative by the Mass
			// visibility processor); enemies still require bVisible (revealed) or bIsSelected.
			if (!bVisible && !bIsSelected && !(bShowAllHealthBarsPermanent && Unit->IsMyTeam)) continue;

			// Settings selection (preliminary determination)
			bool bIsBuilding = !Unit->CanMove;
			bool bIsFlying = Unit->IsFlying;
			float FinalRadiusX = 60.f;
			float FinalRadiusY = 60.f;
			float FinalRadiusZ = 60.f;
			float LastGroundLocationZ = Unit->GetMassActorLocation().Z;

			// Direct component access for size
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

			// BUILD SITES: take the bar from the BUILDING footprint, not from the drone.
			//
			// FinalRadius* comes from the Mass fragment above, i.e. from the own collision of the
			// construction helper unit. That is small, while the build site takes up the space of the future
			// building - the semicircle therefore sat visibly too tight.
			//
			// AConstructionUnit::SeedIndicatorFootprint already stores the footprint of the finished building
			// (tagged box, else building capsule, else the WorkArea surface), so far
			// only for the selection indicator. BoxExtent/CapsuleRadius in the fragment deliberately stay
			// untouched: attack and repair range (GetCombinedRadii) and the hover query depend on them,
			// and those need the collision of the build site itself. This is only about
			// the drawn bar.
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

			// 3. Single projection for this frame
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

			// Apply LOD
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
				// Circle parallel to the ground: use world basis vectors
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
		// BaseLoc already with HeightOffset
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

		// Background of the bar (covers the massive outline inside)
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
				// On the last segment of the bar leave no gap to the right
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

	// Classic horizontal stacking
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

		// Background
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
				// On the bottom segment (i=0) leave no gap below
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
			// Fill from below (background already drawn)
			float FillHeight = BracketHeight * Pct;
			FCanvasTileItem FillItem(Top + FVector2D(0, BracketHeight - FillHeight), FVector2D(Thickness, FillHeight), FLinearColor(Color));
			FillItem.BlendMode = SE_BLEND_Translucent;
			Canvas->DrawItem(FillItem);
		}
	};

	// Left: Health [
	FVector2D L_Top(ScreenPos.X - OffsetX, ScreenPos.Y - BracketHeight * 0.5f);
	DrawSegmentedBracket(L_Top, HealthPct, Settings.HealthColor);

	// Right: Shield ]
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
