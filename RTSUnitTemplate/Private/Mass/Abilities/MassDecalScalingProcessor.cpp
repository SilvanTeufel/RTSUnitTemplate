// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Mass/Abilities/MassDecalScalingProcessor.h"
#include "MassCommonFragments.h"
#include "MassExecutionContext.h"
#include "MassEntityView.h"
#include "MassActorSubsystem.h" 
#include "Mass/UnitMassTag.h"
#include "Actors/AreaDecalComponent.h"
#include "Characters/Unit/UnitBase.h"
#include "Characters/Unit/BuildingBase.h"
#include "Actors/EffectArea.h"
#include "Mass/Abilities/DecalScalingFragments.h"
#include "ProfilingDebugging/CsvProfiler.h"

UMassDecalScalingProcessor::UMassDecalScalingProcessor()
{
	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::All);
	ProcessingPhase = EMassProcessingPhase::PostPhysics;
	bAutoRegisterWithProcessingPhases = true;
	bRequiresGameThreadExecution = true; // Needed to call into Actors
}

void UMassDecalScalingProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.Initialize(EntityManager);
	EntityQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FMassGameplayEffectFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddRequirement<FMassBeaconFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddTagRequirement<FMassDecalScalingTag>(EMassFragmentPresence::All);
	EntityQuery.RegisterWithProcessor(*this);
}

void UMassDecalScalingProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{

	// Siehe mass_scopes: macht diesen Prozessor als Spalte Exclusive/UMassDecalScalingProcessor im CSV sichtbar.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UMassDecalScalingProcessor);

	TimeSinceLastRun += Context.GetDeltaTimeSeconds();
	if (TimeSinceLastRun < ExecutionInterval)
	{
		return;
	}
	
	const float AccumulatedDeltaTime = TimeSinceLastRun;
	TimeSinceLastRun = 0.0f; // Reset timer

	EntityQuery.ForEachEntityChunk(Context, [this, AccumulatedDeltaTime](FMassExecutionContext& ChunkContext)
	{
		const int32 NumEntities = ChunkContext.GetNumEntities();
		TArrayView<FMassActorFragment> ActorList = ChunkContext.GetMutableFragmentView<FMassActorFragment>();
		TArrayView<FMassGameplayEffectFragment> EffectList = ChunkContext.GetMutableFragmentView<FMassGameplayEffectFragment>();
		TArrayView<FMassBeaconFragment> BeaconList = ChunkContext.GetMutableFragmentView<FMassBeaconFragment>();
		const bool bHasEffectFragment = EffectList.Num() > 0;
		const bool bHasBeaconFragment = BeaconList.Num() > 0;

		for (int32 i = 0; i < NumEntities; ++i)
		{
			FMassActorFragment& ActorFrag = ActorList[i];
			
			bool bDone = false;
			float NewRadius = 0.f;

			if (AActor* Actor = ActorFrag.GetMutable())
			{
				if (UAreaDecalComponent* DecalComp = Actor->FindComponentByClass<UAreaDecalComponent>())
				{
					if (DecalComp->AdvanceMassScaling(AccumulatedDeltaTime, NewRadius, bDone))
					{
						if (bHasEffectFragment)
						{
							EffectList[i].EffectRadius = NewRadius;
						}
						
						DecalComp->SetCurrentDecalRadiusFromMass(NewRadius);
						if (DecalComp->IsBeaconScaling())
						{
							if (ABuildingBase* Building = Cast<ABuildingBase>(Actor))
							{
								Building->SetBeaconRange(NewRadius);
							}
							else if (AEffectArea* EffectArea = Cast<AEffectArea>(Actor))
							{
								EffectArea->SetBeaconRange(NewRadius);
							}

							if (bHasBeaconFragment)
							{
								BeaconList[i].BeaconRange = NewRadius;
							}
						}
					}
				}
			}

			if (bDone)
			{
				ChunkContext.Defer().RemoveTag<FMassDecalScalingTag>(ChunkContext.GetEntity(i));
			}
		}
	});
}
