// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/States/PreventIdlingProcessor.h"
#include "Core/RTSLog.h"

#include "MassExecutionContext.h"
#include "MassEntityManager.h"
#include "MassSignalSubsystem.h"
#include "Mass/UnitMassTag.h"
#include "Mass/Signals/MySignals.h"
#include "ProfilingDebugging/CsvProfiler.h"

UPreventIdlingProcessor::UPreventIdlingProcessor()
	: PatrolIdleQuery(), IdleQuery()
{
	ExecutionFlags = (int32)EProcessorExecutionFlags::Server | (int32)EProcessorExecutionFlags::Standalone;
	ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::Behavior;
	ProcessingPhase = EMassProcessingPhase::PostPhysics;
	bAutoRegisterWithProcessingPhases = true;

	// Only own fragments are read and signals emitted deferred -
	// no access to foreign entities, so no game-thread requirement.
	bRequiresGameThreadExecution = false;
}

void UPreventIdlingProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	// Requiring FMassPatrolFragment also filters out everything that
	// has no patrol at all - buildings and effect areas thus drop out of the query
	// by themselves.
	auto Setup = [&EntityManager](FMassEntityQuery& Query)
	{
		Query.Initialize(EntityManager);
		Query.AddTagRequirement<FMassPreventIdlingTag>(EMassFragmentPresence::All);

		Query.AddRequirement<FMassAIStateFragment>(EMassFragmentAccess::ReadWrite);
		Query.AddRequirement<FMassAITargetFragment>(EMassFragmentAccess::ReadOnly);
		Query.AddRequirement<FMassPatrolFragment>(EMassFragmentAccess::ReadOnly);

		// Whoever is fighting, casting or being hit is left alone.
		Query.AddTagRequirement<FMassStateDeadTag>(EMassFragmentPresence::None);
		Query.AddTagRequirement<FMassStateAttackTag>(EMassFragmentPresence::None);
		Query.AddTagRequirement<FMassStatePauseTag>(EMassFragmentPresence::None);
		Query.AddTagRequirement<FMassStateCastingTag>(EMassFragmentPresence::None);
		Query.AddTagRequirement<FMassStateIsAttackedTag>(EMassFragmentPresence::None);
		Query.AddTagRequirement<FMassIsEffectAreaTag>(EMassFragmentPresence::None);
	};

	Setup(PatrolIdleQuery);
	PatrolIdleQuery.AddTagRequirement<FMassStatePatrolIdleTag>(EMassFragmentPresence::All);
	PatrolIdleQuery.AddTagRequirement<FMassStateIdleTag>(EMassFragmentPresence::None);
	PatrolIdleQuery.RegisterWithProcessor(*this);

	Setup(IdleQuery);
	IdleQuery.AddTagRequirement<FMassStateIdleTag>(EMassFragmentPresence::All);
	IdleQuery.AddTagRequirement<FMassStatePatrolIdleTag>(EMassFragmentPresence::None);
	IdleQuery.RegisterWithProcessor(*this);
}

void UPreventIdlingProcessor::InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager)
{
	Super::InitializeInternal(Owner, EntityManager);
	SignalSubsystem = UWorld::GetSubsystem<UMassSignalSubsystem>(Owner.GetWorld());
}

void UPreventIdlingProcessor::RunQuery(FMassEntityQuery& Query, FMassExecutionContext& Context)
{
	DbgSeen = 0;
	DbgSwitching = 0;
	DbgHasTarget = 0;
	DbgNoWaypoint = 0;
	DbgTooEarly = 0;
	DbgSignalled = 0;

	Query.ForEachEntityChunk(Context, [this](FMassExecutionContext& ChunkContext)
	{
		const int32 NumEntities = ChunkContext.GetNumEntities();
		auto StateList = ChunkContext.GetMutableFragmentView<FMassAIStateFragment>();
		const auto TargetList = ChunkContext.GetFragmentView<FMassAITargetFragment>();
		const auto PatrolList = ChunkContext.GetFragmentView<FMassPatrolFragment>();

		for (int32 i = 0; i < NumEntities; ++i)
		{
			FMassAIStateFragment& StateFrag = StateList[i];
			const FMassAITargetFragment& TargetFrag = TargetList[i];
			const FMassPatrolFragment& PatrolFrag = PatrolList[i];

			++DbgSeen;

			// Do not interfere in the middle of a state change.
			if (StateFrag.SwitchingState)
			{
				++DbgSwitching;
				continue;
			}

			// Whoever has a target is not standing around pointlessly - the combat path
			// takes care of that, and a patrol command would disturb it.
			if (TargetFrag.bHasValidTarget)
			{
				++DbgHasTarget;
				continue;
			}

			// Without a waypoint there is no patrol target; PISwitcher would only
			// reset the state timer and the unit would stay put.
			if (PatrolFrag.TargetWaypointLocation.IsNearlyZero())
			{
				++DbgNoWaypoint;
				continue;
			}

			// Only effective if MaxIdleSeconds was explicitly raised -
			// see the reasoning at the declaration.
			if (MaxIdleSeconds > 0.f && StateFrag.StateTimer < MaxIdleSeconds)
			{
				++DbgTooEarly;
				continue;
			}

			++DbgSignalled;

			if (bRepairPlaceholderSignal)
			{
				StateFrag.PlaceholderSignal = UnitSignals::PatrolRandom;
			}

			// The same path the unit would have taken by itself: the
			// handler looks for a new random target and switches to PatrolRandom.
			SignalSubsystem->SignalEntityDeferred(ChunkContext, UnitSignals::PISwitcher, ChunkContext.GetEntity(i));
			StateFrag.StateTimer = 0.f;
		}
	});
}

void UPreventIdlingProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{

	// See mass_scopes: makes this processor visible as column Exclusive/UPreventIdlingProcessor in the CSV.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UPreventIdlingProcessor);

	TimeSinceLastRun += Context.GetDeltaTimeSeconds();
	if (TimeSinceLastRun < ExecutionInterval)
	{
		return;
	}
	TimeSinceLastRun -= ExecutionInterval;

	if (!SignalSubsystem)
	{
		return;
	}

	RunQuery(PatrolIdleQuery, Context);
	const FString PatrolIdleReport = DbgReport();

	RunQuery(IdleQuery, Context);
	const FString IdleReport = DbgReport();

	if (bDebugLog)
	{
		DbgLogAccu += ExecutionInterval;
		if (DbgLogAccu >= 3.f)
		{
			DbgLogAccu = 0.f;
		}
	}
}

FString UPreventIdlingProcessor::DbgReport() const
{
	return FString::Printf(
		TEXT("gesehen=%d switching=%d ziel=%d ohneWP=%d zufrueh=%d signal=%d"),
		DbgSeen, DbgSwitching, DbgHasTarget, DbgNoWaypoint, DbgTooEarly, DbgSignalled);
}
