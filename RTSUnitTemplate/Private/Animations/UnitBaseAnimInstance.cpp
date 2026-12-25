// Copyright 2022 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.


#include "Animations/UnitBaseAnimInstance.h"
#include "Core/RTSLog.h"

#include "Characters/Unit/SpeakingUnit.h"
#include "Characters/Unit/UnitBase.h"
#include "Characters/Unit/SpeakingUnit.h"
#include "Core/UnitData.h"
#include "Net/UnrealNetwork.h"
#include "Animation/AnimMontage.h"
#include "MassEntitySubsystem.h"
#include "MassMovementFragments.h" // LUX-ANPASSUNG (16.08.2026): FMassVelocityFragment for MassSpeed
#include "Mass/MassActorBindingComponent.h"
#include "Animations/UnitAnimationProcessor.h"   // RTSDiagIsSelected
#include "HAL/IConsoleManager.h"

/**
  * Comparison measurement Soldier vs. MassShooter.
  *
  * Three explanations for "a mix of shooting and idle animation" could not be told apart:
  * wrong blend points, wrong move direction, or a state that toggles too quickly.
  * The line shows all three quantities side by side - then the measurement decides.
  */
static TAutoConsoleVariable<int32> CVarRTS_AnimBlendDiag(
	TEXT("rts.anim.blend.diag"),
	0,
	TEXT("1 = protokolliert Zustand, Mischpunkte, Tempo und Richtung je Einheit."),
	ECVF_Default);
#include "MassExecutionContext.h"
#include "Components/SkeletalMeshComponent.h"
#include "Animation/AnimMontage.h"

UUnitBaseAnimInstance::UUnitBaseAnimInstance() {
	CharAnimState = UnitData::Idle;
}


void UUnitBaseAnimInstance::NativeInitializeAnimation()
{
	Super::NativeInitializeAnimation();
}

void UUnitBaseAnimInstance::GetLifetimeReplicatedProps(TArray< FLifetimeProperty > & OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(UUnitBaseAnimInstance, AnimDataTable);
}

void UUnitBaseAnimInstance::NativeUpdateAnimation(float Deltaseconds)
{
	Super::NativeUpdateAnimation(Deltaseconds);
	/*
	ControlTimer += Deltaseconds;
	if(ControlTimer < UpdateTime) return;
	ControlTimer = 0.f;
	*/
	AActor* OwningActor = GetOwningActor();

	// Only recomputed for real units (below). A replay stand-in sets speed and
	// validity from outside - cleared here, its AnimBP never saw a valid velocity.
	if (Cast<AUnitBase>(OwningActor))
	{
		bMassSpeedValid = false;
	}

	if (OwningActor != nullptr) {
		AUnitBase* UnitBase = Cast<AUnitBase>(OwningActor);
		if (UnitBase != nullptr && UnitBase->IsOnViewport) {

			if (UnitBase->MassActorBindingComponent)
			{
				const FMassEntityHandle Entity = UnitBase->MassActorBindingComponent->GetEntityHandle();
				if (Entity.IsValid())
				{
					UWorld* World = UnitBase->GetWorld();
					UMassEntitySubsystem* EntitySubsystem = World ? World->GetSubsystem<UMassEntitySubsystem>() : nullptr;
					if (EntitySubsystem)
					{
						const FMassEntityManager& EntityManager = EntitySubsystem->GetEntityManager();
						if (EntityManager.IsEntityValid(Entity))
						{
							FUnitAnimationFragment* AnimFrag = EntityManager.GetFragmentDataPtr<FUnitAnimationFragment>(Entity);
							if (AnimFrag)
							{
								BlendPoint_1 = AnimFrag->TargetBlendPoint_1;
								BlendPoint_2 = AnimFrag->TargetBlendPoint_2;
								CurrentBlendPoint_1 = AnimFrag->CurrentBlendPoint_1;
								CurrentBlendPoint_2 = AnimFrag->CurrentBlendPoint_2;
								TransitionRate_1 = AnimFrag->TransitionRate_1;
								TransitionRate_2 = AnimFrag->TransitionRate_2;
								Resolution_1 = AnimFrag->Resolution_1;
								Resolution_2 = AnimFrag->Resolution_2;
								Sound = AnimFrag->Sound;
								ContinuousPlayRate = AnimFrag->PlayRate;
								ContinuousAnimationPosition = AnimFrag->AnimationPosition;

								// ============================================================
								// LUX-ANPASSUNG (16.08.2026) — Mass velocity for the
								// AnimBP. See the comment on MassSpeed in the .h.
								//
								// Deliberately HERE and not in the UnitAnimationProcessor: its
								// AnimInstance access sits in a branch that only runs on
								// STATE CHANGES (LastProcessedState != CurrentState).
								// Measured, MassSpeed stayed at 0 there although the unit was walking.
								// Per frame it would only work there with an additional
								// GetAnimInstance() + Cast per entity - more expensive than the one
								// fragment lookup here, which moreover only runs for visible units
								// (IsOnViewport). Purely additive.
								// ============================================================
								if (const FMassVelocityFragment* VelFrag =
									EntityManager.GetFragmentDataPtr<FMassVelocityFragment>(Entity))
								{
									MassVelocity = VelFrag->Value;
									MassSpeed = MassVelocity.Size2D();
									bMassSpeedValid = true;
								}
								// ===================== ENDE LUX-ANPASSUNG ===================

								/*
								*/
							}
							else
							{
							}
						}
					}
				}
			}

			CharAnimState = UnitBase->GetUnitState();

			// An ability's display state takes precedence while it runs. See
			// AnimStateOverride in the .h - the unit's real state stays untouched.
			bool bStateBlendPointPriority = false;
			float StateBlendPointPriority_1 = 0.f;
			float StateBlendPointPriority_2 = 0.f;
			if (AnimStateOverride != UnitData::None)
			{
				const UWorld* OverrideWorld = UnitBase->GetWorld();
				if (OverrideWorld && OverrideWorld->GetTimeSeconds() <= AnimStateOverrideUntil)
				{
					CharAnimState = AnimStateOverride;

					// The BLEND POINTS must come along - otherwise the precedence has no effect.
					//
					// Measured (26.09.2026): the blend points come from UUnitAnimationProcessor
					// from the row of the REAL state. If the unit is on Idle, those are
					// (25, 75). A merely rewritten CharAnimState then makes the
					// attack state sample BS_Wraith at (25, 75) - that is where
					// Idle_NonCombat lies, not Fire_A_Slow at (25, 25). That produces the reported
					// "mix of shooting and idle animation".
					//
					// With the WeaponModule character the REAL state changes, so the
					// processor sets the attack row there and it looks right.
					if (AnimDataTable)
					{
						for (const TPair<FName, uint8*>& ListEntry : AnimDataTable->GetRowMap())
						{
							const FUnitAnimData* TableRow = reinterpret_cast<const FUnitAnimData*>(ListEntry.Value);
							if (TableRow && TableRow->AnimState == AnimStateOverride)
							{
								// ONLY the state values - CurrentBlendPoint belongs to the legs.
								StateBlendPointPriority_1 = TableRow->BlendPoint_1;
								StateBlendPointPriority_2 = TableRow->BlendPoint_2;
								bStateBlendPointPriority = true;
								break;
							}
						}
					}
				}
				else
				{
					AnimStateOverride = UnitData::None;
				}
			}

			// The display state brings its own state values.
			if (bStateBlendPointPriority)
			{
				CurrentBlendPoint_1 = StateBlendPointPriority_1;
				CurrentBlendPoint_2 = StateBlendPointPriority_2;
			}

			// Full-body death pose: see bIsDeadPose in the .h.
			bIsDeadPose = (CharAnimState == UnitData::Dead);

			// Comparison measurement, see rts.anim.blend.diag.
			if (CVarRTS_AnimBlendDiag.GetValueOnGameThread() != 0)
			{
				++BlendDiagCounter;
			}

			// ================================================================================
			// LUX-ANPASSUNG (26.08.2026) - move direction and speed. See the comment on
			// LocomotionDirection in the .h.
			//
			// Deliberately here and not in the UnitAnimationProcessor: its AnimInstance branch
			// only runs on state changes, but direction and speed need a fresh
			// value every frame. Purely additive - only writes new fields.
			// ================================================================================
			if (bMassSpeedValid && MassSpeed > IdleAnimSpeedThreshold)
			{
				// Rotate the velocity into the unit's local space: X = forward,
				// Y = right. Atan2(Y, X) thus directly gives the angle against the
				// view direction, 0 = forward, +/-180 = backward.
				const FVector LocalVelocity =
					UnitBase->GetMassActorRotation().UnrotateVector(MassVelocity);
				LocomotionDirection = FMath::RadiansToDegrees(
					FMath::Atan2(LocalVelocity.Y, LocalVelocity.X));

				const float Reference = FMath::Max(LocomotionReferenceSpeed, 1.0f);
				LocomotionPlayRate = FMath::Clamp(MassSpeed / Reference,
					LocomotionMinPlayRate, LocomotionMaxPlayRate);
			}
			else
			{
				// When standing don't derive an angle from the residual noise - that would make the
				// legs rotate on the spot. Speed back to neutral.
				LocomotionDirection = 0.0f;
				LocomotionPlayRate = 1.0f;
			}

			// Redirect the blend points to movement - only if explicitly wanted.
			// The value from the fragment was read further up and is deliberately
			// overwritten here; the fragment value is state-based and knows no direction.
			// CORRECTION (26.09.2026): do NOT overwrite in death - otherwise the
			// death animation does not play.
			//
			// The block previously ran every frame and unfiltered. On death
			// UUnitAnimationProcessor sets the blend points from the "Dead" row of
			// DT_UnitAnimData to (100, 0) - but two lines later direction (~0) and
			// speed (0) were written here again. The AnimBP's Dead state thus samples its
			// blendspace at (0,0) instead of (100,0): the death animation exists
			// and is on the right skeleton, it just never gets driven.
			//
			// Only affects units with bUseDirectionalLocomotion - i.e.
			// BP_Soldier_Weapon_AH; on the Xeno AnimBPs the switch is false,
			// which is why their death animation always played.
			//
			// CharAnimState is already fresh here: it is set further up from
			// UnitBase->GetUnitState().
			if (bUseDirectionalLocomotion && CharAnimState != UnitData::Dead)
			{
				// Deliberately NOT CurrentBlendPoint: those are the state values for BS_Wraith.
				// See LocomotionBlendPoint_1 in the .h.
				LocomotionBlendPoint_1 = LocomotionDirection;
				LocomotionBlendPoint_2 = bMassSpeedValid ? MassSpeed : 0.0f;
			}

			// Diagnostics: once per unit on the transition into death. Shows whether the
			// blend points of the Dead row now really stay.
			if (CharAnimState == UnitData::Dead && !bDeathMixPointsReported)
			{
				bDeathMixPointsReported = true;
			}
			// ===================== ENDE LUX-ANPASSUNG (26.08.2026) ==========================

			// If the unit is standing, it also looks standing - even if its state says walking.
			//
			// Run/Chase/PatrolRandom and the GoTo states stay active while the unit
			// stands still: pathfinding is running, the target is reached, or the path is blocked.
			// The AnimBP still showed the walk animation - running on the spot. Only the
			// display reported to the AnimBP is changed, the unit's state stays untouched.
			bool bOnIdleCorrected = false;

			// Only correct if the actor REALLY is not moving either.
			//
			// The velocity fragment is zero on the client even when the unit is pulled not by
			// its own mover but by the server position (pathfinding,
			// distance brake). The unit then moved in the idle pose - reported
			// 04.11.2026 as "units sliding". Only the displacement tells whether it really stands.
			// Running on the spot (fragment > 0, unit jittering) is still caught by
			// UUnitAnimationProcessor via its net window.
			const FVector GlidePose = UnitBase->GetActorLocation();
			const float GlideSpeed = (bGlidePoseValid && Deltaseconds > KINDA_SMALL_NUMBER)
				? FVector::Dist2D(GlidePose, GlideLastPose) / Deltaseconds : 0.f;
			GlideLastPose = GlidePose;
			bGlidePoseValid = true;
			constexpr float GlideThreshold = 40.f;

			if (bMassSpeedValid && MassSpeed <= IdleAnimSpeedThreshold && GlideSpeed <= GlideThreshold)
			{
				switch (CharAnimState.GetValue())
				{
				case UnitData::Run:
				case UnitData::Chase:
				case UnitData::Patrol:
				case UnitData::PatrolRandom:
				case UnitData::GoToBase:
				case UnitData::GoToBuild:
				case UnitData::GoToResourceExtraction:
					CharAnimState = UnitData::Idle;
					bOnIdleCorrected = true;
					break;
				default:
					break;
				}
			}

			// The blend points MUST come along, otherwise the correction above has no effect.
			//
			// Checked on the AnimBP on 14.09.2026: the General state of BP_UnitBaseAnimVector
			// contains exactly three nodes - CurrentBlendPoint_1 on X, CurrentBlendPoint_2 on Y,
			// and the blendspace. CharAnimState does NOT appear in it. So the walk pose depends
			// solely on the blend points; a rewritten CharAnimState changes nothing about it.
			// In blendspace BS_Vector (25,75) is Idle_NonCombat and (75,75) is Jog_Fwd.
			//
			// Measured it looked like this:
			//   [AnimUebergabe] V0 Aktor=6 Anzeige=0 Tempo=4.0 | Ziel=(75.0,75.0) Jetzt=(75.0,75.0)
			// So the display already said Idle, but the blend points still said walking - and
			// what is in the blend points is what gets played.
			//
			// The reason for the gap: the blend points are set by UUnitAnimationProcessor, and
			// its standstill detection requires 0.5 s of continuously measured standstill. The
			// detection here, in contrast, works immediately on the velocity fragment. In the
			// window between the two they contradict each other - and the blend points win.
			//
			// So take the same row here from which the unit otherwise gets its
			// values: the Idle row of its own animation table. No fixed numbers, so that
			// units with a different blendspace stay correct.
			if (bOnIdleCorrected && AnimDataTable)
			{
				static const FString Context(TEXT("UnitBaseAnimInstance Idle"));
				if (const FUnitAnimData* IdleRow = AnimDataTable->FindRow<FUnitAnimData>(FName("Idle"), Context, false))
				{
					BlendPoint_1 = IdleRow->BlendPoint_1;
					BlendPoint_2 = IdleRow->BlendPoint_2;
					CurrentBlendPoint_1 = IdleRow->BlendPoint_1;
					CurrentBlendPoint_2 = IdleRow->BlendPoint_2;
				}
			}
			// ================================================================================
			// During a cast with a running montage the montage wins.
			//
			// In the AnimGraph the locomotion blendspace and montage slot sit side by side in a
			// LayeredBoneBlend. If the walk animation keeps running, it overlays the montage in
			// all bones not in the layer - on reload you then saw the walking
			// motion again. The unit CAN'T move during the cast anyway, so
			// the movement side is shut down here.
			//
			// Deliberately tied to the casting state and not to "any montage":
			// shooting also runs via a montage, but may happen while walking.
			// ================================================================================
			// [AnimUebergabe] - the LAST link of the chain, every 2 s per unit.
			//
			// Up to here, as of 14.09.2026, everything is proven correct: the fragment delivers the
			// Idle row (25,75), LastProcessedState is Idle, the crossfade has
			// completed, and the correction above also sets CharAnimState to Idle.
			// Still the walk animation runs. What is printed here is exactly what the
			// AnimBP gets - if it says Idle and it still walks, the problem is in the AnimBP graph.
			{
				static TMap<TWeakObjectPtr<AUnitBase>, float> NextOutput;
				const float NowSeconds = UnitBase->GetWorld() ? UnitBase->GetWorld()->GetTimeSeconds() : 0.f;
				float& Due = NextOutput.FindOrAdd(UnitBase);
				// Since 16.09.2026 by default ONLY for the selected unit (switch
				// RTS.StandDiagNurAuswahl, shared with [StandDiag] in the processor). In return more frequent:
				// for a single unit a half-second tick costs nothing and shows
				// the progression, instead of only a snapshot every 2 s.
				static IConsoleVariable* CVarSelectionOnly =
					IConsoleManager::Get().FindConsoleVariable(TEXT("RTS.StandDiagNurAuswahl"));
				const bool bSelectionOnly = !CVarSelectionOnly || CVarSelectionOnly->GetInt() != 0;
				const bool bMayWrite = !bSelectionOnly || RTSDiagIsSelected(UnitBase);
				if (bMayWrite && bMassSpeedValid && MassSpeed <= IdleAnimSpeedThreshold && NowSeconds >= Due)
				{
					Due = NowSeconds + (bSelectionOnly ? 0.5f : 2.f);
				}
			}

			// Only a montage belonging to this skeleton may shut down the locomotion side (10.11.2026).
			// GA_Summon_Parent_AH plays the mannequin montage Manny_Test_Montage on every summon - also
			// on the KrakenBoss. It does not move its skeleton, but still set all blend points to 0:
			// the boss stood in the idle pose for the whole cast ("stuck"). Without a matching montage the
			// casting state now shows its row from the animation table.
			const UAnimMontage* ActiveMontage = GetCurrentActiveMontage();
			const bool bMontageFits = ActiveMontage && ActiveMontage->GetSkeleton() == CurrentSkeleton;
			if (CharAnimState == UnitData::Casting && bMontageFits)
			{
				if (!bMontageHaltActive)
				{
					bMontageHaltActive = true;
				}
				CharAnimState = UnitData::Idle;
				LocomotionDirection = 0.0f;
				LocomotionPlayRate = 1.0f;
				CurrentBlendPoint_1 = 0.0f;
				CurrentBlendPoint_2 = 0.0f;
				BlendPoint_1 = 0.0f;
				BlendPoint_2 = 0.0f;
				MassSpeed = 0.0f;
			}
			else if (bMontageHaltActive)
			{
				bMontageHaltActive = false;
			}

			// SetBlendPoints(UnitBase, Deltaseconds); // Processor handles this now

			if(LastAnimState != CharAnimState)
			{
				SoundTimer = 0.f;
				LastAnimState = CharAnimState;

				// Sound is now set in the fragment via the UnitAnimationProcessor.
			}
			
			if(Sound && UnitBase)
			{
				if(SoundTimer == 0.f)
					UGameplayStatics::PlaySoundAtLocation(UnitBase, Sound, UnitBase->GetMassActorLocation(), 1.f);

				SoundTimer += Deltaseconds;
				
			}
		}
	}
}


void UUnitBaseAnimInstance::SetBlendPoints(AUnitBase* Unit, float Deltaseconds)
{
	TEnumAsByte<UnitData::EState> AnimState = Unit->GetUnitState();
	
	if (AnimDataTable)
	{
		for(auto it : AnimDataTable->GetRowMap())
		{
			FString Key = it.Key.ToString();
			UnitAnimData = reinterpret_cast<FUnitAnimData*>(it.Value);
			if(UnitAnimData->AnimState == AnimState && UnitAnimData->AnimState != UnitData::Speaking)
			{
				BlendPoint_1 = UnitAnimData->BlendPoint_1;
				BlendPoint_2 = UnitAnimData->BlendPoint_2;
				TransitionRate_1 = UnitAnimData->TransitionRate_1;
				TransitionRate_2 = UnitAnimData->TransitionRate_2;
				Resolution_1 = UnitAnimData->Resolution_1;
				Resolution_2 = UnitAnimData->Resolution_2;
				Sound = UnitAnimData->Sound;
			}else
			{
				ASpeakingUnit* SpeakingUnit = Cast<ASpeakingUnit>(Unit);

				if(SpeakingUnit && SpeakingUnit->SpeechBubble)
				{
					SpeakingUnit->SpeechBubble->AnimationTime += Deltaseconds;
					if(SpeakingUnit->SpeechBubble->AnimationTime <= SpeakingUnit->SpeechBubble->MaxAnimationTime)
					{
						BlendPoint_1 = SpeakingUnit->SpeechBubble->BlendPoint_1;
						BlendPoint_2 = SpeakingUnit->SpeechBubble->BlendPoint_2;
					}else
					{
						BlendPoint_1 = UnitAnimData->BlendPoint_1;
						BlendPoint_2 = UnitAnimData->BlendPoint_2;
					}
					

					TransitionRate_1 = UnitAnimData->TransitionRate_1;
					TransitionRate_2 = UnitAnimData->TransitionRate_2;
					Resolution_1 = UnitAnimData->Resolution_1;
					Resolution_2 = UnitAnimData->Resolution_2;
				}
			}
		}
		
		
	}

}

void UUnitBaseAnimInstance::SetAnimStateOverride(TEnumAsByte<UnitData::EState> NewState, float DurationSeconds)
{
	AnimStateOverride = NewState;
	const UWorld* World = GetWorld();
	AnimStateOverrideUntil = (World ? World->GetTimeSeconds() : 0.f) + FMath::Max(0.f, DurationSeconds);
}
