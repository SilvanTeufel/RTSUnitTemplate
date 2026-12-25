// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "BossAoeBlueprintLibrary.generated.h"

class AUnitBase;

/**
 * Target points for the bosses' area abilities.
 *
 * So far all boss AOEs hang on GetMassActorLocation(Boss) plus a random offset of at
 * most Range. Whoever stands further away than Range therefore never has to dodge - the fight
 * becomes a formality at distance. This library instead provides an anchor point that
 * lies on a player with an adjustable probability.
 */
UCLASS()
class RTSUNITTEMPLATE_API UBossAoeBlueprintLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/**
	 * Anchor point for an area ability.
	 *
	 * @param Boss            The casting unit.
	 * @param PlayerChance    Probability (0..1) that the anchor lies on a player
	 *                        instead of on the boss. 0 = old behaviour.
	 * @param bFallBackToChasedUnit  Without a player camera unit, use the boss's current target
	 *                        as substitute before falling back to the boss itself.
	 * @return World position around which the areas are to be scattered.
	 */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Boss",
	          meta = (AdvancedDisplay = "2"))
	static FVector GetAoeAnchorLocation(AUnitBase* Boss, float PlayerChance = 0.6f,
	                                    bool bFallBackToChasedUnit = true);

	/**
	 * All enemy camera units (the characters the players control).
	 *
	 * They come from AControllerBase::CameraUnitWithTag, not from a search over all
	 * actors - this hits exactly the controlled characters and no companion unit.
	 */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Boss")
	static void GetEnemyPlayerUnits(AUnitBase* Boss, TArray<AUnitBase*>& OutUnits);

	/**
	 * Ready-made spawn point for a single area - anchor plus random offset in one.
	 *
	 * Replaces the whole computation block in the Blueprint
	 *     BossLocation + ForwardVector(MakeRotator(0,0,Random(0,360))) * Random(Min, Range)
	 * with one node. The difference: if the anchor lies on a player, the scatter is only
	 * PlayerSpread - so the area actually lands ON him. If it lies on the
	 * boss, the full ring from MinRadius to Range applies as before.
	 *
	 * !! Every call rolls anew. The node therefore belongs INSIDE the loop, otherwise
	 * all areas land on the same point (exactly this bug was in SkyFall).
	 *
	 * @param Range        Range of the ability (scatter radius around the boss).
	 * @param PlayerChance Probability (0..1) for the anchor on a player.
	 * @param MinRadius    Minimum distance when scattering around the boss.
	 * @param PlayerSpread Scatter around the player.
	 */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Boss",
	          meta = (AdvancedDisplay = "3"))
	static FVector GetAoeSpawnLocation(AUnitBase* Boss, float Range, float PlayerChance = 0.6f,
	                                   float MinRadius = 250.f, float PlayerSpread = 350.f);
};
