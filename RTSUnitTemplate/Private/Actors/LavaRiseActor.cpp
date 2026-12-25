// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Actors/LavaRiseActor.h"
#include "Core/RTSLog.h"

#include "Characters/Unit/UnitBase.h"
#include "Engine/World.h"
#include "EngineUtils.h"

ALavaRiseActor::ALavaRiseActor()
{
	PrimaryActorTick.bCanEverTick = true;
	bReplicates = true;

	// The rise runs only on the server (Tick checks HasAuthority). Without movement replication
	// the client never gets the new height - the lava stood still there while it rose on the
	// server, and the damage seemed to come out of nowhere.
	SetReplicateMovement(true);
}

void ALavaRiseActor::BeginPlay()
{
	Super::BeginPlay();

	if (!LavaActor)
	{
		// No target set: raise itself. This way the lava can be built as ONE Blueprint
		// (rise logic + surface as a component) instead of wiring two actors in the level
		// - and the values live in the Blueprint instead of as instance overrides.
		LavaActor = this;
	}
}

void ALavaRiseActor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	// The rise is game state and belongs on the server. The movement of the lava surface
	// reaches the clients via its own replication.
	if (!HasAuthority() || !IsValid(LavaActor))
	{
		return;
	}

	UWorld* WorldPtr = GetWorld();
	if (!WorldPtr || WorldPtr->GetTimeSeconds() < StartDelaySeconds)
	{
		return;
	}

	if (RisenSoFar < MaxRise)
	{
		// Rising and pausing alternately. The pause is intentional: the player gets time to
		// rebuild, and the following surge is therefore clearly noticeable.
		if (RisePhaseSeconds > 0.f)
		{
			PhaseTime += DeltaSeconds;
			if (bInPause)
			{
				if (PhaseTime >= CurrentPauseDuration)
				{
					bInPause = false;
					PhaseTime = 0.f;
					PauseBonus += SpeedBoostPerPause;
				}
			}
			else if (PhaseTime >= RisePhaseSeconds)
			{
				bInPause = true;
				PhaseTime = 0.f;
				CurrentPauseDuration = FMath::FRandRange(PauseSecondsMin, FMath::Max(PauseSecondsMin, PauseSecondsMax));
			}
		}

		if (!bInPause)
		{
			// The speed grows with the RISING TIME already elapsed - pauses don't
			// count. If world time were used here, the lava would have gotten waiting time and pauses as
			// a free acceleration run and would race away after every pause.
			RiseTime += DeltaSeconds;
			float Tempo = RiseSpeed + PauseBonus + RiseAcceleration * RiseTime;
			if (MaxRiseSpeed > 0.f)
			{
				Tempo = FMath::Min(Tempo, MaxRiseSpeed);
			}
			const float StepDelta = FMath::Min(Tempo * DeltaSeconds, MaxRise - RisenSoFar);
			FVector BuildingLocation = LavaActor->GetActorLocation();
			BuildingLocation.Z += StepDelta;
			LavaActor->SetActorLocation(BuildingLocation);
			RisenSoFar += StepDelta;
		}
	}

	TimeSinceCheck += DeltaSeconds;
	if (TimeSinceCheck < KillCheckInterval)
	{
		return;
	}
	TimeSinceCheck = 0.f;

	KillEngulfed(LavaActor->GetActorLocation().Z);
}

void ALavaRiseActor::KillEngulfed(float SurfaceZ)
{
	UWorld* WorldPtr = GetWorld();
	if (!WorldPtr)
	{
		return;
	}

	const float Threshold = SurfaceZ - KillDepth;

	for (TActorIterator<AUnitBase> It(WorldPtr); It; ++It)
	{
		AUnitBase* UnitActor = *It;
		if (!IsValid(UnitActor))
		{
			continue;
		}

		// A unit's reference point is its CAPSULE CENTER, not its foot. Holding the center
		// against the surface lets it die only when the lava is up to its
		// hip - about 88 units too late for a standard capsule. Visible
		// surface and damage thus visibly diverged.
		const float FootZ = UnitActor->GetMassActorLocation().Z - UnitActor->GetSimpleCollisionHalfHeight();
		if (FootZ >= Threshold)
		{
			continue;
		}

		if (OnlyTeamIds.Num() > 0 && !OnlyTeamIds.Contains(UnitActor->TeamId))
		{
			continue;
		}

		// Deliberately SetHealth instead of KillSilently: the lava should trigger the normal death
		// effects. KillSilently explicitly suppresses them.
		// DeadEffectsExecuted is the flag the unit itself sets against dying twice
		// - so an already sunk unit is not touched again every half
		// second.
		if (!UnitActor->DeadEffectsExecuted)
		{
			UnitActor->SetHealth(0.f);
		}
	}
}
