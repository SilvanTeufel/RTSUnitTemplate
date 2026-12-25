// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/Abilities/AbilityTemplateProcessor.h"
#include "Core/RTSLog.h"

#include "MassExecutionContext.h"
#include "MassEntityManager.h"
#include "MassActorSubsystem.h"
#include "Mass/UnitMassTag.h"
#include "Characters/Unit/AbilityUnit.h"
#include "System/AbilityTemplateSubsystem.h"
#include "Engine/World.h"
#include "ProfilingDebugging/CsvProfiler.h"

UAbilityTemplateProcessor::UAbilityTemplateProcessor()
{
	ExecutionFlags = (int32)EProcessorExecutionFlags::Server | (int32)EProcessorExecutionFlags::Standalone;
	ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::Behavior;
	// GAS data of other actors is touched here - that belongs on the GameThread.
	bRequiresGameThreadExecution = true;
}

void UAbilityTemplateProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.Initialize(EntityManager);
	EntityQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddTagRequirement<FMassStateDeadTag>(EMassFragmentPresence::None);
	EntityQuery.RegisterWithProcessor(*this);
}

void UAbilityTemplateProcessor::Execute(FMassEntityManager& EntityManager,
                                        FMassExecutionContext& Context)
{

	// See mass_scopes: makes this processor visible as column Exclusive/UAbilityTemplateProcessor in the CSV.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UAbilityTemplateProcessor);

	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	// Run slowly: the template rarely changes, and it only needs checking
	// whether a unit has points by now.
	TimeSinceLastRun += Context.GetDeltaTimeSeconds();
	if (TimeSinceLastRun < ExecutionInterval)
	{
		return;
	}
	TimeSinceLastRun -= ExecutionInterval;

	UAbilityTemplateSubsystem* Templates = World->GetSubsystem<UAbilityTemplateSubsystem>();
	if (!Templates)
	{
		return;
	}

	int32 Applied = 0;
	EntityQuery.ForEachEntityChunk(Context, [&](FMassExecutionContext& ChunkContext)
	{
		const int32 NumEntities = ChunkContext.GetNumEntities();
		const auto ActorList = ChunkContext.GetFragmentView<FMassActorFragment>();

		for (int32 i = 0; i < NumEntities; ++i)
		{
			AAbilityUnit* Unit = Cast<AAbilityUnit>(
				const_cast<AActor*>(ActorList[i].Get()));
			if (!IsValid(Unit))
			{
				continue;
			}
			// No point check anymore (02.09.2026): the template should apply regardless of
			// the point balance, otherwise part of the class would never get it.

			TArray<FGameplayTag> Tags;
			Templates->GatherTags(Unit->TeamId, Tags);
			for (const FGameplayTag& Tag : Tags)
			{
				// Allow both tag terms: the chooser's slot buttons remember the unit's
				// TalentTag, the tier buttons a Units.Tier.N from UnitTags.
				// ALevelUnit::DoesAttributeTreeNodeMatchUnit also checks both.
				if (!(Unit->TalentTag == Tag || Unit->UnitTags.HasTag(Tag)))
				{
					continue;
				}
				const FTierAbilityTemplate* Template = Templates->Hole(Unit->TeamId, Tag);
				if (!Template)
				{
					continue;
				}

				for (int32 Slot = 0; Slot < 4; ++Slot)
				{
					const EGASAbilityInputID Desired = Template->Hole(Slot);
					if (Desired == EGASAbilityInputID::None)
					{
						continue;
					}
					// Only set if the slot is still free - a deliberate deviation
					// by the player on a single unit should not be overwritten.
					EGASAbilityInputID Current = EGASAbilityInputID::None;
					switch (Slot)
					{
					case 0:  Current = Unit->OffensiveAbilityID; break;
					case 1:  Current = Unit->DefensiveAbilityID; break;
					case 2:  Current = Unit->AttackAbilityID;    break;
					default: Current = Unit->ThrowAbilityID;     break;
					}
					if (Current != EGASAbilityInputID::None)
					{
						continue;
					}
					if (Unit->ApplyAbilityFromTemplate(Desired, Slot))
					{
						++Applied;
					}
				}
			}
		}
	});

}
