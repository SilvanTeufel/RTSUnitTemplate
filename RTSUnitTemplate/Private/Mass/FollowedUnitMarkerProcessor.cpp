// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Mass/FollowedUnitMarkerProcessor.h"

#include "Controller/PlayerController/ControllerBase.h"
#include "Engine/World.h"
#include "MassActorSubsystem.h"
#include "MassCommonFragments.h"
#include "MassExecutionContext.h"
#include "Mass/UnitMassTag.h"
#include "Characters/Unit/UnitBase.h"
#include "GameStates/ResourceGameState.h"

namespace
{
	TMap<TWeakObjectPtr<const UWorld>, TArray<FFollowedLeaderMark>> GFollowMarks;
	const TArray<FFollowedLeaderMark> GNoMarks;
}

const TArray<FFollowedLeaderMark>& UFollowedUnitMarkerProcessor::GetMarks(const UWorld* World)
{
	const TArray<FFollowedLeaderMark>* Found = World ? GFollowMarks.Find(World) : nullptr;
	return Found ? *Found : GNoMarks;
}

UFollowedUnitMarkerProcessor::UFollowedUnitMarkerProcessor()
{
	bAutoRegisterWithProcessingPhases = true;
	ExecutionFlags = (int32)EProcessorExecutionFlags::All;
	bRequiresGameThreadExecution = true; // reads actors
}

void UFollowedUnitMarkerProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	FollowerQuery.Initialize(EntityManager);
	FollowerQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadOnly);
	FollowerQuery.AddTagRequirement<FMassStateDeadTag>(EMassFragmentPresence::None);
	FollowerQuery.AddTagRequirement<FMassIsEffectAreaTag>(EMassFragmentPresence::None);
	FollowerQuery.RegisterWithProcessor(*this);
}

void UFollowedUnitMarkerProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	TimeSinceLastRun += Context.GetDeltaTimeSeconds();
	if (TimeSinceLastRun < UpdateInterval)
	{
		return;
	}
	TimeSinceLastRun = 0.f;

	UWorld* World = EntityManager.GetWorld();
	if (!World || World->GetNetMode() == NM_DedicatedServer)
	{
		return;
	}
	for (auto It = GFollowMarks.CreateIterator(); It; ++It)
	{
		if (!It.Key().IsValid())
		{
			It.RemoveCurrent();
		}
	}

	// Leaders of all living followers. AUnitBase::FollowUnit is the follow itself (replicated) - FriendlyTargetEntity
	// is also the target of healers / repairers and stayed set after a follow (09.12.2026). Units the leader summoned
	// itself (its escort, e.g. the Sovereign's interceptors) are no follow command and not marked.
	TSet<AUnitBase*> Leaders;
	FollowerQuery.ForEachEntityChunk(Context, [&Leaders](FMassExecutionContext& ChunkContext)
	{
		const TConstArrayView<FMassActorFragment> ActorList = ChunkContext.GetFragmentView<FMassActorFragment>();
		for (int32 i = 0; i < ChunkContext.GetNumEntities(); ++i)
		{
			const AUnitBase* Follower = Cast<AUnitBase>(ActorList[i].Get());
			AUnitBase* Leader = Follower ? Follower->FollowUnit : nullptr;
			if (!IsValid(Leader) || Leader == Follower || Follower->GetUnitState() == UnitData::Dead
				|| Leader->GetUnitState() == UnitData::Dead || Leaders.Contains(Leader))
			{
				continue;
			}
			bool bSummonedByLeader = false;
			for (const FUnitSpawnData& Data : Leader->SummonedUnitsDataSet)
			{
				if (Data.UnitBase == Follower)
				{
					bSummonedByLeader = true;
					break;
				}
			}
			if (!bSummonedByLeader)
			{
				Leaders.Add(Leader);
			}
		}
	});

	int32 LocalTeam = -1;
	if (const AControllerBase* PC = Cast<AControllerBase>(World->GetFirstPlayerController()))
	{
		LocalTeam = PC->SelectableTeamId;
	}
	const AResourceGameState* GS = World->GetGameState<AResourceGameState>();

	TArray<FFollowedLeaderMark>& Marks = GFollowMarks.FindOrAdd(World);
	Marks.Reset();
	for (AUnitBase* LeaderActor : Leaders)
	{
		if (bOnlyLocalTeam && LocalTeam > 0 && LeaderActor->TeamId != LocalTeam)
		{
			continue;
		}
		FMassEntityManager* LeaderManager = nullptr;
		FMassEntityHandle Leader;
		if (!LeaderActor->GetMassEntityData(LeaderManager, Leader) || !EntityManager.IsEntityActive(Leader))
		{
			continue;
		}
		FFollowedLeaderMark& Mark = Marks.AddDefaulted_GetRef();
		Mark.Unit = LeaderActor;
		float Radius = 60.f;
		if (const FMassAgentCharacteristicsFragment* Char = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(Leader))
		{
			Radius = Char->bUseBoxComponent ? FMath::Max(Char->BoxExtent.X, Char->BoxExtent.Y) : Char->CapsuleRadius;
		}
		Mark.Radius = FMath::Max(Radius * RadiusScale, MinRadius);
		// The team's own colour (player colour, strong); without one the configured marker colour.
		Mark.Colour = MarkerColor;
		if (GS)
		{
			const FLinearColor Team = GS->GetTeamColorVivid(LeaderActor->TeamId);
			if (Team.A > 0.f && (Team.R + Team.G + Team.B) > 0.05f)
			{
				Mark.Colour = FLinearColor(Team.R, Team.G, Team.B, 1.f);
			}
		}
	}
	// [FollowMarker] diagnosis: leaders found / marked this pass.
	UE_LOG(LogTemp, Verbose, TEXT("[FollowMarker] Leaders=%d Marks=%d"), Leaders.Num(), Marks.Num());
}
