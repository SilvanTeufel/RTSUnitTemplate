// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AUnitBase: flying buildings, landing, snapping to a location (split from UnitBase.cpp, 22.12.2026 - no logic change).

#include "Characters/Unit/UnitBase.h"
#include "Core/RTSLog.h"
#include "System/DeathVFXBudgetSubsystem.h"
#include "Actors/LevelVFXSettingsActor.h"
#include "NiagaraFunctionLibrary.h"
#include "NiagaraSystem.h"
#include "Components/DecalComponent.h"
#include "Core/RTSSupplyMeasurement.h"
#include "GameModes/ResourceGameMode.h"
#include "Actors/EffectArea.h"
#include "Actors/AreaDecalComponent.h"
#include "Characters/Unit/BuildingBase.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "Actors/Waypoint.h"
#include "GAS/AttributeSetBase.h"
#include "AbilitySystemComponent.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "AIController.h"
#include "NavCollision.h"
#include "Widgets/UnitBaseHealthBar.h"
#include "Components/CapsuleComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Actors/Projectile.h"
#include "Hud/HUDBase.h"
#include "Kismet/GameplayStatics.h"
#include "Components/SkeletalMeshComponent.h"
#include "Controller/PlayerController/ControllerBase.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameModes/RTSGameModeBase.h"
#include "NavFilters/NavigationQueryFilter.h"
#include "System/LogisticsSubsystem.h"
#include "Navigation/CrowdAgentInterface.h"
#include "Navigation/CrowdManager.h"
#include "NavModifierComponent.h"
#include "NavAreas/NavArea_Obstacle.h"
#include "NavMesh/RecastNavMesh.h"
#include "System/RTSBuildingGapSubsystem.h"
#include "Components/BoxComponent.h"
#include "Core/CollisionUtils.h"
#include "Net/UnrealNetwork.h"
#include "Widgets/UnitTimerWidget.h"
#include "Mass/Replication/UnitRegistryReplicator.h"
#include "Widgets/SquadHealthBar.h"
#include "EngineUtils.h"
#include "System/PlayerTeamSubsystem.h"
#include "Components/AudioComponent.h"
#include "NiagaraComponent.h"
#include <climits>
#include "Mass/Projectile/ProjectileVisualManager.h"
#include "MassCommonFragments.h"
#include "MassEntitySubsystem.h"
#include "MassEntityManager.h"
#include "Mass/UnitMassTag.h"
#include "Core/RTSDeathBlast.h"
#include "Mass/MassActorBindingComponent.h"
#include "MassSignalSubsystem.h"
#include "Mass/Signals/MySignals.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Characters/Unit/GASUnit.h"
#include "Mass/MassUnitVisualFragments.h"
#include "Mass/Replication/ReplicationSettings.h"
#include "MassReplicationFragments.h"
#include "System/AutoAbilitySubsystem.h"


// ---- Flying-building helpers -------------------------------------------------------------------
void AUnitBase::StartBuildingFlight(float InFlyHeight)
{
	if (!HasAuthority()) return;

	FlyHeight = InFlyHeight;   // replicated (AMassUnitBase) -> synced to the Mass fragment on all machines
	IsFlying = true;           // replicated -> HandleGroundAndHeight interps Z up to LastGroundLocation+FlyHeight

	// FIRST switch off avoidance and obstacle, only THEN CanMove. A building is many times
	// larger than a unit; as soon as it becomes movable, separation and
	// avoidance push it apart at full overlap and catapult it sideways. The
	// launch should only run in Z.
	SetUnitAvoidanceEnabled(false);
	EnableDynamicObstacle(false);

	CanMove = true;            // unlocks the movers + the Z-interp (StopMovement freeze excludes it otherwise)

	// Drop the navmesh obstacle so ground units can path under the lifted-off building.
	Multicast_UnregisterObstacle();

	// Fire SyncUnitBase: its handler removes FMassStateStopMovementTag now that CanMove is true.
	FMassEntityManager* EntityManager = nullptr;
	FMassEntityHandle EntityHandle;
	if (GetMassEntityData(EntityManager, EntityHandle))
	{
		if (UMassSignalSubsystem* SignalSubsystem = GetWorld() ? GetWorld()->GetSubsystem<UMassSignalSubsystem>() : nullptr)
		{
			SignalSubsystem->SignalEntity(UnitSignals::SyncUnitBase, EntityHandle);
		}
	}
}

void AUnitBase::MoveUnitToLocation(FVector WorldLocation, float MoveSpeed, float AcceptanceRadius)
{
	if (!HasAuthority()) return;

	FMassEntityManager* EntityManager = nullptr;
	FMassEntityHandle EntityHandle;
	if (!GetMassEntityData(EntityManager, EntityHandle) || !EntityManager) return;

	FMassMoveTargetFragment* MoveTarget = EntityManager->GetFragmentDataPtr<FMassMoveTargetFragment>(EntityHandle);
	if (!MoveTarget) return;

	UpdateMoveTarget(*MoveTarget, WorldLocation, MoveSpeed, GetWorld());
	MoveTarget->SlackRadius = AcceptanceRadius;

	// Put the unit into Run (sets actor state + Run tag, strips the other state tags). Arrival is the
	// 2D Dist check in the Run state processor -> it switches to Idle when X/Y reaches the target.
	SwitchEntityTagByState(UnitData::Run, UnitStatePlaceholder);
}

void AUnitBase::BeginLanding()
{
	if (!HasAuthority()) return;
	// Keep CanMove=true so HandleGroundAndHeight keeps running and smoothly interps Z down to the ground.
	IsFlying = false;
}

void AUnitBase::FinishLanding(bool bReRegisterObstacle)
{
	if (!HasAuthority()) return;
	IsFlying = false;
	CanMove = false;               // re-freeze the building in place
	AddStopMovementTagToEntity();  // stop the mover
	if (bReRegisterObstacle)
	{
		Multicast_RegisterBuildingAsObstacle(); // re-carve the navmesh hole at the new position
	}
}

bool AUnitBase::IsUnitAtLocation2D(FVector WorldLocation, float AcceptanceRadius) const
{
	return FVector::Dist2D(GetActorLocation(), WorldLocation) <= AcceptanceRadius;
}

void AUnitBase::SnapUnitToLocation2D(FVector WorldLocation)
{
	if (!HasAuthority()) return;

	SnapExecute(WorldLocation);

	// And the same on every client machine. The client keeps simulating its Mass entity
	// itself; if its move target is still at the old point, it drags the building away every
	// tick and replication brings it back - visible as jitter during landing.
	Multicast_SnapUnitToLocation2D(WorldLocation);
}

void AUnitBase::Multicast_SnapUnitToLocation2D_Implementation(FVector WorldLocation)
{
	// On the server the work is already done.
	if (HasAuthority()) return;

	SnapExecute(WorldLocation);
}

void AUnitBase::SnapExecute(FVector WorldLocation)
{
	FMassEntityManager* EntityManager = nullptr;
	FMassEntityHandle EntityHandle;
	if (!GetMassEntityData(EntityManager, EntityHandle) || !EntityManager) return;

	FTransformFragment* TransformFrag = EntityManager->GetFragmentDataPtr<FTransformFragment>(EntityHandle);
	if (!TransformFrag) return;

	// Only X/Y. Lowering is done by HandleGroundAndHeight via the fly height - whoever also sets Z
	// here leaves the building stuck in the ground.
	FTransform NewTransform = TransformFrag->GetTransform();
	FVector NewPosition = NewTransform.GetLocation();
	NewPosition.X = WorldLocation.X;
	NewPosition.Y = WorldLocation.Y;
	NewTransform.SetLocation(NewPosition);
	TransformFrag->SetTransform(NewTransform);

	SetActorLocation(NewPosition, false, nullptr, ETeleportType::TeleportPhysics);

	// The move target MUST be pulled along. If it stays on the old point, the
	// next mover tick immediately drags the building away from the indicator again.
	//
	// ONLY on the authority: UpdateMoveTarget and the SetDesiredAction called in it each have an
	// ensure against NM_Client. On the client both fired on every landing, and every ensure
	// does a stack walk including an error report - measured 1.1 s and 2.7 s. That was exactly the
	// hitch on landing. The client does not need the target anyway: its position comes from
	// replication, the transform and actor position above are enough for it.
	if (HasAuthority())
	{
		if (FMassMoveTargetFragment* MoveTarget = EntityManager->GetFragmentDataPtr<FMassMoveTargetFragment>(EntityHandle))
		{
			UpdateMoveTarget(*MoveTarget, NewPosition, 0.f, GetWorld());
			MoveTarget->SlackRadius = 1.f;
		}

		AddStopMovementTagToEntity();
	}
}

void AUnitBase::FlyUnitToLocationAndLand(FVector WorldLocation, float InFlyHeight, float MoveSpeed, float AcceptanceRadius, float DescendTime)
{
	if (!HasAuthority()) return;

	FlyLandTarget = WorldLocation;
	FlyLandAcceptance = AcceptanceRadius;
	FlyLandDescendTime = FMath::Max(0.1f, DescendTime);

	StartBuildingFlight(InFlyHeight);
	MoveUnitToLocation(WorldLocation, MoveSpeed, AcceptanceRadius);

	// Poll for arrival, then start the descend timer.
	GetWorldTimerManager().SetTimer(FlyLandArrivalTimer, this, &AUnitBase::PollFlyArrival, 0.2f, true);
}

void AUnitBase::PollFlyArrival()
{
	if (!HasAuthority() || !IsFlying)
	{
		GetWorldTimerManager().ClearTimer(FlyLandArrivalTimer);
		return;
	}

	if (IsUnitAtLocation2D(FlyLandTarget, FlyLandAcceptance) || GetUnitState() == UnitData::Idle)
	{
		GetWorldTimerManager().ClearTimer(FlyLandArrivalTimer);
		BeginLanding(); // start descending
		GetWorldTimerManager().SetTimer(FlyLandDescendTimer, this, &AUnitBase::FinishLandingDefault, FlyLandDescendTime, false);
	}
}

void AUnitBase::FinishLandingDefault()
{
	FinishLanding(true);
}
