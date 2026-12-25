// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"

class UWorld;

/**
 * Which teams are driven by the AI, per world (21.12.2026).
 *
 * The AI plays through the player's own controller class (ACameraControllerBase as AIPlayerControllerClass),
 * so a class check cannot tell an AI team from a human one. AI-only behaviour (focus-fire micro in
 * UDetectionProcessor) asks this registry instead. A team is marked by the AI decision task
 * (UBTT_ChooseAction_RuleBased) - the only place that runs exclusively for AI agents - and never if a human
 * PlayerController (one with a UPlayer: local player or net connection) owns that team.
 *
 * Reads are thread-safe: Mass processors may query it off the game thread.
 */
struct RTSUNITTEMPLATE_API FRTSAITeamRegistry
{
	/** Marks TeamId (0..63) as AI-driven in World. Ignored for a team a human controls. */
	static void MarkTeamAsAI(const UWorld* World, int32 TeamId);

	/** Bit i set = team i is AI-driven in World. 0 if nothing is registered. */
	static uint64 GetAITeamMask(const UWorld* World);
};
