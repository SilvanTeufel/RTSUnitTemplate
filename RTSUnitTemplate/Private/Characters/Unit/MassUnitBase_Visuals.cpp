// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AMassUnitBase: pooled visuals, ISM registration (split from MassUnitBase.cpp, 22.12.2026 - no logic change).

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



void AMassUnitBase::CachePooledVisual(UInstancedStaticMeshComponent* InTargetISM, int32 InInstanceIndex)
{
	if (!InTargetISM || InInstanceIndex == INDEX_NONE)
	{
		return;
	}
	for (const FCachedPooledVisual& C : CachedPooledVisuals)
	{
		if (C.TargetISM.Get() == InTargetISM && C.InstanceIndex == InInstanceIndex)
		{
			return; // already cached
		}
	}
	FCachedPooledVisual New;
	New.TargetISM = InTargetISM;
	New.InstanceIndex = InInstanceIndex;
	CachedPooledVisuals.Add(New);
}

void AMassUnitBase::InitializeUnitMode()
{
	if (bUseSkeletalMovement)
	{
		if (GetMesh()) GetMesh()->SetVisibility(true);
		if (ISMComponent) ISMComponent->SetVisibility(false);
	}
	else
	{
		if (GetMesh()) GetMesh()->SetVisibility(false);
		if (ISMComponent) ISMComponent->SetVisibility(true);
	}

	
	if (!bUseSkeletalMovement && ISMComponent && ISMComponent->GetStaticMesh())
	{

		const FTransform LocalIdentityTransform = FTransform::Identity;
		
		if (InstanceIndex == INDEX_NONE)
		{
			// Add a new instance at the component's local origin.
			InstanceIndex = ISMComponent->AddInstance(LocalIdentityTransform, false);
			MeshRotationOffset = ISMComponent->GetRelativeRotation().Quaternion().GetNormalized();
		}
		else
		{
			// Update the existing instance to be at the component's local origin.
			ISMComponent->UpdateInstanceTransform(InstanceIndex, LocalIdentityTransform, false, true, false);
			MeshRotationOffset = ISMComponent->GetRelativeRotation().Quaternion().GetNormalized();
		}
	}
	
	if (Niagara_A)
	{
		Niagara_A_Start_Transform = Niagara_A->GetRelativeTransform();
	}

	if (Niagara_B)
	{
		Niagara_B_Start_Transform = Niagara_B->GetRelativeTransform();
	}
}

bool AMassUnitBase::RegisterVisualsToMass()
{
	if (!GetWorld() || !GetWorld()->IsGameWorld() || bMassVisualsRegistered) return true;

	if (!bUseSkeletalMovement)
	{
		UCharacterMovementComponent* MoveComp = GetCharacterMovement();
		if (MoveComp)
		{
			MoveComp->Deactivate();
			MoveComp->SetComponentTickEnabled(false);
		}
		
		if (ISMComponent)
		{
			if (ISMComponent->GetStaticMesh())
			{
				UUnitVisualManager* VisualManager = GetWorld()->GetSubsystem<UUnitVisualManager>();
				if (VisualManager && MassActorBindingComponent)
				{
					FMassEntityHandle EntityHandle = MassActorBindingComponent->GetEntityHandle();
					if (EntityHandle.IsValid())
					{
 					VisualManager->AssignUnitVisual(EntityHandle, ISMComponent, this);

						if (FMassVisualEffectFragment* EffectFrag = GetMutableEffectFragment())
						{
							EffectFrag->bPulsateEnabled = (Rep_VE_ActiveEffects & (1 << 0)) != 0;
							EffectFrag->PulsateMinScale = Rep_VE_PulsateMinScale;
							EffectFrag->PulsateMaxScale = Rep_VE_PulsateMaxScale;
							EffectFrag->PulsateHalfPeriod = Rep_VE_PulsateHalfPeriod;

							EffectFrag->bRotationEnabled = (Rep_VE_ActiveEffects & (1 << 1)) != 0;
							EffectFrag->RotationAxis = Rep_VE_RotationAxis;
							EffectFrag->RotationDegreesPerSecond = Rep_VE_RotationDegreesPerSecond;

							EffectFrag->bOscillationEnabled = (Rep_VE_ActiveEffects & (1 << 2)) != 0;

							EffectFrag->bDishRotationEnabled = (Rep_VE_ActiveEffects & (1 << 3)) != 0;
							EffectFrag->DishSpeedMin = Rep_VE_DishSpeedMin;
							EffectFrag->DishSpeedMax = Rep_VE_DishSpeedMax;
							EffectFrag->DishDurationMin = Rep_VE_DishDurationMin;
							EffectFrag->DishDurationMax = Rep_VE_DishDurationMax;

							// Restore the replicated target ISMs. Before they were replicated this always fell
							// back to ISMComponent, so an effect meant for an additional ISM ("Dynamic") turned
							// the main mesh instead whenever it was started before registration or on late join.
							EffectFrag->PulsateTargetISM = Rep_VE_PulsateTargetISM ? Rep_VE_PulsateTargetISM.Get() : ISMComponent;
							EffectFrag->RotationTargetISM = Rep_VE_RotationTargetISM; // null = whole unit
							EffectFrag->OscillationTargetISM = ISMComponent;
							EffectFrag->DishTargetISM = Rep_VE_DishTargetISM ? Rep_VE_DishTargetISM.Get() : ISMComponent;

							EffectFrag->bCastOscillationEnabled = (Rep_VE_ActiveEffects & (1 << 4)) != 0;
							EffectFrag->CastOscTopZ = Rep_VE_CastOscTopZ;
							EffectFrag->CastOscLowZ = Rep_VE_CastOscLowZ;
							EffectFrag->CastOscCyclesPerSecond = Rep_VE_CastOscCyclesPerSecond;
							EffectFrag->CastOscFollowSpeed = Rep_VE_CastOscFollowSpeed;
							EffectFrag->CastOscYawRate = Rep_VE_CastOscYawRate;
							EffectFrag->CastOscAxis = FVector(Rep_VE_CastOscAxis).GetSafeNormal(UE_SMALL_NUMBER, FVector::UpVector);
							EffectFrag->CastOscSwingDegrees = Rep_VE_CastOscSwingDegrees;
							EffectFrag->CastOscSwingCycles = Rep_VE_CastOscSwingCycles;
							EffectFrag->CastOscTargetISM = Rep_VE_CastOscTargetISM ? Rep_VE_CastOscTargetISM.Get() : ISMComponent;
						}

						return true;
					}
					return false;
				}
			}
			else
			{
			}
		}
		else
		{
		}
	}
	return true;
}

bool AMassUnitBase::RegisterAdditionalVisualsToMass()
{
	if (!GetWorld() || !GetWorld()->IsGameWorld() || bMassVisualsRegistered) return true;

	// Cleanup null pointers to ensure accurate count and avoid processing dead components
	AdditionalISMComponents.Remove(nullptr);

	if (AdditionalISMComponents.Num() == 0) return true;

	UUnitVisualManager* VisualManager = GetWorld()->GetSubsystem<UUnitVisualManager>();
	if (VisualManager && MassActorBindingComponent)
	{
		FMassEntityHandle EntityHandle = MassActorBindingComponent->GetEntityHandle();
		if (EntityHandle.IsValid())
		{
			for (UInstancedStaticMeshComponent* Comp : AdditionalISMComponents)
			{
				if (Comp)
				{
					VisualManager->AssignUnitVisual(EntityHandle, Comp, this);
				}
			}
			return true;
		}
		return false;
	}
	return true;
}

void AMassUnitBase::RemoveAdditionalISMInstances()
{
	// Process main ISMComponent
	if (ISMComponent)
	{
		ISMComponent->SetVisibility(false);
		ISMComponent->SetCastShadow(false);
		ISMComponent->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		if (ISMComponent->GetInstanceCount() > 0)
		{
			ISMComponent->ClearInstances();
		}
		InstanceIndex = INDEX_NONE;
	}

	// Process additional ISMs
	for (UInstancedStaticMeshComponent* Comp : AdditionalISMComponents)
	{
		if (Comp)
		{
			Comp->SetVisibility(false);
			Comp->SetCastShadow(false);
			Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			if (Comp->GetInstanceCount() > 0)
			{
				Comp->ClearInstances();
			}
		}
	}
}

void AMassUnitBase::InitializeAdditionalISM(UInstancedStaticMeshComponent* InISMComponent)
{
	if (!InISMComponent)
	{
		return;
	}

	// Cleanup: Remove null pointers from previous construction cycles
	AdditionalISMComponents.Remove(nullptr);

	// AddUnique returns the index where the component was added/found
	AdditionalISMComponents.AddUnique(InISMComponent);

	if (GetWorld() && GetWorld()->IsGameWorld())
	{
		// Deactivate local rendering/collision immediately to avoid double rendering
		InISMComponent->SetVisibility(false);
		InISMComponent->SetCastShadow(false);
		InISMComponent->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	}
	else
	{
		// Still create a local instance in Editor for visibility
		if (InISMComponent->GetInstanceCount() == 0)
		{
			const FTransform LocalIdentityTransform = FTransform::Identity;
			InISMComponent->AddInstance(LocalIdentityTransform, false);
		}
	}
}

bool AMassUnitBase::RegisterAdditionalVisualNow(UInstancedStaticMeshComponent* InISMComponent)
{
	if (!InISMComponent) return false;

	// Track the component like any other additional ISM (AddUnique + local visibility/collision disable).
	InitializeAdditionalISM(InISMComponent);

	if (!GetWorld() || !GetWorld()->IsGameWorld()) return false;

	// RegisterAdditionalVisualsToMass only runs once during Mass setup (it early-outs after
	// bMassVisualsRegistered), so an ISM added afterwards would never receive a pooled visual. Create it
	// directly here when the Mass entity is live. AssignUnitVisual reuses an existing instance for the
	// same template (idempotent) and is a safe no-op while the entity is inactive, in which case the
	// component is still picked up by the normal registration pass because it is now in the array.
	if (MassActorBindingComponent)
	{
		if (UUnitVisualManager* VisualManager = GetWorld()->GetSubsystem<UUnitVisualManager>())
		{
			const FMassEntityHandle EntityHandle = MassActorBindingComponent->GetEntityHandle();
			if (EntityHandle.IsValid())
			{
				VisualManager->AssignUnitVisual(EntityHandle, InISMComponent, this);
				return true;
			}
		}
	}
	return false;
}

bool AMassUnitBase::GetMassVisualInstance(UInstancedStaticMeshComponent* TemplateISM, UInstancedStaticMeshComponent*& OutComponent, int32& OutInstanceIndex) const
{
	if (const FMassUnitVisualFragment* VisualFrag = GetVisualFragment())
	{
		for (const FMassUnitVisualInstance& Instance : VisualFrag->VisualInstances)
		{
			if (Instance.TemplateISM == TemplateISM)
			{
				OutComponent = Instance.TargetISM.Get();
				OutInstanceIndex = Instance.InstanceIndex;
				return OutComponent != nullptr && OutInstanceIndex != INDEX_NONE;
			}
		}
	}
	return false;
}

FMassUnitVisualFragment* AMassUnitBase::GetMutableVisualFragment()
{
	FMassEntityManager* EntityManager = nullptr;
	FMassEntityHandle EntityHandle;
	if (GetMassEntityData(EntityManager, EntityHandle))
	{
		return EntityManager->GetFragmentDataPtr<FMassUnitVisualFragment>(EntityHandle);
	}
	return nullptr;
}

const FMassUnitVisualFragment* AMassUnitBase::GetVisualFragment() const
{
	FMassEntityManager* EntityManager = nullptr;
	FMassEntityHandle EntityHandle;
	// Use the non-const GetMassEntityData by temporarily casting away const
	if (const_cast<AMassUnitBase*>(this)->GetMassEntityData(EntityManager, EntityHandle))
	{
		return EntityManager->GetFragmentDataPtr<FMassUnitVisualFragment>(EntityHandle);
	}
	return nullptr;
}

const FMassVisualEffectFragment* AMassUnitBase::GetEffectFragment() const
{
	FMassEntityManager* EntityManager = nullptr;
	FMassEntityHandle EntityHandle;
	if (const_cast<AMassUnitBase*>(this)->GetMassEntityData(EntityManager, EntityHandle))
	{
		return EntityManager->GetFragmentDataPtr<FMassVisualEffectFragment>(EntityHandle);
	}
	return nullptr;
}

FMassVisualTweenFragment* AMassUnitBase::GetMutableTweenFragment()
{
	FMassEntityManager* EntityManager = nullptr;
	FMassEntityHandle EntityHandle;
	if (GetMassEntityData(EntityManager, EntityHandle))
	{
		return EntityManager->GetFragmentDataPtr<FMassVisualTweenFragment>(EntityHandle);
	}
	return nullptr;
}

FMassVisualEffectFragment* AMassUnitBase::GetMutableEffectFragment()
{
	FMassEntityManager* EntityManager = nullptr;
	FMassEntityHandle EntityHandle;
	if (GetMassEntityData(EntityManager, EntityHandle))
	{
		return EntityManager->GetFragmentDataPtr<FMassVisualEffectFragment>(EntityHandle);
	}
	return nullptr;
}
