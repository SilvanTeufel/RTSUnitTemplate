// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AMassUnitBase: transform sync, prediction, charge, path waypoints, follow target (split from MassUnitBase.cpp, 22.12.2026 - no logic change).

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


bool AMassUnitBase::SyncTranslation()
{
	FMassEntityManager* EntityManager = nullptr;
	FMassEntityHandle   EntityHandle;

	// Grab our Mass entity data
	if (!GetMassEntityData(EntityManager, EntityHandle))
	{
		// already logged in GetMassEntityData
		return false;
	}

	// Make sure it�s still alive
	if (!EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}

	// Fetch the transform fragment and overwrite its translation
	FTransformFragment* TransformFrag = EntityManager->GetFragmentDataPtr<FTransformFragment>(EntityHandle);
	if (!TransformFrag)
	{
		return false;
	}

	// Sync
	FTransform& Current = TransformFrag->GetMutableTransform();
	Current.SetTranslation(GetActorLocation()); Current.SetRotation(GetActorRotation().Quaternion()); Current.SetScale3D(GetActorScale3D());

	// Mark dirty so PlacementProcessor picks it up
	if (FMassAgentCharacteristicsFragment* CharFrag = EntityManager->GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(EntityHandle))
	{
		CharFrag->PositionedTransform = Current;
		CharFrag->bTransformDirty = true;
	}

	return true;
}


bool AMassUnitBase::SyncRotation()
{
	FMassEntityManager* EntityManager = nullptr;
	FMassEntityHandle   EntityHandle;

	// Grab our Mass entity data
	if (!GetMassEntityData(EntityManager, EntityHandle))
	{
		// already logged in GetMassEntityData
		return false;
	}

	// Make sure it�s still alive
	if (!EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}

	// Fetch the transform fragment and overwrite its rotation
	FTransformFragment* TransformFrag = EntityManager->GetFragmentDataPtr<FTransformFragment>(EntityHandle);
	if (!TransformFrag)
	{
		return false;
	}

	// Sync
	FTransform& Current = TransformFrag->GetMutableTransform();
	Current.SetRotation(GetActorRotation().Quaternion());

	// Mark dirty so PlacementProcessor picks it up
	if (FMassAgentCharacteristicsFragment* CharFrag = EntityManager->GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(EntityHandle))
	{
		CharFrag->PositionedTransform.SetRotation(Current.GetRotation());
		CharFrag->bTransformDirty = true;
	}

	return true;
}


bool AMassUnitBase::SetTranslationLocation(FVector NewLocation)
{
	FMassEntityManager* EntityManager = nullptr;
	FMassEntityHandle   EntityHandle;

	// Grab our Mass entity data
	if (!GetMassEntityData(EntityManager, EntityHandle))
	{
		// already logged in GetMassEntityData
		return false;
	}

	// Make sure it�s still alive
	if (!EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}

	// Fetch the transform fragment and overwrite its translation
	FTransformFragment* TransformFrag = EntityManager->GetFragmentDataPtr<FTransformFragment>(EntityHandle);
	if (!TransformFrag)
	{
		return false;
	}

	// Sync
	FTransform& Current = TransformFrag->GetMutableTransform();
	Current.SetTranslation(NewLocation);

	// Mark dirty so PlacementProcessor picks it up
	if (FMassAgentCharacteristicsFragment* CharFrag = EntityManager->GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(EntityHandle))
	{
		CharFrag->PositionedTransform.SetTranslation(NewLocation);
		CharFrag->bTransformDirty = true;
	}

	// A hard reposition must also move the AI "anchor" (StoredLocation) so the idle/walk-back
	// logic doesn't try to run the unit back to its old spot after a teleport/unload/save-restore.
	// StoredLocation is not replicated, so doing it here (runs on server AND clients) keeps the
	// client-side state processors in sync without a separate RPC.
	if (FMassAIStateFragment* AIStateFrag = EntityManager->GetFragmentDataPtr<FMassAIStateFragment>(EntityHandle))
	{
		AIStateFrag->StoredLocation = NewLocation;
	}

	return true;
}

bool AMassUnitBase::UpdatePredictionFragment(const FVector& NewLocation, float DesiredSpeed, bool bArm)
{
	if (GetNetMode() != NM_Client ) return false;
	
	FMassEntityManager* EntityManager = nullptr;
	FMassEntityHandle   EntityHandle;

	if (!GetMassEntityData(EntityManager, EntityHandle))
	{
		return false;
	}
	if (!EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}

	// Update client prediction fragment
	if (FMassClientPredictionFragment* Pred = EntityManager->GetFragmentDataPtr<FMassClientPredictionFragment>(EntityHandle))
	{
		Pred->Location = NewLocation;
		Pred->PredDesiredSpeed = DesiredSpeed;
		if (bArm)
		{
			Pred->bHasData = true;
			Pred->PredSource = 2; // [PredDiag]
		}
	}

	return true;
}

void AMassUnitBase::Multicast_UpdateISMInstanceTransform_Implementation(int32 InstIndex, const FTransform& NewTransform)
{
	UInstancedStaticMeshComponent* TargetISM = nullptr;
	int32 TargetInstIndex = INDEX_NONE;

	if (const FMassUnitVisualFragment* VisualFrag = GetVisualFragment())
	{
		if (VisualFrag->VisualInstances.IsValidIndex(InstIndex))
		{
			const FMassUnitVisualInstance& Data = VisualFrag->VisualInstances[InstIndex];
			TargetISM = Data.TargetISM.Get();
			TargetInstIndex = Data.InstanceIndex;
		}
	}

	// Prioritize Mass Manager Visuals
	if (TargetISM && TargetInstIndex != INDEX_NONE)
	{
		TargetISM->UpdateInstanceTransform(TargetInstIndex, NewTransform, true, false, false);
		TargetISM->MarkRenderDynamicDataDirty();
	}
	else
	{
		if (this->ISMComponent && this->ISMComponent->IsValidInstance(InstIndex))
		{
			this->ISMComponent->UpdateInstanceTransform(InstIndex, NewTransform, true, false, false);
			this->ISMComponent->MarkRenderDynamicDataDirty();
		}
	}
	
	if (Niagara_A && !Niagara_A->bHiddenInGame)
	{
		// Get the local offset vector (e.g., FVector(-750, 0, 0)) from the start transform
		const FVector LocalOffset = Niagara_A_Start_Transform.GetLocation();

		// Rotate this local offset by the new instance's world rotation
		const FVector WorldOffset = NewTransform.GetRotation().RotateVector(LocalOffset);
    
		// Add the correctly rotated offset to the instance's location
		const FVector FinalWorldLocation = NewTransform.GetLocation() + WorldOffset;

		// Combine the instance's rotation with the component's relative rotation
		const FQuat FinalWorldRotation = NewTransform.GetRotation() * Niagara_A_Start_Transform.GetRotation();
       
		// Create the final transform
		const FTransform FinalWorldTransform(FinalWorldRotation, FinalWorldLocation, NewTransform.GetScale3D());

		// Set the final transform on the Niagara component
		Niagara_A->SetWorldTransform(FinalWorldTransform, false, nullptr, ETeleportType::TeleportPhysics);
	}

	// Manually move Niagara_B to the new location
	if (Niagara_B && !Niagara_B->bHiddenInGame)
	{
		// Get the local offset vector (e.g., FVector(-750, 0, 0)) from the start transform
		const FVector LocalOffset = Niagara_B_Start_Transform.GetLocation();

		// Rotate this local offset by the new instance's world rotation
		const FVector WorldOffset = NewTransform.GetRotation().RotateVector(LocalOffset);
    
		// Add the correctly rotated offset to the instance's location
		const FVector FinalWorldLocation = NewTransform.GetLocation() + WorldOffset;

		// Combine the instance's rotation with the component's relative rotation
		const FQuat FinalWorldRotation = NewTransform.GetRotation() * Niagara_B_Start_Transform.GetRotation();
       
		// Create the final transform
		const FTransform FinalWorldTransform(FinalWorldRotation, FinalWorldLocation, NewTransform.GetScale3D());

		// Set the final transform on the Niagara component
		Niagara_B->SetWorldTransform(FinalWorldTransform, false, nullptr, ETeleportType::TeleportPhysics);
	}

	
}


void AMassUnitBase::StartAcceleratingTowardsDestination(const FVector& NewDestination, float NewAccelerationRate, float NewRequiredDistanceToStart)
{
	// Don't initiate a charge if the unit is dead.
	if (GetUnitState() == UnitData::Dead)
	{
		return;
	}
    
	// Compute the current distance to the destination.
	const FVector CurrentLocation = GetActorLocation();
	const float DistanceToTarget = FVector::Dist(CurrentLocation, NewDestination);
    
	// If already close enough, abort the charge.
	if (DistanceToTarget <= NewRequiredDistanceToStart)
	{
		return;
	}
	
	// NOTE: this function currently has NO caller - neither in C++ nor in any asset
	// (checked on 11.09.2026). It is BlueprintCallable, so it could get one any
	// time, and then you notice: it multiplies the ATTRIBUTE RunSpeed by ten and nothing ever
	// sets it back. The ChargeMonitorProcessor only resets the FRAGMENT, and the
	// sync writes the attribute over it again every tick - the tenfold speed would be
	// permanent until ResetTalents runs.
	//
	// So go via the fragment here, as StartCharge does too: there the initial value
	// lives in FMassChargeTimerFragment::OriginalDesiredSpeed and gets restored.
	// The attribute stays untouched.
	FMassEntityManager* EntityManager = nullptr;
	FMassEntityHandle EntityHandle;
	if (GetMassEntityData(EntityManager, EntityHandle) && EntityManager->IsEntityValid(EntityHandle))
	{
		if (FMassCombatStatsFragment* StatsFrag = EntityManager->GetFragmentDataPtr<FMassCombatStatsFragment>(EntityHandle))
		{
			StatsFrag->RunSpeed = Attributes->GetRunSpeed() * 10.f;
		}
	}
}

void AMassUnitBase::StartCharge(const FVector& NewDestination, float ChargeSpeed, float ChargeDuration)
{
    if (GetUnitState() == UnitData::Dead)
    {
        return;
    }

    FMassEntityManager* EntityManager;
    FMassEntityHandle EntityHandle;

    if (!GetMassEntityData(EntityManager, EntityHandle))
    {
        return;
    }

    if (!EntityManager->IsEntityValid(EntityHandle))
    {
        return;
    }

    // --- 1. Get/Add FMassChargeTimerFragment ---
    FMassChargeTimerFragment* ChargeTimer = EntityManager->GetFragmentDataPtr<FMassChargeTimerFragment>(EntityHandle);
    if (!ChargeTimer)
    {
    	return;
    }
	
    // --- 2. Update FMassMoveTargetFragment ---
    FMassMoveTargetFragment* MoveTargetFrag = EntityManager->GetFragmentDataPtr<FMassMoveTargetFragment>(EntityHandle);
    if (!MoveTargetFrag)
    {
        EntityManager->RemoveFragmentFromEntity(EntityHandle, FMassChargeTimerFragment::StaticStruct()); // Clean up
        return;
    }
	
	UpdateMoveTarget(*MoveTargetFrag, NewDestination, ChargeSpeed, GetWorld());
	
    // --- 3. Set Charge Timer and Tag ---
    ChargeTimer->ChargeEndTime = ChargeDuration;
	ChargeTimer->OriginalDesiredSpeed = Attributes->GetRunSpeed();
	ChargeTimer->bOriginalSpeedSet = true;


	FMassAIStateFragment* StateFrag = EntityManager->GetFragmentDataPtr<FMassAIStateFragment>(EntityHandle);
	if (!StateFrag)
	{
		return;
	}

	FMassCombatStatsFragment* StatsFrag = EntityManager->GetFragmentDataPtr<FMassCombatStatsFragment>(EntityHandle);
	if (!StatsFrag)
	{
		return;
	}

	StateFrag->StateTimer = 0.f;
	StatsFrag->RunSpeed = ChargeSpeed;

    //EntityManager->AddTagToEntity(EntityHandle, FMassStateChargingTag::StaticStruct());
	EntityManager->Defer().AddTag<FMassStateChargingTag>(EntityHandle);
}

bool AMassUnitBase::StopMassMovement()
{
	// Only meaningful on authority/server
	if (GetNetMode() == NM_Client)
	{
		return false;
	}

	FMassEntityManager* EntityManager = nullptr;
	FMassEntityHandle   EntityHandle;
	if (!GetMassEntityData(EntityManager, EntityHandle) || EntityManager == nullptr || !EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}

	if (FMassMoveTargetFragment* MoveTargetFrag = EntityManager->GetFragmentDataPtr<FMassMoveTargetFragment>(EntityHandle))
	{
		StopMovement(*MoveTargetFrag, GetWorld());
		return true;
	}

	return false;
}

bool AMassUnitBase::SetPathWaypoints(const TArray<FVector>& NewPoints, bool bClearExistingFirst, bool bAttackToggled)
{
	if (GetNetMode() == NM_Client)
	{
		return false;
	}

	FMassEntityManager* EntityManager = nullptr;
	FMassEntityHandle   EntityHandle;
	if (!GetMassEntityData(EntityManager, EntityHandle) || EntityManager == nullptr || !EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}

	FMassUnitPathFragment* PathFrag = EntityManager->GetFragmentDataPtr<FMassUnitPathFragment>(EntityHandle);
	if (!PathFrag)
	{
		return false;
	}

	if (bClearExistingFirst)
	{
		PathFrag->Waypoints.Reset();
		PathFrag->CurrentIndex = 0;
	}

	PathFrag->bAttackToggled = bAttackToggled;

	for (const FVector& P : NewPoints)
	{
		if (PathFrag->Waypoints.Num() < 10)
		{
			PathFrag->Waypoints.Add(P);
		}
		else
		{
			break;
		}
	}
	return true;
}

bool AMassUnitBase::ClearPathWaypoints()
{
	if (GetNetMode() == NM_Client)
	{
		return false;
	}

	FMassEntityManager* EntityManager = nullptr;
	FMassEntityHandle   EntityHandle;
	if (!GetMassEntityData(EntityManager, EntityHandle) || EntityManager == nullptr || !EntityManager->IsEntityValid(EntityHandle))
	{
		return false;
	}
	FMassUnitPathFragment* PathFrag = EntityManager->GetFragmentDataPtr<FMassUnitPathFragment>(EntityHandle);
	if (!PathFrag)
	{
		return false;
	}
	PathFrag->Waypoints.Reset();
	PathFrag->CurrentIndex = 0;
	return true;
}



// Static helper to apply/clear follow target for a unit at the Mass level.
void AMassUnitBase::ApplyFollowTargetForUnit(AUnitBase* ThisUnit, AUnitBase* NewFollowTarget)
{
	if (!ThisUnit)
	{
		return;
	}

	// Assign follow on the actor side and reset cached data so follow target recomputes
	ThisUnit->FollowUnit = NewFollowTarget;


	UWorld* World = ThisUnit->GetWorld();
	if (!World)
	{
		return;
	}

	UMassEntitySubsystem* MassSubsystem = World->GetSubsystem<UMassEntitySubsystem>();
	if (!MassSubsystem)
	{
		return;
	}

	FMassEntityManager& EntityManager = MassSubsystem->GetMutableEntityManager();

	// Retrieve Mass entity handle from the binding component
	if (!ThisUnit->MassActorBindingComponent)
	{
		return;
	}
	const FMassEntityHandle MassEntityHandle = ThisUnit->MassActorBindingComponent->GetMassEntityHandle();
	if (!EntityManager.IsEntityValid(MassEntityHandle))
	{
		return;
	}

	// Set/clear the friendly follow target on the Mass AI target fragment
	if (FMassAITargetFragment* AITFrag = EntityManager.GetFragmentDataPtr<FMassAITargetFragment>(MassEntityHandle))
	{
		if (NewFollowTarget && NewFollowTarget->MassActorBindingComponent)
		{
			const FMassEntityHandle TargetHandle = NewFollowTarget->MassActorBindingComponent->GetMassEntityHandle();
			if (EntityManager.IsEntityValid(TargetHandle))
			{
				AITFrag->FriendlyTargetEntity = TargetHandle;
				AITFrag->LastKnownFriendlyLocation = NewFollowTarget->GetMassActorLocation();

				// If target is a building, ensure we follow at a safe distance from its obstacle
				const bool bIsBuilding = Cast<ABuildingBase>(NewFollowTarget) != nullptr;
				if (bIsBuilding)
				{
					float TargetRadius = 300.f;
					bool bBoundsFound = false;
					if (NewFollowTarget->NavObstacleProxy)
					{
						const FBox ProxyBox = NewFollowTarget->NavObstacleProxy->GetComponentsBoundingBox(true);
						if (ProxyBox.IsValid)
						{
							TargetRadius = ProxyBox.GetExtent().Size2D();
							bBoundsFound = true;
						}
					}
					
					if (!bBoundsFound)
					{
						const FBox B = NewFollowTarget->GetComponentsBoundingBox(true);
						if (B.IsValid)
						{
							TargetRadius = B.GetExtent().Size2D();
							bBoundsFound = true;
						}
					}

					if (!bBoundsFound)
					{
						if (const FMassAgentCharacteristicsFragment* TargetChar = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(TargetHandle))
						{
							TargetRadius = TargetChar->CapsuleRadius;
						}
					}
					
					AITFrag->FollowRadius = TargetRadius + 150.f; // Substantial buffer to stay clear of dirty area
				}
				else
				{
					AITFrag->FollowRadius = 200.f; // Default for regular units
				}
				AITFrag->bFollowLeashBroken = false;
			}
			else
			{
				AITFrag->FriendlyTargetEntity.Reset();
				AITFrag->LastKnownFriendlyLocation = FVector::ZeroVector;
			}
		}
		else
		{
			FMassCombatStatsFragment* CombatStatsFrag = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(MassEntityHandle);
			bool bIsAttackingOrPausing = DoesEntityHaveTag(EntityManager, MassEntityHandle, FMassStateAttackTag::StaticStruct()) || DoesEntityHaveTag(EntityManager, MassEntityHandle, FMassStatePauseTag::StaticStruct());
			bool bIsMovingWhileAttacking = CombatStatsFrag && CombatStatsFrag->bCanMoveWhileAttacking && bIsAttackingOrPausing;

			AITFrag->FriendlyTargetEntity.Reset();
			AITFrag->LastKnownFriendlyLocation = FVector::ZeroVector;

			if (!bIsMovingWhileAttacking)
			{
				AITFrag->TargetEntity.Reset();
				AITFrag->IsFocusedOnTarget = false;
				AITFrag->bHasValidTarget = false;
			}
		}
	}

	// Immediately switch to appropriate state so movement starts instantly
	if (UMassSignalSubsystem* Signals = World->GetSubsystem<UMassSignalSubsystem>())
	{
		bool bWantsRepair = false;
		if (ThisUnit->IsWorker && ThisUnit->CanRepair && NewFollowTarget && NewFollowTarget->CanBeRepaired)
		{
			if (NewFollowTarget->Attributes && NewFollowTarget->Attributes->GetHealth() < NewFollowTarget->Attributes->GetMaxHealth())
			{
				bWantsRepair = true;
			}
		}

		if (bWantsRepair)
		{
			// Enter dedicated GoToRepair flow; specialized processors will drive follow updates
			Signals->SignalEntity(UnitSignals::GoToRepair, MassEntityHandle);
		}
		else if (NewFollowTarget)
		{
			if (ThisUnit->IsWorker)
			{
				if (ABuildingBase* Building = Cast<ABuildingBase>(NewFollowTarget))
				{
					if (Building->IsBase)
					{
						Signals->SignalEntity(UnitSignals::GoToBase, MassEntityHandle);
						return;
					}
				}
			}
			
			Signals->SignalEntity(UnitSignals::Run, MassEntityHandle);
			/*
			// Immediately push a MoveTarget towards the follow target's current location to get moving this tick.
			if (FMassMoveTargetFragment* MoveTargetFragmentPtr = EntityManager.GetFragmentDataPtr<FMassMoveTargetFragment>(MassEntityHandle))
			{
				const FVector NewTargetLocation = NewFollowTarget->GetMassActorLocation();
				float DesiredSpeed = 300.f;
				if (ThisUnit && ThisUnit->Attributes)
				{
					DesiredSpeed = ThisUnit->Attributes->GetRunSpeed();
				}
				UpdateMoveTarget(*MoveTargetFragmentPtr, NewTargetLocation, DesiredSpeed, World);
			}
			*/
		}
		else
		{
			// Clearing follow: controllers will drive the next state/order; no signal here.
		}
	}
}
