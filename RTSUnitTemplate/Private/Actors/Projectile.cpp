// Copyright 2022 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.


#include "Actors/Projectile.h"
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

// Sets default values
AProjectile::AProjectile()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.TickInterval = TickInterval; 

	// Create a new scene component as the root
	SceneRoot = CreateDefaultSubobject<USceneComponent>(TEXT("SceneRoot"));
	SetRootComponent(SceneRoot); // Set it as the root component

	ISMComponent = CreateDefaultSubobject<UInstancedStaticMeshComponent>(TEXT("ISMComponent"));
	ISMComponent->SetupAttachment(RootComponent);
	ISMComponent->SetCollisionEnabled(ECollisionEnabled::NoCollision); // Disable collision on the ISM
	ISMComponent->SetIsReplicated(true);
	ISMComponent->SetHiddenInGame(true);
	ISMComponent->SetMobility(EComponentMobility::Movable);
	// ISMComponent->SetIsVisualizationComponent(true);
	
	Niagara_A = CreateDefaultSubobject<UNiagaraComponent>(TEXT("Niagara_A"));
	Niagara_A->SetupAttachment(SceneRoot);
	Niagara_A->SetMobility(EComponentMobility::Movable);
	// Niagara_A->SetIsVisualizationComponent(true);
	Niagara_A->SetAutoActivate(false);
	
	Niagara_B = CreateDefaultSubobject<UNiagaraComponent>(TEXT("Niagara_B"));
	Niagara_B->SetupAttachment(SceneRoot);
	Niagara_B->SetMobility(EComponentMobility::Movable);
	// Niagara_B->SetIsVisualizationComponent(true);
	Niagara_B->SetAutoActivate(false);
	
	bReplicates = true;
	InstanceIndex = INDEX_NONE; // Initialize the instance index
	LastWallHitLocation = FVector::ZeroVector;
}

void AProjectile::OnConstruction(const FTransform& Transform)
{
	Super::OnConstruction(Transform);

	// FIX: Zuerst alle alten Instanzen löschen, um "Artefakte" zu vermeiden
	if (ISMComponent)
	{
		ISMComponent->ClearInstances();
		InstanceIndex = INDEX_NONE;

		// Fügt eine neue Instanz für die Vorschau hinzu, falls ein Mesh gewählt wurde
		if (ISMComponent->GetStaticMesh())
		{
			InstanceIndex = ISMComponent->AddInstance(FTransform::Identity);
		}

		// Initialisiert die Instanz für den Flug (setzt Richtung etc.)
		InitISMComponent(Transform);
	}
	
	if (Niagara_A)
	{
		Niagara_A_Start_Transform = Niagara_A->GetRelativeTransform();
	}

	if (Niagara_B)
	{
		Niagara_B_Start_Transform = Niagara_B->GetRelativeTransform();
	}
	
}

void AProjectile::InitISMComponent(FTransform Transform)
{
	// Create a single instance for this projectile actor in its own ISM component
	if (ISMComponent && ISMComponent->GetStaticMesh())
	{
		FTransform LocalIdentityTransform = FTransform::Identity;
		
		if (InstanceIndex == INDEX_NONE)
		{
			// Add a new instance at the component's local origin.
			InstanceIndex = ISMComponent->AddInstance(LocalIdentityTransform, /*bWorldSpace=*/false);
		}
		else
		{
			// Update the existing instance to be at the component's local origin.
			ISMComponent->UpdateInstanceTransform(InstanceIndex, LocalIdentityTransform, /*bWorldSpace=*/false, /*bMarkRenderStateDirty=*/true, /*bTeleport=*/true);
		}

		const FVector StartLocation = Transform.GetLocation();
		if (!TargetLocation.IsNearlyZero())
		{
			FlightDirection = (TargetLocation - StartLocation).GetSafeNormal();
		}
	}
}


void AProjectile::Init(AActor* TargetActor, AActor* ShootingActor)
{
	Target = TargetActor;
	Shooter = ShootingActor;
	SetOwner(Shooter);
	
	if (Target)
	{
		if (AUnitBase* UnitTarget = Cast<AUnitBase>(Target))
		{
			TargetLocation = UnitTarget->GetMassActorLocation();
		}
	}
	
	AUnitBase* ShootingUnit = Cast<AUnitBase>(Shooter);
	if(ShootingUnit)
	{
		Damage = ShootingUnit->Attributes->GetAttackDamage();
		TeamId = ShootingUnit->TeamId;
		MovementSpeed = ShootingUnit->Attributes->GetProjectileSpeed();


		ShooterLocation = ShootingUnit->GetProjectileSpawnLocation();
 	InitArc(ShooterLocation);
	}
	bIsInitialized = true;

	if (HomingMissleCount > 0) {
		FollowTarget = true;
		HomingInitialAngle = FMath::RandRange(0.f, 360.f);
		HomingRotationSpeed *= FMath::RandRange(0.8f, 2.0f);
		if (FMath::RandBool()) HomingRotationSpeed *= -1.f;
		HomingMaxSpiralRadius *= FMath::RandRange(0.6f, 1.5f);
		HomingOffset = FVector::ZeroVector;
		MovementSpeed += FMath::RandRange(-HomingSpeedVariation, HomingSpeedVariation);
	}
}

void AProjectile::InitForAbility(AActor* TargetActor, AActor* ShootingActor)
{
	Target = TargetActor;
	Shooter = ShootingActor;
	SetOwner(Shooter);
	
	if (Target)
	{
		if (AUnitBase* UnitTarget = Cast<AUnitBase>(Target))
		{
			TargetLocation = UnitTarget->GetMassActorLocation();
		}
		else
		{
			TargetLocation = Target->GetActorLocation();
		}
	}
	
	AUnitBase* ShootingUnit = Cast<AUnitBase>(Shooter);
	if (ShootingUnit)
	{
		ShooterLocation = ShootingUnit->GetProjectileSpawnLocation();
	}
	else if (Shooter)
	{
		ShooterLocation = Shooter->GetActorLocation();
	}
	
	if(ShootingUnit)
	{
		//Damage = ShootingUnit->Attributes->GetAttackDamage();
		UseAttributeDamage = false;
		TeamId = ShootingUnit->TeamId;
	}

	InitArc(ShooterLocation);
	bIsInitialized = true;

	if (HomingMissleCount > 0) {
		FollowTarget = true;
		HomingInitialAngle = FMath::RandRange(0.f, 360.f);
		HomingRotationSpeed *= FMath::RandRange(0.8f, 2.0f);
		if (FMath::RandBool()) HomingRotationSpeed *= -1.f;
		HomingMaxSpiralRadius *= FMath::RandRange(0.6f, 1.5f);
		HomingOffset = FVector::ZeroVector;
		MovementSpeed += FMath::RandRange(-HomingSpeedVariation, HomingSpeedVariation);
	}
}

void AProjectile::InitForLocationPosition(FVector Aim, AActor* ShootingActor)
{

	Shooter = ShootingActor;
	TargetLocation = Aim;
	SetOwner(Shooter);
	
	AUnitBase* ShootingUnit = Cast<AUnitBase>(Shooter);
	if (ShootingUnit)
	{
		ShooterLocation = ShootingUnit->GetProjectileSpawnLocation();
	}
	else if (Shooter)
	{
		ShooterLocation = Shooter->GetActorLocation();
	}
	
	if(ShootingUnit)
	{
		//Damage = ShootingUnit->Attributes->GetAttackDamage();
		UseAttributeDamage = false;
		TeamId = ShootingUnit->TeamId;
	}


	FTransform InstanceTransform;
	if (ISMComponent && ISMComponent->IsValidInstance(InstanceIndex))
	{
		ISMComponent->GetInstanceTransform(InstanceIndex, InstanceTransform, true);
	}
	else
	{
		// Fallback to actor location if instance is somehow invalid
		InstanceTransform = GetActorTransform();
	}
    
	const FVector StartLocation = InstanceTransform.GetLocation();

	// Calculate the one-time flight direction
	FlightDirection = (TargetLocation - StartLocation).GetSafeNormal();

	// Check for a zero vector to prevent getting stuck
	if (FlightDirection.IsNearlyZero())
	{
		// The target is the same as the start, destroy the projectile to prevent errors
		Destroy();
		return;
	}

	InitArc(ShooterLocation);
	bIsInitialized = true;

	if (HomingMissleCount > 0) {
		FollowTarget = true;
		HomingInitialAngle = FMath::RandRange(0.f, 360.f);
		HomingRotationSpeed *= FMath::RandRange(0.8f, 2.0f);
		if (FMath::RandBool()) HomingRotationSpeed *= -1.f;
		HomingMaxSpiralRadius *= FMath::RandRange(0.6f, 1.5f);
		HomingOffset = FVector::ZeroVector;
		MovementSpeed += FMath::RandRange(-HomingSpeedVariation, HomingSpeedVariation);
	}
}


void AProjectile::SetProjectileVisibility_Implementation()
{
	const bool bGameWorld = GetWorld() && GetWorld()->IsGameWorld();

	if (bGameWorld)
	{
		// In game, the Actor's own components are just previews/templates and should stay hidden.
		// The actual visuals are managed by Mass/VisualManager via separate instances.
		if (ISMComponent) ISMComponent->SetHiddenInGame(true);
		if (Niagara_A) Niagara_A->SetHiddenInGame(true);
		if (Niagara_B) Niagara_B->SetHiddenInGame(true);
		return;
	}

	AUnitBase* ShootingUnit = Cast<AUnitBase>(Shooter);
	AUnitBase* TargetUnit = Cast<AUnitBase>(Target);
	
	bool bShootingVisible = ShootingUnit ? ((ShootingUnit->IsVisibleEnemy || ShootingUnit->IsMyTeam) ? true : (!ShootingUnit->EnableFog)) : false;
	bool bTargetVisible   = TargetUnit ? ((TargetUnit->IsVisibleEnemy  || TargetUnit->IsMyTeam)  ? true : (!TargetUnit->EnableFog))   : false;
	bool bFinalVisibility = bShootingVisible || bTargetVisible;
	
	//SceneRoot->SetVisibility(bFinalVisibility, true);
	ISMComponent->SetVisibility(bFinalVisibility, true);
}

// Called when the game starts or when spawned
void AProjectile::BeginPlay()
{
	Super::BeginPlay();

	// 1) Preview-Instanzen entfernen
	if (ISMComponent)
	{
		ISMComponent->ClearInstances();
		InstanceIndex = INDEX_NONE;
		ISMComponent->SetHiddenInGame(true);
	}

	// 2) Editor-VFX im Spiel deaktivieren & verstecken
	if (Niagara_A)
	{
		Niagara_A->Deactivate();
		Niagara_A->SetHiddenInGame(true);
	}
	if (Niagara_B)
	{
		Niagara_B->Deactivate();
		Niagara_B->SetHiddenInGame(true);
	}

	// 3) Zur Sicherheit: keine Actor-Transform-Replikation für das Template
	// (die Mass-Visuals kommen aus dem VisualManager)
	SetReplicateMovement(false);
}

void AProjectile::InitArc(FVector ArcBeginLocation)
{
	if (ArcHeight <= 0.f && ArcHeightDistanceFactor <= 0.f) return;

	// We no longer set ArcStartLocation here because it might be inaccurate (e.g. missing twin offsets).
	// FlyInArc will initialize it from the actual spawn location on the first tick.
}

void AProjectile::GetLifetimeReplicatedProps(TArray< FLifetimeProperty > & OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(AProjectile, Target);
	DOREPLIFETIME(AProjectile, Shooter);
	DOREPLIFETIME(AProjectile, ArcHeight);
	DOREPLIFETIME(AProjectile, ArcHeightDistanceFactor);
	DOREPLIFETIME(AProjectile, TwinProjectileDistance);
	DOREPLIFETIME(AProjectile, HomingMissleCount);
	DOREPLIFETIME(AProjectile, HomingOffset);

	DOREPLIFETIME(AProjectile, HomingMaxSpiralRadius);
	DOREPLIFETIME(AProjectile, HomingRotationSpeed);
	DOREPLIFETIME(AProjectile, HomingInitialAngle);
	DOREPLIFETIME(AProjectile, HomingSpeedVariation);
	DOREPLIFETIME(AProjectile, ImpactSound);
	DOREPLIFETIME(AProjectile, bEnableLandscapeHit);
	DOREPLIFETIME(AProjectile, ImpactVFX);
	
	//DOREPLIFETIME(AProjectile, Material);
	DOREPLIFETIME(AProjectile, Damage);
	DOREPLIFETIME(AProjectile, LifeTime);
	DOREPLIFETIME(AProjectile, MaxLifeTime);
	DOREPLIFETIME(AProjectile, TeamId);
	DOREPLIFETIME(AProjectile, MovementSpeed);
	DOREPLIFETIME(AProjectile, DestructionDelayTime);
	DOREPLIFETIME(AProjectile, RotateMesh);
	DOREPLIFETIME(AProjectile, DisableAnyRotation);
	DOREPLIFETIME(AProjectile, RotationSpeed);
	DOREPLIFETIME(AProjectile, TargetLocation);
	DOREPLIFETIME(AProjectile, ShooterLocation);
	DOREPLIFETIME(AProjectile, FollowTarget);
	DOREPLIFETIME(AProjectile, MaxPiercedTargets);
	DOREPLIFETIME(AProjectile, PiercedTargets);
	DOREPLIFETIME(AProjectile, IsHealing);
	DOREPLIFETIME(AProjectile, IsBouncingBack);
	DOREPLIFETIME(AProjectile, IsBouncingNext);
	DOREPLIFETIME(AProjectile, bCanBeRepelledByEnergyWall);
	DOREPLIFETIME(AProjectile, BouncedBack);
	DOREPLIFETIME(AProjectile, ProjectileEffect); // Added for Build
	DOREPLIFETIME(AProjectile, ProjectileEffect2);
	DOREPLIFETIME(AProjectile, ProjectileEffect3);
	DOREPLIFETIME(AProjectile, UseAttributeDamage);
	DOREPLIFETIME(AProjectile, PiercedActors);

	DOREPLIFETIME(AProjectile, ScaleImpactVFX);
	DOREPLIFETIME(AProjectile, ScaleImpactSound);

	DOREPLIFETIME(AProjectile, InstanceIndex);
	DOREPLIFETIME(AProjectile, ISMComponent);
	
	DOREPLIFETIME(AProjectile, Niagara_A);
	DOREPLIFETIME(AProjectile, Niagara_B);

	DOREPLIFETIME(AProjectile, Niagara_A_Start_Transform);
	DOREPLIFETIME(AProjectile, Niagara_B_Start_Transform);

	DOREPLIFETIME(AProjectile, FlightDirection);
	DOREPLIFETIME(AProjectile, bIsInitialized);
	DOREPLIFETIME(AProjectile, bImpacted);
	DOREPLIFETIME(AProjectile, ArcStartLocation);
	DOREPLIFETIME(AProjectile, ArcTravelTime);
}

// Implement the new multicast function to update clients
void AProjectile::OnRep_bImpacted()
{
	SetVisibility(false);
	SetActorHiddenInGame(true);
	if (ISMComponent)
	{
		ISMComponent->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	}
}

void AProjectile::Multicast_UpdateISMTransform_Implementation(const FTransform& NewTransform)
{
	if (ISMComponent && ISMComponent->IsValidInstance(InstanceIndex))
	{
		ISMComponent->UpdateInstanceTransform(InstanceIndex, NewTransform, true, false, false);
	}

	// Manually move Niagara_A, preserving its relative offset
	if (Niagara_A)
	{
		// Get the local offset vector (e.g., FVector(-750, 0, 0)) from the start transform
		const FVector LocalOffset = Niagara_A_Start_Transform.GetLocation();

		// Rotate this local offset by the new instance's world rotation
		const FVector WorldOffset = NewTransform.GetRotation().RotateVector(LocalOffset);
    
		// Add the correctly rotated offset to the instance's location
		const FVector FinalWorldLocation = NewTransform.GetLocation() + WorldOffset;

		// Combine the instance's rotation with the component's relative rotation
		const FQuat FinalWorldRotation = NewTransform.GetRotation() * Niagara_A_Start_Transform.GetRotation();
       
		// Create the final transform
		const FTransform FinalWorldTransform(FinalWorldRotation, FinalWorldLocation, Niagara_A_Start_Transform.GetScale3D());

		// Set the final transform on the Niagara component
		Niagara_A->SetWorldTransform(FinalWorldTransform, false, nullptr, ETeleportType::TeleportPhysics);
	}

	// Manually move Niagara_B to the new location
	if (Niagara_B)
	{
		// Get the local offset vector (e.g., FVector(-750, 0, 0)) from the start transform
		const FVector LocalOffset = Niagara_B_Start_Transform.GetLocation();

		// Rotate this local offset by the new instance's world rotation
		const FVector WorldOffset = NewTransform.GetRotation().RotateVector(LocalOffset);
    
		// Add the correctly rotated offset to the instance's location
		const FVector FinalWorldLocation = NewTransform.GetLocation() + WorldOffset;

		// Combine the instance's rotation with the component's relative rotation
		const FQuat FinalWorldRotation = NewTransform.GetRotation() * Niagara_B_Start_Transform.GetRotation();
       
		// Create the final transform
		const FTransform FinalWorldTransform(FinalWorldRotation, FinalWorldLocation, Niagara_B_Start_Transform.GetScale3D());

		// Set the final transform on the Niagara component
		Niagara_B->SetWorldTransform(FinalWorldTransform, false, nullptr, ETeleportType::TeleportPhysics);
	}
}

// Called every frame
void AProjectile::Tick(float DeltaTime)
{
	if (bUseMass) return;
	
	if (ISMComponent && ISMComponent->IsValidInstance(InstanceIndex))
	{
		FTransform InstanceXform;
		ISMComponent->GetInstanceTransform(InstanceIndex, InstanceXform, true);
		PreviousLocation = InstanceXform.GetLocation();
	}
	else
	{
		PreviousLocation = GetActorLocation();
	}

	Super::Tick(DeltaTime);
	CheckViewport();
	LifeTime += DeltaTime;
	
	if(RotateMesh && !DisableAnyRotation)
	{
		// 1. Get the current transform of the instance. It already includes this frame's movement.
		FTransform CurrentTransform;
		if (ISMComponent && ISMComponent->IsValidInstance(InstanceIndex))
		{
			ISMComponent->GetInstanceTransform(InstanceIndex, CurrentTransform, true);

			// 2. Calculate the rotation amount (the delta) for this frame.
			FRotator RotationDelta = FRotator(RotationSpeed.X * DeltaTime, RotationSpeed.Y * DeltaTime, RotationSpeed.Z * DeltaTime);

			// 3. Add the rotation delta to the instance's current rotation.
			CurrentTransform.ConcatenateRotation(RotationDelta.Quaternion());
			
			// 4. Update locally.
			Multicast_UpdateISMTransform(CurrentTransform);
		}
	}
	if(LifeTime > MaxLifeTime && !FollowTarget)
	{
		if (HasAuthority() && Shooter && Target)
		{
			AUnitBase* ShootingUnit = Cast<AUnitBase>(Shooter);
			AUnitBase* UnitToHit = Cast<AUnitBase>(Target);
	
			if (!UnitToHit || !UnitToHit->IsUnitDetectable())
			{
				ShootingUnit->ResetTarget();
				ShootingUnit->UnitToChase = nullptr;
				return;
			}
		}
		if (HasAuthority()) Destroy(true, false);
	}else if(LifeTime > MaxLifeTime && FollowTarget)
	{
		if (HasAuthority() && Shooter && Target)
		{
			AUnitBase* ShootingUnit = Cast<AUnitBase>(Shooter);
			AUnitBase* UnitToHit = Cast<AUnitBase>(Target);
			if (!UnitToHit || !UnitToHit->IsUnitDetectable())
			{
				ShootingUnit->ResetTarget();
				ShootingUnit->UnitToChase = nullptr;
				return;
			}
		}
		if (HasAuthority()) Destroy(true, false);
	}
 else if (bImpacted)
 {
 	// Keep moving forward in the last known direction while hidden
 	FlyToLocationTarget(DeltaTime);
 }
	else if (ArcHeight > 0.f || ArcHeightDistanceFactor > 0.f)
	{
		FlyInArc(DeltaTime);
	}else if(Target)
	{
		FlyToUnitTarget(DeltaTime);
	}else
	{
		FlyToLocationTarget(DeltaTime);
	}

	if (HasAuthority() && bCanBeRepelledByEnergyWall && !bImpacted)
	{
		FTransform CurrentTransform;
		FVector CurrentLocation;
		if (ISMComponent && ISMComponent->IsValidInstance(InstanceIndex))
		{
			ISMComponent->GetInstanceTransform(InstanceIndex, CurrentTransform, true);
			CurrentLocation = CurrentTransform.GetLocation();
		}
		else
		{
			CurrentLocation = GetActorLocation();
		}

		FHitResult HitResult;
		FCollisionQueryParams Params;
		Params.AddIgnoredActor(this);
		Params.AddIgnoredActor(Shooter);

		if (GetWorld()->LineTraceSingleByChannel(HitResult, PreviousLocation, CurrentLocation, ECC_WorldDynamic, Params))
		{
			if (AEnergyWall* EnergyWall = Cast<AEnergyWall>(HitResult.GetActor()))
			{
				// Update location to impact point
				if (ISMComponent && ISMComponent->IsValidInstance(InstanceIndex))
				{
					CurrentTransform.SetLocation(HitResult.ImpactPoint);
					Multicast_UpdateISMTransform(CurrentTransform);
				}
				else
				{
					SetActorLocation(HitResult.ImpactPoint);
				}

				LastWallHitLocation = HitResult.ImpactPoint;
				Impact(HitResult.GetActor());
				DestroyProjectileWithDelay();
			}
		}
	}
}

void AProjectile::CheckViewport()
{
	if (IsInViewport(GetActorLocation(), VisibilityOffset))
	{
		IsOnViewport = true;
	}
	else
	{
		IsOnViewport = false;
	}
}

bool AProjectile::IsInViewport(FVector WorldPosition, float Offset)
{
	if (APlayerController* PlayerController = GetWorld()->GetFirstPlayerController())
	{
		FVector2D ScreenPosition;
		UGameplayStatics::ProjectWorldToScreen(PlayerController, WorldPosition, ScreenPosition);

		int32 ViewportSizeX, ViewportSizeY;
		PlayerController->GetViewportSize(ViewportSizeX, ViewportSizeY);

		return ScreenPosition.X >= -Offset && ScreenPosition.X <= ViewportSizeX + Offset && ScreenPosition.Y >= -Offset && ScreenPosition.Y <= ViewportSizeY + Offset;
	}

	return false;
}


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

void AProjectile::Impact(AActor* ImpactTarget)
{
	// Sicherheitscheck am Anfang: Nur auf dem Server, gültiges Ziel und noch nicht getroffen
	if (!HasAuthority() || !ImpactTarget || PiercedActors.Contains(ImpactTarget)) return;

	AUnitBase* UnitToHit = Cast<AUnitBase>(ImpactTarget);
	if (UnitToHit && UnitToHit->TeamId == TeamId && !IsHealing && ImpactTarget != Target)
	{
		return; // Ignore hits on friendly units if not healing and not the intended target
	}

	// Ziel als getroffen markieren
	PiercedActors.Add(ImpactTarget);

	// Impact-Visuals erst nach dem Check auslösen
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
	// Sicherheitscheck am Anfang: Nur auf dem Server, gültiges Ziel und noch nicht getroffen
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
		// Ziel registrieren und Impact-Visuals auslösen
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

	// Prüfen, ob wir NICHT im Game Thread sind
	if ( !IsInGameThread() )
	{
		// Sicherere Erfassung mit Weak Pointers für UObjects
		TWeakObjectPtr<AProjectile> WeakThis(this);
		TWeakObjectPtr<UPrimitiveComponent> WeakOverlappedComp(OverlappedComp);
		TWeakObjectPtr<AActor> WeakOtherActor(OtherActor);
		TWeakObjectPtr<UPrimitiveComponent> WeakOtherComp(OtherComp);
		// HitResult und primitive Typen per Wert kopieren ist sicher
		FHitResult CapturedSweepResult = SweepResult;

		AsyncTask(ENamedThreads::GameThread,
			[WeakThis, WeakOverlappedComp, WeakOtherActor, WeakOtherComp, OtherBodyIndex, bFromSweep, CapturedSweepResult]() // Erfasste Variablen
		{
		   // Starke Pointer im Game Thread holen
		   AProjectile* StrongThis = WeakThis.Get();
		   UPrimitiveComponent* StrongOverlappedComp = WeakOverlappedComp.Get();
		   AActor* StrongOtherActor = WeakOtherActor.Get();
		   UPrimitiveComponent* StrongOtherComp = WeakOtherComp.Get();

		   // Prüfen, ob 'this' und ggf. andere kritische Objekte noch gültig sind
		   if (StrongThis /* && StrongOverlappedComp && StrongOtherActor */) // Prüfe nach Bedarf
		   {
			  // Funktion erneut aufrufen, jetzt garantiert im Game Thread
			  // Verwende die starken Pointer oder kopierten Werte
			  StrongThis->OnOverlapBegin(StrongOverlappedComp, StrongOtherActor, StrongOtherComp, OtherBodyIndex, bFromSweep, CapturedSweepResult);
			  // Oder ggf. direkt die _Implementation aufrufen:
			  // StrongThis->OnOverlapBegin_Implementation(StrongOverlappedComp, StrongOtherActor, StrongOtherComp, OtherBodyIndex, bFromSweep, CapturedSweepResult);
		   }
		});
		// Ursprüngliche Ausführung beenden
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

void AProjectile::SetVisibility(bool Visible)
{
	if (ISMComponent && ISMComponent->IsValidInstance(InstanceIndex))
	{
		FTransform InstanceTransform;
		ISMComponent->GetInstanceTransform(InstanceIndex, InstanceTransform, true);

		// Hide the instance by scaling it to zero, show it by scaling it back to one.
		InstanceTransform.SetScale3D(Visible ? FVector(1.0f) : FVector::ZeroVector);
        
		ISMComponent->UpdateInstanceTransform(InstanceIndex, InstanceTransform, true, true);
	}

	if (Niagara_A) Niagara_A->SetVisibility(Visible);
	if (Niagara_B) Niagara_B->SetVisibility(Visible);
}

FTransform AProjectile::GetMassProjectileTransform(UObject* WorldContext) const
{
    UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContext, EGetWorldErrorMode::LogAndReturnNull) : nullptr;
    if (!World) World = GetWorld();

    if (const UMassActorBindingComponent* BindingComp = FindComponentByClass<UMassActorBindingComponent>())
	{
		FMassEntityHandle EntityHandle = BindingComp->GetMassEntityHandle();
		if (EntityHandle.IsValid())
		{
			if (const UProjectileVisualManager* VisualManager = World ? World->GetSubsystem<UProjectileVisualManager>() : nullptr)
			{
				return VisualManager->GetProjectileTransform(EntityHandle);
			}
		}
	}
	
	return GetActorTransform();
}

UInstancedStaticMeshComponent* AProjectile::GetVisualISM(UInstancedStaticMeshComponent* TemplateISM, UObject* WorldContext)
{
    UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContext, EGetWorldErrorMode::LogAndReturnNull) : nullptr;
    if (!World) World = GetWorld();

    if (UProjectileVisualManager* VisualManager = World ? World->GetSubsystem<UProjectileVisualManager>() : nullptr)
    {
        return VisualManager->GetVisualISM(TemplateISM);
    }
    return nullptr;
}

void AProjectile::SpawnEffectArea(UObject* WorldContext, int32 InTeamId, FVector Location, FVector Scale, TSubclassOf<class AEffectArea> EAClass, FEffectAreaInfo AreaInfo, AUnitBase* ActorToLockOn, bool UseAreaInfo)
{
	if (!EAClass)
	{
		return;
	}

	UWorld* World = nullptr;
	if (WorldContext)
	{
		// Avoid using CDO or UClass as world context; fall back to GetWorld in that case
		if (!WorldContext->HasAnyFlags(RF_ClassDefaultObject) && !WorldContext->IsA<UClass>())
		{
			World = GEngine ? GEngine->GetWorldFromContextObject(WorldContext, EGetWorldErrorMode::LogAndReturnNull) : nullptr;
		}
	}
	
	if (!World)
	{
		World = GetWorld();
	}

	if (!World)
	{
		UE_LOG(LogTemp, Error, TEXT("SpawnEffectArea: No valid world found to spawn EffectArea!"));
		return;
	}

	FQuat VisualRotationOffset = FQuat::Identity;
	FVector SpawnLocation = Location;

	if (World)
	{
		FHitResult HitResult;
		FVector TraceStart = Location + FVector(0, 0, 1000);
		FVector TraceEnd = Location - FVector(0, 0, 1000);
		FCollisionQueryParams TraceParams(SCENE_QUERY_STAT(EffectAreaTrace), true);

		if (World->LineTraceSingleByChannel(HitResult, TraceStart, TraceEnd, ECC_WorldStatic, TraceParams))
		{
			SpawnLocation.Z = HitResult.ImpactPoint.Z;
			VisualRotationOffset = AEffectArea::CalculateGroundRotationOffset(HitResult.ImpactNormal, FVector::ForwardVector);
		}
	}

	FTransform Transform;
	Transform.SetLocation(SpawnLocation);
	Transform.SetRotation(FQuat::Identity);
	Transform.SetScale3D(Scale);
		
	const auto MyEffectArea = Cast<AEffectArea>
						(UGameplayStatics::BeginDeferredActorSpawnFromClass
						(World, EAClass, Transform, ESpawnActorCollisionHandlingMethod::AlwaysSpawn));
	
	if (MyEffectArea != nullptr)
	{
		MyEffectArea->TeamId = InTeamId;
		MyEffectArea->VisualRotationOffset = VisualRotationOffset;

		// Apply AreaInfo if it's "valid" (using radius as indicator or if it was intended to be a pointer)
		// Since we pass it as a value, we check if Radius is non-zero.
		if (UseAreaInfo && AreaInfo.Radius > 0.f)
		{
			//MyEffectArea->StartRadius = AreaInfo.Radius;
			MyEffectArea->EndRadius = AreaInfo.Radius;
			MyEffectArea->BaseRadius = AreaInfo.Radius;
			MyEffectArea->AreaEffectOne = AreaInfo.Effect1;
			MyEffectArea->AreaEffectTwo = AreaInfo.Effect2;
			MyEffectArea->AreaEffectThree = AreaInfo.Effect3;
			MyEffectArea->BaseDamage = AreaInfo.Damage;
		}

		if(ActorToLockOn)
		{
			MyEffectArea->AttachToComponent(ActorToLockOn->GetMesh(), FAttachmentTransformRules::SnapToTargetNotIncludingScale, FName("rootSocket"));
		}
		
		UGameplayStatics::FinishSpawningActor(MyEffectArea, Transform);
	}
}

int32 AProjectile::ApplyRadialGameplayEffects(
	UObject* WorldContextObject,
	FVector Center,
	float Radius,
	int32 InTeamId,
	TSubclassOf<UGameplayEffect> EnemyEffect,
	TSubclassOf<UGameplayEffect> FriendlyEffect,
	bool bDrawDebug,
	float DebugDuration,
	float DebugThickness)
{
	// ImpactEvent/GroundHit fire on the CDO, so never trust 'self' for the world.
	// Resolve a valid world from the passed context object (mirrors SpawnEffectArea).
	UWorld* World = nullptr;
	if (WorldContextObject &&
		!WorldContextObject->HasAnyFlags(RF_ClassDefaultObject) &&
		!WorldContextObject->IsA<UClass>())
	{
		World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::LogAndReturnNull) : nullptr;
	}
	if (!World)
	{
		World = GetWorld();
	}
	if (!World || Radius <= 0.f)
	{
		return 0;
	}

	// Whole affected volume (drawn on every netmode so clients can see it too).
	if (bDrawDebug)
	{
		DrawDebugSphere(World, Center, Radius, 24, FColor::Yellow, false, DebugDuration, 0, DebugThickness);
	}

	// Authoritative state changes (applying gameplay effects) are server-only.
	const bool bServer = (World->GetNetMode() != NM_Client);

	// Allied-team mask lets alliances count as friendly, consistent with AEffectArea.
	int64 AlliedMask = 0;
	if (UGameInstance* GI = World->GetGameInstance())
	{
		if (UPlayerTeamSubsystem* TeamSub = GI->GetSubsystem<UPlayerTeamSubsystem>())
		{
			AlliedMask = TeamSub->GetAlliedTeamsMask(InTeamId);
		}
	}

	// Explicit object types: unit capsules are Pawn; meshes may be WorldDynamic/PhysicsBody.
	// (Don't rely on an empty array - its "match everything" behaviour is engine-version dependent.)
	TArray<TEnumAsByte<EObjectTypeQuery>> ObjectTypes;
	ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECC_Pawn));
	ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECC_WorldDynamic));
	ObjectTypes.Add(UEngineTypes::ConvertToObjectType(ECC_PhysicsBody));

	TArray<AActor*> OverlappedActors;
	UKismetSystemLibrary::SphereOverlapActors(
		World,
		Center,
		Radius,
		ObjectTypes,
		AUnitBase::StaticClass(),
		TArray<AActor*>(),
		OverlappedActors);

	int32 AffectedCount = 0;
	for (AActor* OverlappedActor : OverlappedActors)
	{
		AUnitBase* Unit = Cast<AUnitBase>(OverlappedActor);
		if (!Unit)
		{
			continue;
		}

		// Dead units already have their actor collision disabled, so the overlap won't return
		// them; this is a cheap defensive guard for the frame between death and collision-off.
		if (Unit->GetUnitState() == UnitData::Dead)
		{
			continue;
		}

		// Friendly = same team, or allied to InTeamId per the team subsystem mask.
		const int32 UnitTeam = Unit->TeamId;
		const bool bMaskFriendly = (UnitTeam >= 0 && UnitTeam < 64) && ((AlliedMask & (1LL << UnitTeam)) != 0);
		const bool bIsFriendly = (UnitTeam == InTeamId) || bMaskFriendly;

		const TSubclassOf<UGameplayEffect> EffectToApply = bIsFriendly ? FriendlyEffect : EnemyEffect;

		if (bServer && EffectToApply)
		{
			Unit->ApplyInvestmentEffect(EffectToApply);
			++AffectedCount;
		}

		if (bDrawDebug)
		{
			const FColor MarkColor = bIsFriendly ? FColor::Green : FColor::Red;
			DrawDebugSphere(World, Unit->GetMassActorLocation(), 40.f, 12, MarkColor, false, DebugDuration, 0, DebugThickness);
		}
	}

	return AffectedCount;
}

void AProjectile::GetGroundHitMeshState(FTransform& OutMeshTransform, FVector& OutVelocity, bool& bOutValid) const
{
	OutMeshTransform = GroundHitMeshTransform;
	OutVelocity = GroundHitVelocity;
	bOutValid = bHasGroundHitMeshState;
}

void AProjectile::BeginGroundHitMeshState(UInstancedStaticMeshComponent* InISM, int32 InInstanceIndex, const FTransform& FallbackMeshTransform, const FVector& InVelocity)
{
	GroundHitMeshTransform = FallbackMeshTransform;
	if (InISM && InInstanceIndex != INDEX_NONE)
	{
		FTransform Drawn;
		// World space; a hidden instance (scale 0) would hand over a wrong pose - keep the fallback then.
		if (InISM->GetInstanceTransform(InInstanceIndex, Drawn, true) && !Drawn.GetScale3D().IsNearlyZero())
		{
			GroundHitMeshTransform = Drawn;
		}
	}
	GroundHitVelocity = InVelocity;
	bHasGroundHitMeshState = true;
	ActiveGroundHitProjectile = this;
}

void AProjectile::EndGroundHitMeshState()
{
	bHasGroundHitMeshState = false;
	if (ActiveGroundHitProjectile == this)
	{
		ActiveGroundHitProjectile = nullptr;
	}
}

const AProjectile* AProjectile::ActiveGroundHitProjectile = nullptr;

bool AProjectile::GetActiveGroundHitMeshState(FTransform& OutMeshTransform, FVector& OutVelocity)
{
	// Game thread only: GroundHit is fired from the Mass processors' game-thread part.
	if (!IsInGameThread() || !ActiveGroundHitProjectile || !ActiveGroundHitProjectile->bHasGroundHitMeshState)
	{
		return false;
	}
	OutMeshTransform = ActiveGroundHitProjectile->GroundHitMeshTransform;
	OutVelocity = ActiveGroundHitProjectile->GroundHitVelocity;
	return true;
}
