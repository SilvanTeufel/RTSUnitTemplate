// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AControllerBase: grid formation shape and offsets (split from ControllerBase.cpp, 22.12.2026 - no logic change).

#include "Controller/PlayerController/ControllerBase.h"
#include "Core/RTSLog.h"
#include "Controller/Input/RTSKeyBindings.h"
#include "UnrealClient.h"
#include "NavigationSystem.h" // Include this for navigation functions
#include "Controller/PlayerController/CameraControllerBase.h"
#include "Core/UnitData.h"
#include "AIController.h"
#include "EngineUtils.h"
#include "Landscape.h"
#include "NavModifierVolume.h"
#include "Actors/EffectArea.h"
#include "Actors/MissileRain.h"
#include "Actors/UnitSpawnPlatform.h"
#include "Characters/Camera/ExtendedCameraBase.h"
#include "Characters/Unit/BuildingBase.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "Actors/WorkArea.h"
#include "Actors/Waypoint.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "Kismet/GameplayStatics.h"
#include "Navigation/PathFollowingComponent.h"
#include "Net/UnrealNetwork.h"
#include "NavMesh/NavMeshPath.h"
#include "Components/SkeletalMeshComponent.h"
#include "GameModes/ResourceGameMode.h"
#include "System/StoryTriggerQueueSubsystem.h"
#include "Engine/GameInstance.h"
#include "NavAreas/NavArea_Obstacle.h"
#include "NavMesh/RecastNavMesh.h"
#include "NavFilters/NavigationQueryFilter.h"
#include "AI/Navigation/NavQueryFilter.h"
#include "System/PlayerTeamSubsystem.h"
#include "MassEntitySubsystem.h"
#include "Mass/UnitMassTag.h"
#include "Mass/Abilities/CastingFallBackProcessor.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Controller/PlayerController/ExtendedControllerBase.h"
#include "GAS/GameplayAbilityBase.h"
#include "Characters/Unit/GASUnit.h"
#include "Widgets/RTSMouseCursorWidget.h"
#include "Blueprint/UserWidget.h"
#include "Engine/GameViewportClient.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"




void AControllerBase::CycleGridFormationShape()
{
	if (FormationCycleShapes.Num() == 0)
	{
		return;
	}

	// Find where we currently are in the cycle. A shape that was picked in the details panel but
	// left out of FormationCycleShapes reports INDEX_NONE, and we then start the cycle at entry 0
	// rather than doing nothing.
	const int32 CurrentIndex = FormationCycleShapes.IndexOfByKey(GridFormationShape);
	const int32 NextIndex = (CurrentIndex == INDEX_NONE) ? 0 : (CurrentIndex + 1) % FormationCycleShapes.Num();

	SetGridFormationShape(FormationCycleShapes[NextIndex]);
}

void AControllerBase::SetGridFormationShape(EGridShape NewShape)
{
	if (GridFormationShape == NewShape)
	{
		return;
	}

	GridFormationShape = NewShape;

	// The slot offsets are cached per selection and only rebuilt when the selection changes,
	// so without this the shape swap would not show up until the player re-selected.
	ForceFormationRecalculation();

	// Single notification point for every source of a shape change, so the picker widget's
	// highlight can never drift from the hotkey.
	OnGridFormationShapeChanged.Broadcast(NewShape);

	// Keep the server's copy in step for its off-navmesh re-solve (see the header).
	if (!HasAuthority())
	{
		Server_SetGridFormationShape(NewShape);
	}
}

void AControllerBase::Server_SetGridFormationShape_Implementation(EGridShape NewShape)
{
	// Set directly rather than going through SetGridFormationShape, which would RPC back.
	GridFormationShape = NewShape;
	ForceFormationRecalculation();
	OnGridFormationShapeChanged.Broadcast(NewShape);
}

FText AControllerBase::GetGridFormationShapeText() const
{
	if (const UEnum* EnumPtr = StaticEnum<EGridShape>())
	{
		return EnumPtr->GetDisplayNameTextByValue(static_cast<int64>(GridFormationShape));
	}
	return FText::GetEmpty();
}

int32 AControllerBase::ComputeGridSize(int32 NumUnits) const
{
	switch (GridFormationShape)
	{
	case EGridShape::VerticalLine:
		return 1; // Single column
	case EGridShape::Square:
	case EGridShape::Staggered:
	default:
		// Circle/HalfCircle/Triangle never route through the grid path (see ComputeSlotOffsets),
		// but BuildCostMatrix still calls this, so keep returning a valid non-zero divisor.
		return FMath::Max(1, FMath::CeilToInt(FMath::Sqrt(static_cast<float>(FMath::Max(NumUnits, 1)))));
	}
}

FVector AControllerBase::CalculateGridOffset(int32 Row, int32 Col) const
{
	switch (GridFormationShape)
	{
	case EGridShape::Staggered:
		{
			const float XOffset = (Row % 2 == 0) 
				? Col * GridSpacing
				: Col * GridSpacing + GridSpacing * 0.5f;
			return FVector(XOffset, Row * GridSpacing, 0.f);
		}
            
	case EGridShape::VerticalLine:
		return FVector(0.f, Row * GridSpacing, 0.f);
            
	case EGridShape::Square:
	default:
		return FVector(Col * GridSpacing, Row * GridSpacing, 0.f);
	}
}
