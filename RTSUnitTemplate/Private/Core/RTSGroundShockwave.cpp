// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Core/RTSGroundShockwave.h"
#include "Actors/Projectile.h"
#include "Characters/Unit/PerformanceUnit.h"
#include "Components/DecalComponent.h"
#include "Kismet/GameplayStatics.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "MassEntityManager.h"
#include "MassActorSubsystem.h"
#include "Engine/World.h"

static TAutoConsoleVariable<int32> CVarRTS_DeathShockwaveMax(
	TEXT("rts.DeathShockwave.Max"),
	6,
	TEXT("Most ground shock wave decals (DeathShockwaveMaterial, projectile ImpactShockwaveMaterial) alive at once on this machine; further ones are skipped. 0 = off."),
	ECVF_Default);

namespace RTSGroundShockwave
{
	/** Decals alive right now (all worlds; stale entries drop out when their component dies). */
	static TArray<TWeakObjectPtr<UDecalComponent>> Live;

	void Spawn(UWorld* World, UMaterialInterface* Material, const FVector& Location, float Radius, float Duration, float Depth, float Strength, float RingWidth)
	{
		if (!World || !Material || World->GetNetMode() == NM_DedicatedServer)
		{
			return;
		}
		Live.RemoveAll([](const TWeakObjectPtr<UDecalComponent>& Decal) { return !Decal.IsValid(); });
		if (Live.Num() >= CVarRTS_DeathShockwaveMax.GetValueOnGameThread())
		{
			return;
		}
		// Decal X is the projection axis (pointing down), Y/Z span the ground; a little margin for the ring's soft edge.
		const FVector Size(Depth, Radius * 1.1f, Radius * 1.1f);
		UDecalComponent* Decal = UGameplayStatics::SpawnDecalAtLocation(World, Material, Size, Location, FRotator(-90.f, 0.f, 0.f), Duration + 0.2f);
		if (!Decal)
		{
			return;
		}
		Decal->SetFadeScreenSize(0.f);
		if (UMaterialInstanceDynamic* MID = Decal->CreateDynamicMaterialInstance())
		{
			MID->SetVectorParameterValue(TEXT("Center"), FLinearColor(Location.X, Location.Y, Location.Z, 0.f));
			MID->SetScalarParameterValue(TEXT("StartTime"), World->GetTimeSeconds());
			MID->SetScalarParameterValue(TEXT("Duration"), Duration);
			MID->SetScalarParameterValue(TEXT("MaxRadius"), Radius);
			MID->SetScalarParameterValue(TEXT("Strength"), Strength);
			MID->SetScalarParameterValue(TEXT("RingWidth"), RingWidth);
		}
		Live.Add(Decal);
	}

	void FireProjectileImpact(AActor* Shooter, TSubclassOf<AProjectile> ProjectileClass, const FVector& Location)
	{
		APerformanceUnit* PerfShooter = Cast<APerformanceUnit>(Shooter);
		const AProjectile* CDO = ProjectileClass ? ProjectileClass->GetDefaultObject<AProjectile>() : nullptr;
		if (!PerfShooter || !CDO || !CDO->ImpactShockwaveMaterial || !PerfShooter->HasAuthority())
		{
			return;
		}
		UWorld* World = PerfShooter->GetWorld();
		if (!World)
		{
			return;
		}

		// One wave per shell: an area shell reports a hit for every unit in its radius, plus the ground hit below.
		struct FRecentWave { FVector Location; double Time; TWeakObjectPtr<UWorld> World; };
		static TArray<FRecentWave> Recent;
		const double Now = World->GetTimeSeconds();
		Recent.RemoveAll([Now](const FRecentWave& W) { return !W.World.IsValid() || Now - W.Time > 0.3 || Now < W.Time; });
		const float MergeDistance = FMath::Max(150.f, CDO->ImpactShockwaveRadius * 0.5f);
		for (const FRecentWave& W : Recent)
		{
			if (W.World.Get() == World && FVector::DistSquared2D(W.Location, Location) <= FMath::Square(MergeDistance))
			{
				return;
			}
		}
		Recent.Add({ Location, Now, World });

		PerfShooter->MulticastGroundShockwave(CDO->ImpactShockwaveMaterial, Location, CDO->ImpactShockwaveRadius, CDO->ImpactShockwaveDuration,
			CDO->ImpactShockwaveStrength, CDO->ImpactShockwaveRingWidth, CDO->ImpactShockwaveDepth);
	}

	void FireProjectileImpact(const FMassEntityManager& EntityManager, FMassEntityHandle ShooterEntity, TSubclassOf<AProjectile> ProjectileClass, const FVector& Location)
	{
		const AProjectile* CDO = ProjectileClass ? ProjectileClass->GetDefaultObject<AProjectile>() : nullptr;
		if (!CDO || !CDO->ImpactShockwaveMaterial || !EntityManager.IsEntityActive(ShooterEntity))
		{
			return;
		}
		if (const FMassActorFragment* ActorFrag = EntityManager.GetFragmentDataPtr<FMassActorFragment>(ShooterEntity))
		{
			FireProjectileImpact(const_cast<AActor*>(ActorFrag->Get()), ProjectileClass, Location);
		}
	}
}
