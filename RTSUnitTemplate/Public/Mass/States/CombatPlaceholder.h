// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Mass/UnitMassTag.h"
#include "Mass/Signals/MySignals.h"
#include "Characters/Unit/UnitBase.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "Actors/WorkArea.h"
#include "Characters/Unit/BuildingBase.h"

namespace RTSUnitUtils
{
	/**
	 * Resolve the state a unit falls back to when it leaves combat.
	 *
	 * FMassAIStateFragment::PlaceholderSignal is the unit's memory of what it was doing before a
	 * fight pulled it away - MassActorBindingComponent seeds it with PatrolRandom for every unit
	 * that owns a waypoint. Every combat-exit path used to hardcode UnitSignals::Idle here, which
	 * erased that memory for good: nothing restores it afterwards, so the unit stopped wherever
	 * the fight happened to end instead of resuming its trip. ChaseStateProcessor already did the
	 * right thing and restored the placeholder from the signal; this keeps Attack/Pause/Run
	 * consistent with it.
	 *
	 * Patrol signals are kept, everything else still falls back to Idle.
	 */
	inline void ResolvePlaceholderAfterCombat(FMassAIStateFragment& StateFrag, AActor* Actor, const bool bFromCombat = true)
	{
		// WORKERS GO BACK TO WORK (29.11.2026). An attacked worker fights back (IsAttacked keeps its job signal), but
		// this exit set everything except patrol to Idle - and nothing ever sent it back (IdleStateProcessor leaves
		// workers to the job system, which only resumes mining with AutoMining). Now a worker that was working when
		// the fight began resumes from its own memory: build site, cargo to base, resource place, repair.
		// Not for the end of a plain move (bFromCombat false): a player-ordered stop stays a stop.
		AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(Actor);
		if (bFromCombat && Worker && Worker->IsWorker)
		{
			const FName PS = StateFrag.PlaceholderSignal;
			const bool bWasWorking = PS == UnitSignals::GoToResourceExtraction || PS == UnitSignals::ResourceExtraction
				|| PS == UnitSignals::GoToBase || PS == UnitSignals::GoToBuild || PS == UnitSignals::Build
				|| PS == UnitSignals::GoToRepair || PS == UnitSignals::Repair;
			if (bWasWorking || Worker->AutoMining)
			{
				FName Resume = NAME_None;
				UnitData::EState ResumeState = UnitData::Idle;
				if (IsValid(Worker->BuildArea))
				{
					Resume = UnitSignals::GoToBuild;            ResumeState = UnitData::GoToBuild;
				}
				else if (IsValid(Worker->WorkResource) && IsValid(Worker->Base))
				{
					Resume = UnitSignals::GoToBase;             ResumeState = UnitData::GoToBase;
				}
				else if (PS == UnitSignals::GoToRepair || PS == UnitSignals::Repair)
				{
					Resume = UnitSignals::GoToRepair;           ResumeState = UnitData::GoToRepair;
				}
				else if (IsValid(Worker->ResourcePlace))
				{
					Resume = UnitSignals::GoToResourceExtraction; ResumeState = UnitData::GoToResourceExtraction;
				}
				if (!Resume.IsNone())
				{
					StateFrag.PlaceholderSignal = Resume;
					Worker->UnitStatePlaceholder = ResumeState;
					return;
				}
			}
		}

		const bool bResumesPatrol = StateFrag.PlaceholderSignal == UnitSignals::PatrolRandom
								 || StateFrag.PlaceholderSignal == UnitSignals::PatrolIdle;

		if (!bResumesPatrol)
		{
			StateFrag.PlaceholderSignal = UnitSignals::Idle;
		}

		if (AUnitBase* UnitBase = Cast<AUnitBase>(Actor))
		{
			// Same mapping ChaseStateProcessor uses: the PatrolRandom signal corresponds to the
			// actor-side UnitData::Patrol state, not a UnitData::PatrolRandom.
			UnitBase->UnitStatePlaceholder = bResumesPatrol
				? (StateFrag.PlaceholderSignal == UnitSignals::PatrolIdle ? UnitData::PatrolIdle : UnitData::Patrol)
				: UnitData::Idle;
		}
	}
}
