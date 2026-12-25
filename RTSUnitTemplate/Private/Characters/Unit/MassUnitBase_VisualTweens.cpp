// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AMassUnitBase: visual tween multicasts (rotate/move/scale of actor, ISM and Niagara) (split from MassUnitBase.cpp, 22.12.2026 - no logic change).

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


void AMassUnitBase::MulticastTransformSync_Implementation(const FVector& Location)
{
	//SetActorLocation(Location);
	SetTranslationLocation(Location);
	UpdatePredictionFragment(Location, Attributes->GetRunSpeed());
	StopMassMovement();
	SwitchEntityTagByState(UnitData::Idle, UnitStatePlaceholder);
}

void AMassUnitBase::MulticastRotateISMLinear_Implementation(const FRotator& NewRotation, float InRotateDuration, float InRotationEaseExponent, UInstancedStaticMeshComponent* InISMComponent)
{
	if (FMassVisualTweenFragment* TweenFrag = GetMutableTweenFragment())
	{
		// Start where the mesh is shown right now, in the same (actor-local) space the tween writes into.
		// A running or finished rotation tween on this ISM still overrides BaseOffset, so continue from its
		// current value; otherwise GetCurrentLocalVisualRotation. Reading the pooled instance transform
		// instead (world space, includes the actor yaw) made Siege/UnSiege jump by the unit's heading.
		UInstancedStaticMeshComponent* RotTarget = InISMComponent ? InISMComponent : ISMComponent;
		FMassVisualTweenState& Rot = TweenFrag->RotationTween;
		const bool bTweenShown = (Rot.bActive || Rot.Elapsed > 0.f)
			&& (!Rot.TargetISM.IsValid() || Rot.TargetISM.Get() == RotTarget);
		if (bTweenShown)
		{
			float Alpha = Rot.Duration > KINDA_SMALL_NUMBER ? FMath::Clamp(Rot.Elapsed / Rot.Duration, 0.f, 1.f) : 1.f;
			if (!FMath::IsNearlyEqual(Rot.EaseExp, 1.f))
			{
				Alpha = FMath::Pow(Alpha, Rot.EaseExp);
			}
			TweenFrag->RotationTween.StartRotation = FQuat::Slerp(Rot.StartRotation, Rot.TargetRotation, Alpha).GetNormalized();
		}
		else
		{
			TweenFrag->RotationTween.StartRotation = GetCurrentLocalVisualRotation(InISMComponent);
		}
		TweenFrag->RotationTween.TargetRotation = NewRotation.Quaternion().GetNormalized();
		TweenFrag->RotationTween.Duration = InRotateDuration;
		TweenFrag->RotationTween.Elapsed = 0.f;
		TweenFrag->RotationTween.EaseExp = FMath::Max(InRotationEaseExponent, 0.001f);
		TweenFrag->RotationTween.bActive = true;
		TweenFrag->RotationTween.TargetISM = InISMComponent ? InISMComponent : ISMComponent;

		// Shortest arc
		if ((TweenFrag->RotationTween.StartRotation | TweenFrag->RotationTween.TargetRotation) < 0.f)
		{
			TweenFrag->RotationTween.TargetRotation = (-TweenFrag->RotationTween.TargetRotation);
		}
	}
}

FQuat AMassUnitBase::GetCurrentLocalVisualRotation(UInstancedStaticMeshComponent* InISM) const
{
	UInstancedStaticMeshComponent* TemplateISM = InISM ? InISM : ISMComponent;
	UInstancedStaticMeshComponent* TargetISM = nullptr;
	int32 TargetInstIndex = INDEX_NONE;

	if (const FMassUnitVisualFragment* VisualFrag = GetVisualFragment())
	{
		GetMassVisualInstance(TemplateISM, TargetISM, TargetInstIndex);
	}

	// Prioritize Mass Manager Visuals
	if (TargetISM && TargetInstIndex != INDEX_NONE)
	{
		// The pooled instance's transform lives in the visual manager's space (actor transform included), so
		// it is NOT a local rotation - use the BaseOffset (actor-local), which is what the tween replaces.
		if (const FMassUnitVisualFragment* VisualFrag = GetVisualFragment())
		{
			for (const FMassUnitVisualInstance& Instance : VisualFrag->VisualInstances)
			{
				if (Instance.TemplateISM == TemplateISM)
				{
					return Instance.BaseOffset.GetRotation().GetNormalized();
				}
			}
		}
	}

	if (!bUseSkeletalMovement && TemplateISM)
	{
		// If it's the main ISM component and we have a valid index
		if (TemplateISM == ISMComponent && ISMComponent->IsValidInstance(InstanceIndex))
		{
			FTransform InstanceXf;
			ISMComponent->GetInstanceTransform(InstanceIndex, InstanceXf, /*bWorldSpace*/ false);
			return InstanceXf.GetRotation().GetNormalized();
		}
		
		// Fallback to component's relative rotation
		return TemplateISM->GetRelativeRotation().Quaternion().GetNormalized();
	}

	if (const USkeletalMeshComponent* SkelMesh = GetMesh())
	{
		return SkelMesh->GetRelativeRotation().Quaternion().GetNormalized();
	}

	return GetActorQuat().GetNormalized();
}

void AMassUnitBase::MulticastTweenISMCustomData_Implementation(int32 CustomDataIndex, float TargetValue, float InDuration, float InEaseExponent)
{
	if (CustomDataIndex < 0)
	{
		return;
	}
	FMassVisualTweenFragment* TweenFrag = GetMutableTweenFragment();
	if (!TweenFrag)
	{
		return;
	}
	FMassVisualCustomDataTween* Data = nullptr;
	FMassVisualCustomDataTween* FreeSlot = nullptr;
	for (FMassVisualCustomDataTween& Slot : TweenFrag->CustomDataTweens)
	{
		if (Slot.Index == CustomDataIndex)
		{
			Data = &Slot;
			break;
		}
		if (!FreeSlot && Slot.Index == INDEX_NONE)
		{
			FreeSlot = &Slot;
		}
	}
	if (!Data)
	{
		if (!FreeSlot)
		{
			return;
		}
		Data = FreeSlot;
		Data->Index = CustomDataIndex;
		Data->CurrentValue = 0.f;
	}
	// Continue from what is shown now, so an UnSiege during the Siege fold reverses smoothly.
	Data->StartValue = Data->CurrentValue;
	Data->TargetValue = TargetValue;
	Data->Duration = FMath::Max(InDuration, 0.f);
	Data->Elapsed = 0.f;
	Data->EaseExp = FMath::Max(InEaseExponent, 0.001f);
	Data->bActive = true;
}



void AMassUnitBase::MulticastRotateActorLinear_Implementation(UStaticMeshComponent* MeshToRotate, const FRotator& NewRotation, float InRotateDuration, float InRotationEaseExponent)
{
	if (!MeshToRotate)
	{
		return;
	}

	// Instant snap if duration <= 0
	if (InRotateDuration <= 0.f)
	{
		MeshToRotate->SetRelativeRotation(NewRotation, /*bSweep*/ false, nullptr, ETeleportType::TeleportPhysics);
		return;
	}

	// Setup or update tween for this component
	AMassUnitBase::FStaticMeshRotateTween& Tween = ActiveStaticMeshTweens.FindOrAdd(MeshToRotate);
	Tween.Duration = InRotateDuration;
	Tween.Elapsed = 0.f;
	Tween.EaseExp = FMath::Max(InRotationEaseExponent, 0.001f);
	Tween.Start = MeshToRotate->GetRelativeRotation().Quaternion().GetNormalized();
	Tween.Target = NewRotation.Quaternion().GetNormalized();
	// Enforce shortest-arc interpolation: if start and target are on opposite hemispheres, flip target
	if ((Tween.Start | Tween.Target) < 0.f)
	{
		Tween.Target = (-Tween.Target);
	}

	// Ensure timer is running with a safe non-zero rate
	const float FrameDt = GetWorld() ? GetWorld()->GetDeltaSeconds() : 0.f;
	const float TimerRate = (FrameDt > 0.f) ? FrameDt : (1.f / 60.f);

	// Kick an immediate step for responsiveness
	StaticMeshRotations_Step();

	if (!GetWorldTimerManager().IsTimerActive(StaticMeshRotateTimerHandle))
	{
		GetWorldTimerManager().SetTimer(StaticMeshRotateTimerHandle, this, &AMassUnitBase::StaticMeshRotations_Step, TimerRate, true);
	}
}

void AMassUnitBase::MulticastRotateNiagaraLinear_Implementation(UNiagaraComponent* NiagaraToRotate, const FRotator& NewRotation, float InRotateDuration, float InRotationEaseExponent)
{
	if (!NiagaraToRotate)
	{
		return;
	}

	// Instant snap if duration <= 0
	if (InRotateDuration <= 0.f)
	{
		NiagaraToRotate->SetRelativeRotation(NewRotation, /*bSweep*/ false, nullptr, ETeleportType::TeleportPhysics);
		return;
	}

	// Setup or update tween for this component
	AMassUnitBase::FStaticMeshRotateTween& Tween = ActiveNiagaraTweens.FindOrAdd(NiagaraToRotate);
	Tween.Duration = InRotateDuration;
	Tween.Elapsed = 0.f;
	Tween.EaseExp = FMath::Max(InRotationEaseExponent, 0.001f);
	Tween.Start = NiagaraToRotate->GetRelativeRotation().Quaternion().GetNormalized();
	Tween.Target = NewRotation.Quaternion().GetNormalized();
	// Enforce shortest-arc interpolation: if start and target are on opposite hemispheres, flip target
	if ((Tween.Start | Tween.Target) < 0.f)
	{
		Tween.Target = (-Tween.Target);
	}

	// Ensure timer is running with a safe non-zero rate
	const float FrameDt = GetWorld() ? GetWorld()->GetDeltaSeconds() : 0.f;
	const float TimerRate = (FrameDt > 0.f) ? FrameDt : (1.f / 60.f);

	// Kick an immediate step for responsiveness
	NiagaraRotations_Step();

	if (!GetWorldTimerManager().IsTimerActive(NiagaraRotateTimerHandle))
	{
		GetWorldTimerManager().SetTimer(NiagaraRotateTimerHandle, this, &AMassUnitBase::NiagaraRotations_Step, TimerRate, true);
	}
}

void AMassUnitBase::NiagaraRotations_Step()
{
	if (ActiveNiagaraTweens.Num() == 0)
	{
		GetWorldTimerManager().ClearTimer(NiagaraRotateTimerHandle);
		return;
	}

	const float Dt = GetWorld() ? GetWorld()->GetDeltaSeconds() : 0.f;

	TArray<TWeakObjectPtr<UNiagaraComponent>> ToRemove;
	for (auto& Pair : ActiveNiagaraTweens)
	{
		TWeakObjectPtr<UNiagaraComponent> WeakComp = Pair.Key;
		FStaticMeshRotateTween& Tween = Pair.Value;

		UNiagaraComponent* Comp = WeakComp.Get();
		if (!Comp)
		{
			ToRemove.Add(WeakComp);
			continue;
		}

		Tween.Elapsed += Dt;
		float Alpha = (Tween.Duration > 0.f) ? FMath::Clamp(Tween.Elapsed / Tween.Duration, 0.f, 1.f) : 1.f;
		if (!FMath::IsNearlyEqual(Tween.EaseExp, 1.f))
		{
			Alpha = FMath::Pow(Alpha, Tween.EaseExp);
		}

		const FQuat NewLocal = FQuat::Slerp(Tween.Start, Tween.Target, Alpha).GetNormalized();
		Comp->SetRelativeRotation(NewLocal.Rotator(), /*bSweep*/ false, nullptr, ETeleportType::TeleportPhysics);

		if (Alpha >= 1.f)
		{
			// Snap to exact final target orientation to avoid drift
			Comp->SetRelativeRotation(Tween.Target.Rotator(), /*bSweep*/ false, nullptr, ETeleportType::TeleportPhysics);
			ToRemove.Add(WeakComp);
		}
	}

	for (const auto& Key : ToRemove)
	{
		ActiveNiagaraTweens.Remove(Key);
	}

	if (ActiveNiagaraTweens.Num() == 0)
	{
		GetWorldTimerManager().ClearTimer(NiagaraRotateTimerHandle);
	}
}

void AMassUnitBase::StaticMeshRotations_Step()
{
	if (ActiveStaticMeshTweens.Num() == 0)
	{
		GetWorldTimerManager().ClearTimer(StaticMeshRotateTimerHandle);
		return;
	}

	const float Dt = GetWorld() ? GetWorld()->GetDeltaSeconds() : 0.f;

	TArray<TWeakObjectPtr<UStaticMeshComponent>> ToRemove;
	for (auto& Pair : ActiveStaticMeshTweens)
	{
		TWeakObjectPtr<UStaticMeshComponent> WeakComp = Pair.Key;
		FStaticMeshRotateTween& Tween = Pair.Value;

		UStaticMeshComponent* Comp = WeakComp.Get();
		if (!Comp)
		{
			ToRemove.Add(WeakComp);
			continue;
		}

		Tween.Elapsed += Dt;
		float Alpha = (Tween.Duration > 0.f) ? FMath::Clamp(Tween.Elapsed / Tween.Duration, 0.f, 1.f) : 1.f;
		if (!FMath::IsNearlyEqual(Tween.EaseExp, 1.f))
		{
			Alpha = FMath::Pow(Alpha, Tween.EaseExp);
		}

		const FQuat NewLocal = FQuat::Slerp(Tween.Start, Tween.Target, Alpha).GetNormalized();
		Comp->SetRelativeRotation(NewLocal.Rotator(), /*bSweep*/ false, nullptr, ETeleportType::TeleportPhysics);

		if (Alpha >= 1.f)
		{
			// Snap to exact final target orientation to avoid drift
			Comp->SetRelativeRotation(Tween.Target.Rotator(), /*bSweep*/ false, nullptr, ETeleportType::TeleportPhysics);
			ToRemove.Add(WeakComp);
		}
	}

	for (const auto& Key : ToRemove)
	{
		ActiveStaticMeshTweens.Remove(Key);
	}

	if (ActiveStaticMeshTweens.Num() == 0)
	{
		GetWorldTimerManager().ClearTimer(StaticMeshRotateTimerHandle);
	}
}

void AMassUnitBase::MulticastRotateActorYawToChase_Implementation(UStaticMeshComponent* MeshToRotate, float InRotateDuration, float InRotationEaseExponent, bool bEnable, float YawOffsetDegrees)
{
	if (!MeshToRotate)
	{
		return;
	}

	if (bEnable)
	{
		FYawFollowData& Data = ActiveYawFollows.FindOrAdd(MeshToRotate);
		Data.Duration = InRotateDuration;
		Data.EaseExp = FMath::Max(InRotationEaseExponent, 0.001f);
		Data.OffsetDegrees = YawOffsetDegrees;

		// Start/update the follow timer
		const float FrameDt = GetWorld() ? GetWorld()->GetDeltaSeconds() : 0.f;
		const float TimerRate = (FrameDt > 0.f) ? FrameDt : (1.f / 60.f);

		// Kick immediate step then ensure looping
		StaticMeshYawFollow_Step();
		if (!GetWorldTimerManager().IsTimerActive(StaticMeshYawFollowTimerHandle))
		{
			GetWorldTimerManager().SetTimer(StaticMeshYawFollowTimerHandle, this, &AMassUnitBase::StaticMeshYawFollow_Step, TimerRate, true);
		}
	}
	else
	{
		ActiveYawFollows.Remove(MeshToRotate);
		if (ActiveYawFollows.Num() == 0)
		{
			GetWorldTimerManager().ClearTimer(StaticMeshYawFollowTimerHandle);
		}
	}
}

void AMassUnitBase::MulticastRotateISMYawToChase_Implementation(UInstancedStaticMeshComponent* ISMToRotate, float InRotateDuration, float InRotationEaseExponent, bool bEnable, float YawOffsetDegrees, bool bTeleport)
{
	if (FMassVisualEffectFragment* EffectFrag = GetMutableEffectFragment())
	{
		EffectFrag->bYawChaseEnabled = bEnable;
		EffectFrag->YawChaseOffset = YawOffsetDegrees;
		EffectFrag->YawChaseDuration = InRotateDuration;
		EffectFrag->YawChaseEaseExp = InRotationEaseExponent;
		EffectFrag->bYawChaseTeleport = bTeleport;
		EffectFrag->YawChaseTargetISM = ISMToRotate ? ISMToRotate : ISMComponent;
	}
}

void AMassUnitBase::StaticMeshYawFollow_Step()
{
	if (ActiveYawFollows.Num() == 0)
	{
		GetWorldTimerManager().ClearTimer(StaticMeshYawFollowTimerHandle);
		return;
	}

	TArray<TWeakObjectPtr<UStaticMeshComponent>> ToRemove;
	for (auto& Pair : ActiveYawFollows)
	{
		TWeakObjectPtr<UStaticMeshComponent> WeakComp = Pair.Key;
		FYawFollowData& Data = Pair.Value;

		UStaticMeshComponent* Comp = WeakComp.Get();
		if (!Comp)
		{
			ToRemove.Add(WeakComp);
			continue;
		}

		// Use UnitToChase from AUnitBase if available
		AUnitBase* ThisUnit = Cast<AUnitBase>(this);
		AActor* TargetUnit = ThisUnit ? ThisUnit->UnitToChase : nullptr;

		// Did we resolve a facing toward a live, in-range target this step? If not (target null,
		// dead, out of range, or degenerate direction) we HOLD the mesh's last facing below rather
		// than snapping it back to the actor's forward direction.
		bool bHasValidFacing = false;
		float DesiredWorldYaw = 0.f;

		if (IsValid(TargetUnit))
		{
			bool bIsDead = false;
			if (AMassUnitBase* MassTarget = Cast<AMassUnitBase>(TargetUnit))
			{
				FMassEntityManager* TargetEM;
				FMassEntityHandle TargetHandle;
				if (MassTarget->GetMassEntityData(TargetEM, TargetHandle))
				{
					bIsDead = DoesEntityHaveTag(*TargetEM, TargetHandle, FMassStateDeadTag::StaticStruct());
				}
			}

			const float Distance = FVector::Dist(GetActorLocation(), TargetUnit->GetActorLocation());
			const float MaxRange = MassActorBindingComponent ? MassActorBindingComponent->LoseSightRadius : 2500.f;

			if (!bIsDead && Distance <= MaxRange)
			{
				const FVector CompWorldLoc = Comp->GetComponentLocation();
				FVector TargetLoc = TargetUnit->GetActorLocation();

				// 2D direction on the XY plane
				FVector ToTarget = TargetLoc - CompWorldLoc;
				ToTarget.Z = 0.f;
				if (!ToTarget.IsNearlyZero(1e-3f))
				{
					const FRotator FacingRot = FRotationMatrix::MakeFromX(ToTarget.GetSafeNormal()).Rotator();
					DesiredWorldYaw = FRotator::NormalizeAxis(FacingRot.Yaw + Data.OffsetDegrees);
					bHasValidFacing = true;
				}
			}
		}

		// Target lost this step: keep the last facing. Skip the tween rebuild so any in-flight
		// turn finishes and the mesh then holds its current orientation (mirrors the whole-unit
		// UUnitRotateToTargetProcessor, whose goal defaults to the current rotation on target loss).
		if (!bHasValidFacing)
		{
			continue;
		}

		float ParentYaw = 0.f;
		if (const USceneComponent* Parent = Comp->GetAttachParent())
		{
			ParentYaw = Parent->GetComponentRotation().Yaw;
		}
		float DesiredRelativeYaw = FRotator::NormalizeAxis(DesiredWorldYaw - ParentYaw);

		FRotator NewRelative = Comp->GetRelativeRotation();
		NewRelative.Yaw = DesiredRelativeYaw;

		// Drive/refresh the tween for this component toward the newly computed yaw-only rotation
		FStaticMeshRotateTween& Tween = ActiveStaticMeshTweens.FindOrAdd(Comp);
		Tween.Duration = Data.Duration;
		Tween.EaseExp = FMath::Max(Data.EaseExp, 0.001f);
		Tween.Elapsed = 0.f;
		Tween.Start = Comp->GetRelativeRotation().Quaternion().GetNormalized();
		Tween.Target = NewRelative.Quaternion().GetNormalized();
		if ((Tween.Start | Tween.Target) < 0.f)
		{
			Tween.Target = (-Tween.Target);
		}
	}

	// Ensure rotation tween timer is running
	const float FrameDt = GetWorld() ? GetWorld()->GetDeltaSeconds() : 0.f;
	const float RotateTimerRate = (FrameDt > 0.f) ? FrameDt : (1.f / 60.f);
	StaticMeshRotations_Step();
	if (!GetWorldTimerManager().IsTimerActive(StaticMeshRotateTimerHandle))
	{
		GetWorldTimerManager().SetTimer(StaticMeshRotateTimerHandle, this, &AMassUnitBase::StaticMeshRotations_Step, RotateTimerRate, true);
	}

	for (const auto& Key : ToRemove)
	{
		ActiveYawFollows.Remove(Key);
	}

	if (ActiveYawFollows.Num() == 0)
	{
		GetWorldTimerManager().ClearTimer(StaticMeshYawFollowTimerHandle);
	}
}

void AMassUnitBase::MulticastRotateUnitYawToChase_Implementation(float InRotateDuration, float InRotationEaseExponent, bool bEnable, float YawOffsetDegrees)
{
	FMassEntityManager* EntityManager;
	FMassEntityHandle EntityHandle;
	if (GetMassEntityData(EntityManager, EntityHandle))
	{
		if (bEnable)
		{
			// Enable the processor via Tag
			EntityManager->Defer().AddTag<FMassUnitYawFollowTag>(EntityHandle);
			
			// Provide the rotation parameters to the fragment
			if (FMassUnitYawFollowFragment* FollowFrag = EntityManager->GetFragmentDataPtr<FMassUnitYawFollowFragment>(EntityHandle))
			{
				FollowFrag->Duration = FMath::Max(InRotateDuration, 0.001f);
				FollowFrag->EaseExp = FMath::Max(InRotationEaseExponent, 0.001f);
				FollowFrag->OffsetDegrees = YawOffsetDegrees;
			}
		}
		else
		{
			// Disable the processor
			EntityManager->Defer().RemoveTag<FMassUnitYawFollowTag>(EntityHandle);
		}
	}

}

void AMassUnitBase::MulticastContinuousUnitRotation_Implementation(float YawRate, bool bEnable)
{
	// Update persistent state on Server
	if (HasAuthority())
	{
		if (bEnable) Rep_VE_ActiveEffects |= (1 << 1);
		else Rep_VE_ActiveEffects &= ~(1 << 1);
		Rep_VE_RotationDegreesPerSecond = YawRate;
		Rep_VE_RotationAxis = FVector::UpVector;
		Rep_VE_RotationTargetISM = nullptr; // whole unit
	}

	bContinuousUnitRotationEnabled = bEnable;
	ContinuousUnitYawRate = YawRate;

	if (bEnable)
	{
		// Disable unit-to-chase yaw follow if it was active
		FMassEntityManager* EntityManager;
		FMassEntityHandle EntityHandle;
		if (GetMassEntityData(EntityManager, EntityHandle))
		{
			EntityManager->Defer().RemoveTag<FMassUnitYawFollowTag>(EntityHandle);
		}

		// Handle Actor spin (for non-Mass units or skeletal meshes)
		if (bUseSkeletalMovement || !bIsMassUnit)
		{
			if (!GetWorldTimerManager().IsTimerActive(ContinuousUnitRotationTimerHandle))
			{
				const float FrameDt = GetWorld() ? GetWorld()->GetDeltaSeconds() : 0.f;
				const float TimerRate = (FrameDt > 0.f) ? FrameDt : (1.f / 60.f);
				GetWorldTimerManager().SetTimer(ContinuousUnitRotationTimerHandle, this, &AMassUnitBase::ContinuousUnitRotation_Step, TimerRate, true);
			}
		}
		else
		{
			GetWorldTimerManager().ClearTimer(ContinuousUnitRotationTimerHandle);
		}

		// Handle ISM spin via EffectFragment (for Mass units)
		if (FMassVisualEffectFragment* EffectFrag = GetMutableEffectFragment())
		{
			EffectFrag->bRotationEnabled = true;
			EffectFrag->RotationAxis = FVector::UpVector;
			EffectFrag->RotationDegreesPerSecond = YawRate;
			EffectFrag->RotationDuration = -1.f;
			EffectFrag->RotationElapsed = 0.f;
			EffectFrag->RotationTargetISM = nullptr; // Apply to all instances for whole unit rotation
		}
	}
	else
	{
		GetWorldTimerManager().ClearTimer(ContinuousUnitRotationTimerHandle);

		// Also disable ISM continuous rotation
		if (FMassVisualEffectFragment* EffectFrag = GetMutableEffectFragment())
		{
			EffectFrag->bRotationEnabled = false;
		}
	}
}

void AMassUnitBase::ContinuousUnitRotation_Step()
{
	if (!bContinuousUnitRotationEnabled)
	{
		GetWorldTimerManager().ClearTimer(ContinuousUnitRotationTimerHandle);
		return;
	}

	const float Dt = GetWorld() ? GetWorld()->GetDeltaSeconds() : 0.f;
	
	FRotator NewRotation = GetActorRotation();
	NewRotation.Yaw += ContinuousUnitYawRate * Dt;
	NewRotation.Yaw = FRotator::NormalizeAxis(NewRotation.Yaw);

	SetActorRotation(NewRotation);
	SyncRotation();
}

void AMassUnitBase::MulticastMoveUnitLinear_Implementation(const FVector& RelativeLocationChange, float InMoveDuration, float InMoveEaseExponent)
{
	const FVector WorldOffset = GetActorRotation().RotateVector(RelativeLocationChange);

	// Snap if no duration
	if (InMoveDuration <= 0.f)
	{
		const FVector TargetLoc = GetActorLocation() + WorldOffset;
		SetActorLocation(TargetLoc, false, nullptr, ETeleportType::TeleportPhysics);
		SyncTranslation();
		LinearMoveLiftZ += WorldOffset.Z;
		ApplyGroundAnchors();
		return;
	}

	// Initialize interpolation state
	GetWorldTimerManager().ClearTimer(UnitMoveTimerHandle);
	UnitMoveTween.Duration = InMoveDuration;
	UnitMoveTween.Elapsed = 0.f;
	UnitMoveTween.EaseExp = FMath::Max(InMoveEaseExponent, 0.001f);
	UnitMoveTween.Start = GetActorLocation();
	UnitMoveTween.Target = UnitMoveTween.Start + WorldOffset;
	LinearMoveLiftZAtStart = LinearMoveLiftZ;

	// Immediate step then start timer
	UnitMove_Step();

	const float FrameDt = GetWorld() ? GetWorld()->GetDeltaSeconds() : 0.f;
	const float TimerRate = (FrameDt > 0.f) ? FrameDt : (1.f / 60.f);
	GetWorldTimerManager().SetTimer(UnitMoveTimerHandle, this, &AMassUnitBase::UnitMove_Step, TimerRate, true);
}

void AMassUnitBase::UnitMove_Step()
{
	const float Dt = GetWorld() ? GetWorld()->GetDeltaSeconds() : 0.f;
	UnitMoveTween.Elapsed += Dt;

	float Alpha = (UnitMoveTween.Duration > 0.f) ? FMath::Clamp(UnitMoveTween.Elapsed / UnitMoveTween.Duration, 0.f, 1.f) : 1.f;
	if (!FMath::IsNearlyEqual(UnitMoveTween.EaseExp, 1.f))
	{
		Alpha = FMath::Pow(Alpha, UnitMoveTween.EaseExp);
	}

	const FVector NewLocation = FMath::Lerp(UnitMoveTween.Start, UnitMoveTween.Target, Alpha);
	SetActorLocation(NewLocation, false, nullptr, ETeleportType::TeleportPhysics);
	SyncTranslation();
	LinearMoveLiftZ = LinearMoveLiftZAtStart + float(NewLocation.Z - UnitMoveTween.Start.Z);

	if (Alpha >= 1.f)
	{
		SetActorLocation(UnitMoveTween.Target, false, nullptr, ETeleportType::TeleportPhysics);
		SyncTranslation();
		LinearMoveLiftZ = LinearMoveLiftZAtStart + float(UnitMoveTween.Target.Z - UnitMoveTween.Start.Z);
		GetWorldTimerManager().ClearTimer(UnitMoveTimerHandle);
	}
	ApplyGroundAnchors();
}

void AMassUnitBase::ApplyGroundAnchors()
{
	// The hover and click shapes of a building stand on the ground (RTSUnitGeometry::GetAnchor) - they rise with it.
	{
		FMassEntityManager* EntityManager = nullptr;
		FMassEntityHandle EntityHandle;
		if (GetMassEntityData(EntityManager, EntityHandle))
		{
			if (FMassAgentCharacteristicsFragment* CharFrag = EntityManager->GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(EntityHandle))
			{
				CharFrag->HoverLiftZ = LinearMoveLiftZ;
			}
		}
	}
	if (GroundAnchoredComponentNames.Num() == 0)
	{
		return;
	}
	TInlineComponentArray<USceneComponent*> Components(this);
	for (USceneComponent* Component : Components)
	{
		if (!Component || !GroundAnchoredComponentNames.Contains(Component->GetFName()))
		{
			continue;
		}
		const FVector& Rest = GroundAnchorRestLocations.FindOrAdd(Component->GetFName(), Component->GetRelativeLocation());
		// Back to the rest place, then down by the lift in world space (the parent may be scaled).
		Component->SetRelativeLocation(Rest);
		Component->AddWorldOffset(FVector(0.f, 0.f, -LinearMoveLiftZ));
	}
}

void AMassUnitBase::MulticastMoveISMLinear_Implementation(const FVector& NewLocation, float InMoveDuration, float InMoveEaseExponent, UInstancedStaticMeshComponent* InISMComponent)
{
	if (FMassVisualTweenFragment* TweenFrag = GetMutableTweenFragment())
	{
		TweenFrag->LocationTween.StartLocation = GetCurrentLocalVisualLocation(InISMComponent);
		TweenFrag->LocationTween.TargetLocation = NewLocation;
		TweenFrag->LocationTween.Duration = InMoveDuration;
		TweenFrag->LocationTween.Elapsed = 0.f;
		TweenFrag->LocationTween.EaseExp = FMath::Max(InMoveEaseExponent, 0.001f);
		TweenFrag->LocationTween.bActive = true;
		TweenFrag->LocationTween.TargetISM = InISMComponent ? InISMComponent : ISMComponent;
	}
}

void AMassUnitBase::MulticastContinuousISMRotation_Implementation(float YawRate, bool bEnable, float Duration, UInstancedStaticMeshComponent* InISMComponent)
{
	if (HasAuthority())
	{
		if (bEnable) Rep_VE_ActiveEffects |= (1 << 1);
		else Rep_VE_ActiveEffects &= ~(1 << 1);
		Rep_VE_RotationDegreesPerSecond = YawRate;
		Rep_VE_RotationAxis = FVector::UpVector;
		Rep_VE_RotationTargetISM = InISMComponent ? InISMComponent : ISMComponent;
	}

	if (FMassVisualEffectFragment* EffectFrag = GetMutableEffectFragment())
	{
		EffectFrag->bRotationEnabled = bEnable;
		if (bEnable)
		{
			EffectFrag->RotationAxis = FVector::UpVector;
			EffectFrag->RotationDegreesPerSecond = YawRate;
			EffectFrag->RotationDuration = Duration;
			EffectFrag->RotationElapsed = 0.f;
			EffectFrag->RotationTargetISM = InISMComponent ? InISMComponent : ISMComponent;
		}
	}
}

void AMassUnitBase::MulticastEndlessISMYawRotation_Implementation(UInstancedStaticMeshComponent* InISMComponent, float YawRate, bool bEnable)
{
	MulticastContinuousISMRotation(YawRate, bEnable, -1.f, InISMComponent);
}

void AMassUnitBase::MulticastCastOscillateISM_Implementation(UInstancedStaticMeshComponent* InISMComponent, float TopOffsetZ, float LowOffsetZ, float CyclesPerSecond, float FollowSpeed, bool bEnable, float YawDegreesPerSecond)
{
	UInstancedStaticMeshComponent* Target = InISMComponent ? InISMComponent : ISMComponent;
	if (HasAuthority())
	{
		if (bEnable) Rep_VE_ActiveEffects |= (1 << 4);
		else Rep_VE_ActiveEffects &= ~(1 << 4);
		Rep_VE_CastOscTargetISM = Target;
		Rep_VE_CastOscTopZ = TopOffsetZ;
		Rep_VE_CastOscLowZ = LowOffsetZ;
		Rep_VE_CastOscCyclesPerSecond = CyclesPerSecond;
		Rep_VE_CastOscFollowSpeed = FollowSpeed;
		Rep_VE_CastOscYawRate = YawDegreesPerSecond;
	}

	// Before the Mass visuals are registered there is no fragment yet; RegisterVisualsToMass then picks
	// the settings up from the replicated values above.
	if (FMassVisualEffectFragment* EffectFrag = GetMutableEffectFragment())
	{
		EffectFrag->bCastOscillationEnabled = bEnable;
		EffectFrag->CastOscTopZ = TopOffsetZ;
		EffectFrag->CastOscLowZ = LowOffsetZ;
		EffectFrag->CastOscCyclesPerSecond = CyclesPerSecond;
		EffectFrag->CastOscFollowSpeed = FollowSpeed;
		EffectFrag->CastOscYawRate = YawDegreesPerSecond;
		EffectFrag->CastOscAxis = FVector(Rep_VE_CastOscAxis).GetSafeNormal(UE_SMALL_NUMBER, FVector::UpVector);
		EffectFrag->CastOscSwingDegrees = Rep_VE_CastOscSwingDegrees;
		EffectFrag->CastOscSwingCycles = Rep_VE_CastOscSwingCycles;
		EffectFrag->CastOscTargetISM = Target;
		if (!bEnable)
		{
			EffectFrag->CastOscCurrentZ = 0.f;
			EffectFrag->bCastOscWasCasting = false;
		}
	}
}

void AMassUnitBase::MulticastBlinkEmissive_Implementation(float Duration)
{
	if (const UWorld* World = GetWorld())
	{
		BlinkEmissiveUntil = FMath::Max(BlinkEmissiveUntil, World->GetTimeSeconds() + FMath::Max(Duration, 0.f));
	}
}

void AMassUnitBase::MulticastDishISMYawRotation_Implementation(UInstancedStaticMeshComponent* InISMComponent, float MinSpeed, float MaxSpeed, float MinDur, float MaxDur, bool bEnable)
{
	if (HasAuthority())
	{
		if (bEnable) Rep_VE_ActiveEffects |= (1 << 3);
		else Rep_VE_ActiveEffects &= ~(1 << 3);

		Rep_VE_DishSpeedMin = MinSpeed;
		Rep_VE_DishSpeedMax = MaxSpeed;
		Rep_VE_DishDurationMin = MinDur;
		Rep_VE_DishDurationMax = MaxDur;
		Rep_VE_DishTargetISM = InISMComponent ? InISMComponent : ISMComponent;
	}

	if (FMassVisualEffectFragment* EffectFrag = GetMutableEffectFragment())
	{
		EffectFrag->bDishRotationEnabled = bEnable;
		if (bEnable)
		{
			EffectFrag->DishSpeedMin = MinSpeed;
			EffectFrag->DishSpeedMax = MaxSpeed;
			EffectFrag->DishDurationMin = MinDur;
			EffectFrag->DishDurationMax = MaxDur;
			EffectFrag->DishCurrentSpeed = 0.f;
			EffectFrag->DishTimeRemaining = 0.f;
			EffectFrag->DishAccumulatedAngle = 0.f;
			EffectFrag->DishTargetISM = InISMComponent ? InISMComponent : ISMComponent;
		}
	}
}

void AMassUnitBase::MulticastMoveISMLinearRelative_Implementation(const FVector& RelativeLocationChange, float InMoveDuration, float InMoveEaseExponent, UInstancedStaticMeshComponent* InISMComponent)
{
	if (FMassVisualTweenFragment* TweenFrag = GetMutableTweenFragment())
	{
		FVector CurrentLoc = GetCurrentLocalVisualLocation(InISMComponent);
		TweenFrag->LocationTween.StartLocation = CurrentLoc;
		TweenFrag->LocationTween.TargetLocation = CurrentLoc + RelativeLocationChange;
		TweenFrag->LocationTween.Duration = InMoveDuration;
		TweenFrag->LocationTween.Elapsed = 0.f;
		TweenFrag->LocationTween.EaseExp = FMath::Max(InMoveEaseExponent, 0.001f);
		TweenFrag->LocationTween.bActive = true;
		TweenFrag->LocationTween.TargetISM = InISMComponent ? InISMComponent : ISMComponent;
	}
}

void AMassUnitBase::MulticastISMTransformSync_Implementation(const FVector& Location, const FRotator& Rotation, const FVector& Scale, UInstancedStaticMeshComponent* InISMComponent)
{
	if (FMassVisualTweenFragment* TweenFrag = GetMutableTweenFragment())
	{
		UInstancedStaticMeshComponent* TargetISM = InISMComponent ? InISMComponent : ISMComponent;

		// Snap location
		TweenFrag->LocationTween.StartLocation = Location;
		TweenFrag->LocationTween.TargetLocation = Location;
		TweenFrag->LocationTween.Duration = 0.f;
		TweenFrag->LocationTween.Elapsed = 0.f;
		TweenFrag->LocationTween.bActive = false;
		TweenFrag->LocationTween.TargetISM = TargetISM;

		// Snap rotation
		TweenFrag->RotationTween.StartRotation = Rotation.Quaternion().GetNormalized();
		TweenFrag->RotationTween.TargetRotation = Rotation.Quaternion().GetNormalized();
		TweenFrag->RotationTween.Duration = 0.f;
		TweenFrag->RotationTween.Elapsed = 0.f;
		TweenFrag->RotationTween.bActive = false;
		TweenFrag->RotationTween.TargetISM = TargetISM;

		// Snap scale
		TweenFrag->ScaleTween.StartScale = Scale;
		TweenFrag->ScaleTween.TargetScale = Scale;
		TweenFrag->ScaleTween.Duration = 0.f;
		TweenFrag->ScaleTween.Elapsed = 0.f;
		TweenFrag->ScaleTween.bActive = false;
		TweenFrag->ScaleTween.TargetISM = TargetISM;
	}

	// Also directly apply to the visual fragment so PlacementProcessor picks it up immediately
	if (FMassUnitVisualFragment* VisualFrag = GetMutableVisualFragment())
	{
		UInstancedStaticMeshComponent* TargetISM = InISMComponent ? InISMComponent : ISMComponent;
		for (FMassUnitVisualInstance& Instance : VisualFrag->VisualInstances)
		{
			if (!Instance.TemplateISM.IsValid()) continue;
			if (Instance.TemplateISM == TargetISM)
			{
				FTransform NewTransform;
				NewTransform.SetLocation(Location);
				NewTransform.SetRotation(Rotation.Quaternion().GetNormalized());
				NewTransform.SetScale3D(Scale);
				Instance.CurrentRelativeTransform = NewTransform;
			}
		}
	}

	// Mark transform dirty so PlacementProcessor updates this frame
	FMassEntityManager* EntityManager;
	FMassEntityHandle EntityHandle;
	if (GetMassEntityData(EntityManager, EntityHandle))
	{
		if (FMassAgentCharacteristicsFragment* CharFrag = EntityManager->GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(EntityHandle))
		{
			CharFrag->bTransformDirty = true;
		}
	}
}

FVector AMassUnitBase::GetCurrentLocalVisualLocation(UInstancedStaticMeshComponent* InISM) const
{
	UInstancedStaticMeshComponent* TemplateISM = InISM ? InISM : ISMComponent;
	UInstancedStaticMeshComponent* TargetISM = nullptr;
	int32 TargetInstIndex = INDEX_NONE;

	if (const FMassUnitVisualFragment* VisualFrag = GetVisualFragment())
	{
		GetMassVisualInstance(TemplateISM, TargetISM, TargetInstIndex);
	}

	// Prioritize Mass Manager Visuals
	if (TargetISM && TargetInstIndex != INDEX_NONE)
	{
		FTransform InstanceXf;
		if (TargetISM->GetInstanceTransform(TargetInstIndex, InstanceXf, /*bWorldSpace*/ false))
		{
			if (!InstanceXf.GetLocation().IsNearlyZero())
			{
				return InstanceXf.GetLocation();
			}
		}

		if (const FMassUnitVisualFragment* VisualFrag = GetVisualFragment())
		{
			for (const FMassUnitVisualInstance& Instance : VisualFrag->VisualInstances)
			{
				if (Instance.TemplateISM == TemplateISM)
				{
					return Instance.BaseOffset.GetLocation();
				}
			}
		}
	}

	if (!bUseSkeletalMovement && TemplateISM)
	{
		if (TemplateISM == ISMComponent && ISMComponent->IsValidInstance(InstanceIndex))
		{
			FTransform InstanceXf;
			ISMComponent->GetInstanceTransform(InstanceIndex, InstanceXf, /*bWorldSpace*/ false);
			return InstanceXf.GetLocation();
		}
		return TemplateISM->GetRelativeLocation();
	}

	if (const USkeletalMeshComponent* SkelMesh = GetMesh())
	{
		return SkelMesh->GetRelativeLocation();
	}

	return GetActorLocation();
}



void AMassUnitBase::MulticastMoveActorLinear_Implementation(UStaticMeshComponent* MeshToMove, const FVector& NewLocation, float InMoveDuration, float InMoveEaseExponent)
{
	if (!MeshToMove)
	{
		return;
	}

	if (InMoveDuration <= 0.f)
	{
		MeshToMove->SetRelativeLocation(NewLocation, /*bSweep*/ false, nullptr, ETeleportType::TeleportPhysics);
		return;
	}

	AMassUnitBase::FStaticMeshMoveTween& Tween = ActiveStaticMeshMoveTweens.FindOrAdd(MeshToMove);
	Tween.Duration = InMoveDuration;
	Tween.Elapsed = 0.f;
	Tween.EaseExp = FMath::Max(InMoveEaseExponent, 0.001f);
	Tween.Start = MeshToMove->GetRelativeLocation();
	Tween.Target = NewLocation;

	// Immediate step and ensure timer running
	StaticMeshMoves_Step();

	const float FrameDt = GetWorld() ? GetWorld()->GetDeltaSeconds() : 0.f;
	const float TimerRate = (FrameDt > 0.f) ? FrameDt : (1.f / 60.f);
	if (!GetWorldTimerManager().IsTimerActive(StaticMeshMoveTimerHandle))
	{
		GetWorldTimerManager().SetTimer(StaticMeshMoveTimerHandle, this, &AMassUnitBase::StaticMeshMoves_Step, TimerRate, true);
	}
}

void AMassUnitBase::StaticMeshMoves_Step()
{
	if (ActiveStaticMeshMoveTweens.Num() == 0)
	{
		GetWorldTimerManager().ClearTimer(StaticMeshMoveTimerHandle);
		return;
	}

	const float Dt = GetWorld() ? GetWorld()->GetDeltaSeconds() : 0.f;

	TArray<TWeakObjectPtr<UStaticMeshComponent>> ToRemove;
	for (auto& Pair : ActiveStaticMeshMoveTweens)
	{
		TWeakObjectPtr<UStaticMeshComponent> WeakComp = Pair.Key;
		FStaticMeshMoveTween& Tween = Pair.Value;

		UStaticMeshComponent* Comp = WeakComp.Get();
		if (!Comp)
		{
			ToRemove.Add(WeakComp);
			continue;
		}

		Tween.Elapsed += Dt;
		float Alpha = (Tween.Duration > 0.f) ? FMath::Clamp(Tween.Elapsed / Tween.Duration, 0.f, 1.f) : 1.f;
		if (!FMath::IsNearlyEqual(Tween.EaseExp, 1.f))
		{
			Alpha = FMath::Pow(Alpha, Tween.EaseExp);
		}

		const FVector NewLocal = FMath::Lerp(Tween.Start, Tween.Target, Alpha);
		Comp->SetRelativeLocation(NewLocal, /*bSweep*/ false, nullptr, ETeleportType::TeleportPhysics);

		if (Alpha >= 1.f)
		{
			Comp->SetRelativeLocation(Tween.Target, /*bSweep*/ false, nullptr, ETeleportType::TeleportPhysics);
			ToRemove.Add(WeakComp);
		}
	}

	for (const auto& Key : ToRemove)
	{
		ActiveStaticMeshMoveTweens.Remove(Key);
	}

	if (ActiveStaticMeshMoveTweens.Num() == 0)
	{
		GetWorldTimerManager().ClearTimer(StaticMeshMoveTimerHandle);
	}
}

void AMassUnitBase::MulticastScaleISMLinear_Implementation(const FVector& NewScale, float InScaleDuration, float InScaleEaseExponent, UInstancedStaticMeshComponent* InISMComponent)
{
	if (FMassVisualTweenFragment* TweenFrag = GetMutableTweenFragment())
	{
		TweenFrag->ScaleTween.StartScale = GetCurrentLocalVisualScale(InISMComponent);
		TweenFrag->ScaleTween.TargetScale = NewScale;
		TweenFrag->ScaleTween.Duration = InScaleDuration;
		TweenFrag->ScaleTween.Elapsed = 0.f;
		TweenFrag->ScaleTween.EaseExp = FMath::Max(InScaleEaseExponent, 0.001f);
		TweenFrag->ScaleTween.bActive = true;
		TweenFrag->ScaleTween.TargetISM = InISMComponent ? InISMComponent : ISMComponent;
	}
}

FVector AMassUnitBase::GetCurrentLocalVisualScale(UInstancedStaticMeshComponent* InISM) const
{
	UInstancedStaticMeshComponent* TemplateISM = InISM ? InISM : ISMComponent;
	UInstancedStaticMeshComponent* TargetISM = nullptr;
	int32 TargetInstIndex = INDEX_NONE;

	if (const FMassUnitVisualFragment* VisualFrag = GetVisualFragment())
	{
		GetMassVisualInstance(TemplateISM, TargetISM, TargetInstIndex);
	}

	// Prioritize Mass Manager Visuals
	if (TargetISM && TargetInstIndex != INDEX_NONE)
	{
		FTransform InstanceXf;
		if (TargetISM->GetInstanceTransform(TargetInstIndex, InstanceXf, /*bWorldSpace*/ false))
		{
			if (!InstanceXf.GetScale3D().IsNearlyZero())
			{
				return InstanceXf.GetScale3D();
			}
		}

		if (const FMassUnitVisualFragment* VisualFrag = GetVisualFragment())
		{
			for (const FMassUnitVisualInstance& Instance : VisualFrag->VisualInstances)
			{
				if (Instance.TemplateISM == TemplateISM)
				{
					return Instance.BaseOffset.GetScale3D();
				}
			}
		}
	}

	if (!bUseSkeletalMovement && TemplateISM)
	{
		if (TemplateISM == ISMComponent && ISMComponent->IsValidInstance(InstanceIndex))
		{
			FTransform InstanceXf;
			ISMComponent->GetInstanceTransform(InstanceIndex, InstanceXf, /*bWorldSpace*/ false);
			return InstanceXf.GetScale3D();
		}
		return TemplateISM->GetRelativeScale3D();
	}

	if (const USkeletalMeshComponent* SkelMesh = GetMesh())
	{
		return SkelMesh->GetRelativeScale3D();
	}

	return GetActorScale3D();
}



void AMassUnitBase::MulticastScaleActorLinear_Implementation(UStaticMeshComponent* MeshToScale, const FVector& NewScale, float InScaleDuration, float InScaleEaseExponent)
{
	if (!MeshToScale)
	{
		return;
	}

	if (InScaleDuration <= 0.f)
	{
		MeshToScale->SetRelativeScale3D(NewScale);
		return;
	}

	AMassUnitBase::FStaticMeshScaleTween& Tween = ActiveStaticMeshScaleTweens.FindOrAdd(MeshToScale);
	Tween.Duration = InScaleDuration;
	Tween.Elapsed = 0.f;
	Tween.EaseExp = FMath::Max(InScaleEaseExponent, 0.001f);
	Tween.Start = MeshToScale->GetRelativeScale3D();
	Tween.Target = NewScale;

	// Immediate step and ensure timer running
	StaticMeshScales_Step();

	const float FrameDt = GetWorld() ? GetWorld()->GetDeltaSeconds() : 0.f;
	const float TimerRate = (FrameDt > 0.f) ? FrameDt : (1.f / 60.f);
	if (!GetWorldTimerManager().IsTimerActive(StaticMeshScaleTimerHandle))
	{
		GetWorldTimerManager().SetTimer(StaticMeshScaleTimerHandle, this, &AMassUnitBase::StaticMeshScales_Step, TimerRate, true);
	}
}

void AMassUnitBase::StaticMeshScales_Step()
{
	if (ActiveStaticMeshScaleTweens.Num() == 0)
	{
		GetWorldTimerManager().ClearTimer(StaticMeshScaleTimerHandle);
		return;
	}

	const float Dt = GetWorld() ? GetWorld()->GetDeltaSeconds() : 0.f;

	TArray<TWeakObjectPtr<UStaticMeshComponent>> ToRemove;
	for (auto& Pair : ActiveStaticMeshScaleTweens)
	{
		TWeakObjectPtr<UStaticMeshComponent> WeakComp = Pair.Key;
		FStaticMeshScaleTween& Tween = Pair.Value;

		UStaticMeshComponent* Comp = WeakComp.Get();
		if (!Comp)
		{
			ToRemove.Add(WeakComp);
			continue;
		}

		Tween.Elapsed += Dt;
		float Alpha = (Tween.Duration > 0.f) ? FMath::Clamp(Tween.Elapsed / Tween.Duration, 0.f, 1.f) : 1.f;
		if (!FMath::IsNearlyEqual(Tween.EaseExp, 1.f))
		{
			Alpha = FMath::Pow(Alpha, Tween.EaseExp);
		}

		const FVector NewLocal = FMath::Lerp(Tween.Start, Tween.Target, Alpha);
		Comp->SetRelativeScale3D(NewLocal);

		if (Alpha >= 1.f)
		{
			Comp->SetRelativeScale3D(Tween.Target);
			ToRemove.Add(WeakComp);
		}
	}

	for (const auto& Key : ToRemove)
	{
		ActiveStaticMeshScaleTweens.Remove(Key);
	}

	if (ActiveStaticMeshScaleTweens.Num() == 0)
	{
		GetWorldTimerManager().ClearTimer(StaticMeshScaleTimerHandle);
		GetWorldTimerManager().ClearTimer(NiagaraRotateTimerHandle);
	}
}


void AMassUnitBase::MulticastPulsateISMScale_Implementation(const FVector& InMinScale, const FVector& InMaxScale, float TimeMinToMax, bool bEnable, UInstancedStaticMeshComponent* InISMComponent)
{
	if (HasAuthority())
	{
		if (bEnable) Rep_VE_ActiveEffects |= (1 << 0);
		else Rep_VE_ActiveEffects &= ~(1 << 0);
		Rep_VE_PulsateMinScale = InMinScale;
		Rep_VE_PulsateMaxScale = InMaxScale;
		Rep_VE_PulsateHalfPeriod = TimeMinToMax;
		Rep_VE_PulsateTargetISM = InISMComponent ? InISMComponent : ISMComponent;
	}

	if (FMassVisualEffectFragment* EffectFrag = GetMutableEffectFragment())
	{
		EffectFrag->bPulsateEnabled = bEnable;
		EffectFrag->PulsateMinScale = InMinScale;
		EffectFrag->PulsateMaxScale = InMaxScale;
		EffectFrag->PulsateHalfPeriod = TimeMinToMax;
		EffectFrag->PulsateElapsed = 0.f;
		EffectFrag->PulsateTargetISM = InISMComponent ? InISMComponent : ISMComponent;
	}
}
