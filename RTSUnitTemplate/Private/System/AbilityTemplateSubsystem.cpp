// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "System/AbilityTemplateSubsystem.h"
#include "Core/RTSLog.h"

void UAbilityTemplateSubsystem::Remember(int32 TeamId, FGameplayTag TierTag, int32 Slot,
                                       EGASAbilityInputID AbilityID)
{
	if (!TierTag.IsValid() || Slot < 0 || Slot > 3)
	{
		return;
	}
	FTierAbilityTemplate& ListEntry = Templates.FindOrAdd(TeamId).FindOrAdd(TierTag);
	ListEntry.Set(Slot, AbilityID);

}

const FTierAbilityTemplate* UAbilityTemplateSubsystem::Hole(int32 TeamId,
                                                            FGameplayTag TierTag) const
{
	if (const TMap<FGameplayTag, FTierAbilityTemplate>* ProTeam = Templates.Find(TeamId))
	{
		return ProTeam->Find(TierTag);
	}
	return nullptr;
}

void UAbilityTemplateSubsystem::GatherTags(int32 TeamId, TArray<FGameplayTag>& OutTags) const
{
	OutTags.Reset();
	if (const TMap<FGameplayTag, FTierAbilityTemplate>* ProTeam = Templates.Find(TeamId))
	{
		ProTeam->GetKeys(OutTags);
	}
}
