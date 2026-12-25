// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AMassUnitBase: Mass entity tags, detection, focus target, health sync to the entity (split from MassUnitBase.cpp, 22.12.2026 - no logic change).

#include "Characters/Unit/MassUnitBase.h"
#include "Core/RTSLog.h"
#include "Characters/Unit/GASUnit.h"
#include "GAS/GameplayAbilityBase.h"
#include "NavigationSystem.h"
#include "MassSignalSubsystem.h"
#include "Characters/Unit/UnitBase.h"
#include "Characters/Unit/BuildingBase.h"
#include "GAS/AttributeSetBase.h"
#include "Hud/HUDBase.h"
#include "Mass/Signals/MySignals.h"
#include "Net/UnrealNetwork.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/WidgetComponent.h"
#include "Components/CapsuleComponent.h"
#include "Mass/States/ChaseStateProcessor.h"
#include "MassCommonFragments.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "Mass/UnitMassTag.h"
#include "MassNavigationFragments.h"
#include "TimerManager.h"
#include "Components/StaticMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/StaticMeshActor.h"
#include "System/UnitVisualManager.h"
#include "Mass/MassUnitVisualFragments.h"
#include "MassEntitySubsystem.h"
#include "MassEntityManager.h"
#include "MassCommandBuffer.h"
#include "Animations/UnitAnimationProcessor.h"
#include "Engine/DataTable.h"


bool AMassUnitBase::AddStopMovementTagToEntity()
{
	FMassEntityManager* EntityManager;
	FMassEntityHandle EntityHandle;

	if (!GetMassEntityData(EntityManager, EntityHandle))
	{
		// Error already logged in GetMassEntityData
		return false;
	}

	// Check if entity is still valid
	if (!EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}
	
	if (FMassAgentCharacteristicsFragment* CharFrag = EntityManager->GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(EntityHandle))
	{
		CharFrag->bTransformDirty = true;
	}
	EntityManager->Defer().AddTag<FMassStateStopMovementTag>(EntityHandle);
	
 return true;
}

bool AMassUnitBase::AddStopSeparationTagToEntity()
{
	FMassEntityManager* EntityManager;
	FMassEntityHandle EntityHandle;

	if (!GetMassEntityData(EntityManager, EntityHandle))
	{
		// Error already logged in GetMassEntityData
		return false;
	}

	// Check if entity is still valid
	if (!EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}
	
	EntityManager->Defer().AddTag<FMassStateStopSeparationTag>(EntityHandle);
	
	return true;
}

bool AMassUnitBase::RemoveStopSeparationTagFromEntity()
{
	FMassEntityManager* EntityManager;
	FMassEntityHandle EntityHandle;

	if (!GetMassEntityData(EntityManager, EntityHandle))
	{
		return false;
	}

	if (!EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}

	EntityManager->Defer().RemoveTag<FMassStateStopSeparationTag>(EntityHandle);

	return true;
}

bool AMassUnitBase::SetSeparationEnabled(bool bEnable)
{
	if (bEnable)
	{
		return RemoveStopSeparationTagFromEntity();
	}
	else
	{
		return AddStopSeparationTagToEntity();
	}
}

bool AMassUnitBase::ApplyStopXYMovementTag(bool bApply)
{
	FMassEntityManager* EntityManager;
	FMassEntityHandle EntityHandle;

	if (!GetMassEntityData(EntityManager, EntityHandle) || !EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}

	auto& Defer = EntityManager->Defer();
	if (bApply)
	{
		Defer.AddTag<FMassStateStopXYMovementTag>(EntityHandle);
	}
	else
	{
		Defer.RemoveTag<FMassStateStopXYMovementTag>(EntityHandle);
	}
	return true;
}


bool AMassUnitBase::EnableDynamicObstacle(bool Enable)
{
	FMassEntityManager* EntityManager;
	FMassEntityHandle EntityHandle;

	if (!GetMassEntityData(EntityManager, EntityHandle))
	{
		// Error already logged in GetMassEntityData
		return false;
	}

	// Check if entity is still valid
	if (!EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}

	if (!Enable)
	{
		EntityManager->Defer().AddTag<FMassStateDisableObstacleTag>(EntityHandle);
		EntityManager->Defer().RemoveTag<FMassInNavigationObstacleGridTag>(EntityHandle);
	}
	else
	{
		EntityManager->Defer().RemoveTag<FMassStateDisableObstacleTag>(EntityHandle);
		EntityManager->Defer().AddTag<FMassInNavigationObstacleGridTag>(EntityHandle);
	}
	
	return true;
}

bool AMassUnitBase::SetUnitAvoidanceEnabled(bool bEnable)
{
	FMassEntityManager* EntityManager;
	FMassEntityHandle EntityHandle;

	if (!GetMassEntityData(EntityManager, EntityHandle) || !EntityManager->IsEntityValid(EntityHandle))
		return false;

	auto& Defer = EntityManager->Defer();

	if (bEnable)
	{
		Defer.RemoveTag<FMassDisableAvoidanceTag>(EntityHandle);
	}
	else
	{
		Defer.AddTag<FMassDisableAvoidanceTag>(EntityHandle);
	}

	return true;
}

bool AMassUnitBase::SetNavManipulationEnabled(bool bEnable)
{
	FMassEntityManager* EntityManager;
	FMassEntityHandle EntityHandle;

	if (!GetMassEntityData(EntityManager, EntityHandle) || !EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}

	auto& Defer = EntityManager->Defer();

	if (bEnable)
	{
		// Enable nav manipulation: remove the disabling tag if present
		Defer.RemoveTag<FMassStateDisableNavManipulationTag>(EntityHandle);
	}
	else
	{
		// Disable nav manipulation: add the disabling tag
		Defer.AddTag<FMassStateDisableNavManipulationTag>(EntityHandle);
	}

	return true;
}

bool AMassUnitBase::RemoveStopGameplayEffectTagToEntity()
{
	FMassEntityManager* EntityManager;
	FMassEntityHandle EntityHandle;

	if (!GetMassEntityData(EntityManager, EntityHandle))
	{
		// Error already logged in GetMassEntityData
		return false;
	}

	// Check if entity is still valid
	if (!EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}

	
	EntityManager->Defer().RemoveTag<FMassStopGameplayEffectTag>(EntityHandle);
	// Add the tag

	return true;
}


bool AMassUnitBase::AddStopGameplayEffectTagToEntity()
{
	FMassEntityManager* EntityManager;
	FMassEntityHandle EntityHandle;

	if (!GetMassEntityData(EntityManager, EntityHandle))
	{
		// Error already logged in GetMassEntityData
		return false;
	}

	// Check if entity is still valid
	if (!EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}


	EntityManager->Defer().AddTag<FMassStopGameplayEffectTag>(EntityHandle);
	
	return true;
}



bool AMassUnitBase::SwitchEntityTagByState(TEnumAsByte<UnitData::EState> UState, TEnumAsByte<UnitData::EState> UStatePlaceholder)
{
	// [Fracht] Second bottleneck, same reasoning as in AAbilityUnit::SetUnitState. Without this
	// lock the entity would get the run tag while the actor state stays blocked - a
	// half state change, which is worse than none. Dead stays allowed.
	if (IsOrderLocked() && UState != UnitData::Dead)
	{
		return false;
	}

	FMassEntityManager* EntityManager;
	FMassEntityHandle EntityHandle;

	if (!GetMassEntityData(EntityManager, EntityHandle))
	{
		// Error already logged in GetMassEntityData
	
		return false;
	}

	if (!EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}

	// Remove all state tags
	if (UState != UnitData::Idle) EntityManager->Defer().RemoveTag<FMassStateIdleTag>(EntityHandle);
	if (UState != UnitData::Chase) EntityManager->Defer().RemoveTag<FMassStateChaseTag>(EntityHandle);
	if (UState != UnitData::Attack) EntityManager->Defer().RemoveTag<FMassStateAttackTag>(EntityHandle);
	if (UState != UnitData::Pause) EntityManager->Defer().RemoveTag<FMassStatePauseTag>(EntityHandle);
	//if (UState != UnitData::Dead) EntityManager->Defer().RemoveTag<FMassStateDeadTag>(EntityHandle);
	if (UState != UnitData::Run) EntityManager->Defer().RemoveTag<FMassStateRunTag>(EntityHandle);
	if (UState != UnitData::PatrolRandom) EntityManager->Defer().RemoveTag<FMassStatePatrolRandomTag>(EntityHandle);
	if (UState != UnitData::PatrolIdle) EntityManager->Defer().RemoveTag<FMassStatePatrolIdleTag>(EntityHandle);
	if (UState != UnitData::Casting) EntityManager->Defer().RemoveTag<FMassStateCastingTag>(EntityHandle);
	if (UState != UnitData::IsAttacked) EntityManager->Defer().RemoveTag<FMassStateIsAttackedTag>(EntityHandle);
	if (UState != UnitData::GoToBase) EntityManager->Defer().RemoveTag<FMassStateGoToBaseTag>(EntityHandle);
	if (UState != UnitData::GoToBuild) EntityManager->Defer().RemoveTag<FMassStateGoToBuildTag>(EntityHandle);
	if (UState != UnitData::Build) EntityManager->Defer().RemoveTag<FMassStateBuildTag>(EntityHandle);
	if (UState != UnitData::GoToResourceExtraction) EntityManager->Defer().RemoveTag<FMassStateGoToResourceExtractionTag>(EntityHandle);
	if (UState != UnitData::ResourceExtraction) EntityManager->Defer().RemoveTag<FMassStateResourceExtractionTag>(EntityHandle);
	// Repair-specific
	if (UState != UnitData::GoToRepair) EntityManager->Defer().RemoveTag<FMassStateGoToRepairTag>(EntityHandle);
	if (UState != UnitData::Repair) EntityManager->Defer().RemoveTag<FMassStateRepairTag>(EntityHandle);

	// Reset state timers
	FMassAIStateFragment* StateFrag = EntityManager->GetFragmentDataPtr<FMassAIStateFragment>(EntityHandle);
	// The fragment is optional on the entity; a unit mid-teardown has none. Everything below
	// only touches it, so guard once instead of dereferencing blind.
	if (StateFrag)
	{
	StateFrag->StateTimer = 0.f;
	StateFrag->SwitchingState = false;
	UnitControlTimer = 0.f;

	// Set PlaceholderSignal using UnitStatePlaceholder
	switch (UStatePlaceholder)
	{
	case UnitData::Idle: StateFrag->PlaceholderSignal = UnitSignals::Idle; break;
	// UnitData::Patrol is the ACTOR-side name for "resume patrolling" - there is no plain
	// Patrol Mass processor, only PatrolRandom / PatrolIdle. ChaseStateProcessor and
	// RTSUnitUtils::ResolvePlaceholderAfterCombat both map the PatrolRandom signal onto
	// UnitData::Patrol, and AAbilityUnit defaults UnitStatePlaceholder to Patrol, so this is
	// the single most common value arriving here. Without the case it fell through to
	// default: and spammed a warning on every state switch of every combat unit.
	case UnitData::Patrol: StateFrag->PlaceholderSignal = UnitSignals::PatrolRandom; break;
	//case UnitData::Chase: StateFrag->PlaceholderSignal = UnitSignals::Chase; break;
	// ^ deliberately disabled in e764251a ("Reworked Detection", 2025-06-15): Chase is not a
	//   state a unit should fall back INTO after combat. Leave it commented.
	case UnitData::Attack: StateFrag->PlaceholderSignal = UnitSignals::Attack; break;
	case UnitData::Pause: StateFrag->PlaceholderSignal = UnitSignals::Pause; break;
	case UnitData::Dead: StateFrag->PlaceholderSignal = UnitSignals::Dead; break;
	case UnitData::Run: StateFrag->PlaceholderSignal = UnitSignals::Run; break;
	case UnitData::PatrolRandom: StateFrag->PlaceholderSignal = UnitSignals::PatrolRandom; break;
	case UnitData::PatrolIdle: StateFrag->PlaceholderSignal = UnitSignals::PatrolIdle; break;
	case UnitData::Casting: StateFrag->PlaceholderSignal = UnitSignals::Casting; break;
	case UnitData::IsAttacked: StateFrag->PlaceholderSignal = UnitSignals::IsAttacked; break;
	case UnitData::GoToBase: StateFrag->PlaceholderSignal = UnitSignals::GoToBase; break;
	case UnitData::GoToBuild: StateFrag->PlaceholderSignal = UnitSignals::GoToBuild; break;
	case UnitData::Build: StateFrag->PlaceholderSignal = UnitSignals::Build; break;
	case UnitData::GoToResourceExtraction: StateFrag->PlaceholderSignal = UnitSignals::GoToResourceExtraction; break;
	case UnitData::ResourceExtraction: StateFrag->PlaceholderSignal = UnitSignals::ResourceExtraction; break;
	case UnitData::GoToRepair: StateFrag->PlaceholderSignal = UnitSignals::GoToRepair; break;
	case UnitData::Repair: StateFrag->PlaceholderSignal = UnitSignals::Repair; break;
	default:
		// Verbose, not Warning: reaching this is not an error, it just means the placeholder is a
		// state with no Mass signal (Evasion, Jump, Aim, Custom*, None, ...). PlaceholderSignal
		// simply keeps its previous value, which is the intended fallback. Logging the actual enum
		// value makes it diagnosable instead of guesswork - the old message named neither the value
		// nor a reason and fired several times per second per unit during combat.
		break;
	}
	}
	
	
	// The EntityManager is now handled within the switch
	SetUnitState(UState);
	auto& Defer = EntityManager->Defer();

	switch (UState)
	{
	    case UnitData::Idle:
		    {
			    Defer.AddTag<FMassStateIdleTag>(EntityHandle);
					if (StateFrag->CanAttack && StateFrag->IsInitialized)
					{
						Defer.AddTag<FMassStateDetectTag>(EntityHandle);
					}
		    }
	        break;
	
	    case UnitData::Chase:
			    Defer.AddTag<FMassStateChaseTag>(EntityHandle);
				if (StateFrag->CanAttack && StateFrag->IsInitialized)
				{
					Defer.AddTag<FMassStateDetectTag>(EntityHandle);
				}
	        break;
	
	    case UnitData::Attack:
	        Defer.AddTag<FMassStateAttackTag>(EntityHandle);
			if (StateFrag->CanAttack && StateFrag->IsInitialized)
			{
				Defer.AddTag<FMassStateDetectTag>(EntityHandle);
			}
	        break;
	
	    case UnitData::Pause:
	        Defer.AddTag<FMassStatePauseTag>(EntityHandle);
			if (StateFrag->CanAttack && StateFrag->IsInitialized)
			{
				Defer.AddTag<FMassStateDetectTag>(EntityHandle);
			}
	        break;
	
	    case UnitData::Dead:
	        Defer.AddTag<FMassStateDeadTag>(EntityHandle);
	        break;
	
	    case UnitData::Run:
	        Defer.AddTag<FMassStateRunTag>(EntityHandle);
	        break;
	
	    case UnitData::PatrolRandom:
		    {
			    Defer.AddTag<FMassStatePatrolRandomTag>(EntityHandle);
					if (StateFrag->CanAttack && StateFrag->IsInitialized)
					{
						Defer.AddTag<FMassStateDetectTag>(EntityHandle);
					}
		    }
	        break;
	
	    case UnitData::PatrolIdle:
		    {
			    Defer.AddTag<FMassStatePatrolIdleTag>(EntityHandle);
					if (StateFrag->CanAttack && StateFrag->IsInitialized)Defer.AddTag<FMassStateDetectTag>(EntityHandle);
		    }
	        break;
	
	    case UnitData::Casting:
	        Defer.AddTag<FMassStateCastingTag>(EntityHandle);
	        // Aiming ends when the cast starts: the unit stays facing the last
	        // direction taken. Can be disabled per ability via bStopRotateToMouseWhileCasting.
	        //
	        // This is also why the cast bar stayed invisible before:
	        // UnitClientTagSyncProcessor checks FMassRotateToMouseTag BEFORE the casting tag and therefore
	        // permanently derived Aim, which overwrote the casting state on the actor every tick.
	        {
	            const AGASUnit* GasSelf = Cast<AGASUnit>(this);
	            const UGameplayAbilityBase* RunningAbility = GasSelf ? GasSelf->ActivatedAbilityInstance : nullptr;
	            if (!RunningAbility || RunningAbility->bStopRotateToMouseWhileCasting)
	            {
	                Defer.RemoveTag<FMassRotateToMouseTag>(EntityHandle);
	            }
	        }
	        break;
	
	    case UnitData::IsAttacked:
	        Defer.AddTag<FMassStateIsAttackedTag>(EntityHandle);
	        break;
	
	    case UnitData::GoToBase:
	        Defer.AddTag<FMassStateGoToBaseTag>(EntityHandle);
	        break;
	
	    case UnitData::GoToBuild:
	        Defer.AddTag<FMassStateGoToBuildTag>(EntityHandle);
	        break;
	
	    case UnitData::Build:
	        Defer.AddTag<FMassStateBuildTag>(EntityHandle);
	        break;
	
	    case UnitData::GoToResourceExtraction:
	        Defer.AddTag<FMassStateGoToResourceExtractionTag>(EntityHandle);
	        break;
	
	    case UnitData::ResourceExtraction:
	        Defer.AddTag<FMassStateResourceExtractionTag>(EntityHandle);
	        break;
	
	    case UnitData::GoToRepair:
	        Defer.AddTag<FMassStateGoToRepairTag>(EntityHandle);
	        break;
	
	    case UnitData::Repair:
	        Defer.AddTag<FMassStateRepairTag>(EntityHandle);
	        break;
	
	    default:
	        // Unhandled UnitState -> add a safe Idle instead of returning with every state tag removed.
	        // The remove-all block above already deferred-removed all state tags; returning here (as it
	        // used to) would leave the entity with ZERO state tags -> invisible to all state processors
	        // and frozen animation. Fall back to Idle so it stays in the pipeline.
	        Defer.AddTag<FMassStateIdleTag>(EntityHandle);
	        if (StateFrag->CanAttack && StateFrag->IsInitialized)
	        {
	            Defer.AddTag<FMassStateDetectTag>(EntityHandle);
	        }
	        SetUnitState(UnitData::Idle); // correct the actor state we set to the bad UState above
	        break;
	}
		

	if (UMassSignalSubsystem* SignalSubsystem = GetWorld()->GetSubsystem<UMassSignalSubsystem>())
	{

		SignalSubsystem->SignalEntity(UnitSignals::SyncUnitBase, EntityHandle);
	}

	return true;
}


bool AMassUnitBase::UpdateEntityStateOnUnload(const FVector& UnloadLocation)
{
			FMassEntityManager* EntityManager;
			FMassEntityHandle EntityHandle;
			
			if (!GetMassEntityData(EntityManager, EntityHandle))
			{
				// Error already logged in GetMassEntityData
			
				return false;
			}

			if (!EntityManager->IsEntityValid(EntityHandle))
			{
				return false;
			}
	
				// Pull the unload point onto the navmesh (19.08.).
				//
				// This spot sets StoredLocation AND MoveTarget.Center directly - bypassing the funnel
				// UpdateMoveTarget and the command path. Exactly that explains the measurement: the
				// rejected path goals had exactly "home == goal" (both get the same
				// value here), occurred server-side, and both caller callstacks stayed empty.
				//
				// The unload point is computed around the transporter; if it stands close to the edge,
				// the point lies outside the NavMeshBoundsVolume - then every path request
				// to it fails and is repeated until the end of the match while the unloaded unit
				// stands still with full desired speed.
				FVector TargetPoint = UnloadLocation;
				if (UWorld* WorldPtr = GetWorld())
				{
					if (UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(WorldPtr))
					{
						FNavLocation ProjectedPoint;
						if (NavSys->ProjectPointToNavigation(UnloadLocation, ProjectedPoint, FVector(500.f, 500.f, 1000.f)))
						{
							TargetPoint = ProjectedPoint.Location;
						}
						else
						{
							UE_LOG(LogRTSUnit, Warning,
								TEXT("[Ausladepunkt] (%.0f, %.0f, %.0f) liegt nicht auf dem Navigationsnetz - unveraendert uebernommen"),
								UnloadLocation.X, UnloadLocation.Y, UnloadLocation.Z);
						}
					}
				}

				// Update the AI's stored location
				if (FMassAIStateFragment* AiStatePtr = EntityManager->GetFragmentDataPtr<FMassAIStateFragment>(EntityHandle))
				{
					AiStatePtr->StoredLocation = TargetPoint;
				}
				else
				{
				}

				// Update the movement target
				if (FMassMoveTargetFragment* MoveTargetFrag = EntityManager->GetFragmentDataPtr<FMassMoveTargetFragment>(EntityHandle))
				{
					MoveTargetFrag->Center = TargetPoint;
				}
                
				// Allow the entity to move again by removing the stop tag
				EntityManager->Defer().RemoveTag<FMassStateStopMovementTag>(EntityHandle);
			
	return true;
	
}



bool AMassUnitBase::ResetTarget()
{
	FMassEntityManager* EntityManager;
	FMassEntityHandle EntityHandle;
			
	if (!GetMassEntityData(EntityManager, EntityHandle))
	{
		// Error already logged in GetMassEntityData
			
		return false;
	}

	if (!EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}
	if (FMassAITargetFragment* TargetFrag = EntityManager->GetFragmentDataPtr<FMassAITargetFragment>(EntityHandle))
	{
		TargetFrag->TargetEntity.Reset();
		TargetFrag->bHasValidTarget = false;
		return true;
	}

	return false;
}

bool AMassUnitBase::EditUnitDetection(bool HasDetection)
{

	FMassEntityManager* EntityManager;
	FMassEntityHandle EntityHandle;
	
	if (!GetMassEntityData(EntityManager, EntityHandle))
	{
		// Error already logged in GetMassEntityData
	
		return false;
	}

	if (!EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}

	if (HasDetection)
		EntityManager->Defer().AddTag<FMassStateDetectTag>(EntityHandle);
	else
		EntityManager->Defer().RemoveTag<FMassStateDetectTag>(EntityHandle);
	
	return true;
}

bool AMassUnitBase::EditUnitDetectable(bool IsDetectable)
{

	FMassEntityManager* EntityManager;
	FMassEntityHandle EntityHandle;
	
	if (!GetMassEntityData(EntityManager, EntityHandle))
	{
		// Error already logged in GetMassEntityData
	
		return false;
	}

	if (!EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}

	if (!IsDetectable)
		EntityManager->Defer().AddTag<FMassStopUnitDetectionTag>(EntityHandle);
	else
		EntityManager->Defer().RemoveTag<FMassStopUnitDetectionTag>(EntityHandle);
	
	return true;
}

bool AMassUnitBase::IsUnitDetectable()
{
	
	FMassEntityManager* EntityManager;
	FMassEntityHandle EntityHandle;
	
	if (!GetMassEntityData(EntityManager, EntityHandle))
	{
		// Error already logged in GetMassEntityData
	
		return false;
	}

	if (!EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}
	
	
	return !DoesEntityHaveTag(*EntityManager, EntityHandle, FMassStopUnitDetectionTag::StaticStruct());
}


bool AMassUnitBase::FocusEntityTarget(AUnitBase* TargetUnit)
{
	
	if (!TargetUnit || !TargetUnit->MassActorBindingComponent)
	{
		return false;
	}
	
	FMassEntityManager* EntityManager;
	FMassEntityHandle EntityHandle;
	
	if (!GetMassEntityData(EntityManager, EntityHandle))
	{
		// Error already logged in GetMassEntityData
	
		return false;
	}

	if (!EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}

	FMassEntityHandle TargetEntity = TargetUnit->MassActorBindingComponent->GetEntityHandle();
	
	if (!EntityManager->IsEntityValid(TargetEntity))
	{
		return false;
	}
	// Reset state timers
	FMassAITargetFragment* TargetFrag = EntityManager->GetFragmentDataPtr<FMassAITargetFragment>(EntityHandle);
	
	if (!TargetFrag) return false;
	
	TargetFrag->TargetEntity      = TargetEntity;
	TargetFrag->LastKnownLocation = TargetUnit->GetMassActorLocation();
	TargetFrag->IsFocusedOnTarget = true;
	TargetFrag->bHasValidTarget   = true;

	return true;
}


bool AMassUnitBase::RemoveFocusEntityTarget()
{

	FMassEntityManager* EntityManager;
	FMassEntityHandle EntityHandle;
	
	if (!GetMassEntityData(EntityManager, EntityHandle))
	{
		// Error already logged in GetMassEntityData
	
		return false;
	}

	if (!EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}
	
	FMassAITargetFragment* TargetFrag = EntityManager->GetFragmentDataPtr<FMassAITargetFragment>(EntityHandle);
	
	if (!TargetFrag) return false;
	
	TargetFrag->IsFocusedOnTarget = false;
	TargetFrag->TargetEntity.Reset();
	TargetFrag->FriendlyTargetEntity.Reset();
	TargetFrag->bHasValidTarget = false;

	// Invariant: FollowUnit is the single source of truth for follow (replicated; mirrored into the fragment
	// by SyncAITarget every frame). Clear it here too — otherwise SyncAITarget would resurrect the just-cleared
	// FriendlyTargetEntity on the client from the still-set FollowUnit.
	if (AUnitBase* AsUnit = Cast<AUnitBase>(this)) AsUnit->FollowUnit = nullptr;

	return true;
}

bool AMassUnitBase::RemoveFriendlyFocusEntityTarget()
{

	FMassEntityManager* EntityManager;
	FMassEntityHandle EntityHandle;
	
	if (!GetMassEntityData(EntityManager, EntityHandle))
	{
		// Error already logged in GetMassEntityData
	
		return false;
	}

	if (!EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}
	
	FMassAITargetFragment* TargetFrag = EntityManager->GetFragmentDataPtr<FMassAITargetFragment>(EntityHandle);
	
	if (!TargetFrag) return false;
	
	TargetFrag->FriendlyTargetEntity.Reset();
	//TargetFrag->bHasValidTarget = false;

	// Invariant: also clear FollowUnit (source of truth) so SyncAITarget doesn't restore the follow on the client.
	if (AUnitBase* AsUnit = Cast<AUnitBase>(this)) AsUnit->FollowUnit = nullptr;

	return true;
}


bool AMassUnitBase::UpdateEntityHealth(float NewHealth, float CurrentShield)
{
	FMassEntityManager* EntityManager;
	FMassEntityHandle EntityHandle;
	
	if (!GetMassEntityData(EntityManager, EntityHandle))
	{
		return false;
	}

	if (!EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}
	
	FMassCombatStatsFragment* CombatStats = EntityManager->GetFragmentDataPtr<FMassCombatStatsFragment>(EntityHandle);
	FMassVisibilityFragment* Vis = EntityManager->GetFragmentDataPtr<FMassVisibilityFragment>(EntityHandle);
	
	if (!CombatStats) return false;
	
	if (Attributes)
	{
		const float ActualShield = CurrentShield;
		
		// If we have a visibility fragment, handle logic-driven popups here (signal-driven)
		if (Vis)
		{
			// Only trigger if not the very first sync
			if (Vis->LastHealth >= 0.f)
			{
				// Significant changes trigger the healthbar popup timer
				// Use same logic as previous processor: negative delta > 1.0 or positive delta > HealThreshold
				const bool bIsClient = (GetWorld()->GetNetMode() == NM_Client);
				const float HealThreshold = 10.0f; 

				const bool bDamageTrigger = (NewHealth < Vis->LastHealth - 1.0f) || (ActualShield < Vis->LastShield - 1.0f);
				const bool bHealTrigger = (NewHealth > Vis->LastHealth + HealThreshold) || (ActualShield > Vis->LastShield + HealThreshold);

				if (bDamageTrigger || bHealTrigger)
				{
					// Do NOT stamp during an investment: this timestamp drives
					// bRecentlyDamaged in UMassUnitVisibilityProcessor, which shows the bar
					// for the full display duration. Without this exception the marking in
					// OnAttributeChanged would only have covered half the way - the processor is the
					// second, independent place that turns the bar on.
					if (!IsInvestmentActive())
					{
						Vis->LastHealthChangeTime = GetWorld()->GetTimeSeconds();
					}
				}

				// Always update LastHealth/LastShield to track current state correctly.
				// The previous 'restrictive' update logic caused values to get stuck, leading to 
				// continuous damage triggers during regeneration.
				Vis->LastHealth = NewHealth;
				Vis->LastShield = ActualShield;
			}
			else // First initialization
			{
				Vis->LastHealth = NewHealth;
				Vis->LastShield = ActualShield;
			}
		}

		//CombatStats->Health = NewHealth;
		//CombatStats->Shield = ActualShield;
	}

	if (CombatStats->Health <= 0.f)
	{
		SwitchEntityTag(FMassStateDeadTag::StaticStruct());
	}

	return true;
}


bool AMassUnitBase::UpdateLevelUpTimestamp()
{
	FMassEntityManager* EntityManager;
	FMassEntityHandle EntityHandle;

	if (!GetMassEntityData(EntityManager, EntityHandle))
	{
		return false;
	}

	if (!EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}

	FMassVisibilityFragment* Vis = EntityManager->GetFragmentDataPtr<FMassVisibilityFragment>(EntityHandle);

	if (!Vis) return false;

	if (UWorld* World = GetWorld())
	{
		Vis->LastLevelUpTime = World->GetTimeSeconds();
	}

	return true;
}


bool AMassUnitBase::SwitchEntityTag(UScriptStruct* TagToAdd)
{
	FMassEntityManager* EntityManager;
	FMassEntityHandle EntityHandle;

	if (!GetMassEntityData(EntityManager, EntityHandle))
	{
		// Error already logged in GetMassEntityData
		return false;
	}

	// Check if entity is still valid
	if (!EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}

	// [False-death fix] Entry guard: never switch a genuinely ALIVE unit (GAS initialized -> MaxHealth>0,
	// Health>0) to the Dead tag. The Dead tag is added directly in the Dead branch below and is the Mass
	// counterpart of the SetUnitState(Dead) guard; gating it HERE (before any other state tags are stripped)
	// avoids leaving the unit tagless. This catches the client re-applying a stale/transient StoredUnitState
	// as well as any replicated-state artifact. Real deaths reach here with Health already 0 and still pass;
	// EffectAreas (MaxHealth==0) are not gated.
	if (TagToAdd == FMassStateDeadTag::StaticStruct() && Attributes &&
		Attributes->GetHealth() > 0.f && Attributes->GetMaxHealth() > 0.f)
	{
		return false;
	}


	// Remove the tag
	if (TagToAdd != FMassStateIdleTag::StaticStruct()) EntityManager->Defer().RemoveTag<FMassStateIdleTag>(EntityHandle);
	if (TagToAdd != FMassStateChaseTag::StaticStruct()) EntityManager->Defer().RemoveTag<FMassStateChaseTag>(EntityHandle);

	if (TagToAdd != FMassStateAttackTag::StaticStruct()) EntityManager->Defer().RemoveTag<FMassStateAttackTag>(EntityHandle);
	if (TagToAdd != FMassStatePauseTag::StaticStruct()) EntityManager->Defer().RemoveTag<FMassStatePauseTag>(EntityHandle);
	//if (TagToAdd != FMassStateDeadTag::StaticStruct()) EntityManager->Defer().RemoveTag<FMassStateDeadTag>(EntityHandle);
	if (TagToAdd != FMassStateRunTag::StaticStruct()) EntityManager->Defer().RemoveTag<FMassStateRunTag>(EntityHandle);
	if (TagToAdd != FMassStatePatrolRandomTag::StaticStruct()) EntityManager->Defer().RemoveTag<FMassStatePatrolRandomTag>(EntityHandle);
	if (TagToAdd != FMassStatePatrolIdleTag::StaticStruct()) EntityManager->Defer().RemoveTag<FMassStatePatrolIdleTag>(EntityHandle);
	if (TagToAdd != FMassStateCastingTag::StaticStruct()) EntityManager->Defer().RemoveTag<FMassStateCastingTag>(EntityHandle);
	if (TagToAdd != FMassStateIsAttackedTag::StaticStruct()) EntityManager->Defer().RemoveTag<FMassStateIsAttackedTag>(EntityHandle);
	if (TagToAdd != FMassStateGoToBaseTag::StaticStruct()) EntityManager->Defer().RemoveTag<FMassStateGoToBaseTag>(EntityHandle);
	if (TagToAdd != FMassStateGoToBuildTag::StaticStruct()) EntityManager->Defer().RemoveTag<FMassStateGoToBuildTag>(EntityHandle);
	if (TagToAdd != FMassStateBuildTag::StaticStruct()) EntityManager->Defer().RemoveTag<FMassStateBuildTag>(EntityHandle);

	if (TagToAdd != FMassStateGoToResourceExtractionTag::StaticStruct()) EntityManager->Defer().RemoveTag<FMassStateGoToResourceExtractionTag>(EntityHandle);
	if (TagToAdd != FMassStateResourceExtractionTag::StaticStruct()) EntityManager->Defer().RemoveTag<FMassStateResourceExtractionTag>(EntityHandle);


	FMassAIStateFragment* StateFrag = EntityManager->GetFragmentDataPtr<FMassAIStateFragment>(EntityHandle);

	StateFrag->StateTimer = 0.f;
	UnitControlTimer = 0.f;

	if (GetUnitState() == UnitData::Idle)
		StateFrag->PlaceholderSignal = UnitSignals::Idle;
	else if (GetUnitState() == UnitData::Run)
		StateFrag->PlaceholderSignal = UnitSignals::Run;
	else if (GetUnitState() == UnitData::PatrolRandom)
		StateFrag->PlaceholderSignal = UnitSignals::PatrolRandom;
	else if (GetUnitState() == UnitData::PatrolIdle)
		StateFrag->PlaceholderSignal = UnitSignals::PatrolIdle;
	else if (GetUnitState() == UnitData::GoToResourceExtraction)
		StateFrag->PlaceholderSignal = UnitSignals::GoToResourceExtraction;
	
		
	if      (TagToAdd == FMassStateIdleTag::StaticStruct())
	{
	    SetUnitState(UnitData::Idle);
	    EntityManager->Defer().AddTag<FMassStateIdleTag>(EntityHandle);
	}
	else if (TagToAdd == FMassStateChaseTag::StaticStruct())
	{
	    SetUnitState(UnitData::Chase);
	    EntityManager->Defer().AddTag<FMassStateChaseTag>(EntityHandle);
	}
	else if (TagToAdd == FMassStateAttackTag::StaticStruct())
	{
	    SetUnitState(UnitData::Attack);
	    EntityManager->Defer().AddTag<FMassStateAttackTag>(EntityHandle);
	}
	else if (TagToAdd == FMassStatePauseTag::StaticStruct())
	{
	    SetUnitState(UnitData::Pause);
	    EntityManager->Defer().AddTag<FMassStatePauseTag>(EntityHandle);
	}
	else if (TagToAdd == FMassStateDeadTag::StaticStruct())
	{
	    SetUnitState(UnitData::Dead);
	    EntityManager->Defer().AddTag<FMassStateDeadTag>(EntityHandle);
	}
	else if (TagToAdd == FMassStateRunTag::StaticStruct())
	{
	    SetUnitState(UnitData::Run);
	    EntityManager->Defer().AddTag<FMassStateRunTag>(EntityHandle);
	}
	else if (TagToAdd == FMassStatePatrolRandomTag::StaticStruct())
	{
	    SetUnitState(UnitData::PatrolRandom);
	    EntityManager->Defer().AddTag<FMassStatePatrolRandomTag>(EntityHandle);
	}
	else if (TagToAdd == FMassStatePatrolIdleTag::StaticStruct())
	{
	    SetUnitState(UnitData::PatrolIdle);
	    EntityManager->Defer().AddTag<FMassStatePatrolIdleTag>(EntityHandle);
	}
	else if (TagToAdd == FMassStateCastingTag::StaticStruct())
	{
	    SetUnitState(UnitData::Casting);
	    EntityManager->Defer().AddTag<FMassStateCastingTag>(EntityHandle);

	    // Aiming ends when the cast starts - see bStopRotateToMouseWhileCasting.
	    //
	    // THIS path is the one the Blueprints use ("Switch TO Casting"). The check was
	    // at first only in SwitchEntityTagByState and therefore had no effect: in the test run the
	    // diagnostic there never fired once while the unit stayed in Aim throughout.
	    {
	        const AGASUnit* GasSelf = Cast<AGASUnit>(this);
	        const UGameplayAbilityBase* RunningAbility = GasSelf ? GasSelf->ActivatedAbilityInstance : nullptr;
	        if (!RunningAbility || RunningAbility->bStopRotateToMouseWhileCasting)
	        {
	            EntityManager->Defer().RemoveTag<FMassRotateToMouseTag>(EntityHandle);
	        }
	    }
	}
	else if (TagToAdd == FMassStateIsAttackedTag::StaticStruct())
	{
	    SetUnitState(UnitData::IsAttacked);
	    EntityManager->Defer().AddTag<FMassStateIsAttackedTag>(EntityHandle);
	}
	else if (TagToAdd == FMassStateGoToBaseTag::StaticStruct())
	{
	    SetUnitState(UnitData::GoToBase);
	    EntityManager->Defer().AddTag<FMassStateGoToBaseTag>(EntityHandle);
	}
	else if (TagToAdd == FMassStateGoToBuildTag::StaticStruct())
	{
	    SetUnitState(UnitData::GoToBuild);
	    EntityManager->Defer().AddTag<FMassStateGoToBuildTag>(EntityHandle);
	}
	else if (TagToAdd == FMassStateBuildTag::StaticStruct())
	{
	    SetUnitState(UnitData::Build);
	    EntityManager->Defer().AddTag<FMassStateBuildTag>(EntityHandle);
	}
	else if (TagToAdd == FMassStateGoToResourceExtractionTag::StaticStruct())
	{
	    SetUnitState(UnitData::GoToResourceExtraction);
	    EntityManager->Defer().AddTag<FMassStateGoToResourceExtractionTag>(EntityHandle);
	}
	else if (TagToAdd == FMassStateResourceExtractionTag::StaticStruct())
	{
	    SetUnitState(UnitData::ResourceExtraction);
	    EntityManager->Defer().AddTag<FMassStateResourceExtractionTag>(EntityHandle);
	}
	else
	{
	    // TagToAdd was not one of the handled state tags (e.g. GoToRepair/Repair/Evasion/Rooted/
	    // Charging/ContinuousAttack/Patrol). The block above already stripped the common state tags, so
	    // add a safe Idle fallback instead of leaving the entity tagless (invisible to all state
	    // processors + frozen animation).
	    SetUnitState(UnitData::Idle);
	    EntityManager->Defer().AddTag<FMassStateIdleTag>(EntityHandle);
	}

	// The tag changes above go through Defer() and are only applied at the end of the Mass phase.
	// Outside a running phase - and that is exactly where the GAS path comes from - at least
	// one processor run lies in between. UUnitClientTagSyncProcessor derives the actor state from the
	// TAGS, still sees the old tag in this window and sets the unit just switched to Casting
	// back to Run. The next activation then considers it free, calls
	// SwitchEntityTag again - and that zeroes StateFrag->StateTimer. Result: the cast starts over ten times per
	// second and never reaches its CastTime.
	//
	// Found on 16.08.2026 via three callstacks at the chokepoint AAbilityUnit::SetUnitState
	// (12 hits "Casting -> Run" from ApplyStateToActor) and "Timer=0.10/15.00" across whole runs.
	//
	// Therefore: outside the Mass phase apply the tags IMMEDIATELY. The Defer() calls above
	// stay and thereby become no-ops. Within a phase an immediate
	// structural change would not be allowed - there the previous behavior stays.
	if (!EntityManager->IsProcessing() && EntityManager->IsEntityValid(EntityHandle))
	{
		static const UScriptStruct* StateTags[] = {
			FMassStateIdleTag::StaticStruct(),        FMassStateChaseTag::StaticStruct(),
			FMassStateAttackTag::StaticStruct(),      FMassStatePauseTag::StaticStruct(),
			FMassStateRunTag::StaticStruct(),         FMassStatePatrolRandomTag::StaticStruct(),
			FMassStatePatrolIdleTag::StaticStruct(),  FMassStateCastingTag::StaticStruct(),
			FMassStateIsAttackedTag::StaticStruct(),  FMassStateGoToBaseTag::StaticStruct(),
			FMassStateGoToBuildTag::StaticStruct(),   FMassStateBuildTag::StaticStruct(),
			FMassStateGoToResourceExtractionTag::StaticStruct(),
			FMassStateResourceExtractionTag::StaticStruct(),
		};

		for (const UScriptStruct* Tag : StateTags)
		{
			if (Tag != TagToAdd)
			{
				EntityManager->RemoveTagFromEntity(EntityHandle, Tag);
			}
		}
		if (TagToAdd)
		{
			EntityManager->AddTagToEntity(EntityHandle, TagToAdd);
		}
	}

	if (IsWorker)
	{
		if (UMassSignalSubsystem* SignalSubsystem = GetWorld()->GetSubsystem<UMassSignalSubsystem>())
		{
			SignalSubsystem->SignalEntity(UnitSignals::UpdateWorkerMovement, EntityHandle);
		}
	}
	return true;
}

bool AMassUnitBase::EditHoverTag(bool bApply)
{
	FMassEntityManager* EntityManager = nullptr;
	FMassEntityHandle EntityHandle;

	if (GetMassEntityData(EntityManager, EntityHandle))
	{
		if (bApply)
		{
			// FIX: Use Defer()
			EntityManager->Defer().AddTag<FMassHoverTag>(EntityHandle);
		}
		else
		{
			// FIX: Use Defer()
			EntityManager->Defer().RemoveTag<FMassHoverTag>(EntityHandle);
		}
		return true;
	}
	return false;
}

bool AMassUnitBase::GetMassEntityData(FMassEntityManager*& OutEntityManager, FMassEntityHandle& OutEntityHandle)
{
	OutEntityManager = nullptr;
	OutEntityHandle.Reset();
	
	const UWorld* World = GetWorld();
	if (!World)
	{
		UE_LOG(LogRTSUnit, Error, TEXT("AMassUnitBase (%s): Cannot get Mass Entity Data - World is invalid."), *GetName());
		return false;
	}

	UMassEntitySubsystem* EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>();
	if (!EntitySubsystem)
	{
		UE_LOG(LogRTSUnit, Error, TEXT("AMassUnitBase (%s): Cannot get Mass Entity Data - UMassEntitySubsystem is invalid."), *GetName());
		return false;
	}

	if (!MassActorBindingComponent)
	{
		UE_LOG(LogRTSUnit, Error, TEXT("AMassUnitBase (%s): Cannot get Mass Entity Data - MassActorBindingComponent is missing."), *GetName());
		return false;
	}

	OutEntityHandle = MassActorBindingComponent->GetEntityHandle();
	if (!OutEntityHandle.IsSet())
	{
		// This is expected during early initialization or while Mass is scheduling creation.
		const UWorld* W = GetWorld();
		const float Now = W ? W->GetTimeSeconds() : 0.f;
		const bool bSettingUp = MassActorBindingComponent->bNeedsMassUnitSetup || MassActorBindingComponent->bNeedsMassBuildingSetup;
		if (bSettingUp || Now < 2.2f)
		{
			return false;
		}
		return false;
	}

	OutEntityManager = &EntitySubsystem->GetMutableEntityManager();
	if (!OutEntityManager->IsEntityActive(OutEntityHandle))
	{
		return false;
	}
	return true;
}

bool AMassUnitBase::GetMassEntityData(const FMassEntityManager*& OutEntityManager, FMassEntityHandle& OutEntityHandle) const
{
	OutEntityManager = nullptr;
	OutEntityHandle.Reset();

	const UWorld* World = GetWorld();
	if (!World) return false;

	const UMassEntitySubsystem* EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>();
	if (!EntitySubsystem) return false;

	if (!MassActorBindingComponent) return false;

	OutEntityHandle = MassActorBindingComponent->GetEntityHandle();
	if (!OutEntityHandle.IsSet()) return false;

	OutEntityManager = &EntitySubsystem->GetEntityManager();
	if (!OutEntityManager->IsEntityActive(OutEntityHandle))
	{
		return false;
	}
	return true;
}
