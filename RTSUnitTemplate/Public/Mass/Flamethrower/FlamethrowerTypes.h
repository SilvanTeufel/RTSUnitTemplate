// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "MassEntityTypes.h"
#include "FlamethrowerTypes.generated.h"

class UMaterialInterface;
class USoundBase;

/**
 * Flamethrower attack of a unit (AUnitBase::Flamethrower). Replaces the projectile: while the unit attacks (Attack or
 * Pause state with its target in range) a flame burns towards the target and everything hostile inside the cone takes
 * damage and catches fire. Damage is server side (UFlamethrowerProcessor); the flame and the burning are drawn on every
 * machine from the replicated attack state, so nothing extra goes over the network.
 */
USTRUCT(BlueprintType)
struct RTSUNITTEMPLATE_API FFlamethrowerSettings
{
	GENERATED_BODY()

	/** Use the flamethrower instead of projectiles. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Flamethrower)
	bool bEnabled = false;

	/** Damage per second = AttackDamage / (AttackDuration + PauseDuration) x this, for every enemy in the cone. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Flamethrower, meta = (ClampMin = "0.0"))
	float DamageMultiplier = 1.f;

	/** Half opening angle of the cone (degrees). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Flamethrower, meta = (ClampMin = "1.0", ClampMax = "80.0"))
	float ConeHalfAngle = 16.f;

	/** The flame reaches this far past the target (uu), so units right behind it are hit too. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Flamethrower, meta = (ClampMin = "0.0"))
	float ReachBeyondTarget = 150.f;

	/** Seconds a unit keeps burning after the flame last touched it. 0 = no burning. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Flamethrower, meta = (ClampMin = "0.0"))
	float BurnDuration = 3.f;

	/** Burn damage per second as a fraction of the flame's damage per second. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Flamethrower, meta = (ClampMin = "0.0"))
	float BurnDamageFraction = 0.35f;

	/** Flying units can be hit (and set on fire). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Flamethrower)
	bool bAffectFlyingUnits = true;

	/**
	 * The nozzle is where Niagara_A (the unit's attack effect, e.g. the old flame at the barrel) sits, and it turns with
	 * the vertex turret like that effect did. Off, or no Niagara_A: MuzzleOffset.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Flamethrower)
	bool bMuzzleFromAttackEffect = true;

	/** Nozzle relative to the unit when there is no attack effect to take it from: X along the aim, Y right, Z up from the ground. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Flamethrower)
	FVector MuzzleOffset = FVector(140.f, 0.f, 90.f);

	/** Seconds the flame needs to grow out to its full length. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Flamethrower, meta = (ClampMin = "0.05"))
	float BuildUpTime = 0.45f;

	/** Width of the flame at its end (uu). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Flamethrower, meta = (ClampMin = "10.0"))
	float FlameWidth = 320.f;

	/** Flame material (M_Flamethrower_AH): additive, reads per-instance custom data 0 = intensity, 1 = seed, 2 = length. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Flamethrower)
	TObjectPtr<UMaterialInterface> FlameMaterial = nullptr;

	/** Played at the nozzle when the flame starts and every SoundInterval while it burns. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Flamethrower)
	TObjectPtr<USoundBase> FlameSound = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Flamethrower, meta = (ClampMin = "0.1"))
	float SoundInterval = 1.2f;
};

/** Runtime state of a flamethrower unit (only on units with FFlamethrowerSettings::bEnabled). */
USTRUCT()
struct RTSUNITTEMPLATE_API FMassFlamethrowerFragment : public FMassFragment
{
	GENERATED_BODY()

	/** Settings copied from the actor on first use. */
	bool bInitialized = false;
	float ConeCos = 0.96f;
	float ReachBeyondTarget = 150.f;
	float DamageMultiplier = 1.f;
	/** Damage of one shot of the unit's projectile when that one does not use the AttackDamage attribute; < 0 = use it. */
	float FixedDamagePerHit = -1.f;
	float BurnDuration = 3.f;
	float BurnDamageFraction = 0.35f;
	bool bAffectFlyingUnits = true;
	FVector MuzzleOffset = FVector(140.f, 0.f, 90.f);
	/** Nozzle in actor space (from Niagara_A), turned with the vertex turret. */
	bool bHasLocalMuzzle = false;
	FVector LocalMuzzle = FVector::ZeroVector;
	float BuildUpTime = 0.45f;
	float FlameWidth = 320.f;
	TWeakObjectPtr<UMaterialInterface> Material;
	TWeakObjectPtr<USoundBase> Sound;
	float SoundInterval = 1.2f;
	float Seed = 0.f;

	/** Burning now (attack state, target in range). */
	bool bFlaming = false;
	/** 0..1, eases in and out so the flame does not pop. */
	float Intensity = 0.f;
	/** 0..1, how far the flame has grown out (BuildUpTime). */
	float Grow = 0.f;
	/** Length the flame grows to (nozzle to target + ReachBeyondTarget); Length is the part grown out. */
	float FullLength = 0.f;
	FVector Muzzle = FVector::ZeroVector;
	FVector Direction = FVector::ForwardVector;
	float Length = 0.f;

	/** Instance in UFlamethrowerSubsystem's flame ISM (this machine), INDEX_NONE = none. */
	int32 VisualInstance = INDEX_NONE;
	TWeakObjectPtr<UMaterialInterface> VisualMaterial;
	float NextSoundTime = 0.f;
};
