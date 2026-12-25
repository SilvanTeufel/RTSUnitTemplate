// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

// Part 1/10 of UnitMassTag.h (split 22.12.2026, content unchanged): Mass state/helper tags and the small tag-companion fragments.
// Include "Mass/UnitMassTag.h" to get everything; the parts include each other in their original order.

#include <initializer_list>
#include "Core/RTSLog.h"
#include "MassExecutionContext.h"
#include "CoreMinimal.h"
#include "MassEntityTypes.h"
#include "MassCommonFragments.h"
#include "MassEntityManager.h"
#include "MassMovementFragments.h"
#include "MassNavigationFragments.h"
#include "MassNavigationTypes.h"
#include "NavigationSystem.h"
#include "MassCommandBuffer.h"
#include "Core/UnitData.h"
#include "Core/WorkerData.h"
#include "Mass/ExternalSubsystemTraits.h"
#include "MassVisibilityInterface.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "NiagaraComponent.h"
#include "Actors/Projectile.h"

class UNiagaraComponent;
#include "UnitTags.generated.h"

USTRUCT()
struct FUnitMassTag : public FMassTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FEffectAreaTag : public FMassTag
{
	GENERATED_BODY()
};

// Position + movement are handled by built-in fragments like FMassMovementFragment, so no need to add here.
// --- Core states ---
USTRUCT() struct FMassStateContinuousAttackTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateIdleTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateChaseTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateAttackTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStatePauseTag : public FMassTag { GENERATED_BODY() }; // For pause after attack
USTRUCT() struct FMassStatePauseKickAppliedTag : public FMassTag { GENERATED_BODY() }; // NEW: local on the client only
USTRUCT() struct FMassStateDeadTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateRunTag : public FMassTag { GENERATED_BODY() }; // Generic movement tag (for Run/Patrol)
// LUX-ANPASSUNG (17.08.2026): unit is currently being controlled directly (WASD, CameraUnitMouseFollow=false).
// Measured on the client: with direct control the movement target moves along with the unit, so the
// path was constantly considered outdated - every ~40 ms a new pathfind started, and the movement processor sets
// the steering velocity to ZERO while a search is running ("Steer=0 Pfadsuche=1" in the log).
// That was the reported sluggishness when starting to walk. If a unit carries this tag, it is steered directly.
USTRUCT() struct FMassDirectControlTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateDetectTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateStopMovementTag : public FMassTag { GENERATED_BODY() };
// Animation gate: mirrors StopMovement, but skipped for actors that opt in via AUnitBase::CanAnimate.
// UUnitAnimationProcessor excludes THIS tag (not StopMovement), so a stationary building (StopMovement)
// with CanAnimate=true animates while movement/avoidance stay locked. Toggled in UnitActorToFragmentSyncProcessor.
USTRUCT() struct FMassStateStopAnimationTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateStopSeparationTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateNeedsInitialKickTag : public FMassTag { GENERATED_BODY() };

USTRUCT() struct FMassStateFrozenTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateDisableObstacleTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateDisableNavManipulationTag : public FMassTag { GENERATED_BODY() };
// New tag to freeze only horizontal (X/Y) movement while allowing Z updates (e.g., landing)
USTRUCT() struct FMassStateStopXYMovementTag : public FMassTag { GENERATED_BODY() };

// --- Worker states ---
USTRUCT() struct FMassStateGoToBaseTag : public FMassTag { GENERATED_BODY() }; // For pause after attack
USTRUCT() struct FMassStateGoToBuildTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateGoToResourceExtractionTag : public FMassTag { GENERATED_BODY() }; // Generic movement tag (for Run/Patrol)
USTRUCT() struct FMassStateBuildTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateResourceExtractionTag : public FMassTag { GENERATED_BODY() };
// Repair-specific worker states
USTRUCT() struct FMassStateGoToRepairTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateRepairTag : public FMassTag { GENERATED_BODY() };


// --- Patrol states ---
USTRUCT() struct FMassStatePatrolTag : public FMassTag { GENERATED_BODY() }; // Directly to the WP
USTRUCT() struct FMassStatePatrolRandomTag : public FMassTag { GENERATED_BODY() }; // Randomly around the WP
USTRUCT() struct FMassStatePatrolIdleTag : public FMassTag { GENERATED_BODY() }; // Idle during random patrol

// This unit should not stand around. Set on binding from
// AUnitBase::bPreventIdling, which in turn comes from FUnitSpawnParameter::bPreventIdling
// - so switchable per spawn row, off by default. UPreventIdlingProcessor
// runs exclusively on this tag; without the tag the behavior does not exist.
USTRUCT() struct FMassPreventIdlingTag : public FMassTag { GENERATED_BODY() };

// --- Other states ---
USTRUCT() struct FMassStateEvasionTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateRootedTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateCastingTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStateIsAttackedTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassUseSkeletalMovementTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassTransportTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassTransportProcessorActiveTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassSoftAvoidanceTag : public FMassTag { GENERATED_BODY() };

// --- Helper tags ---
USTRUCT() struct FMassHasTargetTag : public FMassTag { GENERATED_BODY() }; // When bHasValidTarget is true
USTRUCT() struct FMassReachedDestinationTag : public FMassTag { GENERATED_BODY() }; // Set by Movement
//USTRUCT() struct FNeedsActorBindingInitTag : public FMassTag { GENERATED_BODY() }; // For PostInitProcessor
USTRUCT() struct FMassStateChargingTag : public FMassTag { GENERATED_BODY() }; 

USTRUCT() struct FMassStopGameplayEffectTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassStopUnitDetectionTag : public FMassTag { GENERATED_BODY() };
USTRUCT() struct FMassDisableAvoidanceTag : public FMassTag { GENERATED_BODY() };

USTRUCT() struct FMassIsEffectAreaTag : public FMassTag { GENERATED_BODY() };

// Tag to enable the custom chase rotation processor
USTRUCT()
struct FMassHoverTag : public FMassTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FMassUnitYawFollowTag : public FMassTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FMassRotateToMouseTag : public FMassTag
{
	GENERATED_BODY()
};

// ================================================================================================
// LUX-ANPASSUNG (16.08.2026) - make "aiming means standing still" detachable.
// FMassRotateToMouseTag is used in 21 places as a movement block
// (EMassFragmentPresence::None). This made shooting while walking impossible:
// while aiming the unit was excluded from movement AND actor transform sync.
//
// This tag separates the two. It is set everywhere FMassRotateToMouseTag
// is set - EXCEPT on the directly controlled CameraUnit with a weapon that
// reports bCanFireWhileMoving. The three movement/sync processors now block on
// this tag instead of FMassRotateToMouseTag; for all other units nothing
// changes, because they carry both tags.
// The remaining 15 exclusions (state machine) are deliberately left untouched.
// ================================================================================================
USTRUCT()
struct FMassStopWhileAimingTag : public FMassTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FMassRotateToMouseFragment : public FMassFragment
{
	GENERATED_BODY()
};

USTRUCT()
struct FRunAnimationTag : public FMassTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FRunAnimationFragment : public FMassFragment
{
	GENERATED_BODY()
    
	UPROPERTY()
	float Duration = 1.0f;

	UPROPERTY()
	TEnumAsByte<UnitData::EState> AnimationState = UnitData::Attack;
};

// Fragment to store the smoothing parameters
USTRUCT()
struct FMassUnitYawFollowFragment : public FMassFragment
{
	GENERATED_BODY()

	float Duration = 0.25f;
	float EaseExp = 1.0f;
	float OffsetDegrees = 0.0f;
};
