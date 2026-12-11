// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/Flamethrower/FlamethrowerSubsystem.h"

#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Materials/MaterialInterface.h"

namespace FlameVisual
{
	/** Engine plane: 100 x 100 uu in XY, normal +Z, pivot in the middle. U runs along X, V along Y. */
	static const TCHAR* PlaneMeshPath = TEXT("/Engine/BasicShapes/Plane.Plane");
	static constexpr int32 NumCustomData = 3;
	static const FTransform Hidden(FQuat::Identity, FVector(0.f, 0.f, -100000.f), FVector::ZeroVector);
}

void UFlamethrowerSubsystem::Deinitialize()
{
	if (FlameHost)
	{
		FlameHost->Destroy();
		FlameHost = nullptr;
	}
	FlamePools.Empty();
	Burning.Empty();
	PendingDamage.Empty();
	VisualBurnEnd.Empty();
	ActiveFlames.Empty();
	Super::Deinitialize();
}

UFlamethrowerSubsystem::FFlamePool* UFlamethrowerSubsystem::GetPool(UMaterialInterface* Material)
{
	UWorld* World = GetWorld();
	if (!Material || !World || World->GetNetMode() == NM_DedicatedServer)
	{
		return nullptr;
	}
	if (FFlamePool* Existing = FlamePools.Find(Material))
	{
		if (IsValid(Existing->ISM))
		{
			return Existing;
		}
		FlamePools.Remove(Material);
	}
	UStaticMesh* Plane = LoadObject<UStaticMesh>(nullptr, FlameVisual::PlaneMeshPath);
	if (!Plane)
	{
		return nullptr;
	}
	if (!IsValid(FlameHost))
	{
		FActorSpawnParameters Params;
		Params.ObjectFlags |= RF_Transient;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		FlameHost = World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, Params);
		if (!FlameHost)
		{
			return nullptr;
		}
		USceneComponent* Root = NewObject<USceneComponent>(FlameHost, TEXT("Root"));
		FlameHost->SetRootComponent(Root);
		Root->RegisterComponent();
	}
	UInstancedStaticMeshComponent* ISM = NewObject<UInstancedStaticMeshComponent>(FlameHost);
	ISM->SetStaticMesh(Plane);
	ISM->SetMaterial(0, Material);
	ISM->SetMobility(EComponentMobility::Movable);
	ISM->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	ISM->SetCastShadow(false);
	ISM->SetReceivesDecals(false);
	ISM->SetCanEverAffectNavigation(false);
	ISM->SetGenerateOverlapEvents(false);
	ISM->bSelectable = false;
	ISM->SetNumCustomDataFloats(FlameVisual::NumCustomData);
	ISM->SetupAttachment(FlameHost->GetRootComponent());
	ISM->RegisterComponent();
	FlameHost->AddInstanceComponent(ISM);

	FFlamePool& Pool = FlamePools.Add(Material);
	Pool.ISM = ISM;
	return &Pool;
}

int32 UFlamethrowerSubsystem::AcquireFlame(UMaterialInterface* Material)
{
	FFlamePool* Pool = GetPool(Material);
	if (!Pool)
	{
		return INDEX_NONE;
	}
	if (Pool->Free.Num() > 0)
	{
		return Pool->Free.Pop(EAllowShrinking::No);
	}
	Pool->bDirty = true;
	return Pool->ISM->AddInstance(FlameVisual::Hidden, /*bWorldSpace*/ true);
}

void UFlamethrowerSubsystem::ReleaseFlame(UMaterialInterface* Material, int32 Instance)
{
	FFlamePool* Pool = Material ? FlamePools.Find(Material) : nullptr;
	if (!Pool || !IsValid(Pool->ISM) || !Pool->ISM->IsValidInstance(Instance))
	{
		return;
	}
	// Instances are never removed (that would renumber the others), only hidden and reused.
	Pool->ISM->UpdateInstanceTransform(Instance, FlameVisual::Hidden, true, false, true);
	Pool->ISM->SetCustomDataValue(Instance, 0, 0.f, false);
	Pool->Free.Add(Instance);
	Pool->bDirty = true;
}

void UFlamethrowerSubsystem::UpdateFlame(UMaterialInterface* Material, int32 Instance, const FVector& Muzzle, const FVector& Direction,
	float Length, float Width, float Intensity, float Seed, const FVector& CameraLocation)
{
	FFlamePool* Pool = Material ? FlamePools.Find(Material) : nullptr;
	if (!Pool || !IsValid(Pool->ISM) || !Pool->ISM->IsValidInstance(Instance))
	{
		return;
	}
	const FVector Dir = Direction.GetSafeNormal(UE_SMALL_NUMBER, FVector::ForwardVector);
	const FVector Center = Muzzle + Dir * (Length * 0.5f);
	// The plane turns around the flame's axis so that it faces the camera as much as it can (a flat flame seen from
	// the side would vanish).
	FVector ToCamera = CameraLocation - Center;
	ToCamera -= Dir * FVector::DotProduct(ToCamera, Dir);
	if (!ToCamera.Normalize())
	{
		ToCamera = FVector::UpVector;
	}
	const FQuat Rotation = FRotationMatrix::MakeFromXZ(Dir, ToCamera).ToQuat();
	const FTransform Transform(Rotation, Center, FVector(FMath::Max(Length, 10.f) / 100.f, Width / 100.f, 1.f));
	Pool->ISM->UpdateInstanceTransform(Instance, Transform, true, false, true);
	Pool->ISM->SetCustomDataValue(Instance, 0, Intensity, false);
	Pool->ISM->SetCustomDataValue(Instance, 1, Seed, false);
	Pool->ISM->SetCustomDataValue(Instance, 2, Length, false);
	Pool->bDirty = true;
}

void UFlamethrowerSubsystem::FlushFlames()
{
	for (TPair<TWeakObjectPtr<UMaterialInterface>, FFlamePool>& Pair : FlamePools)
	{
		FFlamePool& Pool = Pair.Value;
		if (Pool.bDirty && IsValid(Pool.ISM))
		{
			Pool.ISM->MarkRenderStateDirty();
		}
		Pool.bDirty = false;
	}
}
