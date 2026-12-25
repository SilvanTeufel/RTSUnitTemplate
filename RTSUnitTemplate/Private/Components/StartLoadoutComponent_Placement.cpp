// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// UStartLoadoutComponent: placement helpers and applying the loadout (split from StartLoadoutComponent.cpp, 22.12.2026 - no logic change).

#include "Components/StartLoadoutComponent.h"
#include "Core/RTSLog.h"
#include "GameModes/RTSGameModeBase.h"
#include "GameModes/ResourceGameMode.h"
#include "Components/StartLoadoutPlayerComponent.h"
#include "Widgets/StartLoadoutWidget.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "Characters/Unit/BuildingBase.h"
#include "Characters/Unit/UnitBase.h"
#include "PlayerStart/PlayerStartBase.h"
#include "Actors/WorkArea.h"
#include "Actors/Waypoint.h"
#include "AbilitySystemComponent.h"
#include "Abilities/GameplayAbility.h"
#include "Components/CapsuleComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/DataTable.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GAS/AttributeSetBase.h"
#include "HAL/IConsoleManager.h"
#include "NavigationSystem.h"
#include "TimerManager.h"
#include "GameStates/UpgradeGameState.h"
#include "GAS/AutoAbility.h"


// ---------------------------------------------------------------------------------------------------------------
// Spawning
// ---------------------------------------------------------------------------------------------------------------

namespace
{
	/**
	 * Half the width of a unit or building on the ground: its mesh (the Mass units draw it through instances, so
	 * the actor's own bounds are often empty) or its capsule. With bClass the class default, before it is spawned.
	 */
	float UnitRadius(const AUnitBase* Unit, bool bClass)
	{
		float Radius = 0.f;
		const USceneComponent* Root = Unit->GetRootComponent();
		const FVector RootScale = Root ? (bClass ? Root->GetRelativeScale3D() : Root->GetComponentScale()).GetAbs() : FVector::OneVector;
		if (const UCapsuleComponent* Capsule = Unit->GetCapsuleComponent())
		{
			Radius = Capsule->GetUnscaledCapsuleRadius() * FMath::Max(RootScale.X, RootScale.Y);
		}
		if (const UInstancedStaticMeshComponent* ISM = Unit->ISMComponent; ISM && ISM->GetStaticMesh())
		{
			const FVector Scale = bClass ? ISM->GetRelativeScale3D().GetAbs() * RootScale : ISM->GetComponentScale().GetAbs();
			const FBox Box = ISM->GetStaticMesh()->GetBoundingBox();
			// The mesh may sit off its pivot: the farthest corner from it counts.
			const float X = FMath::Max(FMath::Abs(Box.Min.X), FMath::Abs(Box.Max.X)) * Scale.X;
			const float Y = FMath::Max(FMath::Abs(Box.Min.Y), FMath::Abs(Box.Max.Y)) * Scale.Y;
			Radius = FMath::Max(Radius, FMath::Max(X, Y));
		}
		return Radius;
	}

	float FootprintRadius(const AActor* Actor)
	{
		if (const AUnitBase* Unit = Cast<AUnitBase>(Actor))
		{
			return UnitRadius(Unit, false);
		}
		FVector Origin, Extent;
		Actor->GetActorBounds(true, Origin, Extent);
		return FMath::Max(Extent.X, Extent.Y);
	}

	const UCapsuleComponent* ClassCapsule(TSubclassOf<AUnitBase> Class)
	{
		const AUnitBase* CDO = Class ? Class->GetDefaultObject<AUnitBase>() : nullptr;
		return CDO ? CDO->GetCapsuleComponent() : nullptr;
	}
}

void UStartLoadoutComponent::CollectObstacles()
{
	Obstacles.Reset();
	for (TActorIterator<AActor> It(GetWorld()); It; ++It)
	{
		AActor* Actor = *It;
		if (!IsValid(Actor))
		{
			continue;
		}
		// Buildings, resources and build spots - start buildings keep away from them; units move aside.
		if (Actor->IsA<ABuildingBase>() || Actor->IsA<AWorkArea>())
		{
			Obstacles.Add({ FVector2D(Actor->GetActorLocation()), FMath::Min(FootprintRadius(Actor), 3000.f) });
		}
	}
}

AUnitBase* UStartLoadoutComponent::FindMainBase(int32 TeamId, const FVector& Near) const
{
	ABuildingBase* Best = nullptr;
	for (TActorIterator<ABuildingBase> It(GetWorld()); It; ++It)
	{
		if (IsValid(*It) && It->TeamId == TeamId && It->IsBase
			&& (!Best || FVector::DistSquared2D(It->GetActorLocation(), Near) < FVector::DistSquared2D(Best->GetActorLocation(), Near)))
		{
			Best = *It;
		}
	}
	return Best;
}

bool UStartLoadoutComponent::ProjectToNav(const FVector& P, FVector& Out) const
{
	UNavigationSystemV1* Nav = FNavigationSystem::GetCurrent<UNavigationSystemV1>(GetWorld());
	FNavLocation Loc;
	if (Nav && Nav->ProjectPointToNavigation(P, Loc, FVector(150.f, 150.f, 2000.f)))
	{
		Out = Loc.Location;
		return true;
	}
	return false;
}

bool UStartLoadoutComponent::GroundAt(const FVector& P, FVector& Out) const
{
	FCollisionObjectQueryParams Objects;
	Objects.AddObjectTypesToQuery(ECC_WorldStatic);
	FCollisionQueryParams Params(TEXT("StartLoadoutGround"), true);
	FHitResult Hit;
	if (GetWorld()->LineTraceSingleByObjectType(Hit, P + FVector(0, 0, 5000.f), P - FVector(0, 0, 10000.f), Objects, Params))
	{
		// Not on a building: those are the obstacles, not the ground.
		if (Hit.GetActor() && Hit.GetActor()->IsA<AUnitBase>())
		{
			return false;
		}
		Out = Hit.ImpactPoint;
		return true;
	}
	return false;
}

bool UStartLoadoutComponent::FindBuildingSpot(const FVector& Centre, float CentreRadius, const FVector& Back, float Radius, FVector& Out) const
{
	// Rings around the main base, the side away from the enemy first; on the base's own level first (not down a cliff).
	FVector BaseNav;
	const bool bBaseLevel = ProjectToNav(Centre, BaseNav);
	for (int32 Pass = bBaseLevel ? 0 : 1; Pass < 2; ++Pass)
	for (int32 Ring = 0; Ring < 6; ++Ring)
	{
		const float Dist = CentreRadius + BuildingGap + Radius + Ring * (Radius + BuildingGap) * 0.8f;
		const int32 Steps = FMath::Clamp(FMath::RoundToInt(2.f * PI * Dist / (Radius * 0.9f)), 8, 48);
		float BestScore = MAX_flt;
		bool bFound = false;
		for (int32 s = 0; s < Steps; ++s)
		{
			const float Angle = 2.f * PI * s / Steps;
			const FVector Dir(FMath::Cos(Angle), FMath::Sin(Angle), 0.f);
			FVector Nav, Ground;
			if (!ProjectToNav(Centre + Dir * Dist, Nav) || FVector::Dist2D(Nav, Centre + Dir * Dist) > Radius * 0.5f
				|| !GroundAt(Nav, Ground) || (Pass == 0 && FMath::Abs(Ground.Z - BaseNav.Z) > FMath::Min(MaxHeightDifference * 1.5f, SameLevelMaxHeightDifference)))
			{
				continue;
			}
			// Flat: the ground under the footprint within MaxHeightDifference, and navmesh all around (no cliff edge).
			bool bOk = true;
			for (int32 k = 0; k < 8 && bOk; ++k)
			{
				const float A = 2.f * PI * k / 8.f;
				const FVector Edge = Ground + FVector(FMath::Cos(A), FMath::Sin(A), 0.f) * Radius * 0.85f;
				FVector EdgeGround, EdgeNav;
				bOk = GroundAt(Edge, EdgeGround) && FMath::Abs(EdgeGround.Z - Ground.Z) <= MaxHeightDifference
					&& ProjectToNav(Edge, EdgeNav) && FVector::Dist2D(EdgeNav, Edge) < 150.f;
			}
			for (const FObstacle& O : Obstacles)
			{
				bOk = bOk && FVector2D::Distance(O.Position, FVector2D(Ground)) >= O.Radius + Radius + BuildingGap;
			}
			if (!bOk)
			{
				continue;
			}
			const float Score = -FVector::DotProduct(Dir, Back);
			if (Score < BestScore)
			{
				BestScore = Score;
				Out = Ground;
				bFound = true;
			}
		}
		if (bFound)
		{
			return true;
		}
	}
	return false;
}

AUnitBase* UStartLoadoutComponent::SpawnAt(const FStartLoadoutCard& Card, const FVector& Ground, int32 TeamId, const FSpawnOptions& Options) const
{
	ARTSGameModeBase* GameMode = Cast<ARTSGameModeBase>(GetOwner());
	if (!GameMode || !Card.UnitClass)
	{
		return nullptr;
	}
	const AUnitBase* CDO = Card.UnitClass->GetDefaultObject<AUnitBase>();
	const UCapsuleComponent* Capsule = ClassCapsule(Card.UnitClass);
	const float HalfHeight = Capsule ? Capsule->GetScaledCapsuleHalfHeight() : 100.f;

	FUnitSpawnParameter Param;
	Param.UnitBaseClass = Card.UnitClass;
	Param.UnitCount = 1;
	// SpawnSingleUnit takes Z from UnitOffset alone.
	Param.UnitOffset = FVector(0.f, 0.f, Ground.Z + HalfHeight);
	Param.UnitMinRange = FVector::ZeroVector;
	Param.UnitMaxRange = FVector::ZeroVector;
	Param.State = Options.State != UnitData::None ? Options.State : (Card.State != UnitData::None ? Card.State.GetValue() : CDO->UnitState.GetValue());
	Param.StatePlaceholder = Options.State != UnitData::None ? Options.State : CDO->UnitStatePlaceholder.GetValue();
	Param.CanBeSelected = Options.bSelectable;
	AUnitBase* Unit = GameMode->SpawnSingleUnit(Param, FVector(Ground.X, Ground.Y, 0.f), nullptr, TeamId, Options.Waypoint);
	ChargeSupply(Unit);
	return Unit;
}

void UStartLoadoutComponent::PlaceExtraArmy(const FStartLoadoutSetRow& Set, const FVector& ArmyAnchor, const FVector& Forward, int32 TeamId,
	TArray<AUnitBase*>& OutUnits, const FSpawnOptions& Options) const
{
	// Left and right of the army, then further out.
	const FVector Side(-Forward.Y, Forward.X, 0.f);
	for (int32 i = 0; i < Set.ExtraArmy.Num(); ++i)
	{
		const float Offset = (i % 2 == 0 ? 1.f : -1.f) * (750.f + (i / 2) * 450.f);
		PlaceUnits(Set.ExtraArmy[i], ArmyAnchor + Side * Offset - Forward * 150.f, Forward, TeamId, OutUnits, Options);
	}
}

void UStartLoadoutComponent::PlaceUnits(const FStartLoadoutCard& Card, const FVector& Anchor, const FVector& Forward, int32 TeamId, TArray<AUnitBase*>& OutUnits,
	const FSpawnOptions& Options) const
{
	if (!Card.UnitClass || Card.Count <= 0)
	{
		return;
	}
	const UCapsuleComponent* Capsule = ClassCapsule(Card.UnitClass);
	const float Spacing = FMath::Max(UnitSpacing, Capsule ? Capsule->GetScaledCapsuleRadius() * 2.4f : 0.f);
	const FVector Right(-Forward.Y, Forward.X, 0.f);
	const int32 PerRow = FMath::Clamp(FMath::CeilToInt(FMath::Sqrt(float(Card.Count)) * 1.5f), 1, 8);
	int32 Spawned = 0;
	int32 OffNav = 0, Blocked = 0, OnGround = 0;
	TSet<int32> Used;
	// A grid in front of the anchor; spots off the navmesh (cliffs, water) are skipped. A second pass takes the plain
	// ground where the navmesh is missing - at match start it may still be building. While SameLevelZ is set (the start
	// of a match) both passes keep to the main base's level, so no unit starts on another plateau; only if that
	// leaves units without a spot, a last pass takes any level rather than losing them.
	int32 OtherLevel = 0, AnyLevel = 0;
	for (int32 Pass = 0; Pass < 3 && Spawned < Card.Count; ++Pass)
	{
		const bool bKeepLevel = SameLevelZ.IsSet() && Pass < 2;
		if (Pass == 2 && !SameLevelZ.IsSet())
		{
			break;
		}
		for (int32 Slot = 0; Slot < Card.Count * 8 && Spawned < Card.Count; ++Slot)
		{
			if (Used.Contains(Slot))
			{
				continue;
			}
			const int32 Row = Slot / PerRow;
			const int32 Col = Slot % PerRow;
			const FVector P = Anchor + Forward * (Row * Spacing) + Right * ((Col - (PerRow - 1) * 0.5f) * Spacing);
			FVector Spot;
			if (!ProjectToNav(P, Spot) || FVector::Dist2D(Spot, P) > Spacing * 0.5f)
			{
				if (Pass == 0 || !GroundAt(P, Spot))
				{
					OffNav += Pass == 0 ? 1 : 0;
					continue;
				}
				++OnGround;
			}
			if (bKeepLevel && FMath::Abs(Spot.Z - SameLevelZ.GetValue()) > SameLevelMaxHeightDifference)
			{
				OtherLevel += Pass == 0 ? 1 : 0;
				continue;
			}
			bool bFree = true;
			for (const FObstacle& O : Obstacles)
			{
				bFree = bFree && FVector2D::Distance(O.Position, FVector2D(Spot)) >= O.Radius + Spacing * 0.5f;
			}
			if (!bFree)
			{
				Blocked += Pass == 0 ? 1 : 0;
				continue;
			}
			if (AUnitBase* Unit = SpawnAt(Card, Spot, TeamId, Options))
			{
				Used.Add(Slot);
				OutUnits.Add(Unit);
				++Spawned;
				AnyLevel += Pass == 2 ? 1 : 0;
			}
		}
	}
}

bool UStartLoadoutComponent::FindTeamAnchor(int32 TeamId, FVector& OutCentre, float& OutRadius, FVector& OutForward) const
{
	// The team's main base (else its start) and the direction to the enemy: the other teams' bases, else their starts.
	UWorld* World = GetWorld();
	bool bFound = false;
	FVector Start = FVector::ZeroVector;
	for (TActorIterator<APlayerStartBase> It(World); It; ++It)
	{
		if (It->SelectableTeamId == TeamId)
		{
			Start = It->GetActorLocation();
			bFound = true;
			break;
		}
	}
	const AUnitBase* MainBase = FindMainBase(TeamId, Start);
	if (!bFound && !MainBase)
	{
		return false;
	}
	OutCentre = MainBase ? MainBase->GetActorLocation() : Start;
	OutRadius = MainBase ? FMath::Min(FootprintRadius(MainBase), 2500.f) : 300.f;

	FVector Enemy = FVector::ZeroVector;
	int32 Count = 0;
	for (TActorIterator<ABuildingBase> It(World); It; ++It)
	{
		if (IsValid(*It) && It->IsBase && It->TeamId != TeamId)
		{
			Enemy += It->GetActorLocation();
			++Count;
		}
	}
	if (Count == 0)
	{
		for (TActorIterator<APlayerStartBase> It(World); It; ++It)
		{
			if (It->SelectableTeamId != TeamId)
			{
				Enemy += It->GetActorLocation();
				++Count;
			}
		}
	}
	OutForward = Count > 0 ? (Enemy / Count - OutCentre).GetSafeNormal2D() : FVector::ZeroVector;
	if (OutForward.IsNearlyZero())
	{
		OutForward = FVector::ForwardVector;
	}
	return true;
}

void UStartLoadoutComponent::ApplyLoadout(ACameraControllerBase* PC, const FStartLoadoutFaction& Faction, const FStartLoadoutSetRow& Set)
{
	const int32 TeamId = PC->SelectableTeamId;
	UWorld* World = GetWorld();

	// The team's start and the direction to the enemy (the other teams' bases, else the middle of the map).
	FVector Start = PC->GetPawn() ? PC->GetPawn()->GetActorLocation() : FVector::ZeroVector;
	for (TActorIterator<APlayerStartBase> It(World); It; ++It)
	{
		if (It->SelectableTeamId == TeamId)
		{
			Start = It->GetActorLocation();
			break;
		}
	}
	AUnitBase* MainBase = FindMainBase(TeamId, Start);
	if (!MainBase && Faction.MainBase.UnitClass)
	{
		FVector Nav, Ground;
		if (ProjectToNav(Start, Nav) && GroundAt(Nav, Ground))
		{
			MainBase = SpawnAt(Faction.MainBase, Ground, TeamId);
			if (MainBase)
			{
				Obstacles.Add({ FVector2D(Ground), FootprintRadius(MainBase) });
			}
		}
	}
	const FVector Centre = MainBase ? MainBase->GetActorLocation() : Start;
	const float CentreRadius = MainBase ? FMath::Min(FootprintRadius(MainBase), 2500.f) : 300.f;

	// The start units stay on the main base's level (see PlaceUnits).
	SameLevelZ.Reset();
	{
		FVector BaseNav;
		if (ProjectToNav(Centre, BaseNav))
		{
			SameLevelZ = BaseNav.Z;
		}
	}
	ON_SCOPE_EXIT { SameLevelZ.Reset(); };

	FVector Enemy = FVector::ZeroVector;
	int32 EnemyCount = 0;
	for (TActorIterator<ABuildingBase> It(World); It; ++It)
	{
		if (IsValid(*It) && It->IsBase && It->TeamId != TeamId)
		{
			Enemy += It->GetActorLocation();
			++EnemyCount;
		}
	}
	Enemy = EnemyCount > 0 ? Enemy / EnemyCount : FVector::ZeroVector;
	FVector Forward = (Enemy - Centre).GetSafeNormal2D();
	if (Forward.IsNearlyZero())
	{
		Forward = FVector::ForwardVector;
	}

	// Buildings behind the base.
	for (const FStartLoadoutCard* Card : { &Set.Support, &Set.Tech, &Set.Production })
	{
		if (!Card->UnitClass)
		{
			continue;
		}
		const float Radius = FMath::Max(BuildingRadius, UnitRadius(Card->UnitClass->GetDefaultObject<AUnitBase>(), true));
		for (int32 i = 0; i < FMath::Max(1, Card->Count); ++i)
		{
			FVector Spot;
			if (!FindBuildingSpot(Centre, CentreRadius, -Forward, Radius, Spot))
			{
				break;
			}
			if (AUnitBase* Building = SpawnAt(*Card, Spot, TeamId))
			{
				Obstacles.Add({ FVector2D(Spot), FMath::Max(Radius, FootprintRadius(Building)) });
			}
		}
	}

	// Workers beside the base, the army in front of it.
	const FVector Side(-Forward.Y, Forward.X, 0.f);
	TArray<AUnitBase*> Units;
	PlaceUnits(Set.Workers, Centre + Side * (CentreRadius + 350.f) - Forward * 300.f, Forward, TeamId, Units);
	PlaceUnits(Set.Army, Centre + Forward * (CentreRadius + 500.f), Forward, TeamId, Units);
	PlaceExtraArmy(Set, Centre + Forward * (CentreRadius + 500.f), Forward, TeamId, Units);

	// The set's start bonus on every unit of it.
	ApplyBonusToSpawned(Units, Set.Bonus, TeamId);

	// Camera over the main base (08.12.2026, tester: the camera stayed at the PlayerStart, the base was elsewhere and
	// had to be found on the minimap). Keeps the camera's height.
	if (ACustomControllerBase* CustomPC = Cast<ACustomControllerBase>(PC))
	{
		const APawn* Pawn = PC->GetPawn();
		CustomPC->Multi_SetCamLocation(FVector(Centre.X, Centre.Y, Pawn ? Pawn->GetActorLocation().Z : Centre.Z));
	}
}
