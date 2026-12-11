// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/Projectile/ProjectileVisualManager.h"
#include "System/PlayerTeamSubsystem.h"
#include "Engine/GameInstance.h"
#include "MassCommandBuffer.h"
#include "MassEntityManager.h"
#include "MassEntitySubsystem.h"
#include "Actors/Projectile.h"
#include "Actors/EnergyWall.h"
#include "Mass/UnitMassTag.h"
#include "NiagaraFunctionLibrary.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Mass/MassActorBindingComponent.h"
#include "Mass/MassUnitVisualFragments.h"
#include "MassCommonFragments.h"
#include "UObject/UObjectIterator.h"
#include "LandscapeProxy.h"
#include "Landscape.h"
#include "Core/RTSGround.h"
#include "DrawDebugHelpers.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "Controller/PlayerController/ControllerBase.h"
#include "Kismet/GameplayStatics.h"
#include "Components/AudioComponent.h"
#include "TimerManager.h"
#include "Core/ViewportUtils.h"
#include "Characters/Unit/PerformanceUnit.h"

void UProjectileVisualManager::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	if (UWorld* World = GetWorld())
	{
		if (UMassEntitySubsystem* MassSubsystem = World->GetSubsystem<UMassEntitySubsystem>())
		{
			EntityManager = &MassSubsystem->GetMutableEntityManager();
		}
	}
}

void UProjectileVisualManager::Deinitialize()
{
	Super::Deinitialize();
}

UInstancedStaticMeshComponent* UProjectileVisualManager::GetOrCreateISMComponent(TSubclassOf<AProjectile> ProjectileClass)
{
	if (!ProjectileClass) return nullptr;

	AProjectile* ProjectileCDO = ProjectileClass->GetDefaultObject<AProjectile>();
	
    // Ensure we register the CDO even if there is no ISM
    if (!ProjectileDataMap.Contains(ProjectileClass))
    {
        FProjectileClassData& Data = ProjectileDataMap.Add(ProjectileClass);
        Data.CDO = ProjectileCDO;
    }

    if (!ProjectileCDO || !ProjectileCDO->ISMComponent) return nullptr;

    UStaticMesh* Mesh = ProjectileCDO->ISMComponent->GetStaticMesh();
    UMaterialInterface* Material = ProjectileCDO->ISMComponent->GetMaterial(0);
    bool bCastShadow = ProjectileCDO->ISMComponent->CastShadow;

    if (!Mesh) return nullptr;

    return GetOrCreatePooledISM(Mesh, Material, bCastShadow);
}

AActor* UProjectileVisualManager::GetOrCreateManagerActor()
{
    AActor* ManagerActor = nullptr;
    for (TObjectIterator<AActor> It; It; ++It)
    {
        if (It->GetWorld() == GetWorld() && (It->ActorHasTag(TEXT("ProjectileVisualISMManager")) || It->GetName().Contains(TEXT("ProjectileVisualISMManagerActor"))))
        {
            ManagerActor = *It;
            break;
        }
    }

    if (!ManagerActor)
    {
        ManagerActor = GetWorld()->SpawnActor<AActor>();
        if (GetWorld()->GetNetMode() == NM_Client)
        {
        }
        ManagerActor->Tags.Add(TEXT("ProjectileVisualISMManager"));
        ManagerActor->SetFlags(RF_Transient);
        ManagerActor->SetHidden(false);
        ManagerActor->SetCanBeDamaged(false);
        
        USceneComponent* Root = NewObject<USceneComponent>(ManagerActor, TEXT("Root"));
        ManagerActor->SetRootComponent(Root);
        Root->RegisterComponent();
        Root->SetVisibility(true);

#if WITH_EDITOR
        ManagerActor->SetActorLabel(TEXT("ProjectileVisualISMManagerActor"));
#endif
    }
    return ManagerActor;
}

UInstancedStaticMeshComponent* UProjectileVisualManager::GetOrCreatePooledISM(UStaticMesh* Mesh, UMaterialInterface* Material, bool bCastShadow)
{
    FMeshMaterialKey Key;
    Key.Mesh = Mesh;
    Key.Material = Material;
    Key.bCastShadow = bCastShadow;

    if (ISMPool.Contains(Key))
    {
        return ISMPool[Key];
    }

    AActor* ManagerActor = GetOrCreateManagerActor();

    UInstancedStaticMeshComponent* NewISM = NewObject<UInstancedStaticMeshComponent>(ManagerActor);
    NewISM->SetStaticMesh(Mesh);
    if (Material)
    {
        NewISM->SetMaterial(0, Material);
    }
    else
    {
        // Ohne Material erbt die ISM das Standardmaterial des Meshes - beim Engine-Sphere
        // eine sichtbare graue Kugel. Genau so sieht "das Projektil ist beim ersten Schuss
        // nicht durchsichtig" aus. Der Pool schluesselt nach (Mesh, Material), ein spaeterer
        // Schuss mit gefundenem Material landet also in einem ANDEREN Eintrag und stimmt.
        UE_LOG(LogTemp, Warning,
            TEXT("[Projektil] ISM fuer '%s' ohne Material angelegt - das Mesh zeigt sein "
                 "Standardmaterial. Traegt das Projektil-CDO ein Material auf ISMComponent Slot 0?"),
            *Mesh->GetName());
    }

    // Diagnose bleibt stehen, bis sie abbestellt wird: sie zeigt, welcher Pooleintrag beim
    // ersten Schuss entsteht und mit welchem Material.
    UE_LOG(LogTemp, Log, TEXT("[Projektil] Neuer ISM-Pooleintrag: Mesh='%s' Material='%s' Schatten=%d"),
        *Mesh->GetName(), Material ? *Material->GetName() : TEXT("KEINS"), bCastShadow ? 1 : 0);
    
    NewISM->SetMobility(EComponentMobility::Movable);
    NewISM->SetCastShadow(bCastShadow);
    
    NewISM->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    NewISM->SetCollisionResponseToAllChannels(ECR_Ignore);
    NewISM->SetGenerateOverlapEvents(false);
    NewISM->SetCanEverAffectNavigation(false);

    NewISM->SetVisibility(true);
    NewISM->SetHiddenInGame(false);
    NewISM->AttachToComponent(ManagerActor->GetRootComponent(), FAttachmentTransformRules::KeepRelativeTransform);
    NewISM->RegisterComponent();
    

    ISMPool.Add(Key, NewISM);

    return NewISM;
}

FTransform UProjectileVisualManager::GetProjectileTransform(FMassEntityHandle EntityHandle) const
{
    if (!EntityManager || !EntityHandle.IsValid())
    {
        return FTransform::Identity;
    }

    if (const FTransformFragment* TransformFragment = EntityManager->GetFragmentDataPtr<FTransformFragment>(EntityHandle))
    {
        return TransformFragment->GetTransform();
    }

    return FTransform::Identity;
}

UInstancedStaticMeshComponent* UProjectileVisualManager::GetVisualISM(UInstancedStaticMeshComponent* TemplateISM)
{
    if (!TemplateISM) return nullptr;

    UStaticMesh* Mesh = TemplateISM->GetStaticMesh();
    UMaterialInterface* Material = TemplateISM->GetMaterial(0);
    bool bCastShadow = TemplateISM->CastShadow;

    if (!Mesh) return nullptr;

    return GetOrCreatePooledISM(Mesh, Material, bCastShadow);
}

const AProjectile* UProjectileVisualManager::GetProjectileCDO(TSubclassOf<AProjectile> ProjectileClass)
{
	if (!ProjectileClass) return nullptr;
    
	if (FProjectileClassData* ExistingData = ProjectileDataMap.Find(ProjectileClass))
	{
		return ExistingData->CDO;
	}
    
	return Cast<AProjectile>(ProjectileClass->GetDefaultObject());
}

void UProjectileVisualManager::FireSpawnEffects(const AProjectile* CDO, const FTransform& SpawnTransform, bool bVisible, float ScaleMultiplier, float DistanceToTarget, const FVector& TargetLocation)
{
	if (!CDO || !bVisible) return;
	if (!CDO->SpawnVFX && !CDO->SpawnSound) return;

	// Never CDO->GetWorld() - the CDO is worldless (see Projectile.h). Use the subsystem's world.
	UWorld* World = GetWorld();
	if (!World || World->GetNetMode() == NM_DedicatedServer) return;

	const FVector Loc = SpawnTransform.GetLocation();
	// Quaternion composition, not FRotator addition: adding components is not composing rotations
	// and diverges once pitch and yaw combine - which aimed projectiles always do.
	const FRotator Rot = (SpawnTransform.GetRotation() * CDO->RotateSpawnVFX.Quaternion()).Rotator();
	const float KillDelay = CDO->SpawnEffectKillDelay;

	if (CDO->SpawnVFX)
	{
		// bAutoDestroy (default true) already covers one-shot systems; the kill delay is the backstop
		// for a looping one. Deliberately not registered in APerformanceUnit::ActiveNiagara - that
		// array is only ever emptied by StopAllEffects, so a per-shot effect would accumulate there.
		// A Z-beam stands on the target and points back at the muzzle (see AProjectile::bSpawnVFXFromTargetAlongZ).
		const bool bFromTarget = CDO->bSpawnVFXFromTargetAlongZ && !TargetLocation.IsNearlyZero() && DistanceToTarget > 0.f;
		const FVector VFXLoc = bFromTarget ? TargetLocation : Loc;
		const FRotator VFXRot = bFromTarget ? FRotationMatrix::MakeFromZ((Loc - TargetLocation).GetSafeNormal()).Rotator() : Rot;
		if (UNiagaraComponent* NC = UNiagaraFunctionLibrary::SpawnSystemAtLocation(World, CDO->SpawnVFX, VFXLoc, VFXRot, CDO->ScaleSpawnVFX * ScaleMultiplier))
		{
			if (!CDO->SpawnVFXLengthParameter.IsNone() && DistanceToTarget > 0.f)
			{
				// The component is scaled; the beam length is in its local space.
				const FVector CompScale = NC->GetComponentScale();
				const float AxisScale = FMath::Max(bFromTarget ? CompScale.Z : CompScale.X, KINDA_SMALL_NUMBER);
				NC->SetVariableFloat(CDO->SpawnVFXLengthParameter, DistanceToTarget * CDO->SpawnVFXLengthScale / AxisScale);
			}
			if (KillDelay > 0.f)
			{
				TWeakObjectPtr<UNiagaraComponent> WeakNC = NC;
				FTimerHandle TimerHandle;
				World->GetTimerManager().SetTimer(TimerHandle, FTimerDelegate::CreateLambda([WeakNC]()
				{
					if (UNiagaraComponent* Comp = WeakNC.Get())
					{
						Comp->Deactivate();
						Comp->DestroyComponent();
					}
				}), KillDelay, false);
			}
		}
	}

	// Multishot & co. fire several projectiles of one class in the same frame from (almost) the same muzzle:
	// one shot sound for the volley instead of a stacked, phasing copy per projectile.
	const bool bSameVolley = LastSpawnSoundCDO.Get() == CDO && LastSpawnSoundFrame == GFrameCounter
		&& FVector::DistSquared(LastSpawnSoundLocation, Loc) < FMath::Square(300.f);
	if (CDO->SpawnSound && !bSameVolley)
	{
		LastSpawnSoundCDO = CDO;
		LastSpawnSoundFrame = GFrameCounter;
		LastSpawnSoundLocation = Loc;
		float Multiplier = CDO->ScaleSpawnSound;
		if (UGameInstance* GI = World->GetGameInstance())
		{
			if (APlayerController* PC = GI->GetFirstLocalPlayerController())
			{
				if (AControllerBase* ControllerBase = Cast<AControllerBase>(PC))
				{
					Multiplier *= ControllerBase->GetSoundMultiplier();
				}
			}
		}

		if (UAudioComponent* AC = UGameplayStatics::SpawnSoundAtLocation(World, CDO->SpawnSound, Loc, Rot, Multiplier))
		{
			if (KillDelay > 0.f)
			{
				TWeakObjectPtr<UAudioComponent> WeakAC = AC;
				FTimerHandle TimerHandle;
				World->GetTimerManager().SetTimer(TimerHandle, FTimerDelegate::CreateLambda([WeakAC]()
				{
					if (UAudioComponent* Comp = WeakAC.Get())
					{
						Comp->Stop();
						Comp->DestroyComponent();
					}
				}), KillDelay, false);
			}
		}
	}
}

FMassEntityHandle UProjectileVisualManager::SpawnMassProjectile(TSubclassOf<AProjectile> ProjectileClass, const FTransform& InTransform, AActor* Shooter, AActor* Target, FVector TargetLocation, FMassEntityHandle ShooterEntity, FMassEntityHandle TargetEntity, float ProjectileSpeed, int32 ShooterTeamId, bool bFollowTarget, float HomingInitialAngle, float HomingRotationSpeed, float HomingMaxSpiralRadius, float HomingInterpSpeed, FMassCommandBuffer* CommandBuffer, FVector Scale, float Damage, int32 MaxPiercedTargets, bool bIsPredicted, TSubclassOf<class UGameplayEffect> ProjectileEffect, TSubclassOf<class UGameplayEffect> ProjectileEffect2, TSubclassOf<class UGameplayEffect> ProjectileEffect3, FEffectAreaInfo AreaInfo)
{
    UWorld* World = GetWorld();
    bool bIsClient = World && World->GetNetMode() == NM_Client;
    FTransform Transform = InTransform;

    // Lazy-Initialisierung des EntityManager (besonders wichtig auf Clients)
    if (!EntityManager && World)
    {
        if (UMassEntitySubsystem* MassSubsystem = World->GetSubsystem<UMassEntitySubsystem>())
        {
            EntityManager = &MassSubsystem->GetMutableEntityManager();
        }
    }

	if (!EntityManager || !ProjectileClass)
    {
        return FMassEntityHandle();
    }

    // Defer the call if we are processing or if a command buffer is provided
    if (CommandBuffer || EntityManager->IsProcessing())
    {
        FMassCommandBuffer& TargetBuffer = CommandBuffer ? *CommandBuffer : EntityManager->Defer();
        
        TargetBuffer.PushCommand<FMassDeferredSetCommand>([this, ProjectileClass, Transform, Shooter, Target, TargetLocation, ShooterEntity, TargetEntity, ProjectileSpeed, ShooterTeamId, bFollowTarget, HomingInitialAngle, HomingRotationSpeed, HomingMaxSpiralRadius, HomingInterpSpeed, Scale, Damage, MaxPiercedTargets, bIsPredicted, ProjectileEffect, ProjectileEffect2, ProjectileEffect3, AreaInfo](FMassEntityManager& Manager)
        {
            // This will run in a safe state (not processing) on the main thread
            SpawnMassProjectile(ProjectileClass, Transform, Shooter, Target, TargetLocation, ShooterEntity, TargetEntity, ProjectileSpeed, ShooterTeamId, bFollowTarget, HomingInitialAngle, HomingRotationSpeed, HomingMaxSpiralRadius, HomingInterpSpeed, nullptr, Scale, Damage, MaxPiercedTargets, bIsPredicted, ProjectileEffect, ProjectileEffect2, ProjectileEffect3, AreaInfo);
        });
        return FMassEntityHandle();
    }

    // Climbing shot: start further along the flight path (see AProjectile::ClimbSpawnAdvance). Applied here,
    // after the deferral above, so server, clients and abilities all get it exactly once.
    if (const AProjectile* ClimbCDO = ProjectileClass->GetDefaultObject<AProjectile>())
    {
        if (ClimbCDO->ClimbSpawnAdvance > 0.f && !TargetLocation.IsNearlyZero())
        {
            const FVector Dir = (TargetLocation - Transform.GetLocation()).GetSafeNormal();
            const float Climb = FMath::Clamp(Dir.Z / 0.35f, 0.f, 1.f);
            const float MaxAdvance = FVector::Dist(TargetLocation, Transform.GetLocation()) * 0.5f;
            if (Climb > 0.f)
            {
                Transform.AddToTranslation(Dir * FMath::Min(ClimbCDO->ClimbSpawnAdvance * Climb, MaxAdvance));
            }
        }
    }

	UInstancedStaticMeshComponent* ISM = GetOrCreateISMComponent(ProjectileClass);
    AActor* ManagerActor = GetOrCreateManagerActor();

	// Ensure archetype is created - Note: CreateArchetype must be done on main thread usually or protected
	if (!ProjectileArchetype.IsValid())
	{
		TArray<const UScriptStruct*> Fragments;
		Fragments.Add(FTransformFragment::StaticStruct());
		Fragments.Add(FMassProjectileFragment::StaticStruct());
		Fragments.Add(FMassProjectileVisualFragment::StaticStruct());
		Fragments.Add(FMassVisibilityFragment::StaticStruct());
		Fragments.Add(FMassCombatStatsFragment::StaticStruct());
		Fragments.Add(FMassSightFragment::StaticStruct());
		Fragments.Add(FMassAgentCharacteristicsFragment::StaticStruct());
		Fragments.Add(FMassAllianceFragment::StaticStruct());
        
		TArray<const UScriptStruct*> Tags;
		Tags.Add(FMassProjectileTag::StaticStruct());
		Tags.Add(FMassProjectileActiveTag::StaticStruct());
        
		TArray<const UScriptStruct*> AllFragmentsAndTags;
		AllFragmentsAndTags.Append(Fragments);
		AllFragmentsAndTags.Append(Tags);

		ProjectileArchetype = EntityManager->CreateArchetype(AllFragmentsAndTags);
	}

	// Create Mass Entity
	FMassEntityHandle Entity = EntityManager->CreateEntity(ProjectileArchetype);

	// Initialize fragments
	FTransformFragment TransformFragment;
    FTransform ScaledTransform = Transform;
    ScaledTransform.SetScale3D(Scale);
	TransformFragment.SetTransform(ScaledTransform);

	const AProjectile* CDO = GetProjectileCDO(ProjectileClass);

	// Entity-Handles vom Server sind auf dem Client nicht gültig. Wir müssen sie lokal auflösen.
	FMassEntityHandle ResolvedTargetEntity = TargetEntity;
	if (bIsClient || !ResolvedTargetEntity.IsValid())
	{
		if (Target)
		{
			if (UMassActorBindingComponent* Binding = Target->FindComponentByClass<UMassActorBindingComponent>())
			{
				ResolvedTargetEntity = Binding->GetEntityHandle();
			}
		}
	}

	FVector AdjustedTargetLocation = TargetLocation;
	// Nur anpassen, wenn wir wirklich ein Homing-Projektil haben oder 
	// wenn wir explizit auf eine Entität schießen ohne Positionsvorgabe.
	if (ResolvedTargetEntity.IsValid() && bFollowTarget)
	{
		if (const FMassAgentCharacteristicsFragment* TargetChar = EntityManager->GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(ResolvedTargetEntity))
		{
			AdjustedTargetLocation.Z = (TargetChar->bIsFlying ? TargetChar->FlyHeight : TargetChar->CapsuleHeight) + TargetChar->LastGroundLocation;
		}
	}

	FMassProjectileFragment ProjectileFragment;
	ProjectileFragment.ProjectileClass = ProjectileClass;
	ProjectileFragment.TargetLocation = AdjustedTargetLocation;
	ProjectileFragment.Speed = ProjectileSpeed;
	ProjectileFragment.Damage = (Damage >= 0.f) ? Damage : CDO->Damage;
	ProjectileFragment.CollisionRadius = CDO->CollisionRadius;
	ProjectileFragment.MaxLifeTime = CDO->MaxLifeTime;
	ProjectileFragment.LifeTime = 0.f;
	ProjectileFragment.WorldContext = World;
    ProjectileFragment.bEnableLandscapeHit = CDO->bEnableLandscapeHit;
	ProjectileFragment.ArcHeight = CDO->ArcHeight;
    ProjectileFragment.ArcHeightDistanceFactor = CDO->ArcHeightDistanceFactor;
	ProjectileFragment.ArcStartLocation = Transform.GetLocation();
	ProjectileFragment.bFollowTarget = bFollowTarget;
	ProjectileFragment.TeamId = (ShooterTeamId != -1) ? ShooterTeamId : CDO->TeamId;
	ProjectileFragment.IsHealing = CDO->IsHealing;
	ProjectileFragment.MaxPiercedTargets = (MaxPiercedTargets >= 0) ? MaxPiercedTargets : CDO->MaxPiercedTargets;
	ProjectileFragment.ProjectileEffect = (ProjectileEffect != nullptr) ? ProjectileEffect : CDO->ProjectileEffect;
	ProjectileFragment.ProjectileEffect2 = (ProjectileEffect2 != nullptr) ? ProjectileEffect2 : CDO->ProjectileEffect2;
	ProjectileFragment.ProjectileEffect3 = (ProjectileEffect3 != nullptr) ? ProjectileEffect3 : CDO->ProjectileEffect3;
	ProjectileFragment.bIsPredicted = bIsPredicted;
	ProjectileFragment.AreaInfo = AreaInfo;

	if (FMassAllianceFragment* AllianceFrag = EntityManager->GetFragmentDataPtr<FMassAllianceFragment>(Entity))
	{
		if (UGameInstance* GI = World->GetGameInstance())
		{
			if (UPlayerTeamSubsystem* TeamSubsystem = GI->GetSubsystem<UPlayerTeamSubsystem>())
			{
				AllianceFrag->AlliedTeamsMask = TeamSubsystem->GetAlliedTeamsMask(ProjectileFragment.TeamId);
			}
		}
	}

	ProjectileFragment.bIsHoming = bFollowTarget && CDO->HomingMissleCount > 0;
	ProjectileFragment.HomingInitialAngle = HomingInitialAngle;
	ProjectileFragment.HomingRotationSpeed = HomingRotationSpeed;
	ProjectileFragment.HomingMaxSpiralRadius = HomingMaxSpiralRadius;
	ProjectileFragment.HomingInterpSpeed = HomingInterpSpeed;

    ProjectileFragment.ProjectileScale = Scale;
    ProjectileFragment.bContinueAfterTarget = CDO->bContinueAfterTarget;
    ProjectileFragment.FlightDirection = (AdjustedTargetLocation - Transform.GetLocation()).GetSafeNormal();
    if (ProjectileFragment.FlightDirection.IsNearlyZero())
    {
        ProjectileFragment.FlightDirection = Transform.GetRotation().GetForwardVector();
    }
    ProjectileFragment.TotalDistance = (AdjustedTargetLocation - Transform.GetLocation()).Size();

    // ============================================================================================
    // SPAWNROTATION = FLUGROTATION (17.08.2026) - Ursache des Niagara-Versatzes beim Spawn.
    //
    // MassProjectileMovementProcessor dreht die Entity in JEDEM Takt auf
    // "Flugrichtung * RotationOffset". Beim Spawn stand hier dagegen die Rotation, die der
    // SCHUETZE mitgegeben hat. Mesh und Trail haengen beide relativ an der Entity (beim Rifle
    // 40 bzw. 80 Einheiten hinter dem Ursprung) - eine Winkeldifferenz von wenigen Grad schwenkt
    // diesen Hebel also sichtbar zur Seite, und zwar nur im ERSTEN Frame. Genau das ist der
    // gemeldete Versatz: danach sitzt alles richtig.
    //
    // Es ist kein Skalierungs- und kein Kompositionsfehler - beides wurde geprueft: Spawn und Flug
    // rechnen identisch (Relativ * Entity-Transform), und RotationOffset ist beim Rifle 0.
    // Deshalb wird hier dieselbe Rotation aufgesetzt, die der Prozessor gleich verwenden wird.
    // Ein Ausblenden des Trails im ersten Frame hilft NICHT: ein verstecktes Niagara-System
    // simuliert weiter und stoesst seine Partikel trotzdem an der falschen Stelle aus - sie
    // werden im naechsten Frame nur sichtbar. Die Rotation muss stimmen, nicht die Sichtbarkeit.
    // ============================================================================================
    if (!CDO->DisableAnyRotation)
    {
        const FQuat FlugQuat =
            ProjectileFragment.FlightDirection.ToOrientationQuat() * CDO->RotationOffset.Quaternion();
        ScaledTransform.SetRotation(FlugQuat);
        TransformFragment.SetTransform(ScaledTransform);
    }


	ProjectileFragment.RotationOffset = CDO->RotationOffset;
	ProjectileFragment.RotationSpeed = CDO->RotationSpeed;
	ProjectileFragment.bDisableAnyRotation = CDO->DisableAnyRotation;
	ProjectileFragment.bRotateMesh = CDO->RotateMesh;

	// Trigger BeginSpawn on CDO
	if (AProjectile* MutableCDO = const_cast<AProjectile*>(CDO))
	{
		MutableCDO->BeginSpawn(ScaledTransform, World);
	}
	
	// EnergyWall Interaktion
	ProjectileFragment.bCanBeRepelledByEnergyWall = CDO->bCanBeRepelledByEnergyWall;
	if (ProjectileFragment.bCanBeRepelledByEnergyWall)
	{
		FHitResult WallHit;
		FCollisionQueryParams Params;
		Params.AddIgnoredActor(Shooter);
		if (ISM && ISM->GetOwner()) Params.AddIgnoredActor(ISM->GetOwner());

		FVector TraceStart = Transform.GetLocation();
		FVector TraceEnd = TargetLocation;
		
		if (TraceEnd.IsNearlyZero()) {
			TraceEnd = TraceStart + Transform.GetRotation().GetForwardVector() * 10000.f;
		}

		if (GetWorld() && GetWorld()->LineTraceSingleByChannel(WallHit, TraceStart, TraceEnd, ECC_WorldDynamic, Params))
		{
			if (AEnergyWall* EnergyWall = Cast<AEnergyWall>(WallHit.GetActor()))
			{
				ProjectileFragment.bHasWallImpact = true;
				ProjectileFragment.WallImpactLocation = WallHit.ImpactPoint;
				ProjectileFragment.WallActor = EnergyWall;
			}
		}
	}

	// Landscape Collision Check (Optimization: trace once at start)
	if (ProjectileFragment.bEnableLandscapeHit && GetWorld())
	{
		TArray<FHitResult> HitResults;
		FCollisionQueryParams Params;
		Params.AddIgnoredActor(Shooter);
		if (ManagerActor) Params.AddIgnoredActor(ManagerActor);

		FVector TraceStart = Transform.GetLocation();
		// Trace far ahead (beyond max life time distance)
		FVector TraceEnd = TraceStart + ProjectileFragment.FlightDirection * (ProjectileFragment.Speed * 10.f * ProjectileFragment.MaxLifeTime * 1.5f);

		bool bIsArc = ProjectileFragment.ArcHeight > 0.f || ProjectileFragment.ArcHeightDistanceFactor > 0.f;
		if (bIsArc)
		{
			// Effektive Bogenhöhe berechnen
			float EffectiveArcHeight = ProjectileFragment.ArcHeight + (ProjectileFragment.TotalDistance * ProjectileFragment.ArcHeightDistanceFactor);

			// Mittelpunkt zwischen Start und Ziel finden
			FVector MidPoint = Transform.GetLocation() + (ProjectileFragment.FlightDirection * (ProjectileFragment.TotalDistance * 0.5f));

			// Trace am Scheitelpunkt starten und zum Ziel führen
			TraceStart = MidPoint + FVector(0, 0, EffectiveArcHeight);
			TraceEnd = AdjustedTargetLocation;
		}
		
		if (GetWorld()->LineTraceMultiByChannel(HitResults, TraceStart, TraceEnd, ECC_WorldStatic, Params))
		{
			for (const FHitResult& Hit : HitResults)
			{
				if (RTSGround::IsGround(Hit.GetActor()))
				{
					ProjectileFragment.bHasLandscapeImpact = true;
					ProjectileFragment.LandscapeImpactLocation = Hit.ImpactPoint;
					break; // Found it
				}
			}
		}

		// (2) Robust fallback: vertical down-trace at the target location to find the actual ground.
		//     Reliable in cooked/packaged builds where a horizontal forward trace can miss the terrain,
		//     or where the ground is a static-mesh floor rather than an ALandscape (the forward trace
		//     above only accepts ALandscape/ALandscapeProxy hits, so it silently fails on such ground).
		if (!ProjectileFragment.bHasLandscapeImpact)
		{
			const FVector Base      = AdjustedTargetLocation;
			const FVector DownStart = Base + FVector(0.f, 0.f, 5000.f);
			const FVector DownEnd   = Base - FVector(0.f, 0.f, 100000.f);
			FHitResult GroundResult;
			if (GetWorld()->LineTraceSingleByChannel(GroundResult, DownStart, DownEnd, ECC_WorldStatic, Params))
			{
				ProjectileFragment.bHasLandscapeImpact   = true;
				ProjectileFragment.LandscapeImpactLocation = GroundResult.ImpactPoint;
			}
		}

		// (3) Last-resort fallback for ALL projectiles (previously bIsArc-only):
		//     guarantees GroundHit fires when bEnableLandscapeHit is set, even if every trace missed.
		if (!ProjectileFragment.bHasLandscapeImpact)
		{
			ProjectileFragment.bHasLandscapeImpact   = true;
			ProjectileFragment.LandscapeImpactLocation = AdjustedTargetLocation;
		}
	}

	// Entity-Handles vom Server sind auf dem Client nicht gültig. Wir müssen sie lokal auflösen.
	FMassEntityHandle ResolvedShooterEntity = ShooterEntity;
	if (bIsClient || !ResolvedShooterEntity.IsValid())
	{
		if (Shooter)
		{
			if (UMassActorBindingComponent* Binding = Shooter->FindComponentByClass<UMassActorBindingComponent>())
			{
				ResolvedShooterEntity = Binding->GetEntityHandle();
			}
		}
	}
	ProjectileFragment.ShooterEntity = ResolvedShooterEntity;

	// ResolvedTargetEntity already resolved above
	ProjectileFragment.TargetEntity = ResolvedTargetEntity;

	// Compute initial local visibility BEFORE adding the ISM instance
	int32 LocalTeamId = 0;
	int64 LocalAllianceMask = 0;
	if (World)
	{
		if (APlayerController* PC = World->GetFirstPlayerController())
		{
			if (ACustomControllerBase* CustomPC = Cast<ACustomControllerBase>(PC))
			{
				LocalTeamId = CustomPC->SelectableTeamId;
				LocalAllianceMask = CustomPC->AlliedTeamsMask;

				// Safety repair like UnitVisibilityProcessor does
				if (LocalTeamId != 0 && (LocalAllianceMask & (1LL << LocalTeamId)) == 0)
				{
					if (UGameInstance* GI = World->GetGameInstance())
					{
						if (UPlayerTeamSubsystem* TeamSubsystem = GI->GetSubsystem<UPlayerTeamSubsystem>())
						{
							LocalAllianceMask = TeamSubsystem->GetAlliedTeamsMask(LocalTeamId);
						}
					}
					LocalAllianceMask |= (1LL << LocalTeamId);
				}
			}
		}
	}

	const bool bLocalHasAlliance = (LocalAllianceMask & (1LL << ProjectileFragment.TeamId)) != 0;
	const bool bIsMyTeamInit = bLocalHasAlliance || LocalTeamId == 0; // spectator/neutral sees all
	const bool bInitiallyHidden = CDO->bAffectedByFogOfWar && !bIsMyTeamInit;

	FMassProjectileVisualFragment VisualFragment;
	VisualFragment.ProjectileClass = ProjectileClass;
	VisualFragment.VisualRelativeTransform = CDO->ISMComponent ? CDO->ISMComponent->GetRelativeTransform() : FTransform::Identity;
    
    if (ISM)
    {
		// Initial Transform: Relative Offset * Entity Transform
		FTransform InitialTransform = VisualFragment.VisualRelativeTransform * ScaledTransform;
		if (bInitiallyHidden)
		{
			InitialTransform.SetScale3D(FVector::ZeroVector); // Hide immediately to avoid first-frame blink
		}
        VisualFragment.InstanceIndex = ISM->AddInstance(InitialTransform, true);
        VisualFragment.ISMComponent = ISM;
    }
    else
    {
        VisualFragment.InstanceIndex = INDEX_NONE;
        VisualFragment.ISMComponent = nullptr;
    }

	VisualFragment.Niagara_A_RelativeTransform = (CDO->Niagara_A) ? CDO->Niagara_A->GetRelativeTransform() : CDO->Niagara_A_Start_Transform;
	VisualFragment.Niagara_B_RelativeTransform = (CDO->Niagara_B) ? CDO->Niagara_B->GetRelativeTransform() : CDO->Niagara_B_Start_Transform;

	// Niagara initialization.
	// Compose against ScaledTransform, NOT the raw Transform: ScaledTransform is what went into the
	// TransformFragment above, so it is the entity transform the movement processor composes these
	// same relative transforms against on every subsequent tick
	// (MassProjectileMovementProcessor: Niagara_X_RelativeTransform * Transform). Seeding from the
	// raw Transform instead diverges whenever the caller's transform scale is not the projectile
	// scale - UPauseStateProcessor::ExecuteProjectileSpawn passes the entity transform (unit scale)
	// with Scale = UnitActor->ProjectileScale - which made the trail pop between frame 0 and frame 1.
	if (ManagerActor)
	{
		if (CDO->Niagara_A && CDO->Niagara_A->GetAsset())
		{
			// ZURUECKGENOMMEN (17.08.2026): kurzzeitig hing der Trail am Mesh-Anker
			// (VisualRelativeTransform). Das war falsch, weil dieser Transform die MESH-SKALIERUNG
			// enthaelt - beim Rifle 15 - und eine Komposition A*B die Skalierungen multipliziert.
			// Ergebnis: 15-fach zu grosse Effekte ("Die NiagaraEffekte sind extrem gross").
			//
			// Richtig ist genau diese Komposition: ISM und Niagara sind im Blueprint GESCHWISTER
			// unter der Wurzel, jedes wird also gegen denselben Entity-Transform gerechnet. Damit
			// sitzt der Trail relativ zum Mesh so, wie er im Blueprint gesetzt wurde - beides wird
			// mit derselben Projektilskalierung multipliziert, das Verhaeltnis bleibt erhalten.
			FTransform InitialTransform = VisualFragment.Niagara_A_RelativeTransform * ScaledTransform;
			UNiagaraComponent* NC = UNiagaraFunctionLibrary::SpawnSystemAttached(CDO->Niagara_A->GetAsset(), ManagerActor->GetRootComponent(), NAME_None, InitialTransform.GetLocation(), InitialTransform.Rotator(), EAttachLocation::KeepWorldPosition, false);
			if (NC)
			{
				NC->SetWorldTransform(InitialTransform);
				// ZURUECKGENOMMEN: kurzzeitig war der Trail im ersten Frame ausgeblendet. Das war
				// wirkungslos - ein verstecktes Niagara-System simuliert weiter und stoesst seine
				// Partikel trotzdem am falschen Ort aus. Die Rotation wird jetzt oben korrigiert.
				NC->SetVisibility(!bInitiallyHidden); // Do NOT Deactivate; Movement toggles visibility later
				VisualFragment.Niagara_A = NC;
			}
		}
		if (CDO->Niagara_B && CDO->Niagara_B->GetAsset())
		{
			FTransform InitialTransform = VisualFragment.Niagara_B_RelativeTransform * ScaledTransform;
			UNiagaraComponent* NC = UNiagaraFunctionLibrary::SpawnSystemAttached(CDO->Niagara_B->GetAsset(), ManagerActor->GetRootComponent(), NAME_None, InitialTransform.GetLocation(), InitialTransform.Rotator(), EAttachLocation::KeepWorldPosition, false);
			if (NC)
			{
				NC->SetWorldTransform(InitialTransform);
				NC->SetVisibility(!bInitiallyHidden);
				VisualFragment.Niagara_B = NC;
			}
		}
	}

	// ============================================================================================
	// DIAGNOSE [TrailDiag] (17.08.2026) - falls der Spawnversatz bleibt, sollen beim naechsten Mal
	// ZAHLEN dastehen statt einer weiteren Vermutung. Verglichen wird genau das, was man sieht:
	// Weltort des Mesh-Ankers gegen Weltort des Trails, dazu Rotation und Skalierung, aus denen
	// beide entstehen. Das Gegenstueck steht im MassProjectileMovementProcessor (erster Flugtakt);
	// zwei Zeilen nebeneinander zeigen sofort, ob Frame 0 und Frame 1 auseinanderliegen.
	// Nur die ersten acht Schuesse je Sitzung, danach still.
	// ============================================================================================
	{
		if (TrailDiagSpawnCount < 8)
		{
			++TrailDiagSpawnCount;
			const FVector MeshWelt = (VisualFragment.VisualRelativeTransform * ScaledTransform).GetLocation();
			const FVector TrailWelt = (VisualFragment.Niagara_A_RelativeTransform * ScaledTransform).GetLocation();
			UE_LOG(LogTemp, Warning,
				TEXT("[TrailDiag] SPAWN %s Ursprung=%s Yaw=%.1f Skal=%s | Mesh=%s Trail=%s Abstand=%.1f | RelMesh=%s RelTrail=%s"),
				ProjectileClass ? *ProjectileClass->GetName() : TEXT("?"),
				*ScaledTransform.GetLocation().ToCompactString(),
				ScaledTransform.GetRotation().Rotator().Yaw,
				*ScaledTransform.GetScale3D().ToCompactString(),
				*MeshWelt.ToCompactString(), *TrailWelt.ToCompactString(),
				FVector::Dist(MeshWelt, TrailWelt),
				*VisualFragment.VisualRelativeTransform.GetLocation().ToCompactString(),
				*VisualFragment.Niagara_A_RelativeTransform.GetLocation().ToCompactString());
		}
	}

	// One-shot spawn burst. Unlike the Niagara_A/B trails above - persistent components whose
	// visibility the movement processor re-toggles every tick - this fires once and self-destroys,
	// so when fog hides it we skip it entirely rather than spawn-then-hide. There is no later frame
	// in which it could be un-hidden, and an invisible one-shot is pure cost.
	{
		// bIsVisibleEnemy is the one term the projectile cannot supply at t=0: its own value is
		// seeded false below and its sight fragment is left empty. Take it from the SHOOTER's
		// visibility FRAGMENT rather than the shooter actor's mirror fields - the fragment exists
		// for actor-less ISM-only units (the client often has no shooter actor at all) and it does
		// not vanish when the shooter dies the same frame it fires. At t=0 the projectile is still
		// at the muzzle, so "can the local player see the shooter" is "can they see this flash".
		// IsEntityActive, not IsEntityValid: GetFragmentDataPtr check()s the archetype, so a
		// valid-but-reserved handle would assert.
		bool bShooterVisibleEnemy = false;
		if (EntityManager->IsEntityActive(ResolvedShooterEntity))
		{
			if (const FMassVisibilityFragment* ShooterVis = EntityManager->GetFragmentDataPtr<FMassVisibilityFragment>(ResolvedShooterEntity))
			{
				bShooterVisibleEnemy = ShooterVis->bIsVisibleEnemy;
			}
		}

		// The fog switch is the projectile's own CDO flag, never the shooter's fragment flag -
		// MassActorBindingComponent hardcodes that one to true for every unit, so reading it would
		// make bAffectedByFogOfWar dead. bIsMyTeamInit is reused in place from above.
		// With no resolvable shooter this degrades to the gate the ISM and trails already use.
		const bool bSpawnFXUnfogged = !CDO->bAffectedByFogOfWar || bIsMyTeamInit || bShooterVisibleEnemy;

		// Second, independent gate: is the muzzle actually on this machine's screen? The ISM and the
		// Niagara_A/B trails have been viewport-culled all along (MassProjectileMovementProcessor
		// combines bIsOnViewport with the fog terms every tick); the one-shot burst was the only
		// projectile visual that fired regardless of where the camera looked, so an army skirmishing
		// off-screen still paid for a Niagara system and an audible SpawnSound per shot.
		// The entity's own FMassVisibilityFragment::bIsOnViewport cannot be used here: it is seeded
		// true and first corrected by UUnitVisibilityProcessor up to a 20 Hz tick LATER, which is
		// always after this one-shot has already fired. So project the spawn point directly.
		// Two anchors, OR'ed: the projectile itself and the SHOOTER. Unlike an impact - which is only
		// ever about the point that got hit - a spawn burst is a muzzle flash, i.e. it reads as an
		// event of the unit. A tall/large shooter whose pivot sits just off the rect can still fire a
		// projectile into frame, and a spawn offset, a fly height or a twin-projectile lateral spread
		// can push the muzzle out while the unit is plainly visible. Either one on screen fires it.
		//
		// ANCHOR = the entity transform, i.e. EXACTLY the muzzle the projectile is spawned at, which
		// is AUnitBase::GetProjectileSpawnLocation() (the "ProjectileSpawn"-tagged scene component,
		// else ProjectileSpawnOffset, plus fly height / capsule half height), with the twin-projectile
		// lateral offset and the multi-shot spread already folded in by the caller.
		//
		// Deliberately NOT VisualRelativeTransform * ScaledTransform (what the ISM instance uses).
		// VisualRelativeTransform is the projectile Blueprint's ISMComponent relative transform and is
		// a MESH-PIVOT correction, not a position: BP_Projectile_Rifle for instance carries
		// (-40, 0, 0) / yaw -90 / scale 15. Composing it displaces the burst by
		// ScaledTransform.Rotation.RotateVector(ScaledTransform.Scale3D * (-40,0,0)) - tens of units
		// along the flight axis, scaled by the unit's ProjectileScale. On a mesh that is already
		// flying that offset is invisible; on a one-shot muzzle flash that is meant to sit ON the
		// barrel it is glaring, and it grows with ProjectileScale. The barrel is the anchor.
		//
		// Both sides agree on this without any extra replication - ZERO added network cost: the
		// incoming Transform is the muzzle on the server (UnitBase.cpp SpawnProjectileFromClass /
		// ...WithAim / ...WithEntities) and on the client the replication path feeds the very same
		// function (UnitClientBubbleInfo.cpp: BaseSpawnXf.SetLocation(
		// MyActor->GetProjectileSpawnLocation(...))). Every term below is derived locally from the
		// CDO and from fragments that already replicate.
		//
		// ROTATION stays the entity rotation: that is the aim/flight direction, which is what a muzzle
		// flash wants to point along. RotateSpawnVFX remains the per-class tweak.
		// NUTZERENTSCHEIDUNG (16.08.2026): der Spawn-VFX gehoert dorthin, wo das Projektil-MESH
		// erscheint - nicht auf den rohen Muzzle. Deshalb wird VisualRelativeTransform genauso
		// mitkomponiert wie bei der ISM-Instanz weiter unten (FTransform InitialTransform =
		// VisualFragment.VisualRelativeTransform * ScaledTransform).
		//
		// Der umfangreiche Kommentar oben begruendet die frueher gegenteilige Wahl (Muzzle als Anker,
		// weil VisualRelativeTransform eine MESH-PIVOT-Korrektur ist und den Burst um
		// Rotation.RotateVector(Scale3D * Pivot) verschiebt - bei BP_Projectile_Rifle (-40,0,0) mal
		// ProjectileScale). Genau dieser Versatz war das gemeldete Problem: Projektil und Effekt
		// starteten sichtbar auseinander. Die Begruendung bleibt als Historie stehen, die
		// Entscheidung ist bewusst umgedreht.
		FTransform SpawnFXTransform = VisualFragment.VisualRelativeTransform * ScaledTransform;

		bool bSpawnFXOnScreen = RTSViewportUtils::IsLocationOnLocalViewport(this, SpawnFXTransform.GetLocation(), CDO->VisibilityOffset);

		// Shooter fallback, only paid when the projectile itself missed the rect. Read the shooter's
		// TRANSFORM FRAGMENT, not the Shooter actor: on a client there frequently is no shooter actor
		// at all (UnitClientBubbleInfo handles the actor-less case explicitly), and the fragment also
		// survives a shooter that dies in the same frame it fires. IsEntityActive, not IsEntityValid -
		// GetFragmentDataPtr check()s the archetype, so a valid-but-reserved handle would assert.
		if (!bSpawnFXOnScreen && EntityManager->IsEntityActive(ResolvedShooterEntity))
		{
			if (const FTransformFragment* ShooterXf = EntityManager->GetFragmentDataPtr<FTransformFragment>(ResolvedShooterEntity))
			{
				bSpawnFXOnScreen = RTSViewportUtils::IsLocationOnLocalViewport(this, ShooterXf->GetTransform().GetLocation(), CDO->VisibilityOffset);
			}
		}
		// Last resort when the shooter has no entity (level-placed / not yet bound): the actor.
		if (!bSpawnFXOnScreen && Shooter)
		{
			bSpawnFXOnScreen = RTSViewportUtils::IsLocationOnLocalViewport(this, Shooter->GetActorLocation(), CDO->VisibilityOffset);
		}

		// Per-shooter size of the muzzle flash (weapon table column SpawnVFXScale): the same projectile
		// class flashes smaller on a gunship than on a soldier. No shooter actor (client, actor-less) = 1.
		const APerformanceUnit* PerfShooter = Cast<APerformanceUnit>(Shooter);
		const float SpawnVFXScale = PerfShooter ? PerfShooter->SpawnVFXScaleMultiplier : 1.f;
		const float DistanceToTarget = TargetLocation.IsNearlyZero() ? -1.f : FVector::Dist(TargetLocation, SpawnFXTransform.GetLocation());
		FireSpawnEffects(CDO, SpawnFXTransform, bSpawnFXUnfogged && bSpawnFXOnScreen, SpawnVFXScale, DistanceToTarget, TargetLocation);

		// Recoil of the shooter (FMassBodySwaySettings::RecoilDegrees), in the frame the projectile spawns: the body
		// tips away from the shot. Runs on server and clients alike (both spawn the projectile visual here).
		if (EntityManager->IsEntityActive(ResolvedShooterEntity))
		{
			FMassVisualEffectFragment* ShooterEffect = EntityManager->GetFragmentDataPtr<FMassVisualEffectFragment>(ResolvedShooterEntity);
			const FTransformFragment* ShooterXf = EntityManager->GetFragmentDataPtr<FTransformFragment>(ResolvedShooterEntity);
			if (ShooterEffect && ShooterXf && ShooterEffect->bBodySwayEnabled && ShooterEffect->BodySwayRecoilDegrees > 0.f)
			{
				FVector ShotLocal = ShooterXf->GetTransform().GetRotation().UnrotateVector(ScaledTransform.GetRotation().GetForwardVector());
				ShotLocal.Z = 0.f;
				if (ShotLocal.Normalize())
				{
					// Pitch + = nose down (MF_BodySway_AH): a shot forward lifts the nose; roll + lifts the +Y side.
					const float K = ShooterEffect->BodySwayRecoilDegrees;
					ShooterEffect->BodySwayRecoilPending += FVector2f(-K * ShotLocal.X, K * ShotLocal.Y);
				}
			}
		}
	}

    // Apply fragments
    FMassVisibilityFragment VisibilityFragment;
    VisibilityFragment.VisibilityOffset = CDO->VisibilityOffset;
    VisibilityFragment.bAffectedByFogOfWar = CDO->bAffectedByFogOfWar;
	VisibilityFragment.bIsMyTeam = bIsMyTeamInit; // Use alliance-aware value
    VisibilityFragment.bIsOnViewport = true;      // Will be updated by processor
	VisibilityFragment.bIsVisibleEnemy = false;   // Will be updated by processor

    FMassCombatStatsFragment StatsFragment;
    StatsFragment.TeamId = ProjectileFragment.TeamId;
    StatsFragment.Health = 100.f; // Non-zero for sight system to consider it valid
    StatsFragment.SightRadius = 0.f;
    StatsFragment.LoseSightRadius = 0.f;

    FMassSightFragment SightFragment;
    // Sight settings from CDO if needed, but projectiles usually don't "see", they are seen.
    
    FMassAgentCharacteristicsFragment CharFragment;
    // Basic characteristics
    CharFragment.CapsuleRadius = 10.f; // Small radius for projectiles

    EntityManager->GetFragmentDataChecked<FTransformFragment>(Entity) = TransformFragment;
    EntityManager->GetFragmentDataChecked<FMassProjectileFragment>(Entity) = ProjectileFragment;
    EntityManager->GetFragmentDataChecked<FMassProjectileVisualFragment>(Entity) = VisualFragment;
    EntityManager->GetFragmentDataChecked<FMassVisibilityFragment>(Entity) = VisibilityFragment;
    EntityManager->GetFragmentDataChecked<FMassCombatStatsFragment>(Entity) = StatsFragment;
    EntityManager->GetFragmentDataChecked<FMassSightFragment>(Entity) = SightFragment;
    EntityManager->GetFragmentDataChecked<FMassAgentCharacteristicsFragment>(Entity) = CharFragment;
    
	return Entity;
}
