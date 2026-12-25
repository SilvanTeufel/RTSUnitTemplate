// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Blueprint/BossAoeBlueprintLibrary.h"

#include "Characters/Unit/UnitBase.h"
#include "Controller/PlayerController/ControllerBase.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"

void UBossAoeBlueprintLibrary::GetEnemyPlayerUnits(AUnitBase* Boss, TArray<AUnitBase*>& OutUnits)
{
	OutUnits.Reset();

	UWorld* WorldPtr = Boss ? Boss->GetWorld() : nullptr;
	if (!WorldPtr)
	{
		return;
	}

	for (FConstPlayerControllerIterator It = WorldPtr->GetPlayerControllerIterator(); It; ++It)
	{
		AControllerBase* PC = Cast<AControllerBase>(It->Get());
		if (!PC)
		{
			continue;
		}

		AUnitBase* UnitActor = PC->CameraUnitWithTag;
		if (!IsValid(UnitActor))
		{
			continue;
		}

		// Only enemies of the boss. Without this check a boss also targets allied
		// camera units as soon as several teams have one.
		if (UnitActor->TeamId == Boss->TeamId)
		{
			continue;
		}

		OutUnits.AddUnique(UnitActor);
	}
}

namespace
{
	/** Anchor plus the info whether it lies on a player. */
	struct FAnchor
	{
		FVector BuildingLocation = FVector::ZeroVector;
		bool bOnPlayer = false;
	};

	FAnchor AnchorDetermine(AUnitBase* Boss, float PlayerChance, bool bFallBackToChasedUnit)
	{
		FAnchor ResultValue;
		ResultValue.BuildingLocation = Boss->GetActorLocation();

		if (PlayerChance <= 0.f || FMath::FRand() > PlayerChance)
		{
			return ResultValue;
		}

		TArray<AUnitBase*> PlayerRef;
		UBossAoeBlueprintLibrary::GetEnemyPlayerUnits(Boss, PlayerRef);
		if (PlayerRef.Num() > 0)
		{
			ResultValue.BuildingLocation = PlayerRef[FMath::RandRange(0, PlayerRef.Num() - 1)]->GetActorLocation();
			ResultValue.bOnPlayer = true;
			return ResultValue;
		}

		// No controlled character there (pure RTS team, or camera unit not set yet):
		// then at least aim at the boss's current target instead of at itself.
		if (bFallBackToChasedUnit && IsValid(Boss->UnitToChase))
		{
			ResultValue.BuildingLocation = Boss->UnitToChase->GetActorLocation();
			ResultValue.bOnPlayer = true;
		}
		return ResultValue;
	}
}

FVector UBossAoeBlueprintLibrary::GetAoeSpawnLocation(AUnitBase* Boss, float Range,
                                                      float PlayerChance, float MinRadius,
                                                      float PlayerSpread)
{
	if (!IsValid(Boss))
	{
		return FVector::ZeroVector;
	}

	const FAnchor Anchor = AnchorDetermine(Boss, PlayerChance, true);

	const float Radius = Anchor.bOnPlayer
		? FMath::FRandRange(0.f, FMath::Max(0.f, PlayerSpread))
		: FMath::FRandRange(MinRadius, FMath::Max(MinRadius, Range));

	const FRotator DirectionVec(0.f, FMath::FRandRange(0.f, 360.f), 0.f);
	return Anchor.BuildingLocation + DirectionVec.Vector() * Radius;
}

FVector UBossAoeBlueprintLibrary::GetAoeAnchorLocation(AUnitBase* Boss, float PlayerChance,
                                                       bool bFallBackToChasedUnit)
{
	if (!IsValid(Boss))
	{
		return FVector::ZeroVector;
	}

	return AnchorDetermine(Boss, PlayerChance, bFallBackToChasedUnit).BuildingLocation;
}
