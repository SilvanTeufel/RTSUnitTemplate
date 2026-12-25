// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AProjectile: effect areas, radial effects, ground-hit mesh state (split from Projectile.cpp, 22.12.2026 - no logic change).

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
		UE_LOG(LogRTSActor, Error, TEXT("SpawnEffectArea: No valid world found to spawn EffectArea!"));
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
