// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AProjectile: impact, heal, overlap, pierce and bounce (split from Projectile.cpp, 22.12.2026 - no logic change).

#include "Actors/Projectile.h"
#include "Core/RTSLog.h"
#include "Actors/EnergyWall.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "MassSignalSubsystem.h"
#include "Components/CapsuleComponent.h"
#include "Components/StaticMeshComponent.h"
#include "NiagaraFunctionLibrary.h"
#include "Kismet/GameplayStatics.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "DrawDebugHelpers.h"
#include "System/PlayerTeamSubsystem.h"
#include "Characters/Unit/UnitBase.h"
#include "Actors/EffectArea.h"
#include "Mass/Signals/MySignals.h"
#include "Net/UnrealNetwork.h"
#include "Widgets/UnitBaseHealthBar.h"
#include "Characters/Unit/PerformanceUnit.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Core/CollisionUtils.h"
#include "Mass/MassActorBindingComponent.h"
#include "Mass/Projectile/ProjectileVisualManager.h"
#include "System/AutoAbilitySubsystem.h"


namespace
{
	FVector ComputeImpactSurfaceXY(const FVector& IncomingLocation, const AActor* Target)
	{
		return FCollisionUtils::ComputeImpactSurfaceXY(nullptr, Target, IncomingLocation);
	}

	FRotator MakeFaceRotationXY(const FVector& From, const FVector& To)
	{
		FVector Dir(To.X - From.X, To.Y - From.Y, 0.f);
		Dir.Normalize();
		if (Dir.IsNearlyZero())
		{
			return FRotator::ZeroRotator;
		}
		return Dir.Rotation();
	}
}

void AProjectile::Impact(AActor* ImpactTarget)
{
	// Safety check at the start: only on the server, valid target and not yet hit
	if (!HasAuthority() || !ImpactTarget || PiercedActors.Contains(ImpactTarget)) return;

	AUnitBase* UnitToHit = Cast<AUnitBase>(ImpactTarget);
	if (UnitToHit && UnitToHit->TeamId == TeamId && !IsHealing && ImpactTarget != Target)
	{
		return; // Ignore hits on friendly units if not healing and not the intended target
	}

	// Mark target as hit
	PiercedActors.Add(ImpactTarget);

	// Trigger impact visuals only after the check
	ImpactEvent(GetActorLocation(), this, ImpactTarget, TeamId);

	AUnitBase* ShootingUnit = Cast<AUnitBase>(Shooter);

	if (!UnitToHit || !UnitToHit->IsUnitDetectable())
	{
		AEnergyWall* EnergyWall = Cast<AEnergyWall>(ImpactTarget);
		
		if (ShootingUnit && !EnergyWall)
		{
			ShootingUnit->ResetTarget();
			ShootingUnit->UnitToChase = nullptr;
		}

		if (EnergyWall)
		{
			if (APerformanceUnit* PerfShooter = Cast<APerformanceUnit>(ShootingUnit))
			{
				FVector SurfaceLoc = LastWallHitLocation;
				
				FTransform InstanceXform;
				if (ISMComponent && ISMComponent->IsValidInstance(InstanceIndex))
					ISMComponent->GetInstanceTransform(InstanceIndex, InstanceXform, true);
				else
					InstanceXform = GetActorTransform();
				
				SurfaceLoc.Z = InstanceXform.GetLocation().Z;

				const FVector FromLoc = ShootingUnit->GetMassActorLocation();
				const FRotator FaceRot = MakeFaceRotationXY(FromLoc, SurfaceLoc);
				
				PerfShooter->FireEffectsAtLocation(ImpactVFX, ImpactSound, ScaleImpactVFX, ScaleImpactSound, SurfaceLoc, 2.0f, FaceRot);
			}
		}
		return;
	}
	
	if(UnitToHit && ShootingUnit)
	{
		float NewDamage = Damage;
		// A bunker's shot for a loaded unit hits with that unit's attack values.
		const AUnitBase* DamageUnit = ShootingUnit->GetProjectileDamageSource(GetClass());
		if (UseAttributeDamage)
		{
			NewDamage = DamageUnit->Attributes->GetAttackDamage() - UnitToHit->Attributes->GetArmor();
			
			if(DamageUnit->IsDoingMagicDamage)
				NewDamage = DamageUnit->Attributes->GetAttackDamage() - UnitToHit->Attributes->GetMagicResistance();
		}else
		{
			NewDamage = Damage - UnitToHit->Attributes->GetArmor();
			
			if(DamageUnit->IsDoingMagicDamage)
				NewDamage = Damage - UnitToHit->Attributes->GetMagicResistance();
		}
		
		if (bDamageAsGameplayEffect)
			UnitToHit->ApplyDamageAsEffect(NewDamage);
		else if(UnitToHit->Attributes->GetShield() <= 0)
			UnitToHit->SetHealth_Implementation(UnitToHit->Attributes->GetHealth()-NewDamage);
		else
			UnitToHit->SetShield_Implementation(UnitToHit->Attributes->GetShield()-NewDamage);


			//UnitToHit->Attributes->SetAttributeShield(UnitToHit->Attributes->GetShield()-NewDamage);


		if(UnitToHit && UnitToHit->GetUnitState() == UnitData::Dead)
		{
			// Do Nothing
		}else if(UnitToHit && UnitToHit->TeamId != TeamId)
		{
			UnitToHit->ApplyInvestmentEffect(ProjectileEffect);
			UnitToHit->ApplyInvestmentEffect(ProjectileEffect2);
			UnitToHit->ApplyInvestmentEffect(ProjectileEffect3);
			ShootingUnit->IncreaseExperience();
		}
				
		if (UnitToHit->DefensiveAbilityID != EGASAbilityInputID::None)
		{
			UnitToHit->ActivateAbilityByInputID(UnitToHit->DefensiveAbilityID, UnitToHit->DefensiveAbilities);
		}
		if (UnitToHit->TeamId != TeamId)
		{
			UAutoAbilitySubsystem::NotifyTrigger(UnitToHit, EAutoAbilityTrigger::OnHit, ShootingUnit);
		}
		// Spawn impact effects at the surface point so they are visible on large units/buildings
		if (APerformanceUnit* PerfShooter = Cast<APerformanceUnit>(ShootingUnit))
		{
			FVector SurfaceLoc = ComputeImpactSurfaceXY(PreviousLocation, UnitToHit);
			// Always use the projectile's world Z (ISM instance if available)
			{
				FTransform InstanceXform;
				if (ISMComponent && ISMComponent->IsValidInstance(InstanceIndex))
				{
					ISMComponent->GetInstanceTransform(InstanceIndex, InstanceXform, /*bWorldSpace=*/true);
				}
				else
				{
					InstanceXform = GetActorTransform();
				}
				SurfaceLoc.Z = InstanceXform.GetLocation().Z;
			}
			const FVector FromLoc = ShootingUnit ? (Cast<AUnitBase>(ShootingUnit) ? Cast<AUnitBase>(ShootingUnit)->GetMassActorLocation() : ShootingUnit->GetMassActorLocation()) : SurfaceLoc;
			const FRotator FaceRot = MakeFaceRotationXY(FromLoc, SurfaceLoc);
			const float KillDelay = 2.0f;
			PerfShooter->FireEffectsAtLocation(ImpactVFXForHit(), ImpactSoundForHit(), ScaleImpactVFX, ScaleImpactSound, SurfaceLoc, KillDelay, FaceRot);
			bImpactEffectsShown = true;
		}
		else
		{
			UnitToHit->FireEffects(ImpactVFXForHit(), ImpactSoundForHit(), ScaleImpactVFX, ScaleImpactSound);
			bImpactEffectsShown = true;
		}
		SetNextBouncing(ShootingUnit, UnitToHit);
		SetBackBouncing(ShootingUnit);


		bool bShouldPierceAndContinue = PiercedTargets < MaxPiercedTargets -1 && !IsBouncingNext && !IsBouncingBack;

		if (bShouldPierceAndContinue && (Target == ImpactTarget || Target == nullptr))
		{
			FTransform CurrentTransform;
			if (ISMComponent && ISMComponent->IsValidInstance(InstanceIndex))
			{
				ISMComponent->GetInstanceTransform(InstanceIndex, CurrentTransform, true);
			}
			else
			{
				CurrentTransform = GetActorTransform();
			}
			
			const FVector CurrentLocation = CurrentTransform.GetLocation();
			FVector NewDirection = FVector(FlightDirection.X, FlightDirection.Y, 0.0f);
			TargetLocation = CurrentLocation + NewDirection * 10000.f;


			if (Target != nullptr)
			{
				Target = nullptr;
				bIsInitialized = true;
			}
			
		}
		
		DestroyWhenMaxPierced();
	}			
}


void AProjectile::ImpactHeal(AActor* ImpactTarget)
{
	// Safety check at the start: only on the server, valid target and not yet hit
	if (!HasAuthority() || !ImpactTarget || PiercedActors.Contains(ImpactTarget)) return;
	
	AUnitBase* ShootingUnit = Cast<AUnitBase>(Shooter);
	AUnitBase* UnitToHit = Cast<AUnitBase>(ImpactTarget);
	
	if (!UnitToHit || !UnitToHit->IsUnitDetectable())
	{
		if (ShootingUnit)
		{
			ShootingUnit->ResetTarget();
			ShootingUnit->UnitToChase = nullptr;
		}
		return;
	}
	
	if(UnitToHit && UnitToHit->TeamId == TeamId && ShootingUnit)
	{
		// Register the target and trigger impact visuals
		PiercedActors.Add(ImpactTarget);
		ImpactEvent(GetActorLocation(), this, ImpactTarget, TeamId);
		
		float NewDamage = Damage;
		
		if (UseAttributeDamage)
			NewDamage = ShootingUnit->Attributes->GetAttackDamage();
		
		if(UnitToHit->Attributes->GetShield() <= 0)
			UnitToHit->SetHealth_Implementation(UnitToHit->Attributes->GetHealth()+NewDamage);
		else
			UnitToHit->SetShield_Implementation(UnitToHit->Attributes->GetShield()+NewDamage);
			//UnitToHit->Attributes->SetAttributeShield(UnitToHit->Attributes->GetShield()+NewDamage);


		if(UnitToHit && UnitToHit->GetUnitState() == UnitData::Dead)
		{
			// Do Nothing
		}else if(UnitToHit && UnitToHit->TeamId == TeamId)
		{
			UnitToHit->ApplyInvestmentEffect(ProjectileEffect);
			UnitToHit->ApplyInvestmentEffect(ProjectileEffect2);
			UnitToHit->ApplyInvestmentEffect(ProjectileEffect3);
		}
		
		if (UnitToHit->DefensiveAbilityID != EGASAbilityInputID::None)
		{
			UnitToHit->ActivateAbilityByInputID(UnitToHit->DefensiveAbilityID, UnitToHit->DefensiveAbilities);
		}
		// Spawn impact effects at the surface point even for heals (so it's on the unit surface)
		if (APerformanceUnit* PerfShooter = Cast<APerformanceUnit>(ShootingUnit))
		{
			FVector SurfaceLoc = ComputeImpactSurfaceXY(PreviousLocation, UnitToHit);
			// Always use the projectile's world Z (ISM instance if available)
			{
				FTransform InstanceXform;
				if (ISMComponent && ISMComponent->IsValidInstance(InstanceIndex))
				{
					ISMComponent->GetInstanceTransform(InstanceIndex, InstanceXform, /*bWorldSpace=*/true);
				}
				else
				{
					InstanceXform = GetActorTransform();
				}
				SurfaceLoc.Z = InstanceXform.GetLocation().Z;
			}
			const FVector FromLoc = ShootingUnit ? (Cast<AUnitBase>(ShootingUnit) ? Cast<AUnitBase>(ShootingUnit)->GetMassActorLocation() : ShootingUnit->GetMassActorLocation()) : SurfaceLoc;
			const FRotator FaceRot = MakeFaceRotationXY(FromLoc, SurfaceLoc);
			const float KillDelay = 2.0f;
			PerfShooter->FireEffectsAtLocation(ImpactVFXForHit(), ImpactSoundForHit(), ScaleImpactVFX, ScaleImpactSound, SurfaceLoc, KillDelay, FaceRot);
			bImpactEffectsShown = true;
		}
		else
		{
			UnitToHit->FireEffects(ImpactVFXForHit(), ImpactSoundForHit(), ScaleImpactVFX, ScaleImpactSound);
			bImpactEffectsShown = true;
		}
		SetNextBouncing(ShootingUnit, UnitToHit);
		SetBackBouncing(ShootingUnit);
		DestroyWhenMaxPierced();
	}			
}


void AProjectile::OnOverlapBegin_Implementation(UPrimitiveComponent* OverlappedComp, AActor* OtherActor,
	UPrimitiveComponent* OtherComp, int32 OtherBodyIndex, bool bFromSweep, const FHitResult& SweepResult)
{

	// Check whether we are NOT on the game thread
	if ( !IsInGameThread() )
	{
		// Safer capture with weak pointers for UObjects
		TWeakObjectPtr<AProjectile> WeakThis(this);
		TWeakObjectPtr<UPrimitiveComponent> WeakOverlappedComp(OverlappedComp);
		TWeakObjectPtr<AActor> WeakOtherActor(OtherActor);
		TWeakObjectPtr<UPrimitiveComponent> WeakOtherComp(OtherComp);
		// Copying HitResult and primitive types by value is safe
		FHitResult CapturedSweepResult = SweepResult;

		AsyncTask(ENamedThreads::GameThread,
			[WeakThis, WeakOverlappedComp, WeakOtherActor, WeakOtherComp, OtherBodyIndex, bFromSweep, CapturedSweepResult]() // Captured variables
		{
		   // Get strong pointers on the game thread
		   AProjectile* StrongThis = WeakThis.Get();
		   UPrimitiveComponent* StrongOverlappedComp = WeakOverlappedComp.Get();
		   AActor* StrongOtherActor = WeakOtherActor.Get();
		   UPrimitiveComponent* StrongOtherComp = WeakOtherComp.Get();

		   // Check whether 'this' and possibly other critical objects are still valid
		   if (StrongThis /* && StrongOverlappedComp && StrongOtherActor */) // Check as needed
		   {
			  // Call the function again, now guaranteed on the game thread
			  // Use the strong pointers or copied values
			  StrongThis->OnOverlapBegin(StrongOverlappedComp, StrongOtherActor, StrongOtherComp, OtherBodyIndex, bFromSweep, CapturedSweepResult);
			  // Or call the _Implementation directly if needed:
			  // StrongThis->OnOverlapBegin_Implementation(StrongOverlappedComp, StrongOtherActor, StrongOtherComp, OtherBodyIndex, bFromSweep, CapturedSweepResult);
		   }
		});
		// End the original execution
		return;
	}

	AUnitBase* UnitToHit = nullptr;

	if (OtherActor)
	{
		// 1. First, try to get the unit by casting the actor we directly hit.
		UnitToHit = Cast<AUnitBase>(OtherActor);

		// 2. If the direct cast fails, it might be because we hit a component (like an ISM).
		//    Let's check if the component's OWNER is a unit.
		if (!UnitToHit && OtherComp)
		{
			AActor* OwningActor = OtherComp->GetOwner();

			if (OwningActor)
			{
				// Now, cast the OwningActor to a UnitBase to see if it's what we're looking for.
				UnitToHit = Cast<AUnitBase>(OwningActor);
			}
		}
	}
	
	if(UnitToHit)
	{
		//AUnitBase* UnitToHit = Cast<AUnitBase>(OtherActor);
		AUnitBase* ShootingUnit = Cast<AUnitBase>(Shooter);
		if(UnitToHit && UnitToHit->GetUnitState() == UnitData::Dead)
		{
			if (UnitToHit->TeamId == TeamId && !IsHealing && UnitToHit != Target) return;
			if (PiercedActors.Contains(UnitToHit)) return;
			PiercedActors.Add(UnitToHit);
			ImpactEvent(GetActorLocation(), this, UnitToHit, TeamId);
			if (APerformanceUnit* PerfShooter = Cast<APerformanceUnit>(ShootingUnit))
			{
				FVector SurfaceLoc = ComputeImpactSurfaceXY(PreviousLocation, UnitToHit);
				// Always use the projectile's world Z (ISM instance if available)
				{
					FTransform InstanceXform;
					if (ISMComponent && ISMComponent->IsValidInstance(InstanceIndex))
					{
						ISMComponent->GetInstanceTransform(InstanceIndex, InstanceXform, /*bWorldSpace=*/true);
					}
					else
					{
						InstanceXform = GetActorTransform();
					}
					SurfaceLoc.Z = InstanceXform.GetLocation().Z;
				}
				const FVector FromLoc = ShootingUnit ? (Cast<AUnitBase>(ShootingUnit) ? Cast<AUnitBase>(ShootingUnit)->GetMassActorLocation() : ShootingUnit->GetMassActorLocation()) : SurfaceLoc;
				const FRotator FaceRot = MakeFaceRotationXY(FromLoc, SurfaceLoc);
				const float KillDelay = 2.0f;
				PerfShooter->FireEffectsAtLocation(ImpactVFXForHit(), ImpactSoundForHit(), ScaleImpactVFX, ScaleImpactSound, SurfaceLoc, KillDelay, FaceRot);
				bImpactEffectsShown = true;
			}
			else
			{
				UnitToHit->FireEffects(ImpactVFXForHit(), ImpactSoundForHit(), ScaleImpactVFX, ScaleImpactSound);
				bImpactEffectsShown = true;
			}
			DestroyWhenMaxPierced();
		}else if(UnitToHit && UnitToHit->TeamId == TeamId && BouncedBack && IsHealing)
		{
			ImpactHeal(UnitToHit);
		}else if(UnitToHit && UnitToHit->TeamId == TeamId && BouncedBack && !IsHealing)
		{
			if (PiercedActors.Contains(UnitToHit)) return;
			PiercedActors.Add(UnitToHit);
			ImpactEvent(GetActorLocation(), this, UnitToHit, TeamId);
			if (APerformanceUnit* PerfShooter = Cast<APerformanceUnit>(ShootingUnit))
			{
				FVector SurfaceLoc = ComputeImpactSurfaceXY(PreviousLocation, UnitToHit);
				// Always use the projectile's world Z (ISM instance if available)
				{
					FTransform InstanceXform;
					if (ISMComponent && ISMComponent->IsValidInstance(InstanceIndex))
					{
						ISMComponent->GetInstanceTransform(InstanceIndex, InstanceXform, /*bWorldSpace=*/true);
					}
					else
					{
						InstanceXform = GetActorTransform();
					}
					SurfaceLoc.Z = InstanceXform.GetLocation().Z;
				}
				const FVector FromLoc = ShootingUnit ? (Cast<AUnitBase>(ShootingUnit) ? Cast<AUnitBase>(ShootingUnit)->GetMassActorLocation() : ShootingUnit->GetMassActorLocation()) : SurfaceLoc;
				const FRotator FaceRot = MakeFaceRotationXY(FromLoc, SurfaceLoc);
				const float KillDelay = 2.0f;
				PerfShooter->FireEffectsAtLocation(ImpactVFXForHit(), ImpactSoundForHit(), ScaleImpactVFX, ScaleImpactSound, SurfaceLoc, KillDelay, FaceRot);
				bImpactEffectsShown = true;
			}
			else
			{
				UnitToHit->FireEffects(ImpactVFXForHit(), ImpactSoundForHit(), ScaleImpactVFX, ScaleImpactSound);
				bImpactEffectsShown = true;
			}
			DestroyWhenMaxPierced();
		}else if(UnitToHit && (UnitToHit->TeamId != TeamId || UnitToHit == Target) && !IsHealing)
		{
			Impact(UnitToHit);
			if (bImpacted && UnitToHit->TeamId != TeamId) SetIsAttacked(UnitToHit);
		}else if(UnitToHit && UnitToHit->TeamId == TeamId && IsHealing)
		{
			ImpactHeal(UnitToHit);
		}
			
	}
}

void AProjectile::DestroyWhenMaxPierced()
{
	PiercedTargets += 1;
	if(PiercedTargets >= MaxPiercedTargets)
	{
		DestroyProjectileWithDelay();
	}
}

void AProjectile::DestroyProjectileWithDelay()
{
	if (HasAuthority())
	{
		bImpacted = true;
		SetVisibility(false);
		SetActorHiddenInGame(true);
		if (ISMComponent)
		{
			ISMComponent->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		}
	}
	FTimerHandle TimerHandle;
	GetWorld()->GetTimerManager().SetTimer(TimerHandle, this, &AProjectile::DestroyProjectile, DestructionDelayTime, false);
}

void AProjectile::DestroyProjectile()
{
	Destroy(true, false);
}


void AProjectile::SetIsAttacked(AUnitBase* UnitToHit)
{
	if(UnitToHit->GetUnitState() != UnitData::Run &&
		UnitToHit->GetUnitState() != UnitData::Attack &&
		UnitToHit->GetUnitState() != UnitData::Casting &&
		UnitToHit->GetUnitState() != UnitData::Rooted &&
		UnitToHit->GetUnitState() != UnitData::Pause)
	{
		UnitToHit->UnitControlTimer = 0.f;
		UnitToHit->SetUnitState( UnitData::IsAttacked );
		
		UWorld* World = GetWorld();
				
		if (!World) return;
		
		UMassSignalSubsystem* SignalSubsystem = UWorld::GetSubsystem<UMassSignalSubsystem>(World);

		if (!SignalSubsystem) return;
		
		if (UnitToHit && UnitToHit->MassActorBindingComponent)
		{
			FMassEntityHandle MassEntityHandle =  UnitToHit->MassActorBindingComponent->GetMassEntityHandle();
		
			if (MassEntityHandle.IsValid())
				SignalSubsystem->SignalEntity(UnitSignals::IsAttacked, MassEntityHandle);
		}
	}else if(UnitToHit->GetUnitState() == UnitData::Casting)
	{
		UnitToHit->UnitControlTimer -= UnitToHit->ReduceCastTime;
	}else if(UnitToHit->GetUnitState() == UnitData::Rooted)
	{
		UnitToHit->UnitControlTimer -= UnitToHit->ReduceRootedTime;
	}
}

void AProjectile::SetBackBouncing(AUnitBase* ShootingUnit)
{
	if(IsBouncingBack && IsBouncingNext && PiercedTargets == (MaxPiercedTargets-1))
	{
		Target = ShootingUnit;
		TargetLocation = ShootingUnit->GetMassActorLocation();
		BouncedBack = true;
	}else if(IsBouncingBack && PiercedTargets < MaxPiercedTargets)
	{
		Target = ShootingUnit;
		TargetLocation = ShootingUnit->GetMassActorLocation();
		BouncedBack = true;
	}
}

void AProjectile::SetNextBouncing(AUnitBase* ShootingUnit, AActor* UnitToHit)
{
	if(IsBouncingNext)
	{
		AActor* NewTarget = GetNextUnitInRange(ShootingUnit, UnitToHit);

		if(!NewTarget)
		{
			DestroyProjectileWithDelay();
			return;
		}
		
		Target = NewTarget;
		TargetLocation = NewTarget->GetActorLocation();
	}
}

AActor* AProjectile::GetNextUnitInRange(AUnitBase* ShootingUnit, AActor* UnitToHit)
{
	float Range = 9999999.f;
	AActor* RUnit = nullptr; 
	for (AActor* Unit : ShootingUnit->UnitsToChase)
	{
		if (Unit && Unit != UnitToHit)
		{
			float Distance = FVector::Dist(Unit->GetActorLocation(), ShootingUnit->GetActorLocation());
			if (Distance <= Range)
			{
				Range = Distance;
				RUnit = Unit;
			}else
			{
				
			}
		}
	}
	
	return RUnit;
}
