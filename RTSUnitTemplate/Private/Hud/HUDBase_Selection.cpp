// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AHUDBase: selection indicators, rectangle selection, unit registry (split from HUDBase.cpp, 22.12.2026 - no logic change).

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


void AHUDBase::DrawAllSelectedUnitsIndicators()
{

	if (!bEnableStandardSelection) return;

	UWorld* World = GetWorld();
	UMassEntitySubsystem* EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>();
	if (!EntitySubsystem) return;

	FMassEntityManager& EM = EntitySubsystem->GetMutableEntityManager();
	APlayerController* PC = GetOwningPlayerController();
	if (!PC || !PC->PlayerCameraManager || SelectedUnits.Num() == 0) return;

	// Determine the accuracy based on the number of units
	int32 GlobalSegments = 64; // Highest accuracy (up to 25 units)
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
		GlobalSegments = 32;   // Medium accuracy (26 to 50 units)
	}

	// Fetch camera data ONCE - see SelectionMaxDrawDistance in the header.
	const FVector CameraLocation = PC->PlayerCameraManager->GetCameraLocation();
	const FVector CameraView = PC->PlayerCameraManager->GetCameraRotation().Vector();
	const float MaxDistSquared = (SelectionMaxDrawDistance > 0.f)
		? SelectionMaxDrawDistance * SelectionMaxDrawDistance
		: TNumericLimits<float>::Max();

	// Empty the buffers but keep the allocation - see SelectionBatches in the header.
	for (auto& PairEntry : SelectionBatches)
	{
		PairEntry.Value.Reset();
	}

	for (int32 i = SelectedUnits.Num() - 1; i >= 0; --i)
	{
		AUnitBase* Unit = SelectedUnits[i];
		if (!IsValid(Unit)) { 
			SelectedUnits.RemoveAtSwap(i); 
			SelectedUnitsSet.Remove(Unit);
			continue; 
		}

		// 0a. Visibility is already determined - UMassUnitVisibilityProcessor computes it
		//         centrally for all units (Unit->IsOnViewport). Determining it here again
		//         would be double work, and for a unit outside the image EVERY further
		//         line is wasted: projection, fragment access, segment computation.
		//
		//         Side effect that also fixes a bug: a unit at the image edge could produce a
		//         DEGENERATE ring. Its center was still in front of the camera plane, an
		//         axis point already behind it - the projection of the axis point failed, its
		//         return value was ignored, and the ring became long strokes from the image corner
		//         to the unit. Reported as "green debug lines" but it was this ring.
		if (!Unit->IsOnViewport)
		{
			continue;
		}

		FVector DrawLocation = Unit->GetMassActorLocation();

		// 0b. Cheap pre-check in WORLD COORDINATES before anything is projected.
		//       One dot product instead of four projections - see SelectionMaxDrawDistance.
		const FVector ToUnit = DrawLocation - CameraLocation;
		if (ToUnit.SizeSquared() > MaxDistSquared) continue;          // too far away
		if (FVector::DotProduct(ToUnit, CameraView) <= 0.f) continue;  // behind the camera

		// 1. Frustum culling (rough check whether the unit is in view)
		FVector2D ScreenPos;
		if (!PC->ProjectWorldLocationToScreen(DrawLocation, ScreenPos)) continue;

		FRotator UnitRotation = Unit->GetMassActorRotation();
		float FinalRadiusX = 60.f;
		float FinalRadiusY = 60.f;
		bool bIsFlying = false;

		// 1. Get size from fragment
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
						// Project onto the ground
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
						// Distinguish box vs. capsule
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

		TArray<FCanvasUVTri>* Buffer = nullptr;
		if (EffectiveSettings.SelectionMaterial)
		{
			Buffer = &SelectionBatches.FindOrAdd(EffectiveSettings.SelectionMaterial);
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
			Buffer
		);
	}

	// ONE draw call per material instead of one per unit.
	for (auto& PairEntry : SelectionBatches)
	{
		if (PairEntry.Value.Num() == 0 || !PairEntry.Key)
		{
			continue;
		}
		FCanvasTriangleItem GatherItem(PairEntry.Value, (const FTexture*)nullptr);
		GatherItem.MaterialRenderProxy = PairEntry.Key->GetRenderProxy();
		GatherItem.BlendMode = SE_BLEND_Translucent;
		Canvas->DrawItem(GatherItem);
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
		// Compute center and full size
		FVector2D Center = (InitialPoint + CurrentPoint) * 0.5f;
		FVector2D FullSize = CurrentPoint - InitialPoint;

		// Compute the scaled rectangle
		FVector2D ScaledSize = FullSize * RectangleScaleSelectionFactor;
		FVector2D InitialSelectionPoint = Center - (ScaledSize * 0.5f);
		FVector2D CurrentSelectionPoint = Center + (ScaledSize * 0.5f);

		// 1. Draw the rectangle (keep only the selection rectangle)
		if (SelectionRectSettings.bDrawFill)
		{
			DrawRect(SelectionRectSettings.FillColor, InitialSelectionPoint.X, InitialSelectionPoint.Y,
				CurrentSelectionPoint.X - InitialSelectionPoint.X,
				CurrentSelectionPoint.Y - InitialSelectionPoint.Y);
		}

		if (SelectionRectSettings.bDrawBorder)
		{
			// Draw the 4 lines of the rectangle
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

		// 2. Selection logic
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

	// Mass units/ISM logic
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
            if (IsForeignCameraUnit(UB)) continue; // Another player's CameraUnit
        }

        // Test each instance from VisualInstances in fragment
        // SKELETAL UNITS HAVE NO ISM INSTANCE - they are picked up via their position.
        //
        // There used to be an "if (bUseSkeletalMovement) continue;" here and SKM units were
        // instead picked up by GetActorsInSelectionRectangle. But that goes through
        // GetComponentsBoundingBox, and the call further above passes bIncludeNonColliding
        // = false - since RTS.Units.NoCollision switches off the capsule, an SKM unit thus
        // no longer has a hull and dropped out of the box selection. It still worked via left click
        // because UMassUnitHoverProcessor applies there, which works purely geometrically.
        //
        // Instead of repairing the engine hull, this branch does it like the ISM branch below:
        // project the position, test against the rectangle. That needs NO collision and is thus
        // independent of every collision setting.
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
	// The rule itself is on the controller (AControllerBase::IsForeignCameraUnit) - the
	// assignment lives there. Only forwarded here so that all selection paths use the same one.
	const AControllerBase* PC = Cast<AControllerBase>(GetOwningPlayerController());
	return PC ? PC->IsForeignCameraUnit(Unit) : false;
}

void AHUDBase::SetUnitSelected(AUnitBase* Unit, bool bIsAi)
{
	// Foreign CameraUnit: ignore the click instead of clearing the selection - otherwise a
	// misclick would take the existing selection with it.
	if (IsForeignCameraUnit(Unit))
	{
		return;
	}

	// ================================================================================================
	// LUX-ANPASSUNG (17.08.2026) - jitter while casting: do NOT rebuild the selection if it is
	// already exactly like that.
	//
	// MEASURED: during a cast the SERVER carries the mouse target tag, the CLIENT does not
	// ([RotDiag] MausTag=0 at SRV Zweig=2). Both then rotate by different rules - client
	// to the ability target, server to the mouse - and were constantly 66 or 111 degrees apart.
	//
	// The asymmetry arises here: AUnitBase::SetDeselected() removes FMassRotateToMouseTag
	// ONLY LOCALLY (without server RPC, unlike Batch_RemoveRotateToMouseTag below). The
	// ability path calls SetUnitSelected again on every activation
	// (ExtendedControllerBase::ActivateAbilitiesByIndex, fallback to CameraUnitWithTag) - so the
	// unit is deselected and immediately reselected, and in the process the client loses the tag
	// while the server keeps it.
	//
	// If the desired selection already is exactly this one unit, there is nothing to deselect.
	// This is not a Lux special case but saves needless toggling in every game.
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
