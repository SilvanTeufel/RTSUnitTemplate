// Copyright 2023 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "GAS/GameplayAbilityBase.h"
#include "Core/RTSLog.h"
#include "Core/RTSSupplyMeasurement.h"
#include "Controller/PlayerController/ControllerBase.h"
#include "GAS/AttributeSetBase.h"
#include "System/StoryTriggerQueueSubsystem.h"
#include "Engine/GameInstance.h"

#include "Characters/Unit/UnitBase.h"
#include "Characters/Unit/MassUnitBase.h" // SwitchEntityTag
#include "Characters/Unit/BuildingBase.h" // UnlockedByExtensionClass
#include "GameModes/RTSGameModeBase.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Engine/Engine.h"
#include "EngineUtils.h"
#include "AbilitySystemInterface.h"
#include "AbilitySystemComponent.h"
#include "GameplayEffect.h"
#include "GameplayAbilitySpec.h"
#include "Abilities/GameplayAbilityTypes.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "Engine/EngineTypes.h"
#include "Kismet/GameplayStatics.h"
#include "Animation/AnimInstance.h" // LUX-ANPASSUNG (28.08.2026): montage diagnostic
#include "Animation/AnimMontage.h"
#include "GameFramework/PlayerController.h"
#include "Controller/PlayerController/ExtendedControllerBase.h"
#include "Controller/PlayerController/CameraControllerBase.h" // LUX-ANPASSUNG (16.08.2026): for the direct-control exception with FMassStopWhileAimingTag
#include "Characters/Unit/SpawnerUnit.h"
#include "AI/RLAgent.h"
#include "Characters/Unit/GASUnit.h"
#include "Actors/AbilityIndicator.h"
#include "GameFramework/PlayerState.h"
#include "GameModes/ResourceGameMode.h"
#include "GameStates/UpgradeGameState.h"
#include "MassEntitySubsystem.h"
#include "Mass/UnitMassTag.h"
#include "Mass/Abilities/CastingFallBackProcessor.h"
#include "MassCommonFragments.h"

// Static registry of disabled ability keys per team
static TMap<int32, TSet<FString>> GDisabledAbilityKeysByTeam;
// Static registry of FORCE-enabled ability keys per team (overrides per-ability bDisabled)
static TMap<int32, TSet<FString>> GForceEnabledAbilityKeysByTeam;

// Per-owner (per ASC) registries to enable/disable by key without relying on instancing
static TMap<TWeakObjectPtr<UAbilitySystemComponent>, TSet<FString>> GDisabledAbilityKeysByOwner;
static TMap<TWeakObjectPtr<UAbilitySystemComponent>, TSet<FString>> GForceEnabledAbilityKeysByOwner;

// Registry of executed ability classes within the current play session
static TSet<TWeakObjectPtr<UClass>> GExecutedAbilityClasses;

struct FUpgradeData
{
	TSubclassOf<UGameplayEffect> UpgradeEffect;
	FGameplayTag Tag;
	int32 ExecutionCount = 1;

	bool operator==(const FUpgradeData& Other) const
	{
		return UpgradeEffect == Other.UpgradeEffect && Tag == Other.Tag;
	}
};

static TMap<int32, TArray<FUpgradeData>> GActiveUpgradesByTeam;

// Ensure static registries are cleared between play sessions (PIE/Standalone)
namespace
{
	struct FAbilityKeyGateSessionReset
	{
		FDelegateHandle PostWorldInitHandle;
		FDelegateHandle CleanupHandle;

		FAbilityKeyGateSessionReset()
		{
			PostWorldInitHandle = FWorldDelegates::OnPostWorldInitialization.AddStatic(&FAbilityKeyGateSessionReset::HandlePostWorldInit);
			CleanupHandle = FWorldDelegates::OnWorldCleanup.AddStatic(&FAbilityKeyGateSessionReset::HandleWorldCleanup);
		}

		~FAbilityKeyGateSessionReset()
		{
			FWorldDelegates::OnPostWorldInitialization.Remove(PostWorldInitHandle);
			FWorldDelegates::OnWorldCleanup.Remove(CleanupHandle);
		}

		static void ResetAll(const UWorld* World, const TCHAR* Reason)
		{
			GDisabledAbilityKeysByTeam.Reset();
			GForceEnabledAbilityKeysByTeam.Reset();
			GDisabledAbilityKeysByOwner.Reset();
			GForceEnabledAbilityKeysByOwner.Reset();
			GExecutedAbilityClasses.Reset();
			GActiveUpgradesByTeam.Reset();
		}

		static void HandlePostWorldInit(UWorld* World, const UWorld::InitializationValues IVS)
		{
			if (!World) return;
			const EWorldType::Type WT = World->WorldType;
			if (WT == EWorldType::PIE || WT == EWorldType::Game)
			{
				ResetAll(World, TEXT("PostWorldInitialization"));
			}
		}

		static void HandleWorldCleanup(UWorld* World, bool bSessionEnded, bool bCleanupResources)
		{
			if (!World) return;
			const EWorldType::Type WT = World->WorldType;
			if (WT == EWorldType::PIE || WT == EWorldType::Game)
			{
				ResetAll(World, TEXT("WorldCleanup"));
			}
		}
	};

	static FAbilityKeyGateSessionReset GAbilityKeyGateSessionReset;

	static void SyncTeamAbilityKeyToggle_Server(int32 TeamId, const FString& Key, bool bEnable)
	{
		if (!GEngine) return;
		for (const FWorldContext& Context : GEngine->GetWorldContexts())
		{
			UWorld* World = Context.World();
			if (World && (World->IsNetMode(NM_DedicatedServer) || World->IsNetMode(NM_ListenServer)))
			{
				for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
				{
					ACustomControllerBase* CustomPC = Cast<ACustomControllerBase>(It->Get());
					if (CustomPC && CustomPC->SelectableTeamId == TeamId)
					{
						CustomPC->Client_ApplyTeamAbilityKeyToggle(TeamId, Key, bEnable);
					}
				}
			}
		}
	}
}

UGameplayAbilityBase::UGameplayAbilityBase()
{
	bExecuteOnPressed = false;
	bIsContinuousAbility = false;
	UpdateTooltipText();
}

void UGameplayAbilityBase::OnAbilityMouseHit_Implementation(const FHitResult& InHitResult)
{
	// Default no-op implementation; abilities can override
}

void UGameplayAbilityBase::ActivateAbility(const FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo, const FGameplayAbilityActivationInfo ActivationInfo, const FGameplayEventData* TriggerEventData)
{
	// Every activation starts without a handed-over supply.
	//
	// Important with InstancedPerActor: the same ability instance is reused, a leftover from
	// the previous activation would otherwise wrongly suppress the next refund.
	bSupplyHandedOverToUnit = false;

	// Montage of this ability (e.g. a boss war cry) - replicated via GAS, see PlayMontageOnAvatar.
	if (ActivationMontage)
	{
		PlayMontageOnAvatar(ActivationMontage, ActivationMontagePlayRate);
	}

	// Mark this ability class as executed in this play session (exact class type)
	if (UClass* ThisClass = GetClass())
	{
		GExecutedAbilityClasses.Add(ThisClass);

		// Remember the ability on the unit: a work area spawned by it takes this over as its drop ability.
		if (ActorInfo)
		{
			if (AWorkingUnitBase* WorkingUnit = Cast<AWorkingUnitBase>(ActorInfo->AvatarActor.Get()))
			{
				WorkingUnit->LastActivatedAbilityClass = ThisClass;
			}
		}
	}

	if (UWorld* World = GetWorld())
	{
		ActivationStartTime = World->GetTimeSeconds();
		World->GetTimerManager().ClearTimer(AutoCancelTimer);
		if (AutoCancelAfterSeconds > 0.f && ActorInfo && ActorInfo->IsNetAuthority())
		{
			World->GetTimerManager().SetTimer(AutoCancelTimer, this, &UGameplayAbilityBase::CheckAutoCancel, AutoCancelAfterSeconds, false);
		}
	}


	if (bRotateUnitsToMouse)
	{
		if (ActorInfo && ActorInfo->IsNetAuthority())
		{
			if (AUnitBase* Unit = Cast<AUnitBase>(ActorInfo->OwnerActor.Get()))
			{
				if (ASpawnerUnit* SpawnerUnit = Cast<ASpawnerUnit>(Unit))
				{
					if (APlayerController* PC = ActorInfo->PlayerController.Get())
					{
						if (PC->PlayerState)
						{
							SpawnerUnit->ActiveRotationPlayerId = PC->PlayerState->GetPlayerId();
						}
					}
				}
				
				if (UMassEntitySubsystem* MassSubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>())
				{
					if (Unit->MassActorBindingComponent)
					{
						FMassEntityHandle Entity = Unit->MassActorBindingComponent->GetMassEntityHandle();
						if (Entity.IsValid())
						{
							FMassEntityManager& EntityManager = MassSubsystem->GetMutableEntityManager();

							// Ensure the tag and fragment for the processor are present
							EntityManager.Defer().AddTag<FMassRotateToMouseTag>(Entity);

							// ================================================================
							// LUX-ANPASSUNG (16.08.2026) â€” movement lock while aiming.
							// Previously FMassRotateToMouseTag itself was the lock. Now
							// every unit additionally carries FMassStopWhileAimingTag - except the
							// directly controlled CameraUnit, whose ability allows movement
							// (bStopMovementOnActivation, for the weapon from
							// FWeaponData::bCanFireWhileMoving). For all others the
							// behavior therefore stays exactly as before.
							// ================================================================
							bool bLuxStopWhileAiming = true;
							if (!bStopMovementOnActivation)
							{
								if (UWorld* LuxWorld = Unit->GetWorld())
								{
									for (FConstPlayerControllerIterator It = LuxWorld->GetPlayerControllerIterator(); It; ++It)
									{
										const ACameraControllerBase* LuxPC = Cast<ACameraControllerBase>(It->Get());
										if (LuxPC && LuxPC->bUnitDirectControl && !LuxPC->CameraUnitMouseFollow
											&& LuxPC->CameraUnitWithTag == Unit)
										{
											bLuxStopWhileAiming = false;
											break;
										}
									}
								}
							}
							if (bLuxStopWhileAiming)
							{
								EntityManager.Defer().AddTag<FMassStopWhileAimingTag>(Entity);
							}
							// ===================== ENDE LUX-ANPASSUNG =======================
							if (bIsContinuousAbility)
							{
								if (FMassAIStateFragment* StateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity))
								{
									StateFrag->StateTimerClient = 0.f;
								}
								EntityManager.Defer().AddTag<FMassStateContinuousAttackTag>(Entity);
							}
							if (EntityManager.GetFragmentDataPtr<FMassRotateToMouseFragment>(Entity) == nullptr)
							{
								EntityManager.Defer().AddFragment<FMassRotateToMouseFragment>(Entity);
							}

							if (FTransformFragment* TransformFrag = EntityManager.GetFragmentDataPtr<FTransformFragment>(Entity))
							{
								FTransform& Current = TransformFrag->GetMutableTransform();
								// ISM units: take the position from PositionedTransform, not from the FTransformFragment.
								// Its Z lies lower than the drawn position for ISM units. After a cast,
								// ApplyRunAnimationTag also sets the FRunAnimationTag, which suspends the ActorTransformSyncProcessor (and thus
								// the ground adjustment) for AnimTimeOnRotateFinished - the unit sank into the ground for that long.
								const FMassAgentCharacteristicsFragment* PosFrag = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(Entity);
								Current.SetTranslation((!Unit->bUseSkeletalMovement && PosFrag) ? PosFrag->PositionedTransform.GetLocation() : Unit->GetMassActorLocation());
								Current.SetRotation(Unit->GetMassActorRotation().Quaternion());
								Current.SetScale3D(Unit->GetActorScale3D());

								if (FMassAgentCharacteristicsFragment* CharFrag = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(Entity))
								{
									CharFrag->PositionedTransform = Current;
									CharFrag->bTransformDirty = true;
								}
							}
						}
					}
				}
			}
		}
	}

	// NOTE: the bUseCastingFallbackProcessor block used to sit here. It has to run after the
	// bStopMovementOnActivation block below (that one ends with SetUnitState(Idle) and would otherwise
	// overwrite the Casting actor state) AND after Super::ActivateAbility(), so the Blueprint can still
	// see the pre-cast UnitState. It now lives below the Super call.

	// Beside the slot the unit keeps doing what it does (a building keeps producing) - no stop, no state change.
	if (bStopMovementOnActivation && !bRunsBesideAbilitySlot && ActorInfo && ActorInfo->IsNetAuthority())
	{
		if (AUnitBase* Unit = Cast<AUnitBase>(ActorInfo->OwnerActor.Get()))
		{
			if (Unit->MassActorBindingComponent)
			{
				FMassEntityHandle Entity = Unit->MassActorBindingComponent->GetMassEntityHandle();
				if (Entity.IsValid())
				{
					if (UMassEntitySubsystem* MassSubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>())
					{
						FMassEntityManager& EntityManager = MassSubsystem->GetMutableEntityManager();
						const FVector CurrentLocation = Unit->GetMassActorLocation();

						// 1. StoredLocation for the idle system to keep the unit there
						if (FMassAIStateFragment* StateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity))
						{
							StateFrag->StoredLocation = CurrentLocation;
						}

						// 2. Clear current move target (speed 0)
						if (FMassMoveTargetFragment* MoveTarget = EntityManager.GetFragmentDataPtr<FMassMoveTargetFragment>(Entity))
						{
							StopMovement(*MoveTarget, GetWorld());
						}
                        
						// 3. Set state to Idle to sync animations.
						//    NEVER clobber a running cast. Blueprints gate re-activation on
						//    "UnitState != Casting" (GA_DropReactor_Parent_AH, GA_UpReactor*, GA_Siege_Tank_AH,
						//    GA_UnSiege_Tank_AH, GA_BuildUnit_Parent_AH). This block runs BEFORE
						//    Super::ActivateAbility(), so overwriting Casting with Idle here made that gate
						//    pass on every re-press: the Blueprint restarted its move and SwitchEntityTag
						//    zeroed StateFrag->StateTimer, i.e. the cast restarted from 0 on every press.
						//    Leaving the Casting state intact lets the Blueprint take its else branch and
						//    the running cast finishes undisturbed.
						if (Unit->GetUnitState() != UnitData::Casting)
						{
							Unit->SetUnitState(UnitData::Idle);
						}
					}
				}
			}
		}
	}
	
	// NOTE: the bUseCastingFallbackProcessor block used to sit here, and later just above
	// Super::ActivateAbility(). It now runs AFTER Super - see the block below the Super call.


	Super::ActivateAbility(Handle, ActorInfo, ActivationInfo, TriggerEventData);

	// Enter the Casting state EXCLUSIVELY. This used to be a bare Defer().AddTag<FMassStateCastingTag>,
	// which left the unit's previous state tag in place. A Casting+Run / Casting+Attack / Casting+Pause /
	// Casting+<worker> entity matches NO query at all: UCastingStateProcessor excludes those tags
	// (CastingStateProcessor.cpp:34-46) and every one of those processors excludes Casting. StateTimer
	// then never advances, so EndCast never fires, OnAbilityCastComplete never runs, the Blueprint never
	// ends the ability, and the Casting tag (and animation) stay forever. The watchdog cannot see it
	// either - its condition needs the tag to be MISSING (CastingFallBackProcessor.cpp:69).
	// SwitchEntityTag strips every other state tag, sets the actor UnitState to Casting and zeroes
	// StateTimer, which is exactly the invariant this state machine relies on.
	// [Blueprint-gate fix] This deliberately runs AFTER Super::ActivateAbility(). Super executes the
	// Blueprint's EventActivateAbility, and several abilities gate their entire body on
	// "GetUnitState != Casting" (GA_DropReactor_Parent_AH, GA_Siege_Tank_AH, GA_UnSiege_Tank_AH,
	// GA_BuildUnit_Parent_AH). SwitchEntityTag sets the actor UnitState to Casting immediately
	// (MassUnitBase.cpp SwitchEntityTag -> SetUnitState(UnitData::Casting)), so running this BEFORE
	// Super made that gate ALWAYS false: the ability activated, fell straight into its else branch
	// and ended without ever moving the reactor / entering siege / starting the build. Running it
	// after Super lets the Blueprint see the state from before this activation.
	//
	// The IsActive() guard covers the case the gate exists for: if the Blueprint saw the unit was
	// already casting and called EndAbility, we must NOT re-apply the tag here - SwitchEntityTag
	// zeroes StateFrag->StateTimer, which would restart the cast timer of the running cast.
	if (bUseCastingFallbackProcessor && ActorInfo && ActorInfo->IsNetAuthority() && IsActive())
	{
		if (AUnitBase* Unit = Cast<AUnitBase>(ActorInfo->OwnerActor.Get()))
		{
			if (Unit->MassActorBindingComponent)
			{
				FMassEntityHandle Entity = Unit->MassActorBindingComponent->GetMassEntityHandle();
				if (Entity.IsValid())
				{
					if (UMassEntitySubsystem* MassSubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>())
					{
						FMassEntityManager& EntityManager = MassSubsystem->GetMutableEntityManager();

						if (AMassUnitBase* MassUnit = Cast<AMassUnitBase>(Unit))
						{
							MassUnit->SwitchEntityTag(FMassStateCastingTag::StaticStruct());
						}
						else
						{
							// Only the Mass tag, WITHOUT the actor state: GetUnitState stays Idle and
							// every Blueprint gate "UnitState == Casting" sees the unit as not casting.
							EntityManager.Defer().AddTag<FMassStateCastingTag>(Entity);
						}

						// SwitchEntityTag's removal list (MassUnitBase.cpp:1043-1059) omits these two, so a
						// worker casting mid-repair would still end up double-tagged.
						EntityManager.Defer().RemoveTag<FMassStateGoToRepairTag>(Entity);
						EntityManager.Defer().RemoveTag<FMassStateRepairTag>(Entity);

						EntityManager.Defer().AddTag<FMassCastingFallbackTag>(Entity);
					}
				}
			}
		}
	}
}

bool UGameplayAbilityBase::CheckCost(const FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo, FGameplayTagContainer* OptionalRelevantTags) const
{
	if (!Super::CheckCost(Handle, ActorInfo, OptionalRelevantTags))
	{
		return false;
	}

	if (ManaCost > 0.f && ActorInfo && ActorInfo->AbilitySystemComponent.IsValid())
	{
		const float CurrentMana = ActorInfo->AbilitySystemComponent->GetNumericAttribute(UAttributeSetBase::GetManaAttribute());
		if (CurrentMana < ManaCost)
		{
			return false;
		}
	}
	return true;
}

/**
 * Live count of one unit type on the owner's team. Used by the per-type population cap.
 * Returns false when the cap is not configured, so callers can skip the whole check.
 */
bool UGameplayAbilityBase::IsUnitTypeCapReached(const FGameplayAbilityActorInfo* ActorInfo) const
{
	if (MaxUnitsOfType <= 0 || !UnitCapClass || !ActorInfo)
	{
		return false;
	}

	const AUnitBase* Owner = Cast<AUnitBase>(ActorInfo->OwnerActor.Get());
	const UWorld* World = Owner ? Owner->GetWorld() : nullptr;
	if (!Owner || !World)
	{
		return false;
	}

	// The cap per unit type is a BALANCE tool FOR THE AI and must not restrict the human -
	// he already has limits from the supply cap and the resources.
	// Without this check the player could e.g. no longer build 12 Vectors.
	//
	// A team can have SEVERAL controllers (in the AI test level team 2 holds a human camera
	// AND an RLAgent). It therefore counts as AI as soon as ONE of its controllers is bIsAi - the same
	// approach as ABuildingBase::IsOwnedByAiTeam and AWorkArea::IsOwnedByAiTeam.
	bool bTeamIsAI = false;
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		if (const AControllerBase* PC = Cast<AControllerBase>(It->Get()))
		{
			if (PC->SelectableTeamId == Owner->TeamId && PC->bIsAi)
			{
				bTeamIsAI = true;
				break;
			}
		}
	}

	if (!bTeamIsAI)
	{
		return false;
	}

	ARTSGameModeBase* GameMode = Cast<ARTSGameModeBase>(World->GetAuthGameMode());
	if (!GameMode)
	{
		return false;
	}

	int32 Count = 0;
	for (AActor* Actor : GameMode->AllUnits)
	{
		const AUnitBase* Unit = Cast<AUnitBase>(Actor);
		if (!Unit || Unit->TeamId != Owner->TeamId || !Unit->IsA(UnitCapClass)) continue;

		if (++Count >= MaxUnitsOfType)
		{
			return true;
		}
	}
	return false;
}

void UGameplayAbilityBase::ApplyCost(const FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo, const FGameplayAbilityActivationInfo ActivationInfo) const
{
	Super::ApplyCost(Handle, ActorInfo, ActivationInfo);

	if (ManaCost > 0.f && ActorInfo && ActorInfo->AbilitySystemComponent.IsValid())
	{
		UAbilitySystemComponent* ASC = ActorInfo->AbilitySystemComponent.Get();
		const float CurrentMana = ASC->GetNumericAttribute(UAttributeSetBase::GetManaAttribute());
		ASC->SetNumericAttributeBase(UAttributeSetBase::GetManaAttribute(), CurrentMana - ManaCost);
	}
}

// ================================================================================================
// LUX-ANPASSUNG (28.08.2026) - play a montage from an ability, replicated.
// Silvan: two montages for the grenade (aiming and throwing) that override the animation -
// also on clients.
//
// UAbilitySystemComponent::PlayMontage records the running montage in RepAnimMontageInfo and
// replicates it to all observers; there OnRep_ReplicatedAnimMontage replays it. Hence
// here and not via PlayAnimMontage on the Character - that would stay purely local.
// ================================================================================================
float UGameplayAbilityBase::PlayMontageOnAvatar(UAnimMontage* Montage, float PlayRate, FName StartSection)
{
	if (!Montage)
	{
		return 0.f;
	}

	const FGameplayAbilityActorInfo* Info = GetCurrentActorInfo();
	if (!Info || !Info->IsNetAuthority())
	{
		// Not an error: abilities run on the authority, clients get the montage
		// via replication. A call on the client would therefore be doubled.
		return 0.f;
	}

	UAbilitySystemComponent* ASC = Info->AbilitySystemComponent.Get();
	UAnimInstance* AnimInstance = Info->GetAnimInstance();
	if (!ASC || !AnimInstance)
	{
		return 0.f;
	}

	const float DurationSeconds = ASC->PlayMontage(this, GetCurrentActivationInfo(), Montage, PlayRate, StartSection);
	return DurationSeconds;
}

void UGameplayAbilityBase::StopMontageOnAvatar(float BlendOutTime)
{
	const FGameplayAbilityActorInfo* Info = GetCurrentActorInfo();
	if (!Info || !Info->IsNetAuthority())
	{
		return;
	}

	if (UAbilitySystemComponent* ASC = Info->AbilitySystemComponent.Get())
	{
		ASC->CurrentMontageStop(BlendOutTime);
	}
}
// ===================== ENDE LUX-ANPASSUNG =======================================================

void UGameplayAbilityBase::AddCastingFallback()
{
	bBlueprintCastActive = true;

	// Discard the watchdog's accumulated hits: the state change the Blueprint is currently
	// performing is exactly the switching window the two-hit rule is meant for.
	if (const FGameplayAbilityActorInfo* Info = GetCurrentActorInfo())
	{
		AGASUnit* Unit = Cast<AGASUnit>(Info->OwnerActor.Get());
		if (!Unit)
		{
			Unit = Cast<AGASUnit>(Info->AvatarActor.Get());
		}
		if (Unit)
		{
			Unit->ResetCastInvariantStrikes();
		}

		// Charging: at the unit, for as long as the cast. Not at the muzzle point - the unit only turns
		// toward the target during the cast, the effect then stood beside it in the air.
		// Only the server triggers it - the effect goes to everyone as a multicast, started additionally on the client
		// it would appear twice.
		AUnitBase* Caster = Cast<AUnitBase>(Unit);
		FVector ChargeLocation = Caster ? Caster->GetMassActorLocation() : FVector::ZeroVector;
		if (bAimVertexTurretsAtCastTarget && Caster && Caster->HasAuthority())
		{
			AMassUnitBase* TurretUnit = Cast<AMassUnitBase>(Caster);
			const FStructProperty* HitProperty = FindFProperty<FStructProperty>(GetClass(), TEXT("StoredHit"));
			if (TurretUnit && HitProperty && HitProperty->Struct == TBaseStructure<FVector>::Get())
			{
				const FVector CastTarget = *HitProperty->ContainerPtrToValuePtr<FVector>(this);
				// A little longer than the cast: the shot reads the aim mask in the frame the cast completes.
				TurretUnit->MulticastAimTurretsAt(CastTarget, FMath::Max(Caster->CastTime, 0.2f) + 0.75f);
				if (TurretUnit->TurretAimOverrideTurret != INDEX_NONE)
				{
					ChargeLocation = TurretUnit->GetVertexTurret3DWorldPivot(TurretUnit->TurretAimOverrideTurret);
				}
			}
		}
		if (Caster && Caster->HasAuthority() && (CastChargeVFX || CastChargeSound))
		{
			Caster->FireEffectsAtLocation(CastChargeVFX, CastChargeSound, CastChargeVFXScale, CastChargeSoundScale,
				ChargeLocation, FMath::Max(Caster->CastTime, 0.2f), Caster->GetActorRotation());
		}
	}
}

void UGameplayAbilityBase::RemoveCastingFallback()
{
	bBlueprintCastActive = false;
}

void UGameplayAbilityBase::CheckAutoCancel()
{
	if (!IsActive())
	{
		return;
	}
	const FGameplayAbilityActorInfo* Info = GetCurrentActorInfo();
	AUnitBase* Unit = Info ? Cast<AUnitBase>(Info->OwnerActor.Get()) : nullptr;
	if (Unit && Unit->GetUnitState() == UnitData::Casting)
	{
		// The cast runs - it ends the ability itself; look again in a while.
		if (UWorld* World = GetWorld())
		{
			World->GetTimerManager().SetTimer(AutoCancelTimer, this, &UGameplayAbilityBase::CheckAutoCancel, FMath::Max(1.f, AutoCancelAfterSeconds * 0.5f), false);
		}
		return;
	}
	if (Unit && Unit->ActivatedAbilityInstance == this)
	{
		// The unit's own way: also clears its active ability and snapshot.
		Unit->CancelCurrentAbility();
	}
	else
	{
		K2_CancelAbility();
	}
}

void UGameplayAbilityBase::EndAbility(const FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo, const FGameplayAbilityActivationInfo ActivationInfo, bool bReplicateEndAbility, bool bWasCancelled)
{
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(AutoCancelTimer);
		// A cancelled ability stops everything it still had running. A Blueprint timer (e.g. "wait until the unit is
		// at the spot, then cast" every 0.5 s) would otherwise keep firing on the instance (InstancedPerActor lives
		// on) and start the cast later anyway - the unit freezes long after the player gave another order.
		if (bWasCancelled)
		{
			World->GetTimerManager().ClearAllTimersForObject(this);
		}
	}

	// Withdrawn as soon as the ability ends. Otherwise the instance (InstancedPerActor
	// survives the activation) would next time report a running cast that does not exist - and the
	// watchdog would instead force the unit INTO Casting (rule 1).
	bBlueprintCastActive = false;

	// A cast ability has to clean up its own state when it ends.
	//
	// There are two clean exits - EndCast -> SwitchState(PlaceholderSignal) for the
	// completed cast and CancelCurrentAbility_Implementation -> SwitchEntityTagByState for the
	// abort. If a Blueprint ends its ability a THIRD way (plain EndAbility), the
	// unit stays in Casting. AGASUnit::EnforceCastingInvariant does clear that after ~0.5 s,
	// but within that window the lock in CanActivateAbility rejects every new cast of this unit.
	// Measured on 16.08.2026: 5 such cases in 120 s (SynapseCluster, BroodHive - each
	// GA_UpgradeBuildingExtension_Slime_Free_Xeno_AH). Here the state is correct without any waiting time.
	if (bUseCastingFallbackProcessor && ActorInfo && ActorInfo->IsNetAuthority())
	{
		if (AUnitBase* EndingUnit = Cast<AUnitBase>(ActorInfo->OwnerActor.Get()))
		{
			if (EndingUnit->GetUnitState() == UnitData::Casting)
			{
				if (AMassUnitBase* MassUnit = Cast<AMassUnitBase>(EndingUnit))
				{
					MassUnit->SwitchEntityTagByState(EndingUnit->UnitStatePlaceholder, EndingUnit->UnitStatePlaceholder);
				}
				else
				{
					EndingUnit->SetUnitState(EndingUnit->UnitStatePlaceholder);
				}
			}
		}
	}

	if (!IsEndAbilityValid(Handle, ActorInfo))
	{
		return;
	}


	if (bRotateUnitsToMouse)
	{
		if (ActorInfo && ActorInfo->IsNetAuthority())
		{
			if (AUnitBase* Unit = Cast<AUnitBase>(ActorInfo->OwnerActor.Get()))
			{
				if (ASpawnerUnit* SpawnerUnit = Cast<ASpawnerUnit>(Unit))
				{
					SpawnerUnit->ActiveRotationPlayerId = -1;
				}
				
				if (UMassEntitySubsystem* MassSubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>())
				{
					if (Unit->MassActorBindingComponent)
					{
						FMassEntityHandle Entity = Unit->MassActorBindingComponent->GetMassEntityHandle();
						if (Entity.IsValid())
						{
							FMassEntityManager& EntityManager = MassSubsystem->GetMutableEntityManager(); 
	
							// Ensure the tag and fragment for the processor are removed
							EntityManager.Defer().RemoveTag<FMassRotateToMouseTag>(Entity);
	// LUX-ANPASSUNG (16.08.2026): remove the lock tag together with the target tag.
	EntityManager.Defer().RemoveTag<FMassStopWhileAimingTag>(Entity);
							EntityManager.Defer().RemoveTag<FMassStateContinuousAttackTag>(Entity);
							EntityManager.Defer().RemoveFragment<FMassRotateToMouseFragment>(Entity);

							if (!bWasCancelled && !bIsContinuousAbility) AExtendedControllerBase::ApplyRunAnimationTag(EntityManager, Entity, AnimTimeOnRotateFinished, UnitAnimOnRotateFinished);

							if (FTransformFragment* TransformFrag = EntityManager.GetFragmentDataPtr<FTransformFragment>(Entity))
							{
								FTransform& Current = TransformFrag->GetMutableTransform();
								// ISM units: take the position from PositionedTransform, not from the FTransformFragment.
								// Its Z lies lower than the drawn position for ISM units. After a cast,
								// ApplyRunAnimationTag also sets the FRunAnimationTag, which suspends the ActorTransformSyncProcessor (and thus
								// the ground adjustment) for AnimTimeOnRotateFinished - the unit sank into the ground for that long.
								const FMassAgentCharacteristicsFragment* PosFrag = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(Entity);
								Current.SetTranslation((!Unit->bUseSkeletalMovement && PosFrag) ? PosFrag->PositionedTransform.GetLocation() : Unit->GetMassActorLocation());
								Current.SetRotation(Unit->GetMassActorRotation().Quaternion());
								Current.SetScale3D(Unit->GetActorScale3D());

								if (FMassAgentCharacteristicsFragment* CharFrag = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(Entity))
								{
									CharFrag->PositionedTransform = Current;
									CharFrag->bTransformDirty = true;
								}
							}
						}
					}
				}
			}
		}
	}

	if (bUseCastingFallbackProcessor && ActorInfo && ActorInfo->IsNetAuthority())
	{
		if (AUnitBase* Unit = Cast<AUnitBase>(ActorInfo->OwnerActor.Get()))
		{
			if (Unit->MassActorBindingComponent)
			{
				FMassEntityHandle Entity = Unit->MassActorBindingComponent->GetMassEntityHandle();
				if (Entity.IsValid())
				{
					if (UMassEntitySubsystem* MassSubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>())
					{
						MassSubsystem->GetMutableEntityManager().Defer().RemoveTag<FMassStateCastingTag>(Entity);
						MassSubsystem->GetMutableEntityManager().Defer().RemoveTag<FMassCastingFallbackTag>(Entity);
					}
				}
			}
		}
	}
	
	// Do NOT refund after the spawn.
	//
	// From then on the unit carries the supply itself (ChargedSupplyAmount ->
	// AUnitBase::ReleaseUnitSupply on death). A refund here would be the second one.
	// Proven on 25.09.2026 in a 662 second match in the shipping build: 8 of 12
	// abort refunds ran on producers in state Idle instead of Casting, together
	// 10 supply too much - exclusively for the Singularians, whose
	// production abilities carry bRefundOnCancel = true.
	//
	// Aborting DURING construction still refunds unchanged: then no unit has
	// been created, bSupplyHandedOverToUnit is false.
	if (bWasCancelled && bRefundOnCancel && !bSupplyHandedOverToUnit
		&& ActorInfo && ActorInfo->OwnerActor.IsValid())
	{
		if (AUnitBase* Unit = Cast<AUnitBase>(ActorInfo->OwnerActor.Get()))
		{
			if (Unit->HasAuthority())
			{
				if (AResourceGameMode* RGMode = Cast<AResourceGameMode>(Unit->GetWorld()->GetAuthGameMode()))
				{
					FBuildingCost RefundCost;
					RefundCost.PrimaryCost = -ConstructionCost.PrimaryCost;
					RefundCost.SecondaryCost = -ConstructionCost.SecondaryCost;
					RefundCost.TertiaryCost = -ConstructionCost.TertiaryCost;
					RefundCost.RareCost = -ConstructionCost.RareCost;
					RefundCost.EpicCost = -ConstructionCost.EpicCost;
					RefundCost.LegendaryCost = -ConstructionCost.LegendaryCost;

					// MEASUREMENT (25.09.2026): THE spot that matters. It refunds the full
					// cost without checking whether anything was ever paid and whether the unit has already
					// spawned. The name carries the ability, so the log shows
					// which production refunds twice.
					// The producer's state is the distinguishing factor that matters:
					// Casting = the cast was still running, the unit was "under construction" and never spawned -
					// the refund is then CORRECT. Any other state means the cast
					// was already finished, so the unit exists and carries its supply itself
					// (ChargedSupplyAmount) - then this line refunds a second time.
					const bool bStillInCast = (Unit->GetUnitState() == UnitData::Casting);
					const RTSSupplyMeasurement::FSource SupplySource(
						*FString::Printf(TEXT("AbbruchErstattung:%s"), *GetName()));
					const RTSSupplyMeasurement::FDetail ExtraDetail(
						*FString::Printf(TEXT("Erzeuger=%s Zustand=%d NochImCast=%d"),
							*Unit->GetName(), (int32)Unit->GetUnitState(), bStillInCast ? 1 : 0));

					RGMode->ModifyResourceCCost(RefundCost, Unit->TeamId);
				}
			}
		}
	}
	else if (bWasCancelled && bRefundOnCancel && bSupplyHandedOverToUnit
		&& ActorInfo && ActorInfo->OwnerActor.IsValid())
	{
		// MEASUREMENT (25.09.2026): also record the SUPPRESSED refund. Without this line
		// "no more double booking" cannot be told apart from the condition never
		// applying at all - the difference between a fix and a coincidence.
		if (const AUnitBase* Unit = Cast<AUnitBase>(ActorInfo->OwnerActor.Get()))
		{
			if (Unit->HasAuthority())
			{
				if (AResourceGameMode* RGMode = Cast<AResourceGameMode>(Unit->GetWorld()->GetAuthGameMode()))
				{
					const float Consumed = RGMode->GetResource(Unit->TeamId, EResourceType::Rare);
					RTSSupplyMeasurement::Book(Unit->GetWorld(), TEXT("ErstattungUnterdrueckt"),
						Unit->TeamId, (int32)EResourceType::Rare, 0.f, Consumed, Consumed,
						RGMode->GetMaxResource(EResourceType::Rare, Unit->TeamId),
						FString::Printf(TEXT("Ability=%s Erzeuger=%s Zustand=%d haettenErstattet=%d"),
							*GetName(), *Unit->GetName(), (int32)Unit->GetUnitState(),
							ConstructionCost.RareCost));
				}
			}
		}
	}

	Super::EndAbility(Handle, ActorInfo, ActivationInfo, bReplicateEndAbility, bWasCancelled);
}

// UnlockedByExtensionClass: does any building of the owner's class in this team carry such an Extension?
// Asked by the ability buttons every frame, so the answer is cached for half a second per ability/host/team.
static bool IsUnlockedByTeamExtension(const UGameplayAbilityBase* AbilityCDO, int32 TeamId, const UAbilitySystemComponent* OwnerASC)
{
	const AActor* Owner = OwnerASC->GetAvatarActor() ? OwnerASC->GetAvatarActor() : OwnerASC->GetOwnerActor();
	UWorld* World = Owner ? Owner->GetWorld() : nullptr;
	if (!World || !Owner->IsA(ABuildingBase::StaticClass()))
	{
		return false;
	}

	using FKey = TTuple<const UGameplayAbilityBase*, const UClass*, int32, const UWorld*>;
	static TMap<FKey, TPair<double, bool>> Cache;
	const FKey Key(AbilityCDO, Owner->GetClass(), TeamId, World);
	const double Now = World->GetTimeSeconds();
	if (const TPair<double, bool>* Hit = Cache.Find(Key))
	{
		if (Now >= Hit->Key && Now - Hit->Key < 0.5)
		{
			return Hit->Value;
		}
	}

	bool bUnlocked = false;
	for (TActorIterator<ABuildingBase> It(World); It; ++It)
	{
		const ABuildingBase* Host = *It;
		if (Host->TeamId == TeamId && Host->GetClass() == Owner->GetClass()
			&& IsValid(Host->Extension) && Host->Extension->IsA(AbilityCDO->UnlockedByExtensionClass)
			&& Host->Extension->GetUnitState() != UnitData::Dead)
		{
			bUnlocked = true;
			break;
		}
	}
	Cache.Add(Key, TPair<double, bool>(Now, bUnlocked));
	return bUnlocked;
}

bool UGameplayAbilityBase::IsAbilityKeyGateOpen(const UGameplayAbilityBase* AbilityCDO, int32 TeamId, const UAbilitySystemComponent* OwnerASC)
{
	if (!AbilityCDO)
	{
		return false;
	}

	const FString NormalizedKey = NormalizeAbilityKey(AbilityCDO->AbilityKey);

	// 1) Owner-level FORCE enable overrides everything
	if (OwnerASC && !NormalizedKey.IsEmpty())
	{
		if (const TSet<FString>* ForceSet = GForceEnabledAbilityKeysByOwner.Find(OwnerASC))
		{
			if (ForceSet->Contains(NormalizedKey))
			{
				return true;
			}
		}
	}

	// 2) Owner-level DISABLE should block even if the team force-enabled this key
	if (OwnerASC && !NormalizedKey.IsEmpty())
	{
		if (const TSet<FString>* DisabledSet = GDisabledAbilityKeysByOwner.Find(OwnerASC))
		{
			if (DisabledSet->Contains(NormalizedKey))
			{
				return false;
			}
		}
	}

	// 2b) Fallback unlock by an extension on a host of the owner's class (see UnlockedByExtensionClass)
	if (AbilityCDO->UnlockedByExtensionClass && TeamId != INDEX_NONE && OwnerASC
		&& IsUnlockedByTeamExtension(AbilityCDO, TeamId, OwnerASC))
	{
		return true;
	}

	// 3) If this key is force-enabled for the team, allow regardless of asset flag or team/owner disabled-by-key
	if (TeamId != INDEX_NONE && !NormalizedKey.IsEmpty())
	{
		if (UGameplayAbilityBase::IsAbilityKeyForceEnabledForTeam(NormalizedKey, TeamId))
		{
			return true;
		}
	}

	// 4) Disallow if the ability asset is flagged disabled
	if (AbilityCDO->bDisabled)
	{
		return false;
	}

	// 5) Check team-based disable by key
	if (TeamId != INDEX_NONE && !NormalizedKey.IsEmpty())
	{
		if (UGameplayAbilityBase::IsAbilityKeyDisabledForTeam(NormalizedKey, TeamId))
		{
			return false;
		}
	}

	return true;
}

bool UGameplayAbilityBase::IsAbilityKeyGateOpenForUnit(const UGameplayAbilityBase* AbilityCDO, const AGASUnit* Unit)
{
	int32 TeamId = INDEX_NONE;
	const UAbilitySystemComponent* OwnerASC = nullptr;

	// Resolved the same way CanActivateAbility does, so both answer identically.
	if (const AUnitBase* UnitBase = Cast<AUnitBase>(Unit))
	{
		TeamId = UnitBase->TeamId;
	}
	if (Unit)
	{
		OwnerASC = Unit->GetAbilitySystemComponent();
	}

	return IsAbilityKeyGateOpen(AbilityCDO, TeamId, OwnerASC);
}

bool UGameplayAbilityBase::CanActivateAbility(const FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo, const FGameplayTagContainer* SourceTags, const FGameplayTagContainer* TargetTags, FGameplayTagContainer* OptionalRelevantTags) const
{
	// Resolve team and owner ASC, then defer the whole enable/disable precedence to the shared helper so
	// this and the ability-indicator gate can never disagree again.
	int32 TeamId = INDEX_NONE;
	if (ActorInfo && ActorInfo->OwnerActor.IsValid())
	{
		if (const AUnitBase* Unit = Cast<AUnitBase>(ActorInfo->OwnerActor.Get()))
		{
			TeamId = Unit->TeamId;
		}
	}

	const UAbilitySystemComponent* OwnerASC = (ActorInfo && ActorInfo->AbilitySystemComponent.IsValid()) ? ActorInfo->AbilitySystemComponent.Get() : nullptr;

	if (!bBypassKeyGate && !IsAbilityKeyGateOpen(this, TeamId, OwnerASC))
	{
		return false;
	}

	// The per-type population cap lives HERE, not in CheckCost. CheckCost is called a second time by
	// CommitAbility - and several Blueprints (GA_BuildUnit_Parent_AH and friends) call SwitchEntityTag
	// into the Casting state BEFORE they commit. A cap that fails at commit would therefore leave the
	// unit parked in Casting with no running ability, and every later press hits the Blueprint's own
	// "UnitState == Casting -> EndAbility" gate: the unit would never cast again. As an activation
	// condition the cap simply refuses up front and changes no state.
	// A casting unit must not restart its own cast.
	//
	// Every activation calls SwitchEntityTag(Casting) at the end of ActivateAbility, and that zeroes
	// StateFrag->StateTimer. If the same ability is activated again during the cast - and exactly that
	// is what AExtendedControllerBase::ActivateDefaultAbilities does repeatedly from the Blueprint -, the
	// cast starts at 0 every time and never reaches its CastTime. Measured on 16.08.2026 by callstack:
	// six restarts in a row on BP_BuildingBase_Singularian_DataCenter_C_1, timer constant 0.00-0.30
	// with CastTime 15.00, not a single EndCast, then abort.
	//
	// The lock releases itself: with it the timer runs through, EndCast fires, SwitchState resets
	// the state - and the next activation is allowed again. Only abilities with
	// bUseCastingFallbackProcessor are affected, i.e. exactly those that cast at all.
	if (bUseCastingFallbackProcessor && ActorInfo)
	{
		// Owner OR avatar - depending on the call path only one of the two carries the unit.
		const AUnitBase* OwnerUnit  = Cast<AUnitBase>(ActorInfo->OwnerActor.Get());
		const AUnitBase* AvatarUnit = Cast<AUnitBase>(ActorInfo->AvatarActor.Get());
		const AUnitBase* CastingUnit = OwnerUnit ? OwnerUnit : AvatarUnit;
		if (CastingUnit && CastingUnit->GetUnitState() == UnitData::Casting)
		{
			return false;
		}
	}

	if (IsUnitTypeCapReached(ActorInfo))
	{
		return false;
	}

	if (!Super::CanActivateAbility(Handle, ActorInfo, SourceTags, TargetTags, OptionalRelevantTags))
	{
		return false;
	}
	return true;
}

void UGameplayAbilityBase::Debug_DumpDisabledAbilityKeys()
{

	for (const TPair<int32, TSet<FString>>& Pair : GDisabledAbilityKeysByTeam)
	{
		const int32 TeamId = Pair.Key;
		const FString Keys = FString::Join(Pair.Value.Array(), TEXT(","));
	}

	for (const TPair<int32, TSet<FString>>& Pair : GForceEnabledAbilityKeysByTeam)
	{
		const int32 TeamId = Pair.Key;
		const FString Keys = FString::Join(Pair.Value.Array(), TEXT(","));
	}

}

void UGameplayAbilityBase::SetAbilitiesEnabledForTeamByKey(const FString& Key, bool bEnable)
{
	const FGameplayAbilityActorInfo* Info = GetCurrentActorInfo();
	if (!Info || !Info->OwnerActor.IsValid())
	{
		return;
	}
	AUnitBase* Unit = Cast<AUnitBase>(Info->OwnerActor.Get());
	if (!Unit)
	{
		Unit = Cast<AUnitBase>(Info->AvatarActor.Get());
	}
	
	if (!Unit)
	{
		return;
	}
	const FString NormalizedKey = NormalizeAbilityKey(Key);
	if (NormalizedKey.IsEmpty())
	{
		return;
	}
	
	UGameplayAbilityBase::SetAbilitiesEnabledForTeamByKey_Static(NormalizedKey, Unit->TeamId, bEnable);
}


void UGameplayAbilityBase::SetAbilitiesEnabledForTeamByKey_Static(const FString& Key, int32 TeamId, bool bEnable)
{
	if (TeamId == INDEX_NONE)
	{
		return;
	}
	const FString NormalizedKey = NormalizeAbilityKey(Key);
	if (NormalizedKey.IsEmpty())
	{
		return;
	}
	TSet<FString>& DisabledRef = GDisabledAbilityKeysByTeam.FindOrAdd(TeamId);
	const bool bWasInDisabled = DisabledRef.Contains(NormalizedKey);
	// Log before state

	if (bEnable)
	{
		DisabledRef.Remove(NormalizedKey);
		// Also force-enable so this key works even if assets are bDisabled
		TSet<FString>& ForceRef = GForceEnabledAbilityKeysByTeam.FindOrAdd(TeamId);
		const bool bAlreadyForced = ForceRef.Contains(NormalizedKey);
		if (!bAlreadyForced)
		{
			ForceRef.Add(NormalizedKey);
		}
		// Clean empty force set: not needed since we just added
	}
	else
	{
		DisabledRef.Add(NormalizedKey);
		// When disabling, remove any force-enable override for consistency
		if (TSet<FString>* ForceRef = GForceEnabledAbilityKeysByTeam.Find(TeamId))
		{
			ForceRef->Remove(NormalizedKey);
			if (ForceRef->Num() == 0)
			{
				GForceEnabledAbilityKeysByTeam.Remove(TeamId);
			}
		}
	}
	// Clean up empty disabled set
	if (DisabledRef.Num() == 0)
	{
		GDisabledAbilityKeysByTeam.Remove(TeamId);
	}

	

	SyncTeamAbilityKeyToggle_Server(TeamId, NormalizedKey, bEnable);
}

bool UGameplayAbilityBase::IsAbilityKeyDisabledForTeam(const FString& Key, int32 TeamId)
{
	if (TeamId == INDEX_NONE)
	{
		return false;
	}
	const FString NormalizedKey = NormalizeAbilityKey(Key);
	if (NormalizedKey.IsEmpty())
	{
		return false;
	}
	if (const TSet<FString>* SetPtr = GDisabledAbilityKeysByTeam.Find(TeamId))
	{
		const bool bContains = SetPtr->Contains(NormalizedKey);
		
		return bContains;
	}
	
	return false;
}

void UGameplayAbilityBase::SetAbilitiesForceEnabledForTeamByKey(const FString& Key, bool bForceEnable)
{
	const FGameplayAbilityActorInfo* Info = GetCurrentActorInfo();
	if (!Info || !Info->OwnerActor.IsValid())
	{
		return;
	}
	AUnitBase* Unit = Cast<AUnitBase>(Info->OwnerActor.Get());
	if (!Unit)
	{
		Unit = Cast<AUnitBase>(Info->AvatarActor.Get());
	}
	
	if (!Unit)
	{
		return;
	}
	const FString NormalizedKey = NormalizeAbilityKey(Key);
	if (NormalizedKey.IsEmpty())
	{
		return;
	}
	
	UGameplayAbilityBase::SetAbilitiesForceEnabledForTeamByKey_Static(NormalizedKey, Unit->TeamId, bForceEnable);

	// If this call happens from within an ability that uses the same key and we're removing the force-enable,
	// also disable this key for the team (and owner) so the ability can self-disable after finishing its execution.
	if (!bForceEnable)
	{
		const FString ThisAbilityKey = NormalizeAbilityKey(AbilityKey);
		if (!ThisAbilityKey.IsEmpty() && ThisAbilityKey == NormalizedKey)
		{
			// Team-wide disable for this key (synced via static function call inside)
			SetAbilitiesEnabledForTeamByKey(NormalizedKey, false);
			// Additionally apply owner-scoped disable (synced via SetAbilityEnabledByKey)
			SetAbilityEnabledByKey(NormalizedKey, false);
		}
	}
}

bool UGameplayAbilityBase::IsCooldownResearched(const FGameplayAbilityActorInfo* ActorInfo) const
{
	if (CooldownResearchName.IsEmpty() || !ActorInfo)
	{
		return false;
	}
	const ASpawnerUnit* Unit = Cast<ASpawnerUnit>(ActorInfo->AvatarActor.Get());
	const UWorld* World = Unit ? Unit->GetWorld() : nullptr;
	const AUpgradeGameState* State = World ? World->GetGameState<AUpgradeGameState>() : nullptr;
	return State && State->GetUpgradeResearchedStatus(Unit->TeamId, CooldownResearchName);
}

void UGameplayAbilityBase::ApplyCooldown(const FGameplayAbilitySpecHandle Handle, const FGameplayAbilityActorInfo* ActorInfo, const FGameplayAbilityActivationInfo ActivationInfo) const
{
	const UGameplayEffect* CooldownGE = GetCooldownGameplayEffect();
	if (!CooldownGE || !IsCooldownResearched(ActorInfo))
	{
		Super::ApplyCooldown(Handle, ActorInfo, ActivationInfo);
		return;
	}
	// Same as Super, with the researched duration locked into the spec.
	FGameplayEffectSpecHandle Spec = MakeOutgoingGameplayEffectSpec(Handle, ActorInfo, ActivationInfo, CooldownGE->GetClass(), GetAbilityLevel(Handle, ActorInfo));
	if (Spec.IsValid())
	{
		Spec.Data->SetDuration(Spec.Data->GetDuration() * FMath::Max(ResearchedCooldownMultiplier, 0.01f), true);
		ApplyGameplayEffectSpecToOwner(Handle, ActorInfo, ActivationInfo, Spec);
	}
}

void UGameplayAbilityBase::SetAbilitiesForceEnabledForTeamByKey_Static(const FString& Key, int32 TeamId, bool bForceEnable)
{
	if (TeamId == INDEX_NONE)
	{
		return;
	}
	const FString NormalizedKey = NormalizeAbilityKey(Key);
	if (NormalizedKey.IsEmpty())
	{
		return;
	}
	TSet<FString>& SetRef = GForceEnabledAbilityKeysByTeam.FindOrAdd(TeamId);
	const bool bWasInSet = SetRef.Contains(NormalizedKey);

	if (bForceEnable)
	{
		SetRef.Add(NormalizedKey);
	}
	else
	{
		SetRef.Remove(NormalizedKey);
	}
	if (SetRef.Num() == 0)
	{
		GForceEnabledAbilityKeysByTeam.Remove(TeamId);
	}

	SyncTeamAbilityKeyToggle_Server(TeamId, NormalizedKey, bForceEnable);
}

bool UGameplayAbilityBase::IsAbilityKeyForceEnabledForTeam(const FString& Key, int32 TeamId)
{
	if (TeamId == INDEX_NONE)
	{
		return false;
	}
	const FString NormalizedKey = NormalizeAbilityKey(Key);
	if (NormalizedKey.IsEmpty())
	{
		return false;
	}
	if (const TSet<FString>* SetPtr = GForceEnabledAbilityKeysByTeam.Find(TeamId))
	{
		const bool bContains = SetPtr->Contains(NormalizedKey);
		
		return bContains;
	}
	
	return false;
}

void UGameplayAbilityBase::SpawnProjectileFromClass(FVector Aim, AActor* Attacker, TSubclassOf<class AProjectile> ProjectileClass, int MaxPiercedTargets, int ProjectileCount, float Spread, bool IsBouncingNext, bool IsBouncingBack, float ZOffset, float Scale) // FVector TargetLocation
{
	if(!Attacker || !ProjectileClass)
		return;

	AUnitBase* ShootingUnit = Cast<AUnitBase>(Attacker);

	if (bIsContinuousAbility && ShootingUnit)
	{
		if (const AAbilityUnit* AbilityUnit = Cast<AAbilityUnit>(ShootingUnit))
		{
			if (GetWorld()->GetTimeSeconds() - ActivationStartTime < AbilityUnit->ContinuousAttackDuration)
			{
				return;
			}
		}
	}

	for(int Count = 0; Count < ProjectileCount; Count++){
		int  MultiAngle = (Count == 0) ? 0 : (Count % 2 == 0 ? -1 : 1);
		FVector ShootDirection = UKismetMathLibrary::GetDirectionUnitVector(ShootingUnit->GetMassActorLocation(), Aim);
		FVector ShootOffset = FRotator(0.f,MultiAngle*90.f,0.f).RotateVector(ShootDirection);
		
		FVector LocationToShoot = Aim+ShootOffset*Spread;
		
		LocationToShoot.Z += ShootingUnit->GetMassActorLocation().Z;
		LocationToShoot.Z += ZOffset;
		
		if(ShootingUnit)
		{
			FTransform Transform;
			Transform.SetLocation(ShootingUnit->GetProjectileSpawnLocation());

			FVector Direction = (LocationToShoot - Transform.GetLocation()).GetSafeNormal(); // Target->GetMassActorLocation()
			FRotator InitialRotation = Direction.Rotation() + ShootingUnit->ProjectileRotationOffset;
			
			Transform.SetRotation(FQuat(InitialRotation));
			Transform.SetScale3D(ShootingUnit->ProjectileScale*Scale);
			
			const auto MyProjectile = Cast<AProjectile>
							(UGameplayStatics::BeginDeferredActorSpawnFromClass
							(this, ProjectileClass, Transform,  ESpawnActorCollisionHandlingMethod::AlwaysSpawn));
			
			if (MyProjectile != nullptr)
			{

				//MyProjectile->TargetLocation = LocationToShoot;
				MyProjectile->InitForLocationPosition(LocationToShoot, Attacker);
			
				//MyProjectile->Mesh_A->OnComponentBeginOverlap.AddDynamic(MyProjectile, &AProjectile::OnOverlapBegin);
				MyProjectile->MaxPiercedTargets = MaxPiercedTargets;
				MyProjectile->IsBouncingNext = IsBouncingNext;
				MyProjectile->IsBouncingBack = IsBouncingBack;
			
				//if(!MyProjectile->IsOnViewport) MyProjectile->SetProjectileVisibility(false);
				//MyProjectile->SetProjectileVisibility();
				UGameplayStatics::FinishSpawningActor(MyProjectile, Transform);
				
				//ShootingUnit->ProjectileAndEffectsVisibility(MyProjectile);
			}
		}
	}
}


// In cpp file
FText UGameplayAbilityBase::CreateTooltipText() const
{
	FString costString = ConstructionCost.ToFormattedString();

	if (ManaCost > 0.f)
	{
		if (!costString.IsEmpty())
		{
			costString += TEXT("\n");
		}
		costString += FString::Printf(TEXT("Mana Cost: %.0f"), ManaCost);
	}
	
	const FString fullText = FString::Printf(TEXT("%s\n\n%s\n\nKeyboard %s"),
		*AbilityName,
		*costString, 
		*KeyboardKey);

	return FText::FromString(fullText);
}

FVector UGameplayAbilityBase::GetTargetLocation() const
{
	if (const AGASUnit* GASUnit = Cast<AGASUnit>(GetAvatarActorFromActorInfo()))
	{
		if (const AExtendedControllerBase* PC = Cast<AExtendedControllerBase>(GASUnit->CurrentInstigatorPC.Get()))
		{
			return PC->ReplicatedMouseLocation;
		}
	}
	return FVector::ZeroVector;
}

void UGameplayAbilityBase::UpdateTooltipText()
{
	ToolTipText = CreateTooltipText();
}

void UGameplayAbilityBase::SetAbilityEnabledByKey(const FString& Key, bool bEnable)
{
	const FString NormalizedKey = NormalizeAbilityKey(Key);
	if (NormalizedKey.IsEmpty())
	{
		return;
	}

	const FGameplayAbilityActorInfo* Info = GetCurrentActorInfo();
	if (!Info || !Info->AbilitySystemComponent.IsValid())
	{
		return;
	}

	UAbilitySystemComponent* ASC = Info->AbilitySystemComponent.Get();
	AActor* OwnerActor = Info->OwnerActor.Get();
	AUnitBase* Unit = Cast<AUnitBase>(OwnerActor);
	if (!Unit)
	{
		Unit = Cast<AUnitBase>(Info->AvatarActor.Get());
	}

	// Update per-owner registries instead of touching ability instances/CDOs
	TSet<FString>& DisabledSet = GDisabledAbilityKeysByOwner.FindOrAdd(ASC);
	TSet<FString>& ForceSet = GForceEnabledAbilityKeysByOwner.FindOrAdd(ASC);

	if (bEnable)
	{
		// Enabling per owner: remove from disabled and add to force so it works even if asset bDisabled
		DisabledSet.Remove(NormalizedKey);
		const bool bAlreadyForced = ForceSet.Contains(NormalizedKey);
		if (!bAlreadyForced)
		{
			ForceSet.Add(NormalizedKey);
		}
	}
	else
	{
		// Disabling per owner: add to disabled and remove any per-owner force override
		DisabledSet.Add(NormalizedKey);
		ForceSet.Remove(NormalizedKey);
	}

	// Clean up empty sets to avoid clutter
	if (DisabledSet.Num() == 0)
	{
		GDisabledAbilityKeysByOwner.Remove(ASC);
	}
	if (ForceSet.Num() == 0)
	{
		GForceEnabledAbilityKeysByOwner.Remove(ASC);
	}

	// Mirror the toggle to all relevant owning clients (same team) so their UI can update immediately
	if (Unit && Unit->HasAuthority())
	{
		UWorld* World = Unit->GetWorld();
		if (World)
		{
			int32 SentCount = 0;
			for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
			{
				ACustomControllerBase* CustomPC = Cast<ACustomControllerBase>(It->Get());
				if (!CustomPC) continue;
				if (CustomPC->SelectableTeamId == Unit->TeamId)
				{
					CustomPC->Client_ApplyOwnerAbilityKeyToggle(Unit, NormalizedKey, bEnable);
					++SentCount;
				}
			}
		}
	}
}

void UGameplayAbilityBase::SetAbilityEnabledByKeyForUnit(AUnitBase* Unit, const FString& Key, bool bEnable)
{
	if (!Unit)
	{
		return;
	}

	const FString NormalizedKey = NormalizeAbilityKey(Key);
	if (NormalizedKey.IsEmpty())
	{
		return;
	}

	UAbilitySystemComponent* ASC = Unit->GetAbilitySystemComponent();
	if (!ASC)
	{
		return;
	}

	// Update per-owner registries instead of touching ability instances/CDOs
	TSet<FString>& DisabledSet = GDisabledAbilityKeysByOwner.FindOrAdd(ASC);
	TSet<FString>& ForceSet = GForceEnabledAbilityKeysByOwner.FindOrAdd(ASC);

	if (bEnable)
	{
		// Enabling per owner: remove from disabled and add to force so it works even if asset bDisabled
		DisabledSet.Remove(NormalizedKey);
		const bool bAlreadyForced = ForceSet.Contains(NormalizedKey);
		if (!bAlreadyForced)
		{
			ForceSet.Add(NormalizedKey);
		}
	}
	else
	{
		// Disabling per owner: add to disabled and remove any per-owner force override
		DisabledSet.Add(NormalizedKey);
		ForceSet.Remove(NormalizedKey);
	}

	// Clean up empty sets to avoid clutter
	if (DisabledSet.Num() == 0)
	{
		GDisabledAbilityKeysByOwner.Remove(ASC);
	}
	if (ForceSet.Num() == 0)
	{
		GForceEnabledAbilityKeysByOwner.Remove(ASC);
	}

	// Mirror the toggle to all relevant owning clients (same team) so their UI can update immediately
	if (Unit->HasAuthority())
	{
		UWorld* World = Unit->GetWorld();
		if (World)
		{
			int32 SentCount = 0;
			for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
			{
				ACustomControllerBase* CustomPC = Cast<ACustomControllerBase>(It->Get());
				if (!CustomPC) continue;
				if (CustomPC->SelectableTeamId == Unit->TeamId)
				{
					CustomPC->Client_ApplyOwnerAbilityKeyToggle(Unit, NormalizedKey, bEnable);
					++SentCount;
				}
			}
		}
	}
}


bool UGameplayAbilityBase::IsAbilityKeyDisabledForOwner(class UAbilitySystemComponent* OwnerASC, const FString& Key)
{
	if (!OwnerASC)
	{
		return false;
	}
	const FString NormalizedKey = NormalizeAbilityKey(Key);
	if (NormalizedKey.IsEmpty())
	{
		return false;
	}
	if (const TSet<FString>* SetPtr = GDisabledAbilityKeysByOwner.Find(OwnerASC))
	{
		const bool bContains = SetPtr->Contains(NormalizedKey);
		return bContains;
	}
	return false;
}

bool UGameplayAbilityBase::IsAbilityKeyForceEnabledForOwner(class UAbilitySystemComponent* OwnerASC, const FString& Key)
{
	if (!OwnerASC)
	{
		return false;
	}
	const FString NormalizedKey = NormalizeAbilityKey(Key);
	if (NormalizedKey.IsEmpty())
	{
		return false;
	}
	if (const TSet<FString>* SetPtr = GForceEnabledAbilityKeysByOwner.Find(OwnerASC))
	{
		const bool bContains = SetPtr->Contains(NormalizedKey);
		return bContains;
	}
	return false;
}

void UGameplayAbilityBase::ApplyOwnerAbilityKeyToggle_Local(class UAbilitySystemComponent* OwnerASC, const FString& Key, bool bEnable)
{
	if (!OwnerASC)
	{
		return;
	}
	const FString NormalizedKey = NormalizeAbilityKey(Key);
	if (NormalizedKey.IsEmpty())
	{
		return;
	}
	TSet<FString>& DisabledSet = GDisabledAbilityKeysByOwner.FindOrAdd(OwnerASC);
	TSet<FString>& ForceSet = GForceEnabledAbilityKeysByOwner.FindOrAdd(OwnerASC);

	if (bEnable)
	{
		const bool bWasDisabled = DisabledSet.Remove(NormalizedKey) > 0;
		const bool bAlreadyForced = ForceSet.Contains(NormalizedKey);
		if (!bAlreadyForced)
		{
			ForceSet.Add(NormalizedKey);
		}
	}
	else
	{
		const bool bWasInDisabled = DisabledSet.Contains(NormalizedKey);
		DisabledSet.Add(NormalizedKey);
		const bool bRemovedForce = ForceSet.Remove(NormalizedKey) > 0;
	}

	if (DisabledSet.Num() == 0)
	{
		GDisabledAbilityKeysByOwner.Remove(OwnerASC);
	}
	if (ForceSet.Num() == 0)
	{
		GForceEnabledAbilityKeysByOwner.Remove(OwnerASC);
	}
}

void UGameplayAbilityBase::ApplyTeamAbilityKeyToggle_Local(int32 TeamId, const FString& Key, bool bEnable)
{
	if (TeamId == INDEX_NONE)
	{
		return;
	}
	const FString NormalizedKey = NormalizeAbilityKey(Key);
	if (NormalizedKey.IsEmpty())
	{
		return;
	}

	TSet<FString>& DisabledRef = GDisabledAbilityKeysByTeam.FindOrAdd(TeamId);
	TSet<FString>& ForceRef = GForceEnabledAbilityKeysByTeam.FindOrAdd(TeamId);

	if (bEnable)
	{
		DisabledRef.Remove(NormalizedKey);
		if (!ForceRef.Contains(NormalizedKey))
		{
			ForceRef.Add(NormalizedKey);
		}
	}
	else
	{
		DisabledRef.Add(NormalizedKey);
		ForceRef.Remove(NormalizedKey);
	}

	if (DisabledRef.Num() == 0) GDisabledAbilityKeysByTeam.Remove(TeamId);
	if (ForceRef.Num() == 0) GForceEnabledAbilityKeysByTeam.Remove(TeamId);
}


bool UGameplayAbilityBase::WasAbilityClassExecuted(TSubclassOf<UGameplayAbilityBase> AbilityClass)
{
	UClass* Cls = AbilityClass.Get();
	if (!Cls)
	{
		return false;
	}
	return GExecutedAbilityClasses.Contains(TWeakObjectPtr<UClass>(Cls));
}

bool UGameplayAbilityBase::WasThisAbilityClassExecuted() const
{
	return UGameplayAbilityBase::WasAbilityClassExecuted(GetClass());
}



void UGameplayAbilityBase::UpgradeUnits(TSubclassOf<UGameplayEffect> UpgradeEffect, int32 TeamId, FGameplayTag Tag)
{
	if (!UpgradeEffect || TeamId == INDEX_NONE || !Tag.IsValid())
	{
		return;
	}

	// Store for future units
	TArray<FUpgradeData>& Upgrades = GActiveUpgradesByTeam.FindOrAdd(TeamId);
	FUpgradeData NewUpgrade{ UpgradeEffect, Tag, 1 };
	if (FUpgradeData* Existing = Upgrades.FindByKey(NewUpgrade))
	{
		Existing->ExecutionCount++;
	}
	else
	{
		Upgrades.Add(NewUpgrade);
	}

	// Apply to existing units on the field
	if (!GEngine) return;

	for (const FWorldContext& Context : GEngine->GetWorldContexts())
	{
		UWorld* World = Context.World();
		if (World && !World->IsNetMode(NM_Client)) // Server or Standalone
		{
			for (TActorIterator<AUnitBase> It(World); It; ++It)
			{
				AUnitBase* Unit = *It;
				if (Unit && Unit->TeamId == TeamId && Unit->UnitTags.HasTag(Tag))
				{
					if (UAbilitySystemComponent* ASC = Unit->GetAbilitySystemComponent())
					{
						FGameplayEffectContextHandle EffectContext = ASC->MakeEffectContext();
						EffectContext.AddSourceObject(Unit);
						FGameplayEffectSpecHandle SpecHandle = ASC->MakeOutgoingSpec(UpgradeEffect, 1.0f, EffectContext);
						if (SpecHandle.IsValid())
						{
							ASC->ApplyGameplayEffectSpecToSelf(*SpecHandle.Data.Get());
						}
					}
				}
			}
		}
	}
}

void UGameplayAbilityBase::ApplyActiveUpgradesToUnit(AUnitBase* Unit)
{
	if (!Unit || !Unit->HasAuthority())
	{
		return;
	}

	int32 TeamId = Unit->TeamId;
	if (TArray<FUpgradeData>* Upgrades = GActiveUpgradesByTeam.Find(TeamId))
	{
		if (UAbilitySystemComponent* ASC = Unit->GetAbilitySystemComponent())
		{
			for (const FUpgradeData& Upgrade : *Upgrades)
			{
				if (Unit->UnitTags.HasTag(Upgrade.Tag))
				{
					for (int32 i = 0; i < Upgrade.ExecutionCount; ++i)
					{
						FGameplayEffectContextHandle EffectContext = ASC->MakeEffectContext();
						EffectContext.AddSourceObject(Unit);
						FGameplayEffectSpecHandle SpecHandle = ASC->MakeOutgoingSpec(Upgrade.UpgradeEffect, 1.0f, EffectContext);
						if (SpecHandle.IsValid())
						{
							ASC->ApplyGameplayEffectSpecToSelf(*SpecHandle.Data.Get());
						}
					}
				}
			}
		}
	}
}

void UGameplayAbilityBase::PlayOwnerLocalSound(USoundBase* Sound, float VolumeMultiplier, float PitchMultiplier)
{
	if (!Sound) return;

	const FGameplayAbilityActorInfo* Info = GetCurrentActorInfo();
	if (!Info || !Info->OwnerActor.IsValid()) return;

	int32 TeamId = INDEX_NONE;
	if (const AUnitBase* Unit = Cast<AUnitBase>(Info->OwnerActor.Get()))
	{
		TeamId = Unit->TeamId;
	}

	UWorld* World = GetWorld();
	if (TeamId != INDEX_NONE && World)
	{
		APlayerController* TargetPC = nullptr;

		// 1. Try to get the specific instigator from AGASUnit
		if (const AGASUnit* Unit = Cast<AGASUnit>(Info->AvatarActor.Get()))
		{
			TargetPC = Unit->CurrentInstigatorPC.Get();
		}

		// 2. Fallback to ActorInfo's PlayerController (handles possessed units/standard GAS)
		if (!TargetPC && Info->PlayerController.IsValid())
		{
			TargetPC = Info->PlayerController.Get();
		}

		if (TargetPC)
		{
			if (AExtendedControllerBase* ExtPC = Cast<AExtendedControllerBase>(TargetPC))
			{
				if (ExtPC->SelectableTeamId == TeamId)
				{
					// Filter AI agents
					if (ExtPC->GetPawn() && ExtPC->GetPawn()->IsA(ARLAgent::StaticClass()))
					{
						return;
					}

					if (ExtPC->IsLocalPlayerController())
					{
						UGameplayStatics::PlaySound2D(ExtPC, Sound, VolumeMultiplier * ExtPC->GetSoundMultiplier(), PitchMultiplier);
					}
					else
					{
						ExtPC->Client_PlaySound2D(Sound, VolumeMultiplier, PitchMultiplier);
					}
					return; // Successfully played for the initiator
				}
			}
		}

		// 3. Fallback: Broadcast to the entire team if no specific initiator was found
		// This ensures the sound plays for the player in multiplayer even if context was lost
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			APlayerController* PC = It->Get();
			if (AExtendedControllerBase* ExtPC = Cast<AExtendedControllerBase>(PC))
			{
				if (ExtPC->SelectableTeamId == TeamId)
				{
					if (ExtPC->IsLocalPlayerController())
					{
						UGameplayStatics::PlaySound2D(ExtPC, Sound, VolumeMultiplier * ExtPC->GetSoundMultiplier(), PitchMultiplier);
					}
					else
					{
						ExtPC->Client_PlaySound2D(Sound, VolumeMultiplier, PitchMultiplier);
					}
				}
			}
		}
	}
}
