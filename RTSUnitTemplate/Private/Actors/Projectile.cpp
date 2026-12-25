// Copyright 2022 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.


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

	// FIX: first delete all old instances to avoid "artifacts"
	if (ISMComponent)
	{
		ISMComponent->ClearInstances();
		InstanceIndex = INDEX_NONE;

		// Adds a new instance for the preview if a mesh was chosen
		if (ISMComponent->GetStaticMesh())
		{
			InstanceIndex = ISMComponent->AddInstance(FTransform::Identity);
		}

		// Initialises the instance for flight (sets direction etc.)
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

	// 1) Remove preview instances
	if (ISMComponent)
	{
		ISMComponent->ClearInstances();
		InstanceIndex = INDEX_NONE;
		ISMComponent->SetHiddenInGame(true);
	}

	// 2) Disable & hide editor VFX in game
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

	// 3) To be safe: no actor transform replication for the template
	// (the Mass visuals come from the VisualManager)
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
