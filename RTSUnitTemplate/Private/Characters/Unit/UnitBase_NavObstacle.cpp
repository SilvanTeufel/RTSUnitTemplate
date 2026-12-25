// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AUnitBase: navigation obstacle registration of standing units (split from UnitBase.cpp, 22.12.2026 - no logic change).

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


void AUnitBase::Multicast_RegisterBuildingAsObstacle_Implementation()
{
	if (IsValid(NavObstacleProxy))
	{
		return;
	}

	UWorld* World = GetWorld();
	if (!World) return;

	FBox BoundsBox;

	if (BoxCollisionComponent) {
		BoundsBox = BoxCollisionComponent->Bounds.GetBox();
	}
	else if (UBoxComponent* TaggedBox = FCollisionUtils::FindTaggedBoxComponent(this))
	{
		BoundsBox = TaggedBox->Bounds.GetBox();
	}
	else
	{
		// Try to find a capsule collision component first…
		UCapsuleComponent* Capsule = FindComponentByClass<UCapsuleComponent>();

		if (Capsule)
		{
			// Pull radius & half‑height (accounting for scale)
			float Radius = Capsule->GetScaledCapsuleRadius();
			const float HalfHeight = Capsule->GetScaledCapsuleHalfHeight();
			const FVector Center = Capsule->GetComponentLocation();

			if (const UMassActorBindingComponent* BindingComponent = FindComponentByClass<UMassActorBindingComponent>())
			{
				Radius += BindingComponent->AdditionalCapsuleRadius;
			}

			// Build an FBox from center±extent
			const FVector Extents = FVector(Radius, Radius, HalfHeight);
			BoundsBox = FBox(Center - Extents, Center + Extents);
		}
		else
		{
			// Fallback to component bounding box
			BoundsBox = GetComponentsBoundingBox(true);
			if (!BoundsBox.IsValid)
			{
				return;
			}
		}
	}

	// 2. Pad the bounds slightly to ensure full coverage
	// Ensure PaddedBounds remains valid even with negative padding
	FBox PaddedBounds = BoundsBox.ExpandBy(NavObstaclePadding);
	if (!PaddedBounds.IsValid)
	{
		PaddedBounds = FBox(BoundsBox.GetCenter(), BoundsBox.GetCenter());
	}
	const FVector Center = PaddedBounds.GetCenter();
	FVector Extent = PaddedBounds.GetExtent();
	
	// Ensure Extent is non-negative
	Extent.X = FMath::Max(0.0f, Extent.X);
	Extent.Y = FMath::Max(0.0f, Extent.Y);
	Extent.Z = FMath::Max(0.0f, Extent.Z);

	// Skip degenerate (empty-bounds) obstacles. When the source bounds were invalid the box
	// collapses to ~zero extent; spawning the proxy + NavModifier then only emits the
	// "Empty bounds, ignoring NavModifierComponent" warning and triggers a wasted navoctree
	// dirty/rebuild on every placement (a contributor to the placement hitch). Nothing to register.
	if (Extent.X < 1.0f && Extent.Y < 1.0f)
	{
		return;
	}

	// 3. Spawn a dedicated, lightweight actor to hold the nav modifier
	NavObstacleProxy = World->SpawnActor<AActor>();
	if (!NavObstacleProxy)
	{
		return;
	}
	
	// 4. Create and configure the Box Component for the volume
	UBoxComponent* BoxComp = NewObject<UBoxComponent>(NavObstacleProxy);
	BoxComp->SetWorldLocation(Center);
	BoxComp->SetBoxExtent(Extent, false);
	BoxComp->SetCollisionEnabled(ECollisionEnabled::NoCollision);

	NavObstacleProxy->SetRootComponent(BoxComp);
	BoxComp->RegisterComponent();

	// 5. Create and configure the Nav Modifier Component
	UNavModifierComponent* ModComp = NewObject<UNavModifierComponent>(NavObstacleProxy);
	ModComp->SetAreaClass(UNavArea_Obstacle::StaticClass());
	ModComp->FailsafeExtent = Extent;
	ModComp->RegisterComponent();

	// 6. Mark the area dirty to force a navmesh rebuild
	if (UNavigationSystemV1* NavSys = FNavigationSystem::GetCurrent<UNavigationSystemV1>(World))
	{
		NavSys->AddDirtyArea(PaddedBounds, ENavigationDirtyFlag::All);
	}

	// 7. Narrow gaps to neighbouring buildings get a size tier (URTSBuildingGapSubsystem): too wide units path around.
	if (URTSBuildingGapSubsystem* Gaps = World->GetSubsystem<URTSBuildingGapSubsystem>())
	{
		Gaps->AddObstacle(this, PaddedBounds);
	}

	// 8. Roads and pipelines that now run through this building are routed around it (server).
	if (HasAuthority())
	{
		if (ULogisticsSubsystem* Logistics = World->GetSubsystem<ULogisticsSubsystem>())
		{
			Logistics->NotifyObstaclePlaced(this, PaddedBounds);
		}
	}
}

float AUnitBase::GetCollisionRadiusInDirection(const FVector& Direction) const
{
	UBoxComponent* TargetedBox = BoxCollisionComponent;
	if (!TargetedBox)
	{
		TargetedBox = FCollisionUtils::FindTaggedBoxComponent(this);
	}

	if (TargetedBox) {
		const FVector BoxExtent = TargetedBox->GetUnscaledBoxExtent();
		// Use component rotation in case it's different from actor rotation
		FVector LocalDir = TargetedBox->GetComponentRotation().UnrotateVector(Direction);
		LocalDir.Z = 0.f;
		if (LocalDir.IsNearlyZero()) return 0.f;
		LocalDir.Normalize();
		return 1.0f / FMath::Max(FMath::Abs(LocalDir.X) / BoxExtent.X, FMath::Abs(LocalDir.Y) / BoxExtent.Y);
	}

	if (UCapsuleComponent* Capsule = GetCapsuleComponent())
	{
		return Capsule->GetScaledCapsuleRadius();
	}
	return 0.f;
}

void AUnitBase::Multicast_UnregisterObstacle_Implementation()
{
	if (IsValid(NavObstacleProxy))
	{
		// Get the bounds *before* destroying the actor
		const FBox BoundsToDirty = NavObstacleProxy->GetComponentsBoundingBox(true);

		if (UWorld* GapWorld = GetWorld())
		{
			if (URTSBuildingGapSubsystem* Gaps = GapWorld->GetSubsystem<URTSBuildingGapSubsystem>())
			{
				Gaps->RemoveObstacle(this);
			}
		}

		// Destroy our proxy actor
		NavObstacleProxy->Destroy();
		NavObstacleProxy = nullptr;

		// Mark the area dirty again so the navmesh can reclaim the space
		if (UWorld* World = GetWorld())
		{
			if (UNavigationSystemV1* NavSys = FNavigationSystem::GetCurrent<UNavigationSystemV1>(World))
			{
				NavSys->AddDirtyArea(BoundsToDirty, ENavigationDirtyFlag::All);
			}
		}
	}
}
