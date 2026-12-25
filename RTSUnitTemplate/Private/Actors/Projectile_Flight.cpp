// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AProjectile: flight modes (unit target, location, arc) (split from Projectile.cpp, 22.12.2026 - no logic change).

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



void AProjectile::FlyToUnitTarget(float DeltaSeconds)
{
    // --- 1. Get the INSTANCE'S current transform. ---
    FTransform CurrentTransform;
    if (!ISMComponent || !ISMComponent->IsValidInstance(InstanceIndex))
    {
        return; // Safety check
    }
    ISMComponent->GetInstanceTransform(InstanceIndex, CurrentTransform, true);
    const FVector CurrentLocation = CurrentTransform.GetLocation();


    // --- 2. Update target's location and calculate flight direction ---
    if (FollowTarget)
    {
        AUnitBase* UnitTarget = Cast<AUnitBase>(Target);
        if (UnitTarget && UnitTarget->GetUnitState() != UnitData::Dead)
        {
           TargetLocation =  UnitTarget->GetMassActorLocation();
        }

        if (HomingMissleCount > 0)
        {
            // 1. Calculate the base direction towards the target
            const FVector DirToTarget = (TargetLocation - CurrentLocation).GetSafeNormal();

            // 2. Calculate current spiral parameters
            const float CurrentAngle = HomingInitialAngle + LifeTime * HomingRotationSpeed;

            // 3. Determine Radius: Grow at start, Shrink near target
            float DesiredRadius = HomingMaxSpiralRadius;
            const float DistanceToTarget = FVector::Dist(CurrentLocation, TargetLocation);

            // Shrink as we get closer than 500 units
            if (DistanceToTarget < 500.f)
            {
                DesiredRadius *= (DistanceToTarget / 500.f);
            }
            // Grow during the first 0.1 seconds of flight
            const float GrowthTime = 0.1f;
            if (LifeTime < GrowthTime)
            {
                DesiredRadius *= (LifeTime / GrowthTime);
            }

            // 4. Create spiral offset
            FVector Right, Up;
            DirToTarget.FindBestAxisVectors(Right, Up);

            HomingOffset = (Right * FMath::Cos(FMath::DegreesToRadians(CurrentAngle)) +
                            Up * FMath::Sin(FMath::DegreesToRadians(CurrentAngle))) * DesiredRadius;

            // 5. Compute the final target point including spiral offset
            const FVector CurrentTarget = TargetLocation + HomingOffset;
            FlightDirection = (CurrentTarget - CurrentLocation).GetSafeNormal();
        }
        else
        {
            // Apply the irregular offset to the target location (old logic / non-spiral)
            FVector CurrentTarget = TargetLocation + HomingOffset;
            FlightDirection = (CurrentTarget - CurrentLocation).GetSafeNormal();

            // Gradually reduce the offset so it converges on the target
            HomingOffset = FMath::VInterpTo(HomingOffset, FVector::ZeroVector, DeltaSeconds, HomingInterpSpeed);
        }
    }


    // --- 3. Calculate this frame's movement ---
    // ROBUSTHEIT: Notfall-Geschwindigkeit von 100 Einheiten/s
    const float EffectiveSpeed = FMath::Max(MovementSpeed, 10.f); 
    const float FrameSpeed = EffectiveSpeed * DeltaSeconds * 10.f;
    const FVector FrameMovement = FlightDirection * FrameSpeed;
    
    
    // --- 4. Apply movement locally ---
    FTransform NewTransform = CurrentTransform;
    NewTransform.AddToTranslation(FrameMovement);
    
    // Fix: Face movement direction and apply rotation offset
    if (!DisableAnyRotation && !FlightDirection.IsNearlyZero())
    {
        const FQuat FinalQuat = FlightDirection.Rotation().Quaternion() * RotationOffset.Quaternion();
        NewTransform.SetRotation(FinalQuat);
    }
    
    Multicast_UpdateISMTransform(NewTransform);


    // --- 5. Check for impact (Authority Only) ---
    if (HasAuthority())
    {
        if (bImpacted) return;
        const float Distance = FVector::Dist(NewTransform.GetLocation(), TargetLocation);
        if (Distance <= FrameSpeed + CollisionRadius)
        {
           // Snap to target location for precise impact
           NewTransform.SetLocation(TargetLocation);
           Multicast_UpdateISMTransform(NewTransform);
           Impact(Target);
        }
    }
}

void AProjectile::FlyToLocationTarget(float DeltaSeconds)
{
	if (!bIsInitialized && !Shooter) return;

    // --- 1. Get current transform FROM THE INSTANCE ---
    FTransform CurrentTransform;
    if (!ISMComponent || !ISMComponent->IsValidInstance(InstanceIndex))
    {
        return; // Safety check
    }
    ISMComponent->GetInstanceTransform(InstanceIndex, CurrentTransform, true);

    const FVector CurrentLocation = CurrentTransform.GetLocation();
	
    if (HomingMissleCount > 0)
    {
        // 1. Calculate the base direction towards the target
        const FVector DirToTarget = (TargetLocation - CurrentLocation).GetSafeNormal();

        // 2. Calculate current spiral parameters
        const float CurrentAngle = HomingInitialAngle + LifeTime * HomingRotationSpeed;

        // 3. Determine Radius: Grow at start, Shrink near target
        float DesiredRadius = HomingMaxSpiralRadius;
        const float DistanceToTarget = FVector::Dist(CurrentLocation, TargetLocation);

        // Shrink as we get closer than 500 units
        if (DistanceToTarget < 500.f)
        {
            DesiredRadius *= (DistanceToTarget / 500.f);
        }
        // Grow during the first 0.1 seconds of flight
        const float GrowthTime = 0.1f;
        if (LifeTime < GrowthTime)
        {
            DesiredRadius *= (LifeTime / GrowthTime);
        }

        // 4. Create spiral offset
        FVector Right, Up;
        DirToTarget.FindBestAxisVectors(Right, Up);

        HomingOffset = (Right * FMath::Cos(FMath::DegreesToRadians(CurrentAngle)) +
                        Up * FMath::Sin(FMath::DegreesToRadians(CurrentAngle))) * DesiredRadius;

        // 5. Compute the final target point including spiral offset
        const FVector CurrentTarget = TargetLocation + HomingOffset;
        FlightDirection = (CurrentTarget - CurrentLocation).GetSafeNormal();
    }
	// Check for a zero vector to prevent getting stuck
	else if (FlightDirection.IsNearlyZero(0.1f))
	{
		// The target is the same as the start, destroy the projectile to prevent errors
		FlightDirection = (TargetLocation - CurrentLocation).GetSafeNormal();

		if (FlightDirection.IsNearlyZero(0.1f) && Shooter)
		{
			FlightDirection = Shooter->GetActorForwardVector();
		}
	}
	
    // ROBUSTHEIT: Notfall-Geschwindigkeit von 100 Einheiten/s
    const float EffectiveSpeed = FMath::Max(MovementSpeed, 10.f); 
    const FVector FrameMovement = FlightDirection * EffectiveSpeed * DeltaSeconds * 10.f;
    // The potential new location after this frame's movement
    const FVector EndLocation = CurrentLocation + FrameMovement;
    
    // --- 3. Update Transform Locally ---
    FTransform NewTransform = CurrentTransform;
    NewTransform.AddToTranslation(FrameMovement);
    
    // Fix: Face movement direction and apply rotation offset
    if (!DisableAnyRotation && !FlightDirection.IsNearlyZero())
    {
        const FQuat FinalQuat = FlightDirection.Rotation().Quaternion() * RotationOffset.Quaternion();
        NewTransform.SetRotation(FinalQuat);
    }
    
    Multicast_UpdateISMTransform(NewTransform);

   	if (HasAuthority())
   	{
   		// Once we've impacted something, keep moving forward but do not register further hits.
   		if (bImpacted)
   		{
   			return;
   		}
   		OverlapCheckTimer += DeltaSeconds;
   		if (OverlapCheckTimer >= OverlapCheckInterval)
   		{
   			OverlapCheckTimer = 0.f;

   			TArray<AActor*> OutActors;
   			TArray<AActor*> ActorsToIgnore;
   			ActorsToIgnore.Add(this);
   			ActorsToIgnore.Add(Shooter);

   			TArray<TEnumAsByte<EObjectTypeQuery>> ObjectTypesToQuery;
   			ObjectTypesToQuery.Add(UEngineTypes::ConvertToObjectType(ECollisionChannel::ECC_Pawn));

   			// 1. Visualize the overlap area first for debugging
   			if (DebugTargetLocation)
   				DrawDebugSphere(
   					GetWorld(),
   					EndLocation,         // Center of the sphere is at the end of the intended path
   					CollisionRadius,
   					24,                  // Segments for a smooth sphere
   					FColor::Red,      // A distinct color for the overlap check
   					true,
   					5.0f                 // Lifetime of 5 seconds
   				);

   			// 2. Perform the overlap check
   			UKismetSystemLibrary::SphereOverlapActors(
   				GetWorld(),
   				EndLocation,
   				CollisionRadius,
   				ObjectTypesToQuery,
   				nullptr,             // No specific actor class to filter
   				ActorsToIgnore,
   				OutActors            // Array to be filled with found actors
   			);


			for (AActor* HitActor : OutActors)
			{
				// An overlap doesn't provide a detailed FHitResult, so we create one manually.
				FHitResult ManualHitResult;
				ManualHitResult.ImpactPoint = HitActor->GetActorLocation(); // Approximating impact point
				ManualHitResult.bBlockingHit = true;   // Best guess for the component
				// Call the overlap function for each actor found in the sphere
				OnOverlapBegin_Implementation(
					nullptr,          // We don't have an "OverlappedComp" from the projectile
					HitActor,         // The actor we hit
					nullptr, // The component we hit
					-1,               // OtherBodyIndex, not available from an overlap
					false,            // This was not from a sweep
					ManualHitResult   // The manually created HitResult
				);
				if (bImpacted) return;
			}
   		}
   	}
}


void AProjectile::FlyInArc(float DeltaTime)
{
    // --- 1. Get the current instance transform ---
    FTransform CurrentTransform;
    if (!ISMComponent || !ISMComponent->IsValidInstance(InstanceIndex))
    {
        return; // Safety check
    }
    ISMComponent->GetInstanceTransform(InstanceIndex, CurrentTransform, true);

	if (ArcStartLocation.IsNearlyZero(0.1f))
	{
		// Use the actual instance's current world location so twin projectiles keep their unique lanes
		ArcStartLocation = CurrentTransform.GetLocation();
	}

	if (Shooter)
	{
		if (TargetLocation.IsNearlyZero(0.1f))
		{
			TargetLocation = ArcStartLocation + Shooter->GetActorForwardVector() * 10000.f;
		}
	}

    // --- 2. Update target location if it's a moving target ---
    if (FollowTarget && Target)
    {
        if (AUnitBase* UnitTarget = Cast<AUnitBase>(Target))
        {
            if (UnitTarget->GetUnitState() != UnitData::Dead)
            {
                TargetLocation = UnitTarget->GetMassActorLocation();
            }
        }
    }

    // --- 3. Calculate Arc Progression ---
    const float TotalDistance = FVector::Dist(ArcStartLocation, TargetLocation);
    // Avoid division by zero if speed is not set
    const float TotalTravelTime = MovementSpeed > 0 ? TotalDistance / MovementSpeed : 1.0f;

    ArcTravelTime += DeltaTime*10.f; // The * 10.f matches your existing movement speed multiplier

    // Alpha is our progress along the arc, from 0.0 to 1.0
    const float Alpha = FMath::Clamp(ArcTravelTime / TotalTravelTime, 0.f, 1.f);

    // --- 4. Calculate the new position ---
    // The X and Y position is a simple linear interpolation between start and end
    FVector NewLocation = FMath::Lerp(ArcStartLocation, TargetLocation, Alpha);

    // The Z position is offset by a sine wave to create the arc
    // Sin(0) = 0, Sin(PI/2) = 1 (peak), Sin(PI) = 0 (end)
    float CurrentArcHeight = ArcHeight + (TotalDistance * ArcHeightDistanceFactor);
    float ZOffset = FMath::Sin(Alpha * PI) * CurrentArcHeight;
    NewLocation.Z += ZOffset;
    
    FTransform NewTransform = CurrentTransform;
    NewTransform.SetLocation(NewLocation);

    // --- 5. Make the projectile look towards its flight path ---
    if (Alpha < 0.99f) // Don't update rotation at the very end to prevent weird flips
    {
        // Calculate Tangent: Velocity vector along the arc path
        FVector Chord = TargetLocation - ArcStartLocation;
        FVector Tangent = Chord;
        Tangent.Z += PI * FMath::Cos(Alpha * PI) * CurrentArcHeight;
        
        FVector CombinedDirection = Tangent;

        // --- Homing Spiral Integration ---
        // If we are homing, we need the spiral to affect the "up/down" rotation too.
        if (HomingMissleCount > 0)
        {
            // Calculate current spiral parameters (same as in FlyToUnitTarget)
            const float CurrentAngle = HomingInitialAngle + LifeTime * HomingRotationSpeed;
            float DesiredRadius = HomingMaxSpiralRadius;
            const float DistanceToTarget = FVector::Dist(NewLocation, TargetLocation);

            // Shrink as we get closer than 500 units
            if (DistanceToTarget < 500.f) DesiredRadius *= (DistanceToTarget / 500.f);
            
            // Grow during the first 0.1 seconds of flight
            const float GrowthTime = 0.1f;
            if (LifeTime < GrowthTime) DesiredRadius *= (LifeTime / GrowthTime);

            // Create spiral offset
            FVector Right, Up;
            Tangent.GetSafeNormal().FindBestAxisVectors(Right, Up);

            FVector CurrentHomingOffset = (Right * FMath::Cos(FMath::DegreesToRadians(CurrentAngle)) +
                            Up * FMath::Sin(FMath::DegreesToRadians(CurrentAngle))) * DesiredRadius;

            // We apply the offset to the location
            NewLocation += CurrentHomingOffset;
            NewTransform.SetLocation(NewLocation);

            // And we add the derivative of the spiral to the tangent for better rotation
            // Derivative of Radius * (Right * Cos(w*t) + Up * Sin(w*t)) is roughly Radius * w * (-Right * Sin + Up * Cos)
            // But just pointing at the next "spiral target" is often smoother.
            // Let's approximate the next position to get a better direction
            float NextAlpha = Alpha + 0.01f;
            FVector NextBaseLoc = FMath::Lerp(ArcStartLocation, TargetLocation, NextAlpha);
            NextBaseLoc.Z += FMath::Sin(NextAlpha * PI) * CurrentArcHeight;

            float NextAngle = HomingInitialAngle + (LifeTime + 0.01f) * HomingRotationSpeed;
            FVector NextHomingOffset = (Right * FMath::Cos(FMath::DegreesToRadians(NextAngle)) +
                             Up * FMath::Sin(FMath::DegreesToRadians(NextAngle))) * DesiredRadius;
            FVector NextLocation = NextBaseLoc + NextHomingOffset;

            CombinedDirection = (NextLocation - NewLocation);
        }

        FVector Direction = CombinedDirection.GetSafeNormal();
        if (!DisableAnyRotation && !Direction.IsNearlyZero())
        {
            const FQuat FinalQuat = Direction.Rotation().Quaternion() * RotationOffset.Quaternion();
            NewTransform.SetRotation(FinalQuat);
        }
    }

    // Update locally
    Multicast_UpdateISMTransform(NewTransform);

    if (HasAuthority())
    {
        if (bImpacted) return;
        OverlapCheckTimer += DeltaTime;
        if (OverlapCheckTimer >= OverlapCheckInterval)
        {
            OverlapCheckTimer = 0.f;
            TArray<AActor*> ActorsToIgnore;
            ActorsToIgnore.Add(this);
            ActorsToIgnore.Add(Shooter);

            TArray<TEnumAsByte<EObjectTypeQuery>> ObjectTypesToQuery;
            ObjectTypesToQuery.Add(UEngineTypes::ConvertToObjectType(ECollisionChannel::ECC_Pawn));
           
            TArray<AActor*> OutActors;
            UKismetSystemLibrary::SphereOverlapActors(
               GetWorld(),
               NewLocation, // Check at the new location
               CollisionRadius,
               ObjectTypesToQuery,
               nullptr,
               ActorsToIgnore,
               OutActors
            );

            for (AActor* HitActor : OutActors)
            {
                Impact(HitActor);
                if (bImpacted) return;
            }
        }
        
        // --- 7. Check for Impact ---
        const float FrameSpeed = MovementSpeed * DeltaTime * 10.f;
        const float Distance = FVector::Dist(NewLocation, TargetLocation);

        if (Distance <= FrameSpeed + CollisionRadius || Alpha >= 1.0f)
        {
            // Snap to target location for precise impact
            NewTransform.SetLocation(TargetLocation);
            Multicast_UpdateISMTransform(NewTransform);

            if (Target && Distance <= FrameSpeed + CollisionRadius)
            {
                Impact(Target);
            }
            else
            {
                // Play impact FX even if we didn't hit a unit (e.g., ground impact)
                ImpactEvent(TargetLocation, this, nullptr, TeamId);
                DestroyProjectileWithDelay();
            }
        }
    }
}
