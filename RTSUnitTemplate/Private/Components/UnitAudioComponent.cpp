// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Components/UnitAudioComponent.h"
#include "Core/RTSLog.h"
#include "Characters/Unit/UnitBase.h"
#include "Components/AudioComponent.h"
#include "Kismet/GameplayStatics.h"
#include "NiagaraComponent.h"
#include "TimerManager.h"

UUnitAudioComponent::UUnitAudioComponent()
{
	PrimaryComponentTick.bCanEverTick = false;
	SetIsReplicatedByDefault(false);
}

AUnitBase* UUnitAudioComponent::GetUnit() const
{
	return GetOuterAUnitBase();
}

void UUnitAudioComponent::StartPolling()
{
	AUnitBase* Unit = GetUnit();
	if (!Unit)
	{
		return;
	}
	// Movement loop sound: local only, polled - a few hundred cheap timer calls instead of a per-frame tick.
	if (Unit->MovementLoopSound && Unit->GetNetMode() != NM_DedicatedServer)
	{
		MovementSoundLastLocation = Unit->GetActorLocation();
		Unit->GetWorldTimerManager().SetTimer(MovementSoundTimer, this, &UUnitAudioComponent::UpdateMovementSound,
			MovementSoundInterval, true, FMath::FRandRange(0.05f, MovementSoundInterval));
	}
	// Boss roar: local only, polled like the movement sound.
	if (Unit->RoarSound && Unit->GetNetMode() != NM_DedicatedServer)
	{
		Unit->GetWorldTimerManager().SetTimer(RoarTimer, this, &UUnitAudioComponent::UpdateRoar, RoarPollInterval, true,
			FMath::FRandRange(0.1f, RoarPollInterval));
	}
}

void UUnitAudioComponent::UpdateMovementSound()
{
	AUnitBase* Unit = GetUnit();
	if (!Unit)
	{
		return;
	}
	if (!Unit->MovementLoopSound || Unit->GetUnitState() == UnitData::Dead)
	{
		SetMovementSoundOn(false);
		if (Unit->GetUnitState() == UnitData::Dead)
		{
			Unit->GetWorldTimerManager().ClearTimer(MovementSoundTimer);
		}
		return;
	}

	const FVector Location = Unit->GetMassActorLocation();
	const float Speed = FVector::Dist2D(Location, MovementSoundLastLocation) / MovementSoundInterval;
	MovementSoundLastLocation = Location;

	bool bWant = false;
	if (Unit->bMovementSoundFollowsNiagara)
	{
		auto Shown = [](const UNiagaraComponent* N)
		{
			return N && N->GetAsset() && !N->bHiddenInGame && N->IsVisible();
		};
		bWant = Shown(Unit->Niagara_A) || Shown(Unit->Niagara_B);
	}
	else
	{
		bWant = Speed > Unit->MovementSoundMinSpeed;
	}
	if (bWant && !Unit->CanLocalPlayerPerceiveEffect(Location))
	{
		bWant = false;
	}
	SetMovementSoundOn(bWant);
}

void UUnitAudioComponent::UpdateRoar()
{
	AUnitBase* Unit = GetUnit();
	if (!Unit)
	{
		return;
	}
	if (!Unit->RoarSound || Unit->GetUnitState() == UnitData::Dead)
	{
		Unit->GetWorldTimerManager().ClearTimer(RoarTimer);
		return;
	}
	const UWorld* World = Unit->GetWorld();
	if (!World)
	{
		return;
	}
	const double Now = World->GetTimeSeconds();
	if (!Unit->CanLocalPlayerPerceiveEffect(Unit->GetMassActorLocation()))
	{
		return;
	}
	// Seen again after at least 20 s out of sight (or for the first time): announce itself.
	const bool bJustSeen = Now - LastPerceivedTime > 20.0;
	LastPerceivedTime = Now;
	if (bJustSeen && Unit->bRoarOnSight)
	{
		PlayRoar();
		return;
	}

	const UnitData::EState State = Unit->GetUnitState();
	const bool bFighting = State == UnitData::Attack || State == UnitData::Pause || State == UnitData::Chase
		|| State == UnitData::IsAttacked || State == UnitData::ContinousAttack || State == UnitData::Casting;
	if (bFighting && Now >= NextRoarTime)
	{
		PlayRoar();
	}
}

void UUnitAudioComponent::PlayRoar()
{
	AUnitBase* Unit = GetUnit();
	if (!Unit || !Unit->RoarSound || Unit->GetNetMode() == NM_DedicatedServer || !Unit->GetWorld())
	{
		return;
	}
	const double Now = Unit->GetWorld()->GetTimeSeconds();
	NextRoarTime = Now + FMath::FRandRange(Unit->RoarIntervalMin, FMath::Max(Unit->RoarIntervalMin, Unit->RoarIntervalMax));
	if (!Unit->CanLocalPlayerPerceiveEffect(Unit->GetMassActorLocation()))
	{
		return;
	}
	// The first roar the player hears is FirstRoarSound (if set), later it comes back now and then among the others.
	USoundBase* Sound = Unit->RoarSound;
	if (Unit->FirstRoarSound && (!bFirstRoarPlayed || FMath::FRand() < Unit->FirstRoarRepeatChance))
	{
		Sound = Unit->FirstRoarSound;
	}
	bFirstRoarPlayed = true;
	UGameplayStatics::SpawnSoundAttached(Sound, Unit->GetRootComponent(), NAME_None, FVector::ZeroVector,
		EAttachLocation::KeepRelativeOffset, /*bStopWhenAttachedToDestroyed*/ false, Unit->RoarVolume, FMath::FRandRange(0.95f, 1.05f));
}

void UUnitAudioComponent::SetMovementSoundOn(bool bOn)
{
	AUnitBase* Unit = GetUnit();
	if (!Unit || bOn == bMovementSoundOn)
	{
		return;
	}
	bMovementSoundOn = bOn;
	if (bOn)
	{
		if (!MovementAudio)
		{
			MovementAudio = UGameplayStatics::SpawnSoundAttached(Unit->MovementLoopSound, Unit->GetRootComponent(), NAME_None,
				FVector::ZeroVector, EAttachLocation::KeepRelativeOffset, /*bStopWhenAttachedToDestroyed*/ true,
				Unit->MovementLoopVolume, 1.f, 0.f, nullptr, nullptr, /*bAutoDestroy*/ false);
			if (!MovementAudio)
			{
				return;
			}
			MovementAudio->Stop();
		}
		MovementAudio->FadeIn(Unit->MovementSoundFadeSeconds, Unit->MovementLoopVolume, FMath::FRandRange(0.f, 2.f));
	}
	else if (MovementAudio && MovementAudio->IsPlaying())
	{
		MovementAudio->FadeOut(Unit->MovementSoundFadeSeconds, 0.f);
	}
}
