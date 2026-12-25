#pragma once

// Umbrella header (22.12.2026): the Mass tags, fragments and helpers of the plugin, split into these parts:
//   UnitTags.h             Mass state/helper tags and the small tag-companion fragments
//   UnitStateFragments.h   client prediction, charge, transport, gameplay effect, worker and unit-state fragments
//   UnitSignalPayloads.h   signal payload structs
//   UnitAIFragments.h      AI state, alliance, sight, visibility, target, combat stats, agent characteristics, hover, patrol, path fragments
//   UnitMovementHelpers.h  inline movement helpers (move target, stop, worker stop prediction, patrol targets)
//   UnitTagQuery.h         chunk tag lookup and fragment access helpers
//   ProjectileFragments.h  projectile tags and fragments
//   EffectAreaFragments.h  effect area tags/fragments, fragment traits, IsFullyValidTarget
//   UnitTagReplication.h   replicated tag bits (wire format) and chunk tag verification
//   UnitPushWeight.h       push weight helpers
// The parts include each other in their original order, so including the last one pulls in all of them.

#include "Mass/UnitPushWeight.h"
