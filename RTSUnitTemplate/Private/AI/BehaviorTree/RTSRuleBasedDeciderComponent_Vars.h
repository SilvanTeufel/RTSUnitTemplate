// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

// Console variables and small helpers of URTSRuleBasedDeciderComponent, shared by its split .cpp files (22.12.2026).
// The variables are DEFINED once in RTSRuleBasedDeciderComponent.cpp (with their console registration); this header
// only declares them. Private header: include it after the headers the including .cpp already pulls in.

namespace RTSRuleDeciderVars
{
	extern int32 GRTSWanderPath;            // rts.ai.wander
	extern int32 GRLRecordWander;           // rts.rl.record.wander
	extern int32 GRTSRulesDeterministic;    // rts.ai.rules.deterministic
	extern int32 GRLNetDefence;             // rts.rl.net.defence
	extern int32 GRLCommands;               // rts.rl.commands
	extern float GRLDecisionsPerGameSecond; // rts.ai.decision.hz

	inline bool IsDeterministicRuleSelection()
	{
		return GRTSRulesDeterministic != 0;
	}

	/** Command action index of the single "attack" command (recorded instead of the group/left-click key pairs). */
	constexpr int32 CommandAttackActionIndex = 54;

	/** Fighters further than this from every own building are pulled back by the defend command. */
	constexpr float DefendCommandRecallDistance = 3000.f;
}

using namespace RTSRuleDeciderVars;
