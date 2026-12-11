// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "MassEntityTypes.h"
#include "Subsystems/ResourceVisualManager.h" // For FMeshMaterialKey
#include "Engine/DataTable.h"
#include "UnitVisualManager.generated.h"

/**
 * Where the player crest sits on a mesh (row name = static mesh name), found offline by analysing the geometry
 * (largest flat area with few edges - skill singu-material-look). Mesh space, unscaled; size 0 = no crest there.
 * A row with every size 0 = this mesh carries no crest (sub-mesh of a unit with a larger main mesh).
 */
USTRUCT(BlueprintType)
struct RTSUNITTEMPLATE_API FRTSCrestPlacement : public FTableRowBase
{
	GENERATED_BODY()

	/** Roof, seen from above: X / Y = centre, Z = height of the area, W = width. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Crest")
	FVector4 Top = FVector4(0, 0, 0, 0);

	/**
	 * Walls facing mesh +X, +Y, -X, -Y (buildings): X = centre along the wall (to the right seen from outside),
	 * Y = centre height, Z = width, W = depth of the wall along its normal.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Crest")
	FVector4 WallPosX = FVector4(0, 0, 0, 0);
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Crest")
	FVector4 WallPosY = FVector4(0, 0, 0, 0);
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Crest")
	FVector4 WallNegX = FVector4(0, 0, 0, 0);
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Crest")
	FVector4 WallNegY = FVector4(0, 0, 0, 0);
};

class AMassUnitBase;
class UInstancedStaticMeshComponent;
class UStaticMesh;
class UMaterialInterface;
struct FMassEntityHandle;
struct FMeshMaterialKey;

UCLASS()
class RTSUNITTEMPLATE_API UUnitVisualManager : public UWorldSubsystem {
	GENERATED_BODY()

public:
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void OnWorldBeginPlay(UWorld& InWorld) override;

	void AssignUnitVisual(FMassEntityHandle Entity, UInstancedStaticMeshComponent* TemplateISM, AMassUnitBase* Unit);

	/**
	 * Per-instance custom data 44..46 = player colour of the unit's team (AResourceGameState::TeamColors), 0 = none;
	 * 47 = style code (pattern + 1) + 16 * crest + 256 for buildings + 512 when the crest placement of the mesh is
	 * known; 48 = visual radius; 49..52 = roof crest (x, y, z, width), 53..68 = wall crests +X, +Y, -X, -Y (along,
	 * height, width, depth) - instance space in cm (FRTSCrestPlacement scaled). TeamColorCustomDataNum floats from 44 on.
	 */
	static constexpr int32 TeamColorCustomDataIndex = 44;
	static constexpr int32 TeamColorCustomDataNum = 28;

	/** Writes the team colour of every pooled instance again (after AResourceGameState::TeamColors changed). */
	void RefreshTeamColors();

	/** Writes the team colour of one instance. */
	void WriteTeamColor(UInstancedStaticMeshComponent* ISM, int32 InstanceIndex, const AMassUnitBase* Unit) const;

	/**
	 * The same for an instance outside the pool (colour preview of the start screen): team, building or not, and the
	 * scale the crest placement is measured with (the pool uses its template scale).
	 */
	void WriteTeamColorValues(UInstancedStaticMeshComponent* ISM, int32 InstanceIndex, int32 TeamId, bool bBuilding,
		const FVector* CrestScaleOverride = nullptr) const;

	// After TemplateISM->SetMaterial at runtime: the pool is keyed by mesh + material 0, so the entity's instance of
	// that template moves into the pool of the new material (the old slot is freed). No-op without a live instance.
	void RefreshUnitVisualMaterial(FMassEntityHandle Entity, UInstancedStaticMeshComponent* TemplateISM, AMassUnitBase* Unit);

	void RemoveUnitVisual(FMassEntityHandle Entity);

	void SetUnitVisualVisible(FMassEntityHandle Entity, bool bVisible);

	// Corpse-dissolve: write the dissolve amount (0..1) into PerInstanceCustomData index 13 on every pooled
	// visual instance of this entity. Called each tick by UDeathStateProcessor AFTER the instance has been
	// swapped to a DissolveMaterial-keyed pool (via SwapUnitVisualToRuin with the unit's own mesh). No-op on
	// instances whose ISM isn't sized for index 13.
	void SetUnitDissolve(FMassEntityHandle Entity, float Alpha);

	// Swap this entity's pooled ISM visual(s) to a single "ruin" instance: releases the current visual
	// instances back to the pool, allocates one pooled instance for RuinMesh, and places it fitted to the
	// original building mesh's world bounds (auto-fit, then per-mesh StretchFactor), ground-seated, with
	// the caller-supplied world yaw. Runs per-machine (client + server); the caller supplies a
	// deterministic (mesh, yaw) — seeded by the replicated UnitIndex — so every machine renders the same
	// ruin. The instance is cached on the actor so it is freed when the actor despawns.
	void SwapUnitVisualToRuin(FMassEntityHandle Entity, AMassUnitBase* Unit, UStaticMesh* RuinMesh,
		UMaterialInterface* RuinMaterial, bool bCastShadow, const FVector& StretchFactor, float YawDegrees);

	// Entity-INDEPENDENT release of a single pooled instance (hide + return index to the pool + clear the
	// map slot), guarded so it never touches an index that pooling has already reassigned to a different
	// LIVE unit. Called from AMassUnitBase::EndPlay so a dead actor's pooled instance is always freed even
	// if its Mass entity is already gone (the entity-gated RemoveUnitVisual would no-op -> visible orphan).
	void ReleaseInstanceDirect(UInstancedStaticMeshComponent* ISM, int32 InstanceIndex, AMassUnitBase* Owner);

	// Belt-and-suspenders safety net: reclaim pooled instances whose owning actor was destroyed without
	// ever freeing them (any teardown path). Only acts on STALE map slots (destroyed actor), never on live
	// or explicitly-freed slots. Driven by a low-frequency timer started in OnWorldBeginPlay.
	void SweepStaleInstances();

	UInstancedStaticMeshComponent* GetOrCreateISM(UStaticMesh* Mesh, UMaterialInterface* Material = nullptr, bool bCastShadow = true, bool bReceivesDecals = true);

	AMassUnitBase* GetUnitFromInstance(UInstancedStaticMeshComponent* ISM, int32 InstanceIndex);

protected:
	// Shared free primitive used by RemoveUnitVisual, ReleaseInstanceDirect and SweepStaleInstances.
	// Skips the free if the (ISM,Index) slot currently holds a LIVE unit that is not ExpectedOwner (i.e.
	// pooling already reassigned the index) — prevents hiding/double-freeing a live unit's instance. Uses
	// AddUnique into FreeIndexPool so any combination/order of the free paths is idempotent.
	void ReleasePooledInstanceInternal(UInstancedStaticMeshComponent* ISM, int32 InstanceIndex, AMassUnitBase* ExpectedOwner);

	FTimerHandle SweepTimerHandle;

	/** Spawn materialize (AMassUnitBase::bMaterializeOnSpawn): instances whose custom data 22 still ramps 1 -> 0. */
	struct FMaterializeEntry
	{
		TWeakObjectPtr<UInstancedStaticMeshComponent> ISM;
		int32 InstanceIndex = INDEX_NONE;
		TWeakObjectPtr<AMassUnitBase> Unit;
	};
	TArray<FMaterializeEntry> MaterializeEntries;
	FTimerHandle MaterializeTimerHandle;
	void StartMaterialize(UInstancedStaticMeshComponent* ISM, int32 InstanceIndex, AMassUnitBase* Unit);
	void TickMaterialize();

	UPROPERTY()
	TMap<FMeshMaterialKey, UInstancedStaticMeshComponent*> ISMPool;

	TMap<FMeshMaterialKey, TArray<int32>> FreeIndexPool;

	TMap<TWeakObjectPtr<UInstancedStaticMeshComponent>, TArray<TWeakObjectPtr<AMassUnitBase>>> ISMToUnitMap;

	/** Crest placement of a mesh (AResourceGameState::CrestPlacementTable), nullptr = unknown. */
	const FRTSCrestPlacement* FindCrestPlacement(const UStaticMesh* Mesh) const;
	/** Writes custom data 49..68 for one instance (template scale of the pool applied). */
	void WriteCrestPlacement(UInstancedStaticMeshComponent* ISM, int32 InstanceIndex, const FVector* ScaleOverride = nullptr) const;

	/** Component scale of the template that fills a pool ISM (the crest placement is in mesh space). */
	TMap<TWeakObjectPtr<UInstancedStaticMeshComponent>, FVector> PoolTemplateScale;

	UPROPERTY(Transient)
	mutable TObjectPtr<UDataTable> CrestPlacementTable;
	mutable bool bCrestTableResolved = false;
};
