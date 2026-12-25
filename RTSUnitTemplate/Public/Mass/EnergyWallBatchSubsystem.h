// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "EnergyWallBatchSubsystem.generated.h"

class UInstancedStaticMeshComponent;
class UStaticMesh;
class UMaterialInterface;

/**
 * Which of the three parts of an energy wall is drawn.
 *
 * The order is the index into the field array below - do not reorder.
 */
UENUM()
enum class EEnergyWallPart : uint8
{
	TopRod   = 0,
	BottomRod = 1,
	Shield   = 2,
	Count    = 3
};

/**
 * Draws ALL energy walls of a world in three shared ISM components.
 *
 * Previously each wall held three own ISMs with ONE instance each - so 3N draw calls
 * for three meshes with N walls. Here there are three ISMs in total, no matter how many walls stand.
 *
 * Two things ran per component before and had to move, because a shared ISM has only ONE
 * material and only knows visibility per component:
 *
 *   - Shield flicker and fog visibility ran via SetHiddenInGame PER COMPONENT. That does not exist
 *     per instance, so invisible now means: instance scale zero. That works WITHOUT touching any
 *     material and matches the existing look - the wall moves up and down via its Y scale
 *     during build-up and teardown anyway.
 *   - `DespawnStartTime` was a scalar parameter on a dynamic material PER WALL; shared,
 *     all walls would have had the same dissolve time. The value is now in custom data 0.
 *
 * About the dissolve parameter, measured on 09.09.2026: NEITHER `M_Shield_AH_Inst` NOR `MI_Emissive_03`
 * knows a parameter `DespawnStartTime`. The old code created a dynamic material per wall
 * and wrote a value into it that nobody ever read - silently doing nothing. Custom data 0 is
 * therefore written, but not yet read by today's materials. Whoever wants to make the dissolve
 * visible reads `PerInstanceCustomData` index 0 in the material; the values are there.
 *
 * Free list instead of RemoveInstance: RemoveInstance moves the LAST instance into the resulting
 * gap and thus invalidates every index remembered elsewhere. Released slots are therefore
 * set to scale zero and reused.
 *
 * Runs on server AND client: drawing is purely local, each side maintains its own
 * instances from the replicated wall state.
 */
UCLASS()
class RTSUNITTEMPLATE_API UEnergyWallBatchSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	static UEnergyWallBatchSubsystem* Get(const UObject* WorldContextObject);

	virtual bool ShouldCreateSubsystem(UObject* Outer) const override;
	virtual void Deinitialize() override;

	/** Custom data slot 0: world time at which dissolving started. Negative = not running. */
	static constexpr int32 CustomDataDespawnStart = 0;

	/**
	 * Custom data slot 1: visibility, 0 or 1.
	 *
	 * Carried along, but NOT used as a visibility switch - the scale does that
	 * (see header comment). The slot remains for a material that wants to fade softly.
	 */
	static constexpr int32 CustomDataVisible = 1;

	/**
	 * Custom data slot 2: slope of the wall per unit of length (dZ per uu along the local
	 * Y axis).
	 *
	 * The material builds the shear from it: WorldPositionOffset.Z = slope * local Y. This keeps
	 * the side edges of the wall vertical and only the top and bottom edges run slanted -
	 * a tilted instance, in contrast, would be a tilted rectangle and stand skewed against the towers.
	 *
	 * MUST go through the batch: the own ISMs of the wall actors are switched invisible
	 * (SetVisibility(false)), drawing happens exclusively from the shared batch ISM. Values
	 * landing on the actor ISMs have NO visible effect - exactly that is where the first
	 * attempt failed.
	 */
	static constexpr int32 CustomDataSlope = 2;

	/**
	 * Custom data slots 3 and 4: horizontal direction of the wall (X, Y), normalized.
	 *
	 * PURPOSE: the material needs to know HOW FAR a vertex is from the instance center along the
	 * wall. The obvious way via TransformPosition World->Local does NOT work as expected with
	 * an ISM - "Local" there is the COMPONENT space, and the batch ISM sits at the world
	 * origin. The computation thus effectively yields world coordinates, and the shear threw
	 * the wall far away ("into the ground or into the air").
	 *
	 * With the direction it works per instance and thus reliably:
	 *     along = dot(WorldPosition - ObjectPositionWS, Direction)
	 *     WorldPositionOffset.Z = slope * along
	 * For an ISM, ObjectPositionWS is the center OF THE INSTANCE - exactly the reference that was missing.
	 */
	static constexpr int32 CustomDataDirectionX = 3;
	static constexpr int32 CustomDataDirectionY = 4;

	static constexpr int32 CustomDataCount = 5;

	/**
	 * Allocates an instance slot and returns its index, or INDEX_NONE.
	 *
	 * Mesh and materials come from the FIRST wall that registers - the wall class sets them
	 * in the Blueprint, the plugin does not know them. Later walls with a different mesh are
	 * reported and still drawn in the shared ISM; different meshes per wall would be fundamentally
	 * incompatible with a batch.
	 */
	int32 OccupySlot(EEnergyWallPart Part, const UInstancedStaticMeshComponent* Template,
		const FTransform& WorldTransform);

	/** Sets pose and size of a slot. WorldTransform, not relative. */
	void SetTransform(EEnergyWallPart Part, int32 Index, const FTransform& WorldTransform);

	/** Sets the slope for the shear in the material (custom data 2). */
	void SetSlope(EEnergyWallPart Part, int32 Index, float SlopePerUnit, const FVector2D& DirectionXY);

	/** Sets visibility (custom data 1). */
	void SetVisible(EEnergyWallPart Part, int32 Index, bool bIsVisible);

	/** Sets the start of dissolving (custom data 0). Negative turns it off. */
	void SetDissolveStart(EEnergyWallPart Part, int32 Index, float WorldTime);

	/** Returns a slot: scale zero, index moves to the free list. */
	void ReleaseSlot(EEnergyWallPart Part, int32 Index);

	/** How many slots are currently occupied - for diagnostics. */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|EnergyWall")
	int32 GetOccupiedSlots() const { return OccupiedCount; }

	/** The shared ISM of a part, or nullptr while no wall has registered. */
	const UInstancedStaticMeshComponent* GetISM(EEnergyWallPart Part) const
	{
		const int32 i = static_cast<int32>(Part);
		return (i >= 0 && i < static_cast<int32>(EEnergyWallPart::Count)) ? ISMs[i].Get() : nullptr;
	}

	/** How many slots of a part are waiting in the free list for reuse. */
	int32 GetFreeCount(EEnergyWallPart Part) const
	{
		const int32 i = static_cast<int32>(Part);
		return (i >= 0 && i < static_cast<int32>(EEnergyWallPart::Count)) ? FreeIndices[i].Num() : 0;
	}

private:
	UInstancedStaticMeshComponent* GetOrCreate(EEnergyWallPart Part,
		const UInstancedStaticMeshComponent* Template);

	UPROPERTY()
	TObjectPtr<AActor> BatchActor = nullptr;

	UPROPERTY()
	TObjectPtr<UInstancedStaticMeshComponent> ISMs[static_cast<int32>(EEnergyWallPart::Count)] = { nullptr, nullptr, nullptr };

	TArray<int32> FreeIndices[static_cast<int32>(EEnergyWallPart::Count)];

	int32 OccupiedCount = 0;

	/** Report once if a wall brings a different mesh than the one seen first. */
	bool bMeshDeviationReported[static_cast<int32>(EEnergyWallPart::Count)] = { false, false, false };
};
