// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "MassEntityTypes.h"
#include "FlamethrowerSubsystem.generated.h"

class UInstancedStaticMeshComponent;
class UMaterialInterface;
class AActor;

/**
 * Shared state of the flamethrowers in one world (see UFlamethrowerProcessor):
 * - the flame visuals: one instanced plane per flame, one ISM per flame material, so a thousand flames are one draw call;
 * - the burning units: server side the damage over time, on every machine the end time written to the unit's material
 *   (per-instance custom data BurnCustomDataIndex, read by MF_HoverOutline_AH).
 */
UCLASS()
class RTSUNITTEMPLATE_API UFlamethrowerSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	/** Per-instance custom data float of the unit visuals that holds the world time a unit stops burning. */
	static constexpr int32 BurnCustomDataIndex = 43;

	virtual void Deinitialize() override;

	// --- Flame visuals (not on a dedicated server) ---

	/** A free flame instance of Material's ISM. */
	int32 AcquireFlame(UMaterialInterface* Material);
	void ReleaseFlame(UMaterialInterface* Material, int32 Instance);
	/** Places the flame plane along Direction from Muzzle, turned around its axis towards the camera. */
	void UpdateFlame(UMaterialInterface* Material, int32 Instance, const FVector& Muzzle, const FVector& Direction, float Length,
		float Width, float Intensity, float Seed, const FVector& CameraLocation);
	/** Sends the instance changes of this frame to the renderer (once per ISM). */
	void FlushFlames();

	// --- Burning (server: damage) ---

	struct FBurnState
	{
		float EndTime = 0.f;
		float DamagePerSecond = 0.f;
		TWeakObjectPtr<AActor> Source;
	};
	TMap<FMassEntityHandle, FBurnState> Burning;

	/** Damage collected since the last apply, per victim (flame + burn). */
	struct FPendingDamage
	{
		float Amount = 0.f;
		TWeakObjectPtr<AActor> Source;
	};
	TMap<FMassEntityHandle, FPendingDamage> PendingDamage;

	// --- Burning (every machine with a screen: the material) ---

	/** Burn end time last written to each unit's visuals, so it is only rewritten when it grows noticeably. */
	TMap<FMassEntityHandle, float> VisualBurnEnd;

	/** Who holds which flame instance - a flamer whose entity disappears without releasing it gets it hidden. */
	struct FFlameOwner
	{
		TWeakObjectPtr<UMaterialInterface> Material;
		int32 Instance = INDEX_NONE;
	};
	TMap<FMassEntityHandle, FFlameOwner> ActiveFlames;

private:
	struct FFlamePool
	{
		TObjectPtr<UInstancedStaticMeshComponent> ISM = nullptr;
		TArray<int32> Free;
		bool bDirty = false;
	};
	TMap<TWeakObjectPtr<UMaterialInterface>, FFlamePool> FlamePools;

	UPROPERTY(Transient)
	TObjectPtr<AActor> FlameHost = nullptr;

	FFlamePool* GetPool(UMaterialInterface* Material);
};
