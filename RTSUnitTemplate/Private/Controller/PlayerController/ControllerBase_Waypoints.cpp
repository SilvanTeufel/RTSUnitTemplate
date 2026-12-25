// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AControllerBase: waypoints and building rally waypoints (split from ControllerBase.cpp, 22.12.2026 - no logic change).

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


AWaypoint* AControllerBase::CreateAWaypoint(FVector NewWPLocation, AUnitBase* OwnerUnit)
{
	UWorld* World = GetWorld();


	if (World && WaypointClass && OwnerUnit)
	{
		// If there is already a waypoint, it is MOVED instead of creating a second one.
		//
		// Every relocation of the rally point on a building so far created a new waypoint; the
		// old ones remained as invisible litter in the world and kept attracting units
		// that still pointed at them. Only if SEVERAL units share the same waypoint would
		// moving it interfere with the others - then it stays with creating a new one.
		if (AWaypoint* Present = OwnerUnit->NextWaypoint)
		{
			if (IsValid(Present) && Present->GetAssignedUnitCount() <= 1)
			{
				Present->SetActorLocation(NewWPLocation);
				// Assign again: this keeps the waypoint's bookkeeping consistent in case the
				// caller swapped the pointer in the meantime.
				OwnerUnit->SetWaypoint(Present);
				return Present;
			}
		}

		// Define the spawn parameters
		FActorSpawnParameters SpawnParams;
		SpawnParams.Owner = this;
		SpawnParams.Instigator = GetInstigator();

		// Use deferred spawning to set TeamId before replication and BeginPlay
		AWaypoint* NewWaypoint = World->SpawnActorDeferred<AWaypoint>(
			WaypointClass,
			FTransform(FRotator::ZeroRotator, NewWPLocation),
			this,
			GetInstigator(),
			ESpawnActorCollisionHandlingMethod::AlwaysSpawn
		);

		if (NewWaypoint)
		{
			// Assign the team ID from the owning unit (building or construction site)
			NewWaypoint->TeamId = OwnerUnit->TeamId;

			// Finish spawning
			NewWaypoint->FinishSpawning(FTransform(FRotator::ZeroRotator, NewWPLocation));

			// Assign the new waypoint to the unit. SetWaypoint registers AddAssignedUnit for
			// buildings (preserving the old behavior) and does a raw assign for construction
			// sites, so a transient site never lingers in the waypoint's AssignedUnits set
			// across the build handoff.
			OwnerUnit->SetWaypoint(NewWaypoint);
			return NewWaypoint;
		}
	}

	return nullptr;
}

void AControllerBase::UnregisterWaypointFromBuilding(ABuildingBase* Building)
{
	if (Building && Building->NextWaypoint)
	{
		AWaypoint* WP = Building->NextWaypoint;
		WP->RemoveAssignedUnit(Building);
		if (HasAuthority() && WP->GetAssignedUnitCount() <= 0)
		{
			WP->Destroy(true, true);
		}
		Building->NextWaypoint = nullptr;
	}
}


void AControllerBase::SetBuildingWaypoint(FVector NewWPLocation, AUnitBase* Unit, AWaypoint*& BuildingWaypoint, bool& PlayWaypointSound, bool& Success)
{
	Success = false;

	if (!Unit) return;

	// --- Construction sites (AConstructionUnit): a rally waypoint gated on the finished
	// building's HasWaypoint, mirrored onto the WorkArea so the build-complete handoff
	// (HandleSpawnBuildingRequest) passes it to the finished building. ---
	if (Unit->bIsConstructionUnit)
	{
		PlayWaypointSound = false;
		AConstructionUnit* Site = Cast<AConstructionUnit>(Unit);
		if (!Site || !Site->WorkArea || !Site->WorkArea->BuildingClass) return;

		const ABuildingBase* BuildingCDO = Site->WorkArea->BuildingClass->GetDefaultObject<ABuildingBase>();
		if (!BuildingCDO || !BuildingCDO->HasWaypoint)
		{
			// Consume the click like the building !HasWaypoint case (no waypoint created).
			Success = true;
			return;
		}

		PlayWaypointSound = true;
		Success = true;

		if (HasAuthority())
		{
			NewWPLocation.Z += RelocateWaypointZOffset;

			// One independent rally waypoint per site (no cross-site sharing, no AddAssignedUnit),
			// so the transient site never keeps the waypoint alive after the build handoff.
			if (IsValid(Site->NextWaypoint))
			{
				Site->NextWaypoint->SetActorLocation(NewWPLocation);
			}
			else
			{
				CreateAWaypoint(NewWPLocation, Site);
			}

			// Mirror onto the WorkArea so the finished building inherits this waypoint.
			Site->WorkArea->NextWaypoint = Site->NextWaypoint;

			Multi_SetBuildingWaypoint(NewWPLocation, Unit, Site->NextWaypoint, PlayWaypointSound);
		}
		return;
	}

	// OPTIMIZATION: Use flag instead of Cast
	if (!Unit->bIsBuilding) return;

	ABuildingBase* BuildingBase = static_cast<ABuildingBase*>(Unit);
	
	PlayWaypointSound = false;
	if (BuildingBase->CanMove) return;
	if (!BuildingBase->HasWaypoint)
	{
		Success = true;
		return;
	}
	
	PlayWaypointSound = true;
	Success = true;
	
	if (HasAuthority())
	{
		NewWPLocation.Z += RelocateWaypointZOffset;
		
		// BuildingWaypoint is an OUTPUT parameter, no cache: Server_SetBuildingWaypoint
		// passes nullptr on EVERY click. The old branch "!BuildingWaypoint && not equal NextWaypoint"
		// thus always applied, destroyed the existing waypoint via UnregisterWaypointFromBuilding
		// and created a new one - on every single click. Only the group drive
		// (Server_Batch_SetBuildingWaypoints) deliberately passes a common waypoint through here.
		if (!BuildingWaypoint)
		{
			// Own waypoint shared with nobody: move it.
			if (IsValid(BuildingBase->NextWaypoint) && BuildingBase->NextWaypoint->GetAssignedUnitCount() <= 1)
			{
				BuildingBase->NextWaypoint->SetActorLocation(NewWPLocation);
				BuildingWaypoint = BuildingBase->NextWaypoint;
			}
			else
			{
				// Shared or none there at all - then it must not be moved.
				if (BuildingBase->NextWaypoint) UnregisterWaypointFromBuilding(BuildingBase);

				BuildingWaypoint = CreateAWaypoint(NewWPLocation, BuildingBase);
			}
		}
		else if (BuildingWaypoint != BuildingBase->NextWaypoint)
		{
			if (BuildingBase->NextWaypoint) UnregisterWaypointFromBuilding(BuildingBase);

			BuildingBase->NextWaypoint = BuildingWaypoint;
			BuildingWaypoint->AddAssignedUnit(BuildingBase);
		}
		else
		{
			BuildingBase->NextWaypoint->SetActorLocation(NewWPLocation);
		}
					
		Multi_SetBuildingWaypoint(NewWPLocation, Unit, BuildingWaypoint, PlayWaypointSound);
	}
}

void AControllerBase::Multi_SetBuildingWaypoint_Implementation(FVector NewWPLocation, AUnitBase* Unit, AWaypoint* BuildingWaypoint, bool bPlaySound)
{
	if (!HasAuthority())
	{
		// Applies to finished buildings and construction sites alike. SetWaypoint registers
		// AddAssignedUnit only for buildings; construction sites get a raw assign.
		if (Unit && (Unit->bIsBuilding || Unit->bIsConstructionUnit))
		{
			Unit->SetWaypoint(BuildingWaypoint);
			if (IsValid(Unit->NextWaypoint))
			{
				Unit->NextWaypoint->SetActorLocation(NewWPLocation);
			}
		}
	}
}

void AControllerBase::Server_SetBuildingWaypoint_Implementation(FVector NewWPLocation, AUnitBase* Unit)
{
	if (IsSpectatorController()) return; // Spectators may select, not command (IsSpectatorController).
	AWaypoint* TempWaypoint = nullptr;
	bool TempPlaySound = false;
	bool bSuccess = false;
	SetBuildingWaypoint(NewWPLocation, Unit, TempWaypoint, TempPlaySound, bSuccess);
}

void AControllerBase::Server_Batch_SetBuildingWaypoints_Implementation(const TArray<FVector>& NewWPLocations, const TArray<AUnitBase*>& Units)
{
	if (IsSpectatorController()) return; // Spectators may select, not command (IsSpectatorController).
	AWaypoint* SharedWaypoint = nullptr;
	bool TempPlaySound = false;
	bool bSuccess = false;
	for (int32 i = 0; i < Units.Num(); ++i)
	{
		if (Units.IsValidIndex(i) && NewWPLocations.IsValidIndex(i))
		{
			SetBuildingWaypoint(NewWPLocations[i], Units[i], SharedWaypoint, TempPlaySound, bSuccess);
		}
	}
}
