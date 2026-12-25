// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AExtendedControllerBase: energy wall connection checks (split from ExtendedControllerBase.cpp, 22.12.2026 - no logic change).

#include "Controller/PlayerController/ExtendedControllerBase.h"
#include "Core/RTSLog.h"
#include "HAL/IConsoleManager.h"
#include "LandscapeProxy.h"
#include "System/RTSBeaconSubsystem.h"
#include "Controller/PlayerController/CameraControllerBase.h" // LUX-ANPASSUNG (16.08.2026): for the direct-control exception on FMassStopWhileAimingTag
#include "EngineUtils.h"
#include "GameplayTagsManager.h"
#include "Landscape.h"
#include "Core/RTSGround.h"
#include "MassSignalSubsystem.h"
#include "Characters/Camera/ExtendedCameraBase.h"
#include "AI/RLAgent.h"
#include "Characters/Unit/BuildingBase.h"
#include "Actors/EnergyWall.h"
#include "Actors/WorkArea.h"
#include "Actors/AbilityIndicator.h"
#include "Kismet/KismetSystemLibrary.h"
#include "GameModes/ResourceGameMode.h"
#include "Mass/Signals/MySignals.h"
#include "Mass/MassActorBindingComponent.h"
#include "Hud/HUDBase.h"
#include "GameModes/RTSGameModeBase.h"
#include "Characters/Unit/UnitBase.h"
#include "Characters/Unit/GASUnit.h"
#include "AbilitySystemComponent.h"
#include "GameplayAbilitySpec.h"
#include "GAS/GameplayAbilityBase.h"
#include "Components/PrimitiveComponent.h"
#include "Components/ChildActorComponent.h"
#include "Components/CapsuleComponent.h"
#include "Components/BoxComponent.h"
#include "NavigationSystem.h"
#include "NavigationData.h"   // FPathFindingQuery / IsPartial - only for the building-site diagnostics
#include "NavMesh/RecastNavMesh.h"
#include "NavAreas/NavArea_Default.h"
#include "Engine/EngineTypes.h"
#include "Kismet/GameplayStatics.h"
#include "Net/UnrealNetwork.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "GameFramework/PlayerState.h"
#include "Mass/UnitMassTag.h"
#include "MassEntitySubsystem.h"
#include "Mass/Abilities/CastingFallBackProcessor.h"
#include "MassCommandBuffer.h"
#include "MassCommonFragments.h"
#include "MassNavigationFragments.h"
#include "MassReplicationFragments.h"
#include "MassMovementFragments.h"
#include "MassActorSubsystem.h"
#include "Mass/MassUnitVisualFragments.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Actors/AIExpansionSite.h"
#include "System/UnitVisualManager.h"
#include "Core/UnitData.h"
#include "Components/BuildPlacementPreviewComponent.h"
#include "Core/RTSUnitUtils.h"
#include "Core/RTSUnitGeometry.h"
#include "ExtendedControllerPlacementHelpers.h"
using namespace RTSUnitUtils;
using namespace ExtendedControllerPlacement;


bool AExtendedControllerBase::TryConnectEnergyWall(AUnitBase* UnitBase, AWorkArea* DraggedWorkArea, bool bIsSnapped)
{
	if (!UnitBase || !DraggedWorkArea || !DraggedWorkArea->IsExtensionArea)
	{
		return false;
	}

	ABuildingBase* InitiatingBuilding = Cast<ABuildingBase>(UnitBase);
	if (!InitiatingBuilding || !InitiatingBuilding->ExtensionMovementAllowed)
	{
		return false;
	}

	ABuildingBase* TargetBuilding = nullptr;

	// 1. The tower the preview was snapped to - the player saw it.
	if (bIsSnapped)
	{
		ABuildingBase* Remembered = Cast<ABuildingBase>(CurrentSnapActor);
		if (IsValid(Remembered) && Remembered != InitiatingBuilding && IsCompatibleForEnergyWall(InitiatingBuilding, Remembered))
		{
			TargetBuilding = Remembered;
		}
	}

	// 2. Otherwise via the geometry: a matching tower on whose footprint the area lies.
	//    Also runs on the server, where CurrentSnapActor is not set in multiplayer. The
	//    earlier search via GetOverlappingActors needed collision, which buildings no longer have.
	if (!TargetBuilding)
	{
		const FVector2D Drop(DraggedWorkArea->GetActorLocation().X, DraggedWorkArea->GetActorLocation().Y);
		const float Catch = bIsSnapped ? FMath::Max(SnapDistance, 250.f) : 0.f;
		float BestD = TNumericLimits<float>::Max();
		for (TActorIterator<ABuildingBase> It(GetWorld()); It; ++It)
		{
			ABuildingBase* BB = *It;
			if (!IsValid(BB) || BB == InitiatingBuilding || !IsCompatibleForEnergyWall(InitiatingBuilding, BB))
			{
				continue;
			}
			RTSUnitGeometry::FShapeSet ShapeSet;
			if (!RTSUnitGeometry::BuildForUnit(BB, ShapeSet))
			{
				continue;
			}
			const float D = RTSUnitGeometry::DistanceToFootprint2D(ShapeSet, Drop);
			if (D <= Catch && D < BestD)
			{
				TargetBuilding = BB;
				BestD = D;
			}
		}
	}

	// 3. If a building stands between the two towers, no wall is created - the same check
	//    as the preview (section 2a in UpdateExtensionWorkAreaPosition).
	if (TargetBuilding)
	{
		TArray<AActor*> Ignore;
		Ignore.Add(DraggedWorkArea);
		Ignore.Add(InitiatingBuilding);
		Ignore.Add(TargetBuilding);
		if (const AActor* Lock = FindBlockerAlongWallSpan(GetWorld(), InitiatingBuilding->GetMassActorLocation(),
			TargetBuilding->GetMassActorLocation(), WallPathHalfWidth * 2.f, Ignore,
			InitiatingBuilding->GetClass(), WallSpanClearance))
		{
			if (DropWorkAreaFailedSound) Client_PlaySound2D(DropWorkAreaFailedSound);
			DraggedWorkArea->Destroy();
			UnitBase->BuildArea = nullptr;
			UnitBase->CurrentDraggedWorkArea = nullptr;
			CancelCurrentAbility(UnitBase);
			SendWorkerToBase(UnitBase);
			return true;
		}
	}

	if (TargetBuilding)
	{
		if (HasAuthority())
		{
			// Spawn the wall connecting the buildings. 
			TargetBuilding->SpawnEnergyWall(InitiatingBuilding->EnergyWallClass, InitiatingBuilding);
		}

		// Cancel the WorkArea placement as we converted it to a wall connection
		DraggedWorkArea->Destroy();
		UnitBase->BuildArea = nullptr;
		UnitBase->CurrentDraggedWorkArea = nullptr;
		CancelCurrentAbility(UnitBase);
		SendWorkerToBase(UnitBase);
		return true;
	}

	return false;
}

float AExtendedControllerBase::GetEffectiveExtensionGroundZThreshold(const ABuildingBase* Initiator) const
{
	if (Initiator && Initiator->ExtensionGroundZThresholdOverride >= 0.f)
	{
		return Initiator->ExtensionGroundZThresholdOverride;
	}
	return ExtensionGroundZThreshold;
}

bool AExtendedControllerBase::IsCompatibleForEnergyWall(ABuildingBase* Initiator, ABuildingBase* Target) const
{
	bool bHeightOnly = false;
	float HeightDiff = 0.f;
	return IsCompatibleForEnergyWallDetailed(Initiator, Target, bHeightOnly, HeightDiff);
}

bool AExtendedControllerBase::IsCompatibleForEnergyWallDetailed(ABuildingBase* Initiator, ABuildingBase* Target,
                                                                bool& bOutOnlyHeightFailed, float& OutHeightDiff) const
{
	if (!Initiator || !Target || Initiator == Target || IsDeadForPlacement(Target))
	{
		return false;
	}

	// Check if they already have a connection
	for (AEnergyWall* Wall : Initiator->EnergyWallArray)
	{
		if (Wall && (Wall->GetBuildingA() == Target || Wall->GetBuildingB() == Target))
		{
			return false;
		}
	}

	// Requirement 2: Prevent connecting buildings of different teams
	if (Initiator->TeamId != Target->TeamId)
	{
		return false;
	}

	bool bSameClass = Initiator->EnergyWallClass && Initiator->EnergyWallClass == Target->EnergyWallClass;
	bool bInitiatorHasSpace = Initiator->GetEnergyWallCount() < FMath::Max(1, Initiator->MaxEnergyWalls);
	bool bTargetHasSpace = Target->GetEnergyWallCount() < FMath::Max(1, Target->MaxEnergyWalls);

	float ZDiff = 0.f;
	FVector InitC, InitE, TargetC, TargetE;

	// Use the helper to find the physical bottom of both buildings
	if (GetActorBoundsForSnap(Initiator, InitC, InitE) && GetActorBoundsForSnap(Target, TargetC, TargetE))
	{
		float InitBottomZ = InitC.Z - InitE.Z;
		float TargetBottomZ = TargetC.Z - TargetE.Z;
		ZDiff = FMath::Abs(InitBottomZ - TargetBottomZ);
	}
	else
	{
		// Fallback if bounds fail
		ZDiff = FMath::Abs(Target->GetMassActorLocation().Z - Initiator->GetActorLocation().Z);
	}

	const bool bZValid = ZDiff < EnergyWallMaxHeightDifference;

	OutHeightDiff = ZDiff;

	// Failed on height alone? Only this case justifies a red preview - it is the
	// only one where the player does something wrong that they can also change.
	bOutOnlyHeightFailed = (!bZValid && bSameClass && bInitiatorHasSpace && bTargetHasSpace);

	if (!bSameClass || !bInitiatorHasSpace || !bTargetHasSpace || !bZValid)
	{
		return false;
	}

	return true;
}

bool AExtendedControllerBase::WallTrace(ABuildingBase* Unit, AActor* TargetActor, FVector& OutStart, FVector& OutEnd, float& OutTraceZOffset, AActor* IgnoreBuilding)
{
	OutTraceZOffset = 0.f;
	if (!Unit || !TargetActor) return false;

	if (UCapsuleComponent* Capsule = Unit->FindComponentByClass<UCapsuleComponent>())
	{
		OutTraceZOffset = Capsule->GetScaledCapsuleHalfHeight() / 2.f;
	}

	OutStart = Unit->GetMassActorLocation() - FVector(0, 0, OutTraceZOffset);

	// TAKE THE MASS REFERENCE VALUE, NOT THE FTransformFragment (24.09.2026).
	//
	// GetMassActorLocation returns the FTransformFragment for ISM units, and for some of the
	// buildings it is permanently wrong: measured over about 280,000 lines it holds
	// ground heights without the height offset (190.2 instead of 389.2, 512.1 instead of 711.1) and even oscillates
	// around these values. Who changes the value there has not been found despite 23 measuring points;
	// twenty-three processors and actor places report no write.
	//
	// PositionedTransform did not deviate in a single line in the SAME measurement. It is formed in
	// UMassActorBindingComponent as LastGroundLocation + CapsuleHeight (capsule half height),
	// so it already carries the height offset, and it is the same value from which the visible ISM
	// is drawn - the preview thus matches the visuals by design.
	//
	// Deliberately NO fallback to GetActorLocation: the value stays a Mass fragment.
	if (const AMassUnitBase* MassUnit = Cast<AMassUnitBase>(Unit))
	{
		const FMassEntityManager* EntityManager = nullptr;
		FMassEntityHandle EntityHandle;
		if (MassUnit->GetMassEntityData(EntityManager, EntityHandle) && EntityManager)
		{
			if (const FMassAgentCharacteristicsFragment* CharFragment =
					EntityManager->GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(EntityHandle))
			{
				OutStart = CharFragment->PositionedTransform.GetLocation() - FVector(0, 0, OutTraceZOffset);
			}
		}
	}
	OutEnd = TargetActor->GetActorLocation() - FVector(0, 0, OutTraceZOffset);

	TArray<FHitResult> Hits;
	FCollisionQueryParams Params(SCENE_QUERY_STAT(ExtensionPathTrace), true);
	Params.AddIgnoredActor(Unit);
	Params.AddIgnoredActor(TargetActor);
	
	// Add all attached actors of initiator and ghost to ignore list
	TArray<AActor*> InitiatorAttached;
	Unit->GetAttachedActors(InitiatorAttached, true);
	Params.AddIgnoredActors(InitiatorAttached);
	
	TArray<AActor*> GhostAttached;
	TargetActor->GetAttachedActors(GhostAttached, true);
	Params.AddIgnoredActors(GhostAttached);

	if (IgnoreBuilding)
	{
		Params.AddIgnoredActor(IgnoreBuilding);
		TArray<AActor*> TargetAttached;
		IgnoreBuilding->GetAttachedActors(TargetAttached, true);
		Params.AddIgnoredActors(TargetAttached);
	}

	ABuildingBase* IgnoreBuildingBase = GetBuildingBaseFromActor(IgnoreBuilding);

	// Perform Multi-Trace to filter hits manually
	if (GetWorld()->LineTraceMultiByChannel(Hits, OutStart, OutEnd, ECC_Visibility, Params))
	{
		for (const FHitResult& Hit : Hits)
		{
			AActor* HitActor = Hit.GetActor();
			if (!HitActor) continue;

			// Skip landscape/ground
			if (RTSGround::IsGround(HitActor)) continue;

			// Skip ALL WorkAreas to prevent blocking by foundation actors
			//if (HitActor->IsA<AWorkArea>()) continue;

			// Skip Energy Walls connected to the involved buildings
			if (AEnergyWall* Wall = Cast<AEnergyWall>(HitActor))
			{
				if (Wall->GetBuildingA() == Unit || Wall->GetBuildingB() == Unit ||
					(IgnoreBuildingBase && (Wall->GetBuildingA() == IgnoreBuildingBase || Wall->GetBuildingB() == IgnoreBuildingBase)))
				{
					continue;
				}
			}

			// Check if it belongs to a building we should ignore
			ABuildingBase* HitBuilding = GetBuildingBaseFromActor(HitActor);
			if (HitBuilding)
			{
				if (HitBuilding == Unit) continue;
				if (IsDeadForPlacement(HitBuilding)) continue;
				if (IgnoreBuildingBase && HitBuilding == IgnoreBuildingBase) continue;
				// Fallback if IgnoreBuildingBase was not resolvable but IgnoreBuilding matches
				if (IgnoreBuilding && (HitBuilding == GetBuildingBaseFromActor(IgnoreBuilding))) continue;
			}

			// Final fallback: check direct equality and attachment
			if (HitActor == Unit || HitActor == IgnoreBuilding) continue;
			if (HitActor->IsAttachedTo(Unit) || (IgnoreBuilding && HitActor->IsAttachedTo(IgnoreBuilding))) continue;

			// If we got here, we hit something that is not ground, not the initiator building, 
			// not the target building, not a work area, and not a connected energy wall. 
			// This is a real obstruction (mobile units, rocks, other buildings).
			return true;
		}
	}
	return false;
}

ABuildingBase* AExtendedControllerBase::GetBuildingBaseFromActor(AActor* Actor) const
{
	if (!Actor) return nullptr;
	
	AActor* Current = Actor;
	// Limit iterations to prevent infinite loops in weird hierarchies
	for (int32 i = 0; i < 10; ++i)
	{
		if (ABuildingBase* Building = Cast<ABuildingBase>(Current))
		{
			return Building;
		}

		if (AWorkArea* WA = Cast<AWorkArea>(Current))
		{
			if (WA->Building) return WA->Building;
		}

		AActor* Next = Current->GetOwner();
		
		// If owner is same as current or null, try attach parent
		if (!Next || Next == Current)
		{
			Next = Current->GetAttachParentActor();
		}

		// If still nothing, try to find owner of parent component (for ChildActorComponents)
		if (!Next || Next == Current)
		{
			if (UChildActorComponent* CAC = Current->GetParentComponent())
			{
				Next = CAC->GetOwner();
			}
		}

		if (!Next || Next == Current) break;
		Current = Next;
	}
	return nullptr;
}
