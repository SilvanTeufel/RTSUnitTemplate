// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

/**
 * Log categories of the RTSUnitTemplate plugin (22.12.2026, replaces LogTemp).
 *
 * Every category uses the same default verbosity as LogTemp (Log), so nothing that was visible disappears and
 * nothing hidden shows up - only the prefix of a log line changes ("LogRTSMass: Warning: ..." instead of
 * "LogTemp: Warning: ..."). Event tags inside the message ([NetzDruck], [AttackOrder], ...) are unchanged, so
 * log evaluations that search for those tags keep working.
 *
 * Silence or raise one area at runtime: "log LogRTSMass Warning", "log LogRTSAI Verbose".
 */
RTSUNITTEMPLATE_API DECLARE_LOG_CATEGORY_EXTERN(LogRTS, Log, All);            // core helpers, components, misc
RTSUNITTEMPLATE_API DECLARE_LOG_CATEGORY_EXTERN(LogRTSAI, Log, All);          // rule AI, behaviour tree, RL / inference
RTSUNITTEMPLATE_API DECLARE_LOG_CATEGORY_EXTERN(LogRTSCamera, Log, All);      // camera pawns
RTSUNITTEMPLATE_API DECLARE_LOG_CATEGORY_EXTERN(LogRTSUnit, Log, All);        // unit / building actors, animation
RTSUNITTEMPLATE_API DECLARE_LOG_CATEGORY_EXTERN(LogRTSMass, Log, All);        // Mass processors, fragments, signals, replication
RTSUNITTEMPLATE_API DECLARE_LOG_CATEGORY_EXTERN(LogRTSController, Log, All);  // player controllers, input
RTSUNITTEMPLATE_API DECLARE_LOG_CATEGORY_EXTERN(LogRTSGameMode, Log, All);    // game modes, game states, game instance
RTSUNITTEMPLATE_API DECLARE_LOG_CATEGORY_EXTERN(LogRTSAbility, Log, All);     // GAS abilities, attributes
RTSUNITTEMPLATE_API DECLARE_LOG_CATEGORY_EXTERN(LogRTSActor, Log, All);       // gameplay actors (work areas, projectiles, walls, ...)
RTSUNITTEMPLATE_API DECLARE_LOG_CATEGORY_EXTERN(LogRTSSystem, Log, All);      // world / game-instance subsystems, save games
RTSUNITTEMPLATE_API DECLARE_LOG_CATEGORY_EXTERN(LogRTSUI, Log, All);          // HUD, widgets
