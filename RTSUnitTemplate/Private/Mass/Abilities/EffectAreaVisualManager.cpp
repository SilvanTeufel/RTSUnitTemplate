// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/Abilities/EffectAreaVisualManager.h"
#include "Core/RTSLog.h"
#include "MassEntityManager.h"
#include "MassEntitySubsystem.h"
#include "Actors/EffectArea.h"
#include "Mass/UnitMassTag.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "MassCommonFragments.h"

void UEffectAreaVisualManager::Initialize(FSubsystemCollectionBase& Collection)
{
    Super::Initialize(Collection);
}

void UEffectAreaVisualManager::Deinitialize()
{
    Super::Deinitialize();
}

AActor* UEffectAreaVisualManager::GetOrCreateManagerActor()
{
    if (IsValid(ManagerActor))
    {
        return ManagerActor;
    }

    FActorSpawnParameters SpawnParams;
    SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
    ManagerActor = GetWorld()->SpawnActor<AActor>(AActor::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, SpawnParams);
    
#if WITH_EDITOR
    if (ManagerActor)
    {
        ManagerActor->SetActorLabel(TEXT("EffectAreaVisualManagerActor"));
    }
#endif

    return ManagerActor;
}

UInstancedStaticMeshComponent* UEffectAreaVisualManager::GetOrCreatePooledISM(UStaticMesh* Mesh, UMaterialInterface* Material, bool bCastShadow, bool bReceivesDecals)
{
    if (!Mesh) return nullptr;

    FMeshMaterialKey Key;
    Key.Mesh = Mesh;
    Key.Material = Material ? Material : Mesh->GetMaterial(0);
    Key.bCastShadow = bCastShadow;
    Key.bReceivesDecals = bReceivesDecals;

    if (ISMPool.Contains(Key))
    {
        return ISMPool[Key];
    }

    AActor* Owner = GetOrCreateManagerActor();
    if (!Owner) return nullptr;

    UInstancedStaticMeshComponent* ISM = NewObject<UInstancedStaticMeshComponent>(Owner);
    ISM->SetStaticMesh(Mesh);
    if (Material)
    {
        ISM->SetMaterial(0, Material);
    }
    ISM->SetCastShadow(bCastShadow);
    // Take over from the template ISM. Previously only mesh and material(0) were copied: the
    // setting on the blueprint had no effect because the VISIBLE mesh comes from this pooled
    // component - that is why the creep decal kept painting on the cocoon.
    ISM->SetReceivesDecals(bReceivesDecals);
    ISM->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    ISM->RegisterComponent();

    ISMPool.Add(Key, ISM);
    return ISM;
}

void UEffectAreaVisualManager::AddVisualInstance(FMassEntityHandle EntityHandle, AEffectArea* EffectAreaActor)
{
    if (!EffectAreaActor || !EntityHandle.IsValid()) return;

    UMassEntitySubsystem* EntitySubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>();
    if (!EntitySubsystem) return;

    FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
    FEffectAreaVisualFragment* VisualFrag = EntityManager.GetFragmentDataPtr<FEffectAreaVisualFragment>(EntityHandle);
    if (!VisualFrag) return;

    UStaticMesh* Mesh = nullptr;
    UMaterialInterface* Material = nullptr;
    bool bDecalsAllowed = true;

    if (EffectAreaActor->ISMTemplate)
    {
        Mesh = EffectAreaActor->ISMTemplate->GetStaticMesh();
        Material = EffectAreaActor->ISMTemplate->GetMaterial(0);
        bDecalsAllowed = EffectAreaActor->ISMTemplate->bReceivesDecals;
    }

    if (!Mesh)
    {
        UE_LOG(LogRTSMass, Error, TEXT("AddVisualInstance: No Mesh found for EffectArea %s (ISMTemplate: %d)"), *EffectAreaActor->GetName(), EffectAreaActor->ISMTemplate != nullptr);
        return;
    }

    UInstancedStaticMeshComponent* ISM = GetOrCreatePooledISM(Mesh, Material, false, bDecalsAllowed);
    if (!ISM)
    {
        UE_LOG(LogRTSMass, Error, TEXT("AddVisualInstance: Failed to get or create pooled ISM for %s"), *EffectAreaActor->GetName());
        return;
    }

    FMeshMaterialKey Key;
    Key.Mesh = Mesh;
    Key.Material = Material ? Material : Mesh->GetMaterial(0);
    Key.bCastShadow = false; // AddVisualInstance sets bCastShadow to false in GetOrCreatePooledISM call
    Key.bReceivesDecals = bDecalsAllowed;

    VisualFrag->ISMComponent = ISM;
    
    // Check for free index in pool
    if (FreeIndexPool.Contains(Key) && FreeIndexPool[Key].Num() > 0)
    {
        VisualFrag->InstanceIndex = FreeIndexPool[Key].Pop();
        // Ensure it's hidden and at origin before use
        ISM->UpdateInstanceTransform(VisualFrag->InstanceIndex, FTransform(FRotator::ZeroRotator, FVector::ZeroVector, FVector::ZeroVector), true, true, true);
    }
    else
    {
        // Add instance with zero scale to avoid flickering before the first processor update
        VisualFrag->InstanceIndex = ISM->AddInstance(FTransform(FRotator::ZeroRotator, FVector::ZeroVector, FVector::ZeroVector));
    }

    FTransform VisualOffsetTransform(EffectAreaActor->VisualRotationOffset);

    VisualFrag->BaseRelativeTransform = (EffectAreaActor->ISMTemplate ? EffectAreaActor->ISMTemplate->GetRelativeTransform() : FTransform::Identity);
    VisualFrag->LastAppliedRotationOffset = EffectAreaActor->VisualRotationOffset;
    VisualFrag->VisualRelativeTransform = VisualFrag->BaseRelativeTransform * VisualOffsetTransform;

    VisualFrag->BaseMeshRadius = Mesh->GetBounds().BoxExtent.X;
    
    if (EffectAreaActor->Niagara_A)
    {
        VisualFrag->Niagara_A = EffectAreaActor->Niagara_A;
        VisualFrag->Niagara_A_BaseRelativeTransform = EffectAreaActor->Niagara_A->GetRelativeTransform();
        VisualFrag->Niagara_A_RelativeTransform = VisualFrag->Niagara_A_BaseRelativeTransform * VisualOffsetTransform;
    }

    // Clear the template after registering the visual instance
    if (EffectAreaActor->ISMTemplate && GetWorld()->IsGameWorld())
    {
        EffectAreaActor->ISMTemplate->SetStaticMesh(nullptr);
        EffectAreaActor->ISMTemplate->DestroyComponent();
        EffectAreaActor->ISMTemplate = nullptr;
    }
}

void UEffectAreaVisualManager::RemoveVisualInstance(FMassEntityHandle EntityHandle)
{
    if (!EntityHandle.IsValid()) return;

    UMassEntitySubsystem* EntitySubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>();
    if (!EntitySubsystem) return;

    FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
    FEffectAreaVisualFragment* VisualFrag = EntityManager.GetFragmentDataPtr<FEffectAreaVisualFragment>(EntityHandle);
    
    if (VisualFrag && VisualFrag->ISMComponent.IsValid() && VisualFrag->InstanceIndex != INDEX_NONE)
    {
        // Hide instance by setting scale to zero
        VisualFrag->ISMComponent->UpdateInstanceTransform(VisualFrag->InstanceIndex, FTransform(FRotator::ZeroRotator, FVector::ZeroVector, FVector::ZeroVector), true, true, true);
        
        // Return index to pool
        FMeshMaterialKey Key;
        Key.Mesh = VisualFrag->ISMComponent->GetStaticMesh();
        Key.Material = VisualFrag->ISMComponent->GetMaterial(0);
        Key.bCastShadow = VisualFrag->ISMComponent->CastShadow;
        
        FreeIndexPool.FindOrAdd(Key).Add(VisualFrag->InstanceIndex);
        
        VisualFrag->InstanceIndex = INDEX_NONE;
    }
}
