// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "MassEntityHandle.h"
#include "Subsystems/WorldSubsystem.h"
#include "RTSDeathBlast.generated.h"

class AUnitBase;

/**
 * Damage and push of death explosions (13.12.2026).
 *
 * A unit that explodes when it dies (it has a DeathShockwaveMaterial: buildings, vehicles) hurts the units around it
 * and shoves them away from the blast - EVERY team, own and allied units included. Reach, damage and push follow the
 * size of the explosion (ScaleDeadVFX, the same measure that sizes the explosion and the shock wave), and they go off
 * together with the material shock wave (DeathShockwaveDelay / HideActorTime).
 *
 * Server only: damage goes through the attributes (shield first, then health, armor reduces it but never below
 * rts.DeathBlast.MinDamageFraction); the push moves the Mass transform (XY, along the navmesh), which replicates like
 * every other movement. Buildings are neither damaged nor pushed. Flying units only if the blast reaches their height.
 *
 * Tuning with the rts.DeathBlast.* console variables; rts.DeathBlast.Enable 0 switches it off, rts.DeathBlast.Debug 1
 * draws the reach and logs [DeathBlast] lines.
 */
UCLASS()
class RTSUNITTEMPLATE_API URTSDeathBlastSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	/** Called by the dying unit on the server (AUnitBase::DeadMultiCast). Does nothing for units without an explosion. */
	static void QueueFromDeath(AUnitBase& DeadUnit);

	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override { RETURN_QUICK_DECLARE_CYCLE_STAT(URTSDeathBlastSubsystem, STATGROUP_Tickables); }
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override
	{
		return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
	}

private:
	struct FPendingBlast
	{
		double FireTime = 0.0;
		TWeakObjectPtr<AUnitBase> Source;
		FVector Location = FVector::ZeroVector;
		/** Largest axis of ScaleDeadVFX of the dead unit. */
		float Size = 1.f;
		/** Footprint radius and half height of the dead unit: the blast reaches from its EDGE, not from its centre
		 *  (a main base is ~500 uu wide and its centre ~900 uu above the ground). */
		float SourceRadius = 0.f;
		float SourceHalfHeight = 0.f;
	};

	struct FActivePush
	{
		FMassEntityHandle Entity;
		/** Horizontal speed now (uu/s); decays linearly to zero over the push time. */
		FVector2D Velocity = FVector2D::ZeroVector;
		float Remaining = 0.f;
		float Duration = 0.f;
	};

	void Detonate(const FPendingBlast& Blast);
	void AddPush(const FMassEntityHandle Entity, const FVector2D& Direction, float Distance);
	void TickPushes(float DeltaTime);

	TArray<FPendingBlast> Pending;
	TArray<FActivePush> Pushes;
};
