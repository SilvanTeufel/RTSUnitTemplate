// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "MassEntityTypes.h"

class UWorld;
class AActor;
class AProjectile;
class UMaterialInterface;
struct FMassEntityManager;

/**
 * Ground shock wave drawn by a material instead of a particle system: a deferred decal whose material
 * (M_DeathShockwave_AH and its instances) draws a ring running outwards from Center and fading out.
 * Used by dying units (AUnitBase::SpawnDeathShockwave) and by projectile impacts (AProjectile::ImpactShockwaveMaterial).
 */
namespace RTSGroundShockwave
{
	/** Spawns the decal on THIS machine (cosmetic). Capped by rts.DeathShockwave.Max decals alive at once. */
	RTSUNITTEMPLATE_API void Spawn(UWorld* World, UMaterialInterface* Material, const FVector& Location, float Radius, float Duration, float Depth, float Strength, float RingWidth);

	/**
	 * SERVER: a projectile of ProjectileClass hit at Location - if its CDO has an ImpactShockwaveMaterial, every machine
	 * that can see the spot gets the wave (multicast through the shooter, APerformanceUnit::MulticastGroundShockwave).
	 * Several hits of one shell (area damage on several units, ground hit below the unit) close together in place and
	 * time make one wave only.
	 */
	RTSUNITTEMPLATE_API void FireProjectileImpact(AActor* Shooter, TSubclassOf<AProjectile> ProjectileClass, const FVector& Location);

	/** Same, the shooter given as its Mass entity (projectile processors). */
	RTSUNITTEMPLATE_API void FireProjectileImpact(const FMassEntityManager& EntityManager, FMassEntityHandle ShooterEntity, TSubclassOf<AProjectile> ProjectileClass, const FVector& Location);
}
