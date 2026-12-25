// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

// Part 9/10 of UnitMassTag.h (split 22.12.2026, content unchanged): replicated tag bits (wire format) and chunk tag verification.
// Include "Mass/UnitMassTag.h" to get everything; the parts include each other in their original order.

#include "Mass/EffectAreaFragments.h"

// ---- Replication of key state tags: bit mapping helpers ----
namespace UnitTagBits
{
	// Core states (bit positions)
	static constexpr uint32 Dead                = 1u << 0;
	static constexpr uint32 Rooted              = 1u << 1;
	static constexpr uint32 Casting             = 1u << 2;
	static constexpr uint32 Charging            = 1u << 3;
	static constexpr uint32 IsAttacked          = 1u << 4;
	static constexpr uint32 Idle                = 1u << 5; // Moved from 28, replaces unused Attack
	static constexpr uint32 ContinuousAttack    = 1u << 6;
	// Worker
	static constexpr uint32 Build               = 1u << 7;
	static constexpr uint32 ResourceExtraction  = 1u << 8;
	static constexpr uint32 GoToResource        = 1u << 9;
	static constexpr uint32 GoToBuild           = 1u << 10;
	static constexpr uint32 GoToBase            = 1u << 11;
	// Patrol / Run
	static constexpr uint32 PatrolIdle          = 1u << 12;
	static constexpr uint32 PatrolRandom        = 1u << 13;
	static constexpr uint32 Patrol              = 1u << 14;
	static constexpr uint32 YawFollow           = 1u << 15; // Uses the free slot of 'Run'
	// Other
	static constexpr uint32 Pause               = 1u << 16;
	static constexpr uint32 Evasion             = 1u << 17;
	static constexpr uint32 Detect              = 1u << 18; // Uses the free slot of 'Idle'
	// Always replicated control bits
	static constexpr uint32 StopMovement        = 1u << 19;
	static constexpr uint32 DisableObstacle     = 1u << 20;
	// Worker repair states
	static constexpr uint32 GoToRepair          = 1u << 21;
	static constexpr uint32 Repair              = 1u << 22;
	// Control: stop only horizontal motion while allowing vertical updates
	static constexpr uint32 StopXYMovement      = 1u << 23;
	// Startup freeze state
	static constexpr uint32 Frozen              = 1u << 24;
	static constexpr uint32 SoftAvoidance       = 1u << 25;
	static constexpr uint32 RotateToMouse       = 1u << 26;
	static constexpr uint32 RunAnimation        = 1u << 27;
}


inline uint32 BuildReplicatedTagBits(const FMassEntityManager& EntityManager, FMassEntityHandle Entity)
{
	uint32 Bits = 0u;
	auto H = [&EntityManager, &Entity](const UScriptStruct* S){ return DoesEntityHaveTag(EntityManager, Entity, S); };
	if (H(FMassStateDeadTag::StaticStruct()))                 Bits |= UnitTagBits::Dead;
	if (H(FMassStateRootedTag::StaticStruct()))               Bits |= UnitTagBits::Rooted;
	if (H(FMassStateCastingTag::StaticStruct()))              Bits |= UnitTagBits::Casting;
	if (H(FMassStateChargingTag::StaticStruct()))             Bits |= UnitTagBits::Charging;
	if (H(FMassStateIsAttackedTag::StaticStruct()))           Bits |= UnitTagBits::IsAttacked;
	if (H(FMassStateBuildTag::StaticStruct()))                Bits |= UnitTagBits::Build;
	if (H(FMassStateResourceExtractionTag::StaticStruct()))   Bits |= UnitTagBits::ResourceExtraction;
	if (H(FMassStateGoToResourceExtractionTag::StaticStruct())) Bits |= UnitTagBits::GoToResource;
	if (H(FMassStateGoToBuildTag::StaticStruct()))            Bits |= UnitTagBits::GoToBuild;
	if (H(FMassStateGoToBaseTag::StaticStruct()))             Bits |= UnitTagBits::GoToBase;
	// Repair flow
	if (H(FMassStateGoToRepairTag::StaticStruct()))           Bits |= UnitTagBits::GoToRepair;
	if (H(FMassStateRepairTag::StaticStruct()))               Bits |= UnitTagBits::Repair;
	if (H(FMassStatePatrolIdleTag::StaticStruct()))           Bits |= UnitTagBits::PatrolIdle;
	if (H(FMassStatePatrolRandomTag::StaticStruct()))         Bits |= UnitTagBits::PatrolRandom;
	if (H(FMassStatePatrolTag::StaticStruct()))               Bits |= UnitTagBits::Patrol;
	if (H(FMassStatePauseTag::StaticStruct()))                Bits |= UnitTagBits::Pause;
	if (H(FMassStateEvasionTag::StaticStruct()))              Bits |= UnitTagBits::Evasion;
	// Always replicated control bits
	if (H(FMassStateStopMovementTag::StaticStruct()))         Bits |= UnitTagBits::StopMovement;
	if (H(FMassStateFrozenTag::StaticStruct()))               Bits |= UnitTagBits::Frozen;
	if (H(FMassStateDisableObstacleTag::StaticStruct()))      Bits |= UnitTagBits::DisableObstacle;
	if (H(FMassStateStopXYMovementTag::StaticStruct()))       Bits |= UnitTagBits::StopXYMovement;
	if (H(FMassSoftAvoidanceTag::StaticStruct()))             Bits |= UnitTagBits::SoftAvoidance;
	if (H(FMassRotateToMouseTag::StaticStruct()))             Bits |= UnitTagBits::RotateToMouse;
	if (H(FRunAnimationTag::StaticStruct()))                  Bits |= UnitTagBits::RunAnimation;
	if (H(FMassUnitYawFollowTag::StaticStruct()))             Bits |= UnitTagBits::YawFollow;
	if (H(FMassStateDetectTag::StaticStruct()))               Bits |= UnitTagBits::Detect;
	if (H(FMassStateIdleTag::StaticStruct()))                 Bits |= UnitTagBits::Idle;
	if (H(FMassStateContinuousAttackTag::StaticStruct()))     Bits |= UnitTagBits::ContinuousAttack;
	return Bits;
}

// ReplicatedDesiredSpeed is the server's authoritative move speed for this entity (0 when the move
// slot is absent). It is only consulted by the zero-state-tag backstop at the end of this function.
// Defaulted so the signature stays source-compatible.
inline void ApplyReplicatedTagBits(FMassEntityManager& EntityManager, FMassEntityHandle Entity, uint32 Bits, float ReplicatedDesiredSpeed = 0.f)
{
	// If client-side prediction is active, skip syncing certain tags (start with Idle)
	bool bPredicting = false;
	float CommandPredictTime = -1000.f;
	if (const FMassClientPredictionFragment* Pred = EntityManager.GetFragmentDataPtr<FMassClientPredictionFragment>(Entity))
	{
		bPredicting = Pred->bHasData;
		CommandPredictTime = Pred->CommandPredictTime;
	}

	// Fresh player MOVE command vs. stale replicated worker bits.
	// When the player right-clicks a busy worker, the client predicts Run locally (worker tags
	// removed, Run added) but the bubble keeps replicating the OLD worker state for ~0.5s (2Hz)
	// until the server processes the order. Without this guard the worker-tag SetTags below would
	// re-add the stale job tag AND the WorkerMask block would strip the predicted Run every apply,
	// so the worker snaps back to its job and the move appears ignored (needs repeating).
	//
	// Suppress that re-stamp only while ALL of: prediction active (Pred.bHasData), the client already
	// holds the predicted Run tag, AND we are inside a short grace window since the command was issued.
	// Normal worker travel holds a worker tag (not Run) here, so it is unaffected. The time window is a
	// hard backstop so a LATER genuine server worker order (e.g. move-then-mine, which does not go
	// through client move-prediction) is not suppressed indefinitely if bHasData never converges.
	bool bSuppressWorkerStomp = false;
	if (bPredicting && DoesEntityHaveTag(EntityManager, Entity, FMassStateRunTag::StaticStruct()))
	{
		constexpr float CommandPredictGraceWindow = 0.6f; // ~ one 2Hz replication interval + headroom
		const UWorld* PredWorld = EntityManager.GetWorld();
		const float Now = PredWorld ? PredWorld->GetTimeSeconds() : 0.f;
		bSuppressWorkerStomp = (CommandPredictTime >= 0.f) && ((Now - CommandPredictTime) < CommandPredictGraceWindow);
	}

	// Defer commands to safely modify tags on the client
	auto SetTag = [&EntityManager, &Entity, &Bits](uint32 Mask, auto TagStructType)
	{
		using T = decltype(TagStructType);
		const bool bShouldHave = (Bits & Mask) != 0;
		const bool bHasNow = DoesEntityHaveTag(EntityManager, Entity, T::StaticStruct());
		if (bShouldHave && !bHasNow) { EntityManager.Defer().AddTag<T>(Entity); }
		if (!bShouldHave && bHasNow) { EntityManager.Defer().RemoveTag<T>(Entity); }
	};

	auto SetTagPredictive = [&EntityManager, &Entity, &Bits, bPredicting](uint32 Mask, auto TagStructType)
	{
		using T = decltype(TagStructType);
		const bool bShouldHave = (Bits & Mask) != 0;
		const bool bHasNow = DoesEntityHaveTag(EntityManager, Entity, T::StaticStruct());
		if (bShouldHave && !bHasNow) { EntityManager.Defer().AddTag<T>(Entity); }
		if (!bShouldHave && bHasNow && !bPredicting) { EntityManager.Defer().RemoveTag<T>(Entity); }
	};

	// Always replicate/control these tags regardless of death state
	SetTag(UnitTagBits::StopMovement,        FMassStateStopMovementTag());
	SetTag(UnitTagBits::Frozen,              FMassStateFrozenTag());
	SetTag(UnitTagBits::DisableObstacle,     FMassStateDisableObstacleTag());
	SetTag(UnitTagBits::StopXYMovement,      FMassStateStopXYMovementTag());
	SetTag(UnitTagBits::SoftAvoidance,       FMassSoftAvoidanceTag());
	SetTag(UnitTagBits::RotateToMouse,       FMassRotateToMouseTag());
	
	const bool bShouldHaveContinuousAttack = (Bits & UnitTagBits::ContinuousAttack) != 0;
	const bool bClientHasContinuousAttack = DoesEntityHaveTag(EntityManager, Entity, FMassStateContinuousAttackTag::StaticStruct());
	if (bShouldHaveContinuousAttack && !bClientHasContinuousAttack)
	{
		if (FMassAIStateFragment* StateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity))
		{
			StateFrag->StateTimerClient = 0.f;
		}
	}
	SetTag(UnitTagBits::ContinuousAttack,    FMassStateContinuousAttackTag());
	// NOTE on a revert of 14.09.2026:
	//
	// There was briefly a block here that, along with the RunAnimation tag, also created the
	// FRunAnimationFragment - on the assumption that the client only got the tag. That was wrong: the fragment is
	// already created and removed about thirty lines further down in the SAME function. So the
	// block was a duplicate and healed nothing, it only produced double Defer commands.
	// Do not add it again.
	SetTag(UnitTagBits::RunAnimation,        FRunAnimationTag());
	SetTag(UnitTagBits::YawFollow,           FMassUnitYawFollowTag());
	SetTag(UnitTagBits::Detect,              FMassStateDetectTag());
	{
		const bool bShouldHave = (Bits & UnitTagBits::RotateToMouse) != 0;
		const bool bHasFrag = DoesEntityHaveFragment<FMassRotateToMouseFragment>(EntityManager, Entity);
		if (bShouldHave && !bHasFrag) 
		{ 
			EntityManager.Defer().AddFragment<FMassRotateToMouseFragment>(Entity); 
		}
		else if (!bShouldHave && bHasFrag) 
		{ 
			EntityManager.Defer().RemoveFragment<FMassRotateToMouseFragment>(Entity); 
		}
	}
	{
		const bool bShouldHave = (Bits & UnitTagBits::RunAnimation) != 0;
		const bool bHasFrag = DoesEntityHaveFragment<FRunAnimationFragment>(EntityManager, Entity);
		if (bShouldHave && !bHasFrag) 
		{ 
			EntityManager.Defer().AddFragment<FRunAnimationFragment>(Entity); 
		}
		else if (!bShouldHave && bHasFrag) 
		{ 
			EntityManager.Defer().RemoveFragment<FRunAnimationFragment>(Entity); 
		}
	}

	// If the client already has Dead tag AND Health <= 0 on client, skip replication of other state tags
	const bool bClientHasDead = DoesEntityHaveTag(EntityManager, Entity, FMassStateDeadTag::StaticStruct());
	bool bHealthNonPositive = false;
	if (const FMassCombatStatsFragment* CS = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(Entity))
	{
		bHealthNonPositive = (CS->Health <= 0.f);
	}
	if (!(bClientHasDead && bHealthNonPositive))
	{
		// Special handling for Dead tag to reset timer on first arrival on client
		const bool bShouldHaveDead = (Bits & UnitTagBits::Dead) != 0;
		if (bShouldHaveDead && !bClientHasDead)
		{
			if (FMassAIStateFragment* StateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity))
			{
				StateFrag->StateTimer = 0.f;
			}
		}

		SetTag(UnitTagBits::Dead,                FMassStateDeadTag());
		SetTag(UnitTagBits::Rooted,              FMassStateRootedTag());
		SetTag(UnitTagBits::Casting,             FMassStateCastingTag());
		SetTag(UnitTagBits::Charging,            FMassStateChargingTag());
		SetTag(UnitTagBits::IsAttacked,          FMassStateIsAttackedTag());
		// Worker job tags + the conflicting-tag strip are suppressed while the player's freshly
		// predicted Run must win over stale replicated worker bits (see bSuppressWorkerStomp above).
		if (!bSuppressWorkerStomp)
		{
			SetTag(UnitTagBits::Build,               FMassStateBuildTag());
			SetTag(UnitTagBits::ResourceExtraction,  FMassStateResourceExtractionTag());
			SetTag(UnitTagBits::GoToResource,        FMassStateGoToResourceExtractionTag());
			SetTag(UnitTagBits::GoToBuild,           FMassStateGoToBuildTag());
			SetTag(UnitTagBits::GoToBase,            FMassStateGoToBaseTag());
			// Repair flow
			SetTag(UnitTagBits::GoToRepair,         FMassStateGoToRepairTag());
			SetTag(UnitTagBits::Repair,             FMassStateRepairTag());

			// Remove conflicting tags if any worker tag is synced
			const uint32 WorkerMask = UnitTagBits::Build | UnitTagBits::ResourceExtraction |
									 UnitTagBits::GoToResource | UnitTagBits::GoToBuild |
									 UnitTagBits::GoToBase | UnitTagBits::GoToRepair |
									 UnitTagBits::Repair | UnitTagBits::Casting;

			if ((Bits & WorkerMask) != 0)
			{
				EntityManager.Defer().RemoveTag<FMassStateIdleTag>(Entity);
				EntityManager.Defer().RemoveTag<FMassStatePauseTag>(Entity);
				EntityManager.Defer().RemoveTag<FMassStateAttackTag>(Entity);
				EntityManager.Defer().RemoveTag<FMassStateRunTag>(Entity);
				EntityManager.Defer().RemoveTag<FMassStateChaseTag>(Entity);
			}
		}
		SetTag(UnitTagBits::PatrolIdle,          FMassStatePatrolIdleTag());
		SetTag(UnitTagBits::PatrolRandom,        FMassStatePatrolRandomTag());
		SetTag(UnitTagBits::Patrol,              FMassStatePatrolTag());
		SetTag(UnitTagBits::Evasion,             FMassStateEvasionTag());

		// ---- Zero-state-tag backstop (client) --------------------------------------------
		// Chase/Run/Attack (and plain Pause) have NO bit in UnitTagBits (bit budget exhausted;
		// bits 28-31 are Slot_*). So when the server enters one of those, every SetTag above only
		// REMOVES the prior state tag and none adds a replacement -> the client entity ends up with
		// ZERO FMassState* tags -> invisible to every state processor + frozen animation (this is the
		// reported freeze). Decide purely from Bits (order-independent, cannot be defeated by a
		// not-yet-flushed removal): if the server reports NONE of the bit-backed state tags, the unit
		// is in an un-replicated locomotion/combat state -> guarantee a neutral, pipeline-visible Idle.
		// A replicated FRunAnimationTag still wins in ComputeState, preserving the real moving anim.
		// NOTE: UnitTagBits::Pause is deliberately NOT in this mask: it carries a bit but has no SetTag
		// above (no FMassStatePauseTag is applied by replication), so treat Pause like Chase/Attack and
		// let the unit read Idle instead of churning Idle on/off every frame.
		static constexpr uint32 ReplicatedStateMask =
			UnitTagBits::Dead | UnitTagBits::Rooted | UnitTagBits::Casting | UnitTagBits::Charging |
			UnitTagBits::IsAttacked | UnitTagBits::Idle | UnitTagBits::ContinuousAttack |
			UnitTagBits::Build | UnitTagBits::ResourceExtraction | UnitTagBits::GoToResource |
			UnitTagBits::GoToBuild | UnitTagBits::GoToBase | UnitTagBits::GoToRepair | UnitTagBits::Repair |
			UnitTagBits::PatrolIdle | UnitTagBits::PatrolRandom | UnitTagBits::Patrol |
			UnitTagBits::Evasion;

		if ((Bits & ReplicatedStateMask) == 0)
		{
			// Respect a client-injected, bit-less state (move-order Run at CustomControllerBase.cpp,
			// local Chase/Attack), a locally entered Pause, and any Idle we already parked; else add a
			// neutral state so the entity re-enters the state-processor pipeline instead of being frozen.
			// Pause MUST be listed: Idle+Pause matches NEITHER UIdleStateProcessor (excludes Pause) NOR
			// UPauseStateProcessor (excludes Idle), and UZeroStateTagRecoveryProcessor excludes both ->
			// permanent freeze. Every other Pause producer strips Idle first, so this was the only source.
			const bool bAlreadyStable =
				DoesEntityHaveTag(EntityManager, Entity, FMassStateRunTag::StaticStruct())   ||
				DoesEntityHaveTag(EntityManager, Entity, FMassStateChaseTag::StaticStruct())  ||
				DoesEntityHaveTag(EntityManager, Entity, FMassStateAttackTag::StaticStruct()) ||
				DoesEntityHaveTag(EntityManager, Entity, FMassStatePauseTag::StaticStruct())  ||
				DoesEntityHaveTag(EntityManager, Entity, FMassStateIdleTag::StaticStruct());
			// Idle -> Run as soon as the server drives.
			//
			// Run has no bit. If the unit was already in Idle on the client, it counted as
			// "stable" above and stayed Idle while the server let it run - it then glided across the map in the
			// Idle pose (measured 04.11.2026, listen server + client: EdgeDancer
			// on the server Run at 230 uu/s, on the client Idle throughout). Affects every
			// unit the server sends off without a prediction of the client: AI, units of other
			// players, return from Idle. The same decision as below for the tag-less
			// unit - by the REPLICATED speed, not the local velocity.
			constexpr float ServerDrivesThreshold = 10.f;
			if (!bPredicting
				&& ReplicatedDesiredSpeed > ServerDrivesThreshold
				&& DoesEntityHaveTag(EntityManager, Entity, FMassStateIdleTag::StaticStruct())
				&& !DoesEntityHaveTag(EntityManager, Entity, FMassStateRunTag::StaticStruct())
				&& !DoesEntityHaveTag(EntityManager, Entity, FMassStateChaseTag::StaticStruct())
				&& !DoesEntityHaveTag(EntityManager, Entity, FMassStateAttackTag::StaticStruct())
				&& !DoesEntityHaveTag(EntityManager, Entity, FMassStatePauseTag::StaticStruct()))
			{
				EntityManager.Defer().RemoveTag<FMassStateIdleTag>(Entity);
				EntityManager.Defer().AddTag<FMassStateRunTag>(Entity);
			}
			else if (!bAlreadyStable && !bPredicting)
			{
				// Idle is the wrong guess while the server is moving: it makes bIsStationaryAttack true
				// in UClientReplicationProcessor (Velocity *= 0.05f, Force/Steering zeroed, Kp pinned),
				// which pins velocity at 0 so the state sticks. Decide from the AUTHORITATIVE replicated
				// speed - NOT from Slot_TargetIsMove (bit 28 marks slot occupancy, and is set on standing
				// units too) and NOT from local velocity (the damping above has already zeroed it).
				constexpr float ServerMovingSpeedThreshold = 10.f;
				if (ReplicatedDesiredSpeed > ServerMovingSpeedThreshold)
				{
					EntityManager.Defer().AddTag<FMassStateRunTag>(Entity);
				}
				else
				{
					EntityManager.Defer().AddTag<FMassStateIdleTag>(Entity);
				}
			}
		}
		else if (!bPredicting)
		{
			// Server reports a real bit-backed state -> drive Idle from its own bit, clearing any Idle
			// we parked during an un-replicated window (prevents Idle sticking / accumulation).
			SetTag(UnitTagBits::Idle, FMassStateIdleTag());
		}

		// The server stopped, but the client still runs: Run has no replication bit, so nothing above ever removes
		// it. A replicated Run (the "Idle -> Run once the server moves" rule) stayed beside the server's Idle, and
		// ComputeState ranks Run first - measured 21.11.2026 on a listen server + client: the server's Vectors went
		// Idle 0.05 s after stopping, the client's ran on the spot for another 4 s. A predicted Run stayed until the
		// client's own arrival check passed against the clicked point, not where the server stopped. Once the
		// command is no longer fresh, the server's Idle with zero speed ends the client's Run.
		if ((Bits & UnitTagBits::Idle) && ReplicatedDesiredSpeed <= 10.f
			&& DoesEntityHaveTag(EntityManager, Entity, FMassStateRunTag::StaticStruct()))
		{
			const UWorld* IdleWorld = EntityManager.GetWorld();
			const float IdleNow = IdleWorld ? IdleWorld->GetTimeSeconds() : 0.f;
			constexpr float FreshCommandWindow = 1.5f; // a little over RTS.ClientFreshCommandWindow: the order must have reached the server
			const bool bCommandFresh = CommandPredictTime >= 0.f && (IdleNow - CommandPredictTime) < FreshCommandWindow;
			if (!bCommandFresh)
			{
				EntityManager.Defer().RemoveTag<FMassStateRunTag>(Entity);
				EntityManager.Defer().AddTag<FMassStateIdleTag>(Entity);
				EntityManager.Defer().PushCommand<FMassDeferredSetCommand>([Entity](FMassEntityManager& Manager)
				{
					if (!Manager.IsEntityValid(Entity))
					{
						return;
					}
					const FTransformFragment* Xf = Manager.GetFragmentDataPtr<FTransformFragment>(Entity);
					if (FMassClientPredictionFragment* PredFrag = Manager.GetFragmentDataPtr<FMassClientPredictionFragment>(Entity))
					{
						PredFrag->bHasData = false;
						if (Xf)
						{
							PredFrag->Location = Xf->GetTransform().GetLocation();
						}
					}
					// The client's Idle sends a unit back to StoredLocation once it stands further away - and that
					// was still the spot from BEFORE the move, so it predicted Run straight back every frame while
					// the server held the unit: the running on the spot (measured: pred=1, run=1 for 4 s).
					if (FMassAIStateFragment* AIState = Manager.GetFragmentDataPtr<FMassAIStateFragment>(Entity); AIState && Xf)
					{
						AIState->StoredLocation = Xf->GetTransform().GetLocation();
					}
				});
			}
		}

		// Latency kick for Pause state: only set the timer when the server reports Pause and the client is already locally in Pause
		const bool bServerPause = (Bits & UnitTagBits::Pause) != 0;
		const bool bClientPause = DoesEntityHaveTag(EntityManager, Entity, FMassStatePauseTag::StaticStruct());
		const bool bKickApplied = DoesEntityHaveTag(EntityManager, Entity, FMassStatePauseKickAppliedTag::StaticStruct());

		if (bServerPause && bClientPause && !bKickApplied)
		{
			if (FMassAIStateFragment* StateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity))
			{
				StateFrag->StateTimerClient = 0.1f; // Latency compensation
				EntityManager.Defer().AddTag<FMassStatePauseKickAppliedTag>(Entity);
			}
		}

		// Reset logic: when the client goes into Attack, free the kick status for the next cycle
		if (DoesEntityHaveTag(EntityManager, Entity, FMassStateAttackTag::StaticStruct()))
		{
			if (bKickApplied)
			{
				EntityManager.Defer().RemoveTag<FMassStatePauseKickAppliedTag>(Entity);
			}
		}

		if (!bPredicting)
		{
			// Skip syncing Idle tag while predicting so local fast-start isn't overridden
		}
	}
}


inline void VerifyChunkTags(const FMassEntityManager& EntityManager, const FMassExecutionContext& Context,
	const FChunkTagLookup& Lookup, std::initializer_list<const UScriptStruct*> TagTypes)
{
	static int32 Deviations = 0;
	static int32 CheckedChunks = 0;
	static int32 CheckedEntities = 0;
	static double LastReport = 0.0;

	const int32 ItemAmount = Context.GetNumEntities();
	++CheckedChunks;

	for (int32 i = 0; i < ItemAmount; ++i)
	{
		const FMassEntityHandle Entity = Context.GetEntity(i);
		++CheckedEntities;
		for (const UScriptStruct* TagType : TagTypes)
		{
			if (DoesEntityHaveTag(EntityManager, Entity, TagType) != Lookup.Has(TagType))
			{
				++Deviations;
				UE_LOG(LogRTSMass, Error,
					TEXT("[ChunkTagVerify] ABWEICHUNG: Tag %s, Entitaet %d von %d"),
					*GetNameSafe(TagType), i, ItemAmount);
			}
		}
	}

	// How many DIFFERENT tag combinations occurred at all?
	//
	// WHAT FOR: a check without informative value is worse than none. If in the measured case all
	// units do the same, every chunk is trivially uniform and "0 Deviations" proves nothing.
	// This number says whether the run put the assumption to the test at all: only when
	// several different combinations show up did the units really have
	// different tags - and the chunk answer was still correct for every single one.
	static TSet<uint32> SeenCombinations;
	uint32 Mask = 0;
	uint32 Bit = 1;
	for (const UScriptStruct* TagType : TagTypes)
	{
		if (Lookup.Has(TagType)) { Mask |= Bit; }
		Bit <<= 1;
	}
	SeenCombinations.Add(Mask);

	const double Now = FPlatformTime::Seconds();
	if (Now - LastReport > 5.0)
	{
		LastReport = Now;
		CheckedChunks = 0; CheckedEntities = 0;
	}
}
