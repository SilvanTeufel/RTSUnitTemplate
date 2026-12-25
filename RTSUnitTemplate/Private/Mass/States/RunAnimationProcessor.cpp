// Copyright 2024 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Mass/States/RunAnimationProcessor.h"
#include "MassExecutionContext.h"
#include "MassEntityManager.h"
#include "Mass/UnitMassTag.h"
#include "MassCommonFragments.h"
#include "ProfilingDebugging/CsvProfiler.h"

URunAnimationProcessor::URunAnimationProcessor()
{
	ExecutionFlags = (int32)EProcessorExecutionFlags::All;
	ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::Behavior;
	ProcessingPhase = EMassProcessingPhase::PostPhysics;
	bAutoRegisterWithProcessingPhases = true;
	bRequiresGameThreadExecution = false;
}

void URunAnimationProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.Initialize(EntityManager);
	EntityQuery.AddTagRequirement<FRunAnimationTag>(EMassFragmentPresence::All);
	// Optional, not mandatory: an entity that carries the tag WITHOUT the fragment would otherwise not
	// even be captured - and because this processor is the only one that removes the tag again,
	// it would stay stuck in it forever. That is exactly how it froze on the client. If the
	// fragment is missing, the default duration below applies and the tag is still removed.
	EntityQuery.AddRequirement<FRunAnimationFragment>(EMassFragmentAccess::ReadOnly, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FMassAIStateFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.RegisterWithProcessor(*this);
}

void URunAnimationProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{

	// See mass_scopes: makes this processor visible as column Exclusive/URunAnimationProcessor in the CSV.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(URunAnimationProcessor);

	EntityQuery.ForEachEntityChunk(Context, ([&](FMassExecutionContext& ChunkContext)
	{
		const float DeltaTime = ChunkContext.GetDeltaTimeSeconds();
		auto StateFrags = ChunkContext.GetMutableFragmentView<FMassAIStateFragment>();
		auto RunAnimFrags = ChunkContext.GetFragmentView<FRunAnimationFragment>();
		const bool bHasFragments = RunAnimFrags.Num() > 0;
		constexpr float DefaultDuration = 1.0f;

		for (int32 i = 0; i < ChunkContext.GetNumEntities(); ++i)
		{
			StateFrags[i].StateTimer += DeltaTime;
			const float DurationSeconds = bHasFragments ? RunAnimFrags[i].Duration : DefaultDuration;
			if (StateFrags[i].StateTimer >= DurationSeconds)
			{
				// Timer finished: remove the tag and fragment
				StateFrags[i].StateTimer = 0.f;
				Context.Defer().RemoveTag<FRunAnimationTag>(ChunkContext.GetEntity(i));
				if (bHasFragments)
				{
					Context.Defer().RemoveFragment<FRunAnimationFragment>(ChunkContext.GetEntity(i));
				}
			}
		}
	}));
}
