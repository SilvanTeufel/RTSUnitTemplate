// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AUnitBase: turret aim, muzzle location, projectile and effect-area spawning (split from UnitBase.cpp, 22.12.2026 - no logic change).

#include "Characters/Unit/UnitBase.h"
#include "Core/RTSGroundShockwave.h"
#include "Core/RTSLog.h"
#include "System/DeathVFXBudgetSubsystem.h"
#include "Actors/LevelVFXSettingsActor.h"
#include "NiagaraFunctionLibrary.h"
#include "NiagaraSystem.h"
#include "Components/DecalComponent.h"
#include "Core/RTSSupplyMeasurement.h"
#include "GameModes/ResourceGameMode.h"
#include "Actors/EffectArea.h"
#include "Actors/AreaDecalComponent.h"
#include "Characters/Unit/BuildingBase.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "Actors/Waypoint.h"
#include "GAS/AttributeSetBase.h"
#include "AbilitySystemComponent.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "AIController.h"
#include "NavCollision.h"
#include "Widgets/UnitBaseHealthBar.h"
#include "Components/CapsuleComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Actors/Projectile.h"
#include "Hud/HUDBase.h"
#include "Kismet/GameplayStatics.h"
#include "Components/SkeletalMeshComponent.h"
#include "Controller/PlayerController/ControllerBase.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameModes/RTSGameModeBase.h"
#include "NavFilters/NavigationQueryFilter.h"
#include "System/LogisticsSubsystem.h"
#include "Navigation/CrowdAgentInterface.h"
#include "Navigation/CrowdManager.h"
#include "NavModifierComponent.h"
#include "NavAreas/NavArea_Obstacle.h"
#include "NavMesh/RecastNavMesh.h"
#include "System/RTSBuildingGapSubsystem.h"
#include "Components/BoxComponent.h"
#include "Core/CollisionUtils.h"
#include "Net/UnrealNetwork.h"
#include "Widgets/UnitTimerWidget.h"
#include "Mass/Replication/UnitRegistryReplicator.h"
#include "Widgets/SquadHealthBar.h"
#include "EngineUtils.h"
#include "System/PlayerTeamSubsystem.h"
#include "Components/AudioComponent.h"
#include "NiagaraComponent.h"
#include <climits>
#include "Mass/Projectile/ProjectileVisualManager.h"
#include "MassCommonFragments.h"
#include "MassEntitySubsystem.h"
#include "MassEntityManager.h"
#include "Mass/UnitMassTag.h"
#include "Core/RTSDeathBlast.h"
#include "Mass/MassActorBindingComponent.h"
#include "MassSignalSubsystem.h"
#include "Mass/Signals/MySignals.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Characters/Unit/GASUnit.h"
#include "Mass/MassUnitVisualFragments.h"
#include "Mass/Replication/ReplicationSettings.h"
#include "MassReplicationFragments.h"
#include "System/AutoAbilitySubsystem.h"




FVector AUnitBase::ApplyTurretYaw(const FVector& ActorSpacePoint) const
{
	// Only the vertex turret (one mesh, material turns the turret). A two-ISM turret (YawChaseISMName) already
	// turns its ISM instance, and the muzzle attached to it follows through CurrentRelativeTransform.
	const FMassVisualEffectFragment* Effect = GetEffectFragment();
	if (!Effect || !Effect->bVertexTurretEnabled || FMath::IsNearlyZero(Effect->VertexTurretYaw))
	{
		return ActorSpacePoint;
	}
	return Effect->VertexTurretPivot + FRotator(0.f, Effect->VertexTurretYaw, 0.f).RotateVector(ActorSpacePoint - Effect->VertexTurretPivot);
}

bool AUnitBase::GetMultiTurretMuzzle(FVector& OutActorSpaceMuzzle) const
{
	const AMassUnitBase* MassUnit = Cast<AMassUnitBase>(this);
	const UMassActorBindingComponent* Binding = MassUnit ? MassUnit->MassActorBindingComponent : nullptr;
	if (!Binding || !Binding->VertexTurrets3D.bEnabled || Binding->VertexTurrets3D.Turrets.Num() == 0)
	{
		return false;
	}
	const TArray<FMassVertexTurret3D>& Turrets = Binding->VertexTurrets3D.Turrets;
	const int32 NumTurrets = FMath::Min(Turrets.Num(), FMassVisualEffectFragment::MaxVertexTurrets3D);
	const FMassVisualEffectFragment* Effect = GetEffectFragment();

	// Turrets that aim at the target; none (no target yet, fragment not read yet) = all of them.
	int32 Candidates[FMassVisualEffectFragment::MaxVertexTurrets3D];
	int32 NumCandidates = 0;
	const uint8 AimMask = Effect ? Effect->VertexTurrets3DAimMask : 0;
	for (int32 t = 0; t < NumTurrets; ++t)
	{
		if (AimMask == 0 || (AimMask & (1 << t)))
		{
			Candidates[NumCandidates++] = t;
		}
	}

	const double Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
	if (Now - MultiTurretLastShotTime > MultiTurretShotSpacing)
	{
		++MultiTurretShotCounter;
		MultiTurretLastShotTime = Now;
	}
	const int32 Turret = Candidates[FMath::Max(0, MultiTurretShotCounter) % NumCandidates];

	const FMassVertexTurret3D& Settings = Turrets[Turret];
	FRotator Aim = FRotator::ZeroRotator;
	if (Effect && Turret < Effect->NumVertexTurrets3D)
	{
		Aim.Yaw = Effect->VertexTurret3DAngles[Turret].X;
		Aim.Pitch = Effect->VertexTurret3DAngles[Turret].Y;
	}
	// Same order as the material (Mat_Master_Skin_VAT, UseVertexTurret3D): pitch about Y, then yaw about Z.
	OutActorSpaceMuzzle = Settings.Pivot + Aim.RotateVector(Settings.Muzzle - Settings.Pivot);
	return true;
}

FVector AUnitBase::ApplyVertexAimPitch(const FVector& ActorSpacePoint) const
{
	const FMassVisualEffectFragment* Effect = GetEffectFragment();
	if (!Effect || !Effect->bVertexAimEnabled || FMath::IsNearlyZero(Effect->VertexAimPitch, 0.01f))
	{
		return ActorSpacePoint;
	}
	// Positive pitch turns the forward axis (X) up toward Z - same as the material (UseVertexAim).
	return Effect->VertexAimPivot + FRotator(Effect->VertexAimPitch, 0.f, 0.f).RotateVector(ActorSpacePoint - Effect->VertexAimPivot);
}

FVector AUnitBase::GetProjectileSpawnLocation(const FVector& AdditionalOffset) const
{
	const bool bIsClient = GetWorld() && GetWorld()->GetNetMode() == NM_Client;
	const AMassUnitBase* MassUnit = Cast<AMassUnitBase>(this);

	if (MassUnit && MassUnit->MassActorBindingComponent)
	{
		FMassEntityHandle EntityHandle = MassUnit->MassActorBindingComponent->GetEntityHandle();
		if (EntityHandle.IsValid())
		{
			UMassEntitySubsystem* EntitySubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>();
			if (EntitySubsystem)
			{
				const FMassEntityManager& EntityManager = EntitySubsystem->GetEntityManager();
				const FTransformFragment* TF = EntityManager.GetFragmentDataPtr<FTransformFragment>(EntityHandle);
				const FMassAgentCharacteristicsFragment* AC = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(EntityHandle);
				
				if (TF)
				{
					float LastGround = AC ? AC->LastGroundLocation : (TF->GetTransform().GetLocation().Z - GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
					
					TArray<UActorComponent*> Comps = GetComponentsByTag(USceneComponent::StaticClass(), TEXT("ProjectileSpawn"));
					FVector RelativeMuzzleLocation = ProjectileSpawnOffset;

					if (Comps.Num() > 0 && Comps[0])
					{
						if (USceneComponent* SpawnComp = Cast<USceneComponent>(Comps[0]))
						{
							bool bFoundInMass = false;
							if (UInstancedStaticMeshComponent* ParentISM = Cast<UInstancedStaticMeshComponent>(SpawnComp->GetAttachParent()))
							{
								if (const FMassUnitVisualFragment* VisualFrag = MassUnit->GetVisualFragment())
								{
									for (const FMassUnitVisualInstance& Instance : VisualFrag->VisualInstances)
									{
										if (Instance.TemplateISM == ParentISM)
										{
											RelativeMuzzleLocation = (SpawnComp->GetRelativeTransform() * Instance.CurrentRelativeTransform).GetLocation();
											bFoundInMass = true;
											break;
										}
									}
								}
							}
							
							if (!bFoundInMass)
							{
								RelativeMuzzleLocation = GetActorTransform().InverseTransformPosition(SpawnComp->GetComponentLocation());
							}
						}
					}
					// A turret in the mesh (bTurretAim) carries the muzzle with it. Ball turrets bring their own
					// muzzles and take turns (GetMultiTurretMuzzle).
					FVector MultiTurretMuzzle;
					if (GetMultiTurretMuzzle(MultiTurretMuzzle))
					{
						RelativeMuzzleLocation = MultiTurretMuzzle;
					}
					else
					{
						// A raised / lowered weapon (VertexAim) carries its muzzle along: pitch in the rest pose first, then
						// the turret yaw (the aim pivot lies on the yaw axis, e.g. the SalvoDroid neck).
						RelativeMuzzleLocation = ApplyTurretYaw(ApplyVertexAimPitch(RelativeMuzzleLocation));
					}
					
					// Z position: ground + (half + OffsetZ)
					float HalfHeight = GetCapsuleComponent()->GetScaledCapsuleHalfHeight();

					// CORRECTION: use FlyHeight instead of HalfHeight when the unit is flying
					float VerticalOffset = (AC && AC->bIsFlying) ? AC->FlyHeight : HalfHeight;
					float FinalZ = LastGround + (VerticalOffset + RelativeMuzzleLocation.Z);
					
					// XY-Position: Predicted Transform + Rotated OffsetXY
					FVector MuzzleXY = RelativeMuzzleLocation;
					MuzzleXY.Z = 0.f;
					FVector FinalPos = TF->GetTransform().TransformPosition(MuzzleXY);
					FinalPos.Z = FinalZ;

					// CORRECTION: take AttributeOffset on the server into account
					// A "ProjectileSpawn"-tagged component IS the muzzle: the attribute offset is the fallback for
					// units without one. Adding it on top pushed shot and muzzle flash ahead of the barrel
					// (Vector/Parallax: 200 uu) - and only on the server, the client used 0.
					const bool bHasTaggedMuzzle = Comps.Num() > 0 && Comps[0] != nullptr;
					float AttributeOffset = (bIsClient || bHasTaggedMuzzle) ? 0.f : (Attributes ? Attributes->GetProjectileScaleActorDirectionOffset() : 0.f);
					if (AttributeOffset != 0.f)
					{
						FVector ShootingUnitForward = TF->GetTransform().GetRotation().Vector();
						FinalPos += AttributeOffset * ShootingUnitForward;
					}

					return FinalPos + GetActorRotation().RotateVector(AdditionalOffset);
				}
			}
		}
	}

	const FName ProjectileSpawnTag = TEXT("ProjectileSpawn");

	// 0. Ball turrets bring their own muzzles (no entity yet: actor transform).
	FVector MultiTurretMuzzle;
	if (GetMultiTurretMuzzle(MultiTurretMuzzle))
	{
		return GetActorTransform().TransformPosition(MultiTurretMuzzle) + GetActorRotation().RotateVector(AdditionalOffset);
	}

	// 1. Try to find a component with the specific tag (Server or non-Mass Client)
	TArray<UActorComponent*> Comps = GetComponentsByTag(USceneComponent::StaticClass(), ProjectileSpawnTag);


	if (Comps.Num() > 0)
	{
		if (USceneComponent* SpawnComp = Cast<USceneComponent>(Comps[0]))
		{
			// Check if it's attached to an ISM
			UInstancedStaticMeshComponent* ParentISM = Cast<UInstancedStaticMeshComponent>(SpawnComp->GetAttachParent());
			if (ParentISM && MassUnit)
			{
				const FMassUnitVisualFragment* VisualFrag = MassUnit->GetVisualFragment();
				if (VisualFrag)
				{
					for (const FMassUnitVisualInstance& Instance : VisualFrag->VisualInstances)
					{
						if (Instance.TemplateISM == ParentISM)
						{
							const FVector LocalMuzzle = ApplyTurretYaw((SpawnComp->GetRelativeTransform() * Instance.CurrentRelativeTransform).GetLocation());
							FVector ResultLoc = MassUnit->GetMassActorTransform().TransformPosition(LocalMuzzle);

							return ResultLoc;
						}
					}
				}
			}
			
			// If not attached to ISM (e.g. attached to StaticMeshComponent), just use standard component location
			FVector MuzzleLocation = GetActorTransform().TransformPosition(ApplyTurretYaw(GetActorTransform().InverseTransformPosition(SpawnComp->GetComponentLocation()))) + GetActorRotation().RotateVector(AdditionalOffset);

			return MuzzleLocation;
		}
	}

	// 2. Fallback: Old Mass-based search for bHasMuzzle
	if (MassUnit) {
		const FMassUnitVisualFragment* VisualFrag = MassUnit->GetVisualFragment();
		if (VisualFrag) {
			for (const FMassUnitVisualInstance& Instance : VisualFrag->VisualInstances) {
				if (Instance.bHasMuzzle) {
					FTransform VisualMuzzleTransform = Instance.MuzzleOffset * Instance.CurrentRelativeTransform * MassUnit->GetMassActorTransform();
					return VisualMuzzleTransform.GetLocation();
				}
			}
		}
	}

	// 3. Fallback to default offset logic
	FVector ShootingUnitLocation = GetMassActorLocation();


	// CORRECTION: if the unit is flying, add the flight height to the base Z position
	if (IsFlying)
	{
		ShootingUnitLocation.Z += FlyHeight;
	}

	const FRotator ShootingUnitRotation = MassUnit ? MassUnit->GetMassActorRotation() : GetActorRotation();
	const FVector ShootingUnitForward = ShootingUnitRotation.Vector();
	
	const FVector RotatedProjectileSpawnOffset = ShootingUnitRotation.RotateVector(ProjectileSpawnOffset);
	
	// On client, ProjectileSpawnOffset already includes the attribute offset because it was synced from AIS_ProjectileSpawnOffset.
	float AttributeOffset = bIsClient ? 0.f : Attributes->GetProjectileScaleActorDirectionOffset();
	
	return ShootingUnitLocation + AttributeOffset * ShootingUnitForward + RotatedProjectileSpawnOffset + AdditionalOffset;
}

FVector AUnitBase::GetTwinProjectileRight(const AProjectile* ProjectileCDO, const FVector& DirToTarget2D) const
{
	if (ProjectileCDO && ProjectileCDO->bTwinOffsetFollowsShooter)
	{
		// Same rotation GetProjectileSpawnLocation uses, so the two points sit left and right of that center.
		const AMassUnitBase* MassUnit = Cast<AMassUnitBase>(this);
		const FRotator Rotation = MassUnit ? MassUnit->GetMassActorRotation() : GetActorRotation();
		return FRotator(0.f, Rotation.Yaw, 0.f).RotateVector(FVector::RightVector);
	}
	return DirToTarget2D.IsNearlyZero() ? GetActorRightVector() : FVector::CrossProduct(FVector::UpVector, DirToTarget2D);
}


void AUnitBase::SpawnProjectile_Implementation(AActor* Target, AActor* Attacker) // FVector TargetLocation
{
	AUnitBase* ShootingUnit = Cast<AUnitBase>(Attacker);

	if (!ProjectileBaseClass || !ShootingUnit) return;

	const AProjectile* ProjectileCDO = ProjectileBaseClass->GetDefaultObject<AProjectile>();
	
	if (ProjectileCDO->bUseMass)
	{
		SpawnProjectileWithEntities(Target, Attacker);
		return;
	}

	float TwinDistance = ProjectileCDO->TwinProjectileDistance;
	int32 HomingCount = ProjectileCDO->HomingMissleCount;

	int32 BaseCount = (HomingCount > 0) ? HomingCount : 1;

	// 2) Figure out the exact world‐space "aim" point
	FVector AimLocation = Target->GetActorLocation();
	if (AUnitBase* UnitTarget = Cast<AUnitBase>(Target))
	{
		if (!UnitTarget->bUseSkeletalMovement)
			AimLocation = UnitTarget->GetMassActorLocation(); 
	}
		
	TArray<FVector> SpawnPositions;
	FVector CenterSpawnPos = ShootingUnit->GetProjectileSpawnLocation();

	if (TwinDistance >= 10.f)
	{
		FVector DirToTarget = (AimLocation - CenterSpawnPos).GetSafeNormal2D();
		FVector RightVector = ShootingUnit->GetTwinProjectileRight(ProjectileCDO, DirToTarget);
		FVector RightOffset = RightVector * TwinDistance;
		SpawnPositions.Add(CenterSpawnPos - RightOffset); // Left
		SpawnPositions.Add(CenterSpawnPos + RightOffset); // Right
	}
	else
	{
		SpawnPositions.Add(CenterSpawnPos);
	}

	for (const FVector& ActualSpawnPos : SpawnPositions)
	{
		for (int32 i = 0; i < BaseCount; ++i)
		{
			FTransform Transform;
			Transform.SetLocation(ActualSpawnPos);

			FVector Direction = (AimLocation - Transform.GetLocation()).GetSafeNormal();
			
			// For homing multi-missiles, add a slight spread to the initial direction so they don't overlap perfectly
			if (HomingCount > 0 && BaseCount > 1)
			{
				float SpreadAngle = 10.0f; // degrees
				float Angle = (360.0f / BaseCount) * i;
				FVector Right, Up;
				Direction.FindBestAxisVectors(Right, Up);
				Direction = (Direction + (Right * FMath::Cos(FMath::DegreesToRadians(Angle)) + Up * FMath::Sin(FMath::DegreesToRadians(Angle))) * 0.1f).GetSafeNormal();
			}

			FRotator InitialRotation = Direction.Rotation() + ProjectileRotationOffset;

			Transform.SetRotation(FQuat(InitialRotation));
			Transform.SetScale3D(ShootingUnit->ProjectileScale);

			const auto MyProjectile = Cast<AProjectile>
								(UGameplayStatics::BeginDeferredActorSpawnFromClass
								(this, ProjectileBaseClass, Transform,  ESpawnActorCollisionHandlingMethod::AlwaysSpawn));
				if (MyProjectile != nullptr)
				{
					if (HomingCount > 0) MyProjectile->FollowTarget = true;
					
					// Initialize in-projectile rotation offset so per-frame steering matches mesh forward
					MyProjectile->RotationOffset = ShootingUnit->ProjectileRotationOffset;
					
					MyProjectile->Init(Target, Attacker);
					MyProjectile->SetProjectileVisibility();
					UGameplayStatics::FinishSpawningActor(MyProjectile, Transform);
					MyProjectile->SetReplicates(true);
				}
		}
	}
}


void AUnitBase::SpawnProjectileFromClass_Implementation(
    AActor* Aim,
    AActor* Attacker,
    TSubclassOf<AProjectile> ProjectileClass,
    int MaxPiercedTargets,
    bool FollowTarget,
    int ProjectileCount,
    float Spread,
    bool IsBouncingNext,
    bool IsBouncingBack,
    bool DisableAutoZOffset,
    float ZOffset,
    float Scale,
    FVector SpawnOffset)
{
    if (!Aim || !Attacker || !ProjectileClass) return;

    AUnitBase* ShootingUnit = Cast<AUnitBase>(Attacker);
    if (!ShootingUnit) return;
    AUnitBase* TargetUnit   = Cast<AUnitBase>(Aim);

    const AProjectile* ProjectileCDO = ProjectileClass->GetDefaultObject<AProjectile>();

    // We proceed to the main loop to handle both Actor-based and Mass-based projectiles uniformly,
    // ensuring correct transforms and multi-shot logic.

    float TwinDistance = ProjectileCDO->TwinProjectileDistance;
    int32 HomingCount = ProjectileCDO->HomingMissleCount;

    int32 BaseCount = (HomingCount > 0) ? HomingCount : ProjectileCount;

    FVector ShootingUnitLocation = ShootingUnit->GetMassActorLocation();

    // 1) Determine the true “center” we want to spread around
    FVector AimCenter = Aim->GetActorLocation();
    if (TargetUnit && !TargetUnit->bUseSkeletalMovement)
    {
    	AimCenter = TargetUnit->GetMassActorLocation(); 
    }

    // 2) Compute vertical half-height for auto Z-offset
    FVector TargetBoxSize = Aim->GetComponentsBoundingBox().GetSize();
    const float HalfHeight = DisableAutoZOffset ? 0.f : TargetBoxSize.Z * 0.5f;

    TArray<FVector> SpawnPositions;
    FVector CenterSpawnPos = ShootingUnit->GetProjectileSpawnLocation(SpawnOffset);

    if (TwinDistance >= 10.f)
    {
        FVector DirToTarget = (AimCenter - CenterSpawnPos).GetSafeNormal2D();
        FVector RightVector = ShootingUnit->GetTwinProjectileRight(ProjectileCDO, DirToTarget);
        FVector RightOffset = RightVector * TwinDistance;
        SpawnPositions.Add(CenterSpawnPos - RightOffset); // Left
        SpawnPositions.Add(CenterSpawnPos + RightOffset); // Right
    }
    else
    {
        SpawnPositions.Add(CenterSpawnPos);
    }

    for (const FVector& ActualSpawnPos : SpawnPositions)
    {
        for (int32 Count = 0; Count < BaseCount; ++Count)
        {
            // alternate left/right spread
            int32  MultiAngle     = (Count == 0) ? 0 : ((Count & 1) ? 1 : -1);
            FVector ToCenterDir   = (AimCenter - ShootingUnitLocation).GetSafeNormal();
            FVector PerpOffsetDir = FRotator(0.f, MultiAngle * 90.f, 0.f).RotateVector(ToCenterDir);
            
            float ActualSpread = Spread;
            if (HomingCount <= 0)
            {
                if (Count == 0) ActualSpread = 0.f;
                else if (Count == 1 || Count == 2) ActualSpread = Spread;
                else if (Count == 3 || Count == 4) ActualSpread = Spread / 2.0f;
                else if (Count == 5 || Count == 6) ActualSpread = Spread + (Spread / 2.0f);
                else ActualSpread = Spread + (Count / 2) * (Spread / 2.0f);
            }
            else if (ProjectileCount <= 1)
            {
                ActualSpread = 0.f;
            }
            FVector SpreadOffset  = PerpOffsetDir * ActualSpread;

            // final aim point for this shot
            FVector LocationToShoot = AimCenter + SpreadOffset;
            LocationToShoot.Z     += HalfHeight + ZOffset;

            // 3) Build spawn transform
            FTransform SpawnXf;
            SpawnXf.SetLocation(ActualSpawnPos);

            FVector Dir          = (LocationToShoot - SpawnXf.GetLocation()).GetSafeNormal();

            // For homing multi-missiles, add a slight initial direction variance
            if (HomingCount > 0 && BaseCount > 1)
            {
                float Angle = (360.0f / BaseCount) * Count;
                FVector Right, Up;
                Dir.FindBestAxisVectors(Right, Up);
                Dir = (Dir + (Right * FMath::Cos(FMath::DegreesToRadians(Angle)) + Up * FMath::Sin(FMath::DegreesToRadians(Angle))) * 0.1f).GetSafeNormal();
            }

            const FRotator InitialRot  = Dir.Rotation() + ProjectileRotationOffset;
            SpawnXf.SetRotation(FQuat(InitialRot));
            SpawnXf.SetScale3D(ShootingUnit->ProjectileScale * Scale);

            // 4) Deferred spawn + init
            
            if (ProjectileCDO && ProjectileCDO->bUseMass)
            {
                float SpeedFromAttributes = Attributes ? Attributes->GetProjectileSpeed() : 0.f;
                float FinalSpeed = SpeedFromAttributes;

                // ROBUSTNESS: if the attribute returns 0, use the CDO default value
                if (FinalSpeed <= 0.f && ProjectileCDO)
                {
                    FinalSpeed = ProjectileCDO->MovementSpeed;
                }

                float InitialAngle = 0.f;
                float RotSpeed = 0.f;
                float MaxRadius = 0.f;
                float InterpSpeed = ProjectileCDO->HomingInterpSpeed;
                bool bFollow = ProjectileCDO->FollowTarget;

                if (HomingCount > 0)
                {
                    bFollow = true;
                    FinalSpeed += FMath::RandRange(-ProjectileCDO->HomingSpeedVariation, ProjectileCDO->HomingSpeedVariation);
                    FinalSpeed = FMath::Max(FinalSpeed, 100.f); // At least 100 units/s when homing
                    InitialAngle = FMath::RandRange(0.f, 360.f);
                    RotSpeed = ProjectileCDO->HomingRotationSpeed * FMath::RandRange(0.9f, 1.4f);
                    if (FMath::RandBool()) RotSpeed *= -1.f;
                    MaxRadius = ProjectileCDO->HomingMaxSpiralRadius * FMath::RandRange(0.8f, 1.2f);
                }

                // Resolve Entity Handles for server/client replication
                FMassEntityHandle ShooterEntity;
                if (UMassActorBindingComponent* ShooterBind = ShootingUnit->FindComponentByClass<UMassActorBindingComponent>())
                {
                    ShooterEntity = ShooterBind->GetEntityHandle();
                }

                FMassEntityHandle TargetEntity;
                if (Aim)
                {
                    if (UMassActorBindingComponent* TargetBind = Aim->FindComponentByClass<UMassActorBindingComponent>())
                    {
                        TargetEntity = TargetBind->GetEntityHandle();
                    }
                }

                // 1) Spawn authoritative entity on Server
                if (UProjectileVisualManager* VisualManager = GetWorld()->GetSubsystem<UProjectileVisualManager>())
                {
                    VisualManager->SpawnMassProjectile(ProjectileClass, SpawnXf, Attacker, Aim, LocationToShoot, ShooterEntity, TargetEntity, FinalSpeed, TeamId, bFollow, InitialAngle, RotSpeed, MaxRadius, InterpSpeed, nullptr, SpawnXf.GetScale3D(), -1.f, MaxPiercedTargets, false, nullptr, nullptr, nullptr, FEffectAreaInfo());
                }
            }
            else
            {
                AProjectile* MyProj = Cast<AProjectile>(
                    UGameplayStatics::BeginDeferredActorSpawnFromClass(
                        this,
                        ProjectileClass,
                        SpawnXf,
                        ESpawnActorCollisionHandlingMethod::AlwaysSpawn
                    )
                );

                if (MyProj)
                {
                    // cache our manually computed aim point
                    MyProj->TargetLocation   = LocationToShoot;
            
                    if (HomingCount > 0) MyProj->FollowTarget = true;
                    else MyProj->FollowTarget = FollowTarget;
            
                    // Ensure projectile uses the same mesh rotation offset as the shooter
                    MyProj->RotationOffset = ShootingUnit->ProjectileRotationOffset;
            
                    MyProj->InitForAbility(Aim, Attacker);
            
                    //MyProj->Mesh_A->OnComponentBeginOverlap.AddDynamic(MyProj, &AProjectile::OnOverlapBegin);
                    MyProj->MaxPiercedTargets = MaxPiercedTargets;
                    MyProj->IsBouncingNext    = IsBouncingNext;
                    MyProj->IsBouncingBack    = IsBouncingBack;
            
                    MyProj->SetProjectileVisibility();
                    UGameplayStatics::FinishSpawningActor(MyProj, SpawnXf);
                    MyProj->SetReplicates(true);
                }
            }
        }
    }

    // 2) Increment replication counter for clients once for the whole burst
    if (RTSReplicationSettings::GetReplicationMode() == RTSReplicationSettings::Mass && HasAuthority())
    {
        const AProjectile* ProjectileCDO_Inner = ProjectileClass->GetDefaultObject<AProjectile>();
        float SpeedFromAttributes = Attributes ? Attributes->GetProjectileSpeed() : 0.f;
        if (SpeedFromAttributes <= 0.f) SpeedFromAttributes = ProjectileCDO_Inner->MovementSpeed;

        // Resolve Entity Handles
        FMassEntityHandle ShooterEntity;
        if (UMassActorBindingComponent* ShooterBind = ShootingUnit->FindComponentByClass<UMassActorBindingComponent>())
            ShooterEntity = ShooterBind->GetEntityHandle();

        FMassEntityHandle TargetEntity;
        if (Aim)
            if (UMassActorBindingComponent* TargetBind = Aim->FindComponentByClass<UMassActorBindingComponent>())
                TargetEntity = TargetBind->GetEntityHandle();

        IncrementMassProjectileFireCounter(
            ProjectileClass, 
            SpeedFromAttributes, 
            ShooterEntity, 
            TargetEntity, 
            0.f, // InitialAngle (will be randomized on client if needed)
            ProjectileCDO_Inner->HomingRotationSpeed, 
            ProjectileCDO_Inner->HomingMaxSpiralRadius, 
            ProjectileCDO_Inner->HomingInterpSpeed, 
            ProjectileCDO_Inner->FollowTarget || (HomingCount > 0), 
            AimCenter, // Pass center instead of spread location
            ShootingUnit->ProjectileScale * Scale, 
            Spread, 
            -1.f, 
            MaxPiercedTargets,
            ProjectileCount,
            IsBouncingNext,
            IsBouncingBack,
            ZOffset,
            SpawnOffset,
            DisableAutoZOffset,
            TwinDistance,
            nullptr,
            nullptr,
            nullptr,
            FEffectAreaInfo()
        );
    }
}

void AUnitBase::SpawnProjectileFromClassWithAim_Implementation(
    FVector Aim,
    TSubclassOf<AProjectile> ProjectileClass,
    int MaxPiercedTargets,
    int ProjectileCount,
    float Spread,
    bool IsBouncingNext,
    bool IsBouncingBack,
    float ZOffset,
    float Scale,
    FVector SpawnOffset,
    float ExtraDamage,
    TSubclassOf<class UGameplayEffect> NewEffect,
    TSubclassOf<class UGameplayEffect> NewEffect2,
    TSubclassOf<class UGameplayEffect> NewEffect3,
    FEffectAreaInfo AreaInfo
)
{
    if (!ProjectileClass)
        return;

    const AProjectile* ProjectileCDO = ProjectileClass->GetDefaultObject<AProjectile>();
    float TwinDistance = ProjectileCDO->TwinProjectileDistance;
    int32 HomingCount = ProjectileCDO->HomingMissleCount;

    if (HomingCount > 0) HomingCount = ProjectileCount;

    int32 BaseCount = (HomingCount > 0) ? HomingCount : ProjectileCount;
    float FinalDamage = ProjectileCDO->Damage + ExtraDamage;
    if (ProjectileCDO->AttackDamageMultiplier > 0.f && Attributes)
    {
        FinalDamage += Attributes->GetAttackDamage() * ProjectileCDO->AttackDamageMultiplier;
    }

	// --- ADD THIS SECTION to determine spawner's location for Aim Direction ---
	FVector SpawnerLocationForAimDir = GetMassActorLocation(); // Default to actor's root location

    // Base spawn‐origin offset
    FVector CenterSpawnOrigin = GetProjectileSpawnLocation();

    TArray<FVector> SpawnPositions;
    if (TwinDistance >= 10.f)
    {
        FVector DirToTarget = (Aim - CenterSpawnOrigin).GetSafeNormal2D();
        FVector RightVector = GetTwinProjectileRight(ProjectileCDO, DirToTarget);
        FVector RightOffset = RightVector * TwinDistance;
        SpawnPositions.Add(CenterSpawnOrigin - RightOffset); // Left
        SpawnPositions.Add(CenterSpawnOrigin + RightOffset); // Right
    }
    else
    {
        SpawnPositions.Add(CenterSpawnOrigin);
    }

    for (const FVector& ActualSpawnOrigin : SpawnPositions)
    {
        for (int32 i = 0; i < BaseCount; ++i)
        {
            // Alternate left/right offsets for multi‐shot spread
            const int   MultiAngle    = (i == 0) ? 0 : ((i & 1) ? 1 : -1);
            const FVector ToAimDir     = (Aim - SpawnerLocationForAimDir).GetSafeNormal();
            
            float ActualSpread = Spread;
            if (HomingCount <= 0)
            {
                if (i == 0) ActualSpread = 0.f;
                else if (i == 1 || i == 2) ActualSpread = Spread;
                else if (i == 3 || i == 4) ActualSpread = Spread / 2.0f;
                else if (i == 5 || i == 6) ActualSpread = Spread + (Spread / 2.0f);
                else ActualSpread = Spread + (i / 2) * (Spread / 2.0f);
            }
            else if (ProjectileCount <= 1)
            {
                ActualSpread = 0.f;
            }

            const FVector SpreadOffset = FRotator(0.f, MultiAngle * 90.f, 0.f)
                                         .RotateVector(ToAimDir)
                                         * ActualSpread;

            // Compute this shot’s exact world target point
            FVector LocationToShoot = Aim + SpreadOffset;
            // Overwrite Z so we use the Aim.Z (instead of adding our own Z)
            LocationToShoot.Z = Aim.Z + ZOffset;

            // Build the spawn transform
            FTransform SpawnXf;
            FVector FinalSpawnPos = ActualSpawnOrigin + GetActorRotation().RotateVector(SpawnOffset);
            SpawnXf.SetLocation(FinalSpawnPos);

            FVector Dir         = (LocationToShoot - FinalSpawnPos).GetSafeNormal();

            // For homing multi-missiles, add a slight initial direction variance
            if (HomingCount > 0 && BaseCount > 1)
            {
                float Angle = (360.0f / BaseCount) * i;
                FVector Right, Up;
                Dir.FindBestAxisVectors(Right, Up);
                Dir = (Dir + (Right * FMath::Cos(FMath::DegreesToRadians(Angle)) + Up * FMath::Sin(FMath::DegreesToRadians(Angle))) * 0.1f).GetSafeNormal();
            }

            const FRotator InitialRot = Dir.Rotation() + ProjectileRotationOffset;
            SpawnXf.SetRotation(FQuat(InitialRot));
            SpawnXf.SetScale3D(ProjectileScale * Scale);

            // Spawn deferred so we can Init
            if (ProjectileCDO && ProjectileCDO->bUseMass)
            {
                float SpeedFromAttributes = Attributes ? Attributes->GetProjectileSpeed() : 0.f;
                float FinalSpeed = SpeedFromAttributes;

                // ROBUSTNESS: if the attribute returns 0, use the CDO default value
                if (FinalSpeed <= 0.f && ProjectileCDO)
                {
                    FinalSpeed = ProjectileCDO->MovementSpeed;
                }

                float InitialAngle = 0.f;
                float RotSpeed = 0.f;
                float MaxRadius = 0.f;
                float InterpSpeed = ProjectileCDO->HomingInterpSpeed;
                
                // For aimed shots (static point), we only want to "follow" if it's a homing projectile
                // Non-homing aimed shots should be linear to allow flying past the target easily
                bool bFollow = false;

                if (HomingCount > 0)
                {
                    bFollow = true;
                    FinalSpeed += FMath::RandRange(-ProjectileCDO->HomingSpeedVariation, ProjectileCDO->HomingSpeedVariation);
                    FinalSpeed = FMath::Max(FinalSpeed, 100.f); // At least 100 units/s when homing
                    InitialAngle = FMath::RandRange(0.f, 360.f);
                    RotSpeed = ProjectileCDO->HomingRotationSpeed * FMath::RandRange(0.9f, 1.4f);
                    if (FMath::RandBool()) RotSpeed *= -1.f;
                    MaxRadius = ProjectileCDO->HomingMaxSpiralRadius * FMath::RandRange(0.8f, 1.2f);
                }

                // Resolve Shooter Entity Handle
                FMassEntityHandle ShooterEntity;
                if (UMassActorBindingComponent* ShooterBind = FindComponentByClass<UMassActorBindingComponent>())
                {
                    ShooterEntity = ShooterBind->GetEntityHandle();
                }

                // 1) Spawn authoritative entity on Server
                if (UProjectileVisualManager* VisualManager = GetWorld()->GetSubsystem<UProjectileVisualManager>())
                {
                    VisualManager->SpawnMassProjectile(ProjectileClass, SpawnXf, this, nullptr, LocationToShoot, ShooterEntity, FMassEntityHandle(), FinalSpeed, TeamId, bFollow, InitialAngle, RotSpeed, MaxRadius, InterpSpeed, nullptr, SpawnXf.GetScale3D(), FinalDamage, MaxPiercedTargets, false, NewEffect, NewEffect2, NewEffect3, AreaInfo);
                }
            }
            else
            {
                AProjectile* Proj = Cast<AProjectile>(
                    UGameplayStatics::BeginDeferredActorSpawnFromClass(
                        this,
                        ProjectileClass,
                        SpawnXf,
                        ESpawnActorCollisionHandlingMethod::AlwaysSpawn
                    )
                );

                if (Proj)
                {
                    // Cache our manual location‐aim
                    Proj->TargetLocation    = LocationToShoot;
            
                    // Initialize in-projectile rotation offset from this unit
                    Proj->RotationOffset = ProjectileRotationOffset;
            
                    Proj->InitForLocationPosition(LocationToShoot, this);
            
                    //Proj->Mesh_A->OnComponentBeginOverlap.AddDynamic(Proj, &AProjectile::OnOverlapBegin);
                    Proj->MaxPiercedTargets = MaxPiercedTargets;
                    Proj->Damage = FinalDamage;
                    Proj->IsBouncingNext    = IsBouncingNext;
                    Proj->IsBouncingBack    = IsBouncingBack;
                    Proj->ProjectileEffect = NewEffect;
                    Proj->ProjectileEffect2 = NewEffect2;
                    Proj->ProjectileEffect3 = NewEffect3;
            
                    Proj->SetProjectileVisibility();
                    UGameplayStatics::FinishSpawningActor(Proj, SpawnXf);
                    Proj->SetReplicates(true);
                }
            }
        }
    }

    // 2) Increment replication counter for clients once for the whole burst
    if (RTSReplicationSettings::GetReplicationMode() == RTSReplicationSettings::Mass && HasAuthority())
    {
        const AProjectile* ProjectileCDO_Inner = ProjectileClass->GetDefaultObject<AProjectile>();
        float SpeedFromAttributes = Attributes ? Attributes->GetProjectileSpeed() : 0.f;
        if (SpeedFromAttributes <= 0.f) SpeedFromAttributes = ProjectileCDO_Inner->MovementSpeed;

        FMassEntityHandle ShooterEntity;
        if (UMassActorBindingComponent* ShooterBind = FindComponentByClass<UMassActorBindingComponent>())
            ShooterEntity = ShooterBind->GetEntityHandle();

        IncrementMassProjectileFireCounter(
            ProjectileClass, 
            SpeedFromAttributes, 
            ShooterEntity, 
            FMassEntityHandle(), 
            0.f, 
            ProjectileCDO_Inner->HomingRotationSpeed, 
            ProjectileCDO_Inner->HomingMaxSpiralRadius, 
            ProjectileCDO_Inner->HomingInterpSpeed, 
            HomingCount > 0, 
            Aim, 
            ProjectileScale * Scale, 
            Spread, 
            FinalDamage, 
            MaxPiercedTargets, 
            ProjectileCount, 
            IsBouncingNext, 
            IsBouncingBack, 
            ZOffset, 
            SpawnOffset, 
            false, 
            TwinDistance, 
            NewEffect, 
            NewEffect2, 
            NewEffect3, 
            AreaInfo
        );
    }
}

void AUnitBase::IncrementMassProjectileFireCounter(TSubclassOf<class AProjectile> ProjectileClass, float Speed, FMassEntityHandle ShooterEntity, FMassEntityHandle TargetEntity,
    float InitialAngle, float RotSpeed, float MaxRadius, float InterpSpeed, bool bFollow, FVector TargetLocation, FVector Scale, float Spread, float Damage, int32 MaxPiercedTargets,
    int32 ProjectileCount, bool IsBouncingNext, bool IsBouncingBack, float ZOffset, FVector SpawnOffset, bool DisableAutoZOffset, float TwinProjectileDistance, TSubclassOf<class UGameplayEffect> ProjectileEffect, TSubclassOf<class UGameplayEffect> ProjectileEffect2, TSubclassOf<class UGameplayEffect> ProjectileEffect3, FEffectAreaInfo AreaInfo)
{
    if (!ProjectileClass || !HasAuthority()) return;

    FMassEntityHandle EntityToUse = ShooterEntity;
    if (!EntityToUse.IsValid())
    {
        if (UMassActorBindingComponent* Binding = FindComponentByClass<UMassActorBindingComponent>())
        {
            EntityToUse = Binding->GetEntityHandle();
        }
    }

    if (!EntityToUse.IsValid())
    {
        return;
    }

    if (UMassEntitySubsystem* MassSubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>())
    {
        FMassEntityManager& EntityManager = MassSubsystem->GetMutableEntityManager();
        if (FMassAIStateFragment* AIS = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(EntityToUse))
        {
            AIS->ProjectileFireCounter++;
            AIS->LastProjectileClass = ProjectileClass;
            AIS->LastProjectileSpeed = Speed;
            AIS->LastHomingInitialAngle = InitialAngle;
            AIS->LastHomingRotationSpeed = RotSpeed;
            AIS->LastHomingMaxSpiralRadius = MaxRadius;
            AIS->LastHomingInterpSpeed = InterpSpeed;
            AIS->LastbFollowTarget = bFollow;
            AIS->LastProjectileTargetLocation = TargetLocation;
            AIS->LastProjectileScale = Scale;
            AIS->LastProjectileSpread = Spread;
            AIS->LastProjectileDamage = Damage;
            AIS->LastProjectileMaxPiercedTargets = MaxPiercedTargets;
            AIS->LastProjectileCount = ProjectileCount;
            AIS->LastIsBouncingNext = IsBouncingNext;
            AIS->LastIsBouncingBack = IsBouncingBack;
            AIS->LastZOffset = ZOffset;
            AIS->LastProjectileSpawnOffset = SpawnOffset;
            AIS->LastDisableAutoZOffset = DisableAutoZOffset;
            AIS->LastTwinProjectileDistance = TwinProjectileDistance;
            AIS->LastProjectileEffect = ProjectileEffect;
            AIS->LastProjectileEffect2 = ProjectileEffect2;
            AIS->LastProjectileEffect3 = ProjectileEffect3;
          		AIS->LastAreaInfo = AreaInfo;

            // Resolve target NetID
            AIS->LastTargetNetID = 0;
            if (TargetEntity.IsValid())
            {
                if (const FMassNetworkIDFragment* NetIDFrag = EntityManager.GetFragmentDataPtr<FMassNetworkIDFragment>(TargetEntity))
                {
                    AIS->LastTargetNetID = NetIDFrag->NetID.GetValue();
                }
            }
        }
    }
}


void AUnitBase::HandleProjectileImpact_Implementation(AActor* Shooter, const FVector& ImpactLocation, TSubclassOf<class AProjectile> ProjectileClass, float DamageOverride, TSubclassOf<class UGameplayEffect> ProjectileEffect, TSubclassOf<class UGameplayEffect> ProjectileEffect2, TSubclassOf<class UGameplayEffect> ProjectileEffect3)
{
	if (!ProjectileClass)
	{
		return;
	}

	const AProjectile* CDO = Cast<AProjectile>(ProjectileClass->GetDefaultObject());
	if (!CDO)
	{
		return;
	}

	// Mark as attacked
	Attacked(Shooter);

	// Calculate Damage
	float NewDamage = (DamageOverride >= 0.f) ? DamageOverride : CDO->Damage;
	AUnitBase* ShootingUnit = Cast<AUnitBase>(Shooter);
	// A bunker's shot for a loaded unit hits with that unit's attack values.
	const AUnitBase* DamageUnit = ShootingUnit ? ShootingUnit->GetProjectileDamageSource(ProjectileClass) : nullptr;

	if (DamageUnit)
	{
		const UAttributeSetBase* ShooterAttributes = DamageUnit->Attributes;
		if (ShooterAttributes)
		{
			if (CDO->UseAttributeDamage && DamageOverride < 0.f)
			{
				NewDamage = ShooterAttributes->GetAttackDamage() - Attributes->GetArmor();
				if (DamageUnit->IsDoingMagicDamage)
					NewDamage = ShooterAttributes->GetAttackDamage() - Attributes->GetMagicResistance();
			}
			else if (DamageOverride < 0.f)
			{
				NewDamage = CDO->Damage - Attributes->GetArmor();
				if (DamageUnit->IsDoingMagicDamage)
					NewDamage = CDO->Damage - Attributes->GetMagicResistance();
			}
		}
	}

    if (CDO->IsHealing)
    {
        if (Attributes)
        {
            SetHealth_Implementation(FMath::Min(Attributes->GetMaxHealth(), Attributes->GetHealth() + NewDamage));
        }
    }
    else
    {
        UAttributeSetBase* CurrentAttributes = Attributes;
        if (CDO->bDamageAsGameplayEffect)
            ApplyDamageAsEffect(NewDamage);
        else if (CurrentAttributes && CurrentAttributes->GetShield() <= 0)
            SetHealth_Implementation(CurrentAttributes->GetHealth() - NewDamage);
        else if (CurrentAttributes)
            SetShield_Implementation(CurrentAttributes->GetShield() - NewDamage);

        // Grant Experience - FIX: Added team check to prevent XP on friendly fire
        if (ShootingUnit && (ShootingUnit->TeamId != TeamId))
        {
            ShootingUnit->IncreaseExperience();
            // Automatic abilities of the unit that was hit (Mass projectiles land here, not in AProjectile::Impact).
            UAutoAbilitySubsystem::NotifyTrigger(this, EAutoAbilityTrigger::OnHit, ShootingUnit);
        }
    }

	// Apply ProjectileEffect
	if (ProjectileEffect)
	{
		ApplyInvestmentEffect(ProjectileEffect);
	}
	else if (CDO->ProjectileEffect)
	{
		ApplyInvestmentEffect(CDO->ProjectileEffect);
	}

	if (ProjectileEffect2)
	{
		ApplyInvestmentEffect(ProjectileEffect2);
	}
	else if (CDO->ProjectileEffect2)
	{
		ApplyInvestmentEffect(CDO->ProjectileEffect2);
	}

	if (ProjectileEffect3)
	{
		ApplyInvestmentEffect(ProjectileEffect3);
	}
	else if (CDO->ProjectileEffect3)
	{
		ApplyInvestmentEffect(CDO->ProjectileEffect3);
	}

	// Visuals/Sound
	if (APerformanceUnit* PerfShooter = Cast<APerformanceUnit>(ShootingUnit))
	{
		// Face towards impact
		const FVector FromLoc = ShootingUnit->GetMassActorLocation();
		const FRotator FaceRot = (ImpactLocation - FromLoc).Rotation();
		PerfShooter->FireEffectsAtLocation(CDO->ImpactVFX, CDO->ImpactSound, CDO->ScaleImpactVFX, CDO->ScaleImpactSound, ImpactLocation, 2.0f, FaceRot);
	}
	RTSGroundShockwave::FireProjectileImpact(ShootingUnit, ProjectileClass, ImpactLocation);
}

void AUnitBase::HandleEffectAreaImpact_Implementation(float Damage, bool IsHealing, TSubclassOf<class UGameplayEffect> Effect1, TSubclassOf<class UGameplayEffect> Effect2, TSubclassOf<class UGameplayEffect> Effect3)
{
	if (!HasAuthority()) return;

	float NewDamage = Damage;

	// Apply Magic Resistance logic if it's not a healing area
	// EffectAreas are always considered Magic Damage
	if (!IsHealing && Attributes)
	{
		NewDamage = Damage - Attributes->GetMagicResistance();
	}

	NewDamage = FMath::Max(0.f, NewDamage);

	if (IsHealing)
	{
		if (Attributes)
		{
			SetHealth_Implementation(FMath::Min(Attributes->GetMaxHealth(), Attributes->GetHealth() + NewDamage));
		}
	}
	else
	{
		if (Attributes)
		{
			if (Attributes->GetShield() <= 0)
				SetHealth_Implementation(Attributes->GetHealth() - NewDamage);
			else
				SetShield_Implementation(Attributes->GetShield() - NewDamage);
		}
	}

	// Apply Gameplay Effects
	if (Effect1) ApplyInvestmentEffect(Effect1);
	if (Effect2) ApplyInvestmentEffect(Effect2);
	if (Effect3) ApplyInvestmentEffect(Effect3);
}

void AUnitBase::SpawnEffectArea(int InTeamId, FVector Location, FVector Scale, TSubclassOf<class AEffectArea> EAClass, AUnitBase* ActorToLockOn)
{
	if (!EAClass) return;
	
	FQuat VisualRotationOffset = FQuat::Identity;
	FVector SpawnLocation = Location;

	UWorld* World = GetWorld();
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
						(this, EAClass, Transform,  ESpawnActorCollisionHandlingMethod::AlwaysSpawn));
	
	if (MyEffectArea != nullptr)
	{
		MyEffectArea->TeamId = InTeamId;
		MyEffectArea->VisualRotationOffset = VisualRotationOffset;

		if(ActorToLockOn)
		{
			MyEffectArea->AttachToComponent(ActorToLockOn->GetMesh(), FAttachmentTransformRules::SnapToTargetNotIncludingScale, FName("rootSocket"));
		}
		
		UGameplayStatics::FinishSpawningActor(MyEffectArea, Transform);
	}
}

void AUnitBase::SpawnProjectileWithEntities(AActor* Target, AActor* Attacker, FMassEntityHandle ShooterEntity, FMassEntityHandle TargetEntity, const AUnitBase* Source)
{
    // Source: the unit whose projectile this is (a bunker firing for a loaded unit) - its class, scale,
    // rotation and speed; position and team stay this unit's.
    const AUnitBase* Src = Source ? Source : this;
    // AirGroundAttackMode can pick another class and spawn point per target (own shots only, not a loaded unit's).
    FVector ShotSpawnOffset = FVector::ZeroVector;
    const TSubclassOf<AProjectile> ProjectileClass = Source ? Src->ProjectileBaseClass : GetProjectileClassForCurrentTarget(ShotSpawnOffset);
    if (!ProjectileClass || !Target || !Attacker) return;

    AUnitBase* ShootingUnit = Cast<AUnitBase>(Attacker);
    if (!ShootingUnit) return;

    // --- Optimization: Increment Mass Replication Counter for Clients ---
    if (RTSReplicationSettings::GetReplicationMode() == RTSReplicationSettings::Mass && HasAuthority())
    {
        const AProjectile* ProjectileCDO = ProjectileClass->GetDefaultObject<AProjectile>();
        if (ProjectileCDO && ProjectileCDO->bUseMass)
        {
            // We no longer return here. The main logic below will spawn the authoritative entity on the server.
            // Note: We might want to move this increment into the loop for multi-shot, 
            // but for now we keep it here to avoid multiple increments if not needed.
            // Actually, for consistency with other functions, let's move it into the loop.
        }
    }
    // --- End Optimization ---

    const AProjectile* ProjectileCDO = ProjectileClass->GetDefaultObject<AProjectile>();
    if (ProjectileCDO && ProjectileCDO->bUseMass)
    {
        float TwinDistance = ProjectileCDO->TwinProjectileDistance;
        int32 HomingCount = ProjectileCDO->HomingMissleCount;
        int32 BaseCount = (HomingCount > 0) ? HomingCount : 1;

        FVector ActualSpawnPos = GetProjectileSpawnLocation(ShotSpawnOffset);
        FVector AimLocation = Target->GetActorLocation();
        if (AUnitBase* UnitTarget = Cast<AUnitBase>(Target))
        {
            if (!UnitTarget->bUseSkeletalMovement)
                AimLocation = UnitTarget->GetMassActorLocation();
        }

        TArray<FVector> SpawnPositions;
        if (TwinDistance >= 10.f)
        {
            FVector DirToTarget = (AimLocation - ActualSpawnPos).GetSafeNormal2D();
            FVector RightVector = GetTwinProjectileRight(ProjectileCDO, DirToTarget);
            FVector RightOffset = RightVector * TwinDistance;
            SpawnPositions.Add(ActualSpawnPos - RightOffset); // Left
            SpawnPositions.Add(ActualSpawnPos + RightOffset); // Right
        }
        else
        {
            SpawnPositions.Add(ActualSpawnPos);
        }

        float SpeedFromAttributes = 0.f;
        if (Src->Attributes)
        {
            SpeedFromAttributes = Src->Attributes->GetProjectileSpeed();
        }

        for (const FVector& Pos : SpawnPositions)
        {
            for (int32 i = 0; i < BaseCount; ++i)
            {
                FTransform Transform;
                Transform.SetLocation(Pos);
                FVector Direction = (AimLocation - Pos).GetSafeNormal();

                if (HomingCount > 0 && BaseCount > 1)
                {
                    float Angle = (360.0f / BaseCount) * i;
                    FVector Right, Up;
                    Direction.FindBestAxisVectors(Right, Up);
                    Direction = (Direction + (Right * FMath::Cos(FMath::DegreesToRadians(Angle)) + Up * FMath::Sin(FMath::DegreesToRadians(Angle))) * 0.1f).GetSafeNormal();
                }

                FRotator InitialRotation = Direction.Rotation() + Src->ProjectileRotationOffset;
                Transform.SetRotation(FQuat(InitialRotation));
                Transform.SetScale3D(FVector(Src->ProjectileScale));

                float FinalSpeed = SpeedFromAttributes;

                // ROBUSTNESS: if the attribute returns 0, use the CDO default value
                if (FinalSpeed <= 0.f && ProjectileCDO)
                {
                    FinalSpeed = ProjectileCDO->MovementSpeed;
                }

                float InitialAngle = 0.f;
                float RotSpeed = 0.f;
                float MaxRadius = 0.f;
                float InterpSpeed = ProjectileCDO->HomingInterpSpeed;
                bool bFollow = ProjectileCDO->FollowTarget;

                if (HomingCount > 0)
                {
                    bFollow = true;
                    FinalSpeed += FMath::RandRange(-ProjectileCDO->HomingSpeedVariation, ProjectileCDO->HomingSpeedVariation);
                    FinalSpeed = FMath::Max(FinalSpeed, 100.f); // At least 100 units/s when homing
                    InitialAngle = FMath::RandRange(0.f, 360.f);
                    RotSpeed = ProjectileCDO->HomingRotationSpeed * FMath::RandRange(0.9f, 1.4f);
                    if (FMath::RandBool()) RotSpeed *= -1.f;
                    MaxRadius = ProjectileCDO->HomingMaxSpiralRadius * FMath::RandRange(0.8f, 1.2f);
                }

                if (UProjectileVisualManager* VisualManager = GetWorld()->GetSubsystem<UProjectileVisualManager>())
                {
                    // Identical log format as on the client for easy comparison

                    VisualManager->SpawnMassProjectile(ProjectileClass, Transform, Attacker, Target, AimLocation, ShooterEntity, TargetEntity, FinalSpeed, TeamId, bFollow, InitialAngle, RotSpeed, MaxRadius, InterpSpeed, nullptr, Transform.GetScale3D(), -1.f, ProjectileCDO->MaxPiercedTargets, false, nullptr, nullptr, nullptr, FEffectAreaInfo());
                }
            }
        }

        // Increment replication counter for clients once for the whole burst
        if (RTSReplicationSettings::GetReplicationMode() == RTSReplicationSettings::Mass && HasAuthority())
        {
            float SpeedFromAttributesInner = Src->Attributes ? Src->Attributes->GetProjectileSpeed() : 0.f;
            if (SpeedFromAttributesInner <= 0.f) SpeedFromAttributesInner = ProjectileCDO->MovementSpeed;

            IncrementMassProjectileFireCounter(
                ProjectileClass, 
                SpeedFromAttributesInner, 
                ShooterEntity, 
                TargetEntity, 
                0.f, 
                ProjectileCDO->HomingRotationSpeed, 
                ProjectileCDO->HomingMaxSpiralRadius, 
                ProjectileCDO->HomingInterpSpeed, 
                ProjectileCDO->FollowTarget || (HomingCount > 0), 
                AimLocation, 
                Src->ProjectileScale, 
                0.f, 
                -1.f, 
                ProjectileCDO->MaxPiercedTargets,
                (HomingCount > 0) ? HomingCount : 1, // ProjectileCount
                false, // IsBouncingNext
                false, // IsBouncingBack
                0.f,   // ZOffset
                ShotSpawnOffset, // SpawnOffset (clients add it to their spawn point, see UnitClientBubbleInfo)
                false, // DisableAutoZOffset
                TwinDistance,
                nullptr,
                nullptr,
                nullptr,
                FEffectAreaInfo()
            );
        }
    }
    else if (Src != this)
    {
        SpawnProjectileFromClass(Target, Attacker, ProjectileClass, ProjectileCDO ? ProjectileCDO->MaxPiercedTargets : 1, ProjectileCDO && ProjectileCDO->FollowTarget,
            1, 0.f, false, false, false, 0.f, Src->ProjectileScale.X);
    }
    else
    {
        SpawnProjectile(Target, Attacker);
    }
}
