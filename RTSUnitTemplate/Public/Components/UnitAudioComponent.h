// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "UnitAudioComponent.generated.h"

class AUnitBase;
class UAudioComponent;

/**
 * Local unit audio (22.12.2026, moved unchanged out of AUnitBase): the movement loop sound and the boss roar.
 *
 * Runtime state only - the tuning (MovementLoopSound, RoarSound, volumes, intervals, ...) stays on AUnitBase, so no
 * Blueprint value moves. The unit creates this component in BeginPlay when it has a movement or roar sound and is not
 * a dedicated server; it is never part of a Blueprint or the CDO and is not replicated (purely local, like before).
 */
UCLASS(ClassGroup = (RTSUnitTemplate), Within = UnitBase)
class RTSUNITTEMPLATE_API UUnitAudioComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	UUnitAudioComponent();

	/** Starts the polling timers (what AUnitBase::BeginPlay did before). */
	void StartPolling();

	/** Plays the roar now (local, if the player can perceive the unit). */
	void PlayRoar();

private:
	AUnitBase* GetUnit() const;

	void UpdateMovementSound();
	void SetMovementSoundOn(bool bOn);
	void UpdateRoar();

	FTimerHandle RoarTimer;
	double NextRoarTime = 0.0;
	double LastPerceivedTime = -1000.0;
	bool bFirstRoarPlayed = false;
	static constexpr float RoarPollInterval = 0.5f;

	UPROPERTY(Transient)
	TObjectPtr<UAudioComponent> MovementAudio = nullptr;
	FTimerHandle MovementSoundTimer;
	FVector MovementSoundLastLocation = FVector::ZeroVector;
	bool bMovementSoundOn = false;
	static constexpr float MovementSoundInterval = 0.2f;
};
