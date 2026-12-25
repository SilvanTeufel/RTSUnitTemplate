// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Actors/BossWaveSpawner.h"
#include "Core/RTSLog.h"

#include "Characters/Unit/UnitBase.h"
#include "GameModes/RTSGameModeBase.h"
#include "Core/UnitData.h"
#include "Net/UnrealNetwork.h"
#include "TimerManager.h"
#include "Components/SceneComponent.h"

ABossWaveSpawner::ABossWaveSpawner()
{
	PrimaryActorTick.bCanEverTick = false;
	bReplicates = true;

	// Without a root component the actor has no position, and AActor::IsNetRelevantFor cannot
	// determine the distance to the viewer. The network therefore warned in EVERY
	// relevancy tick ("has no root component in AActor::IsNetRelevantFor") and flooded the log.
	// The spawner stands at a fixed point of the map anyway - an empty scene component
	// as root is enough and costs nothing.
	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Wurzel"));

	// It spawns waves for the whole map, so it is relevant for every player, regardless of
	// where its root is.
	bAlwaysRelevant = true;
}

void ABossWaveSpawner::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(ABossWaveSpawner, WaveIndex);
}

void ABossWaveSpawner::BeginPlay()
{
	Super::BeginPlay();

	if (!HasAuthority() || !bEnabled || BossClasses.Num() == 0)
	{
		return;
	}

	GetWorldTimerManager().SetTimer(WaveTimer, this, &ABossWaveSpawner::SpawnWave,
		FMath::Max(1.f, IntervalSeconds), true, FMath::Max(1.f, FirstWaveDelay));
	// A dead boss may be cleaned up long before its class comes again - note its level while it is there.
	GetWorldTimerManager().SetTimer(LevelTimer, this, &ABossWaveSpawner::RememberEarnedLevels, 5.f, true);

}

int32 ABossWaveSpawner::GetNextWaveLevel() const
{
	return FMath::Clamp(StartLevel + WaveIndex * LevelPerWave, 1, FMath::Max(1, MaxLevel));
}

void ABossWaveSpawner::SpawnWaveNow()
{
	SpawnWave();
}

void ABossWaveSpawner::SpawnWave()
{
	if (!HasAuthority() || BossClasses.Num() == 0)
	{
		return;
	}

	ARTSGameModeBase* GameMode = Cast<ARTSGameModeBase>(GetWorld()->GetAuthGameMode());
	if (!GameMode)
	{
		return;
	}

	const int32 UnitLevel = GetNextWaveLevel();
	int32 Set = 0;
	RememberEarnedLevels();

	for (int32 i = 0; i < FMath::Max(1, BossesPerWave); ++i)
	{
		TSubclassOf<AUnitBase> Class = BossClasses[NextBossIndex(i)];
		if (!Class)
		{
			continue;
		}

		// Spawn via the GameMode so the unit ends up in AllUnits - otherwise
		// neither the victory check nor the selection sees the boss.
		FUnitSpawnParameter Parameter;
		Parameter.UnitBaseClass = Class;
		Parameter.UnitCount = 1;
		Parameter.State = UnitData::PatrolRandom;
		Parameter.StatePlaceholder = UnitData::PatrolRandom;
		Parameter.WaypointTag = WaypointTag;
		Parameter.TeamId = TeamId;
		Parameter.CanBeSelected = false;

		const FVector Spread(FMath::FRandRange(-SpawnRadius, SpawnRadius),
		                       FMath::FRandRange(-SpawnRadius, SpawnRadius), 0.f);
		AUnitBase* Boss = GameMode->SpawnSingleUnit(Parameter, GetActorLocation() + Spread,
			nullptr, TeamId, nullptr);

		if (Boss)
		{
			const int32* Earned = bKeepEarnedLevel ? EarnedLevels.Find(Class.Get()) : nullptr;
			RaiseToLevel(Boss, FMath::Max(UnitLevel, Earned ? *Earned : 0));
			SpawnedBosses.Add(Boss);
			++Set;
		}
	}

	// Companions of the same wave - see EscortClasses. They get the boss's level, so that
	// the wave grows as a whole and not only its leader.
	int32 Companion = 0;
	if (EscortClasses.Num() > 0 && EscortsPerWave > 0)
	{
		const int32 ItemAmount = FMath::Clamp(EscortsPerWave + WaveIndex * EscortsAddedPerWave,
			0, FMath::Max(0, MaxEscortsPerWave));

		for (int32 i = 0; i < ItemAmount; ++i)
		{
			TSubclassOf<AUnitBase> Class = EscortClasses[(WaveIndex + i) % EscortClasses.Num()];
			if (!Class)
			{
				continue;
			}

			FUnitSpawnParameter Parameter;
			Parameter.UnitBaseClass = Class;
			Parameter.UnitCount = 1;
			Parameter.State = UnitData::PatrolRandom;
			Parameter.StatePlaceholder = UnitData::PatrolRandom;
			Parameter.WaypointTag = WaypointTag;
			Parameter.TeamId = TeamId;
			Parameter.CanBeSelected = false;

			const FVector Spread(FMath::FRandRange(-SpawnRadius, SpawnRadius),
			                       FMath::FRandRange(-SpawnRadius, SpawnRadius), 0.f);
			AUnitBase* UnitActor = GameMode->SpawnSingleUnit(Parameter, GetActorLocation() + Spread,
				nullptr, TeamId, nullptr);

			if (UnitActor)
			{
				RaiseToLevel(UnitActor, UnitLevel);
				++Companion;
			}
		}
	}

	++WaveIndex;
}

int32 ABossWaveSpawner::NextBossIndex(int32 Slot)
{
	if (!bRandomBossOrder)
	{
		return (WaveIndex + Slot) % BossClasses.Num();
	}
	// Shuffle bag: each boss exactly once per pass - and at the pass boundary not the
	// same one twice in a row.
	if (BossOrder.Num() == 0)
	{
		for (int32 Idx = 0; Idx < BossClasses.Num(); ++Idx)
		{
			BossOrder.Add(Idx);
		}
		for (int32 Idx = BossOrder.Num() - 1; Idx > 0; --Idx)
		{
			BossOrder.Swap(Idx, FMath::RandRange(0, Idx));
		}
		if (BossOrder.Num() > 1 && BossOrder.Last() == LastBossIndex)
		{
			BossOrder.Swap(BossOrder.Num() - 1, 0);
		}
	}
	LastBossIndex = BossOrder.Pop(EAllowShrinking::No);
	return LastBossIndex;
}

void ABossWaveSpawner::RememberEarnedLevels()
{
	// Dead bosses stay valid until they are cleaned up; read every one that is still there.
	for (int32 i = SpawnedBosses.Num() - 1; i >= 0; --i)
	{
		const AUnitBase* Boss = SpawnedBosses[i].Get();
		if (!IsValid(Boss))
		{
			SpawnedBosses.RemoveAt(i);
			continue;
		}
		int32& Level = EarnedLevels.FindOrAdd(Boss->GetClass());
		Level = FMath::Max(Level, Boss->LevelData.CharacterLevel);
	}
}

void ABossWaveSpawner::RaiseToLevel(AUnitBase* UnitActor, int32 TargetLevel) const
{
	if (!UnitActor)
	{
		return;
	}

	// LevelUp() only advances if there is enough experience, and subtracts it afterwards.
	// Therefore refill before every step; AutoLevelUp also invests the talent points,
	// otherwise the boss would be high level but not stronger.
	int32 Steps = 0;
	while (UnitActor->LevelData.CharacterLevel < TargetLevel && Steps < 500)
	{
		UnitActor->LevelData.Experience =
			UnitActor->LevelUpData.ExperiencePerLevel * (UnitActor->LevelData.CharacterLevel + 1) + 1;
		const int32 PreviousValue = UnitActor->LevelData.CharacterLevel;
		UnitActor->AutoLevelUp();
		if (UnitActor->LevelData.CharacterLevel == PreviousValue)
		{
			// MaxCharacterLevel reached - further attempts would only spin.
			break;
		}
		++Steps;
	}

}
