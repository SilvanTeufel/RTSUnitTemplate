// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "GameplayTagContainer.h"
#include "GAS/GAS.h"
#include "AbilityTemplateSubsystem.generated.h"

/**
 * The four ability slots of a unit class, as the player set them in the AbilityChooser.
 * None means "not assigned".
 */
USTRUCT()
struct FTierAbilityTemplate
{
	GENERATED_BODY()

	EGASAbilityInputID Offensive = EGASAbilityInputID::None;

	EGASAbilityInputID Defensive = EGASAbilityInputID::None;

	EGASAbilityInputID Attack = EGASAbilityInputID::None;

	EGASAbilityInputID Throw = EGASAbilityInputID::None;

	/** Slot 0 Offensive, 1 Defensive, 2 Attack, 3 Throw - the same order as in
	 *  AAbilityUnit::SpendAbilityPoints. */
	EGASAbilityInputID Hole(int32 Slot) const
	{
		switch (Slot)
		{
		case 0:  return Offensive;
		case 1:  return Defensive;
		case 2:  return Attack;
		default: return Throw;
		}
	}

	void Set(int32 Slot, EGASAbilityInputID RawValue)
	{
		switch (Slot)
		{
		case 0:  Offensive = RawValue; break;
		case 1:  Defensive = RawValue; break;
		case 2:  Attack    = RawValue; break;
		default: Throw     = RawValue; break;
		}
	}
};

/**
 * Remembers per team and unit class which abilities the player chose.
 *
 * Background: the AbilityChooser so far only assigned to the units that existed at the moment of the
 * click. Every unit built later was again without them and had to be clicked individually.
 * The template here is applied by UAbilityTemplateProcessor to new units every few
 * seconds.
 *
 * Deliberately a WorldSubsystem and not a field on the controller: the processor runs over Mass and
 * has no controller at hand, and the template should last for one match - no longer.
 */
UCLASS()
class RTSUNITTEMPLATE_API UAbilityTemplateSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	/** Records a choice. Slot as in SpendAbilityPoints (0-3). */
	void Remember(int32 TeamId, FGameplayTag TierTag, int32 Slot, EGASAbilityInputID AbilityID);

	/** The template of the unit class, or nullptr if the player has not chosen anything there yet. */
	const FTierAbilityTemplate* Hole(int32 TeamId, FGameplayTag TierTag) const;

	/** All known tags of a team - the processor checks a unit's tags against them. */
	void GatherTags(int32 TeamId, TArray<FGameplayTag>& OutTags) const;

private:
	/** Team -> unit class tag -> template. */
	TMap<int32, TMap<FGameplayTag, FTierAbilityTemplate>> Templates;
};
