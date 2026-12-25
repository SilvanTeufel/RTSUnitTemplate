// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Core/WorkerData.h"
#include "Core/ResourceVisualConfig.h"
#include "MassEntityTypes.h"
#include "ResourceVisualManager.generated.h"

USTRUCT()
struct FMeshMaterialKey
{
    GENERATED_BODY()

    UPROPERTY()
    UStaticMesh* Mesh = nullptr;

    UPROPERTY()
    UMaterialInterface* Material = nullptr;

    UPROPERTY()
    bool bCastShadow = true;

    // Part of the key, because two templates with the same mesh and material may differ
    // here - otherwise the second would silently inherit the first one's setting.
    UPROPERTY()
    bool bReceivesDecals = true;

    bool operator==(const FMeshMaterialKey& Other) const
    {
        return Mesh == Other.Mesh && Material == Other.Material && bCastShadow == Other.bCastShadow
            && bReceivesDecals == Other.bReceivesDecals;
    }

    friend uint32 GetTypeHash(const FMeshMaterialKey& Key)
    {
        return HashCombine(HashCombine(HashCombine(GetTypeHash(Key.Mesh), GetTypeHash(Key.Material)),
            GetTypeHash(Key.bCastShadow)), GetTypeHash(Key.bReceivesDecals));
    }
};

UCLASS()
class RTSUNITTEMPLATE_API UResourceVisualManager : public UWorldSubsystem {
    GENERATED_BODY()

public:
    virtual void Initialize(FSubsystemCollectionBase& Collection) override;

    UFUNCTION(Category = "RTS|Resources")
    void AssignResource(FMassEntityHandle Entity, EResourceType ResourceType, TSubclassOf<class AWorkResource> ResourceClass = nullptr);

    UFUNCTION(Category = "RTS|Resources")
    void RemoveResource(FMassEntityHandle Entity);

    // Resources no longer cast a real shadow: shadows come via
    // MaterialDrivenShadows (one draw call for everything). A real cast shadow only on the
    // carried resource looked as if the resource cast a shadow and the unit did not.
    UInstancedStaticMeshComponent* GetOrCreateISM(UStaticMesh* Mesh, UMaterialInterface* Material = nullptr, bool bCastShadow = false);

protected:
    UPROPERTY()
    UResourceVisualConfig* VisualConfig;

    UPROPERTY()
    TMap<FMeshMaterialKey, UInstancedStaticMeshComponent*> ISMPool;

    TMap<FMeshMaterialKey, TArray<int32>> FreeIndexPool;
};
