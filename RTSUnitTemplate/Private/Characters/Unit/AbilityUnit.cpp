// Copyright 2023 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Characters/Unit/AbilityUnit.h"
#include "Core/RTSLog.h"
#include "Characters/Unit/WorkingUnitBase.h"   // bProtectedWhileBuilding (Xeno worker build protection)
#include "Characters/Unit/MassUnitBase.h"      // SetInvisibility
#include "Controller/PlayerController/ControllerBase.h"   // bIsAi / SelectableTeamId (worker diagnostic)

#include <rapidjson/reader.h>

#include "AIController.h"
#include "GAS/AttributeSetBase.h"
#include "GAS/AbilitySystemComponentBase.h"
#include "GAS/GameplayAbilityBase.h"
#include "Characters/Unit/SpeakingUnit.h"
#include "Blueprint/UserWidget.h"
#include "Core/TalentSaveGame.h"
#include "Kismet/GameplayStatics.h"
#include "Net/UnrealNetwork.h"
#include "Components/CapsuleComponent.h"
#include "Sound/SoundCue.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Engine/World.h"
#include "TimerManager.h"
#include "GameModes/RTSGameModeBase.h"
#include "System/LogisticsSubsystem.h"
#include "System/ResourceVisualManager.h"
#include "MassActorSubsystem.h"
#include "Actors/WorkArea.h"
#include "System/AutoAbilitySubsystem.h"
#include "GAS/AutoAbility.h"
#include "Characters/Unit/UnitBase.h"

void AAbilityUnit::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(AAbilityUnit, UnitStatePlaceholder);
	DOREPLIFETIME(AAbilityUnit, StoredUnitState);
	DOREPLIFETIME(AAbilityUnit, ContinuousAttackDuration);
	DOREPLIFETIME(AAbilityUnit, UnitRole);
	DOREPLIFETIME(AAbilityUnit, LogisticsCargo);
	DOREPLIFETIME(AAbilityUnit, LogisticsJobState);
	DOREPLIFETIME(AAbilityUnit, CarryingResourceType);
	DOREPLIFETIME(AAbilityUnit, AutoAbilityStatus);
}

bool FAutoAbilityStatus::operator==(const FAutoAbilityStatus& O) const
{
	return Ability.Get() == O.Ability.Get() && ReadyAt == O.ReadyAt && CooldownMultiplier == O.CooldownMultiplier;
}

void AAbilityUnit::OnRep_CarryingResourceType()
{
	if (GetNetMode() == NM_DedicatedServer) return;

	UResourceVisualManager* VisualManager = GetWorld()->GetSubsystem<UResourceVisualManager>();
	if (!VisualManager) return;

	UMassActorSubsystem* MassActorSubsystem = GetWorld()->GetSubsystem<UMassActorSubsystem>();
	if (!MassActorSubsystem) return;

	FMassEntityHandle EntityHandle = MassActorSubsystem->GetEntityHandleFromActor(this);
	if (!EntityHandle.IsValid()) return;

	if (CarryingResourceType != EResourceType::MAX)
	{
		// Only workers know their resource place; a logistics unit takes its visuals from WorkResourceVisuals.
		TSubclassOf<AWorkResource> ResourceClass = nullptr;
		if (const AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(this))
		{
			if (Worker->ResourcePlace)
			{
				ResourceClass = Worker->ResourcePlace->WorkResourceClass;
			}
		}
		VisualManager->AssignResource(EntityHandle, CarryingResourceType, ResourceClass);
	}
	else
	{
		VisualManager->RemoveResource(EntityHandle);
	}
}

void AAbilityUnit::SyncUnitRoleMirror()
{
	// Legacy data: saved before UnitRole existed, so only the bool says "worker". Only upgrades the
	// default role - a role someone picked on purpose always wins over the old flag.
	if (UnitRole == EUnitRole::Combat && IsWorker)
	{
		UnitRole = EUnitRole::Worker;
	}
	IsWorker = (UnitRole == EUnitRole::Worker);
}

void AAbilityUnit::PostLoad()
{
	Super::PostLoad();
	SyncUnitRoleMirror();
}

#if WITH_EDITOR
void AAbilityUnit::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	// The role was edited: derive the mirror from it. Not via SyncUnitRoleMirror - choosing Combat on
	// a former worker must not be turned straight back into Worker by the stale bool.
	if (PropertyChangedEvent.GetPropertyName() == GET_MEMBER_NAME_CHECKED(AAbilityUnit, UnitRole))
	{
		IsWorker = (UnitRole == EUnitRole::Worker);
	}
	Super::PostEditChangeProperty(PropertyChangedEvent);
}
#endif

void AAbilityUnit::SetUnitRole(EUnitRole NewRole)
{
	UnitRole = NewRole;
	IsWorker = (UnitRole == EUnitRole::Worker);

	if (HasAuthority())
	{
		if (ULogisticsSubsystem* Logistics = GetWorld() ? GetWorld()->GetSubsystem<ULogisticsSubsystem>() : nullptr)
		{
			Logistics->RefreshLogisticsUnit(this);
		}
	}
}

float AAbilityUnit::GetLogisticsCargoTotal() const
{
	float Total = 0.f;
	for (const float Amount : LogisticsCargo)
	{
		Total += Amount;
	}
	return Total;
}

void AAbilityUnit::PossessedBy(AController* NewController)
{
	Super::PossessedBy(NewController);
	GetAbilitiesArrays();

	// Defer activation of start abilities by configurable delay to ensure ASC and specs are ready (server only)
	if (HasAuthority())
	{
		if (UWorld* World = GetWorld())
		{
			float EffectiveDelay = FMath::Max(0.0f, StartAbilitiesActivationDelay);
			if (ARTSGameModeBase* GM = World->GetAuthGameMode<ARTSGameModeBase>())
			{
				const float WorldSeconds = World->GetTimeSeconds();
				if (WorldSeconds < 1.0f)
				{
					EffectiveDelay += static_cast<float>(GM->GatherControllerTimer);
				}
			}

			bStartAbilitiesActivationScheduled = true;
			FTimerDelegate Delegate;
			Delegate.BindUFunction(this, FName("ActivateStartAbilitiesOnSpawn"));
			World->GetTimerManager().SetTimer(StartAbilitiesActivationTimer, Delegate, EffectiveDelay, false);
		}
	}

	AutoAbility();
}

void AAbilityUnit::LevelUp_Implementation()
{
	if(LevelData.CharacterLevel < LevelUpData.MaxCharacterLevel && LevelData.Experience > LevelUpData.ExperiencePerLevel*LevelData.CharacterLevel)
	{
		Super::LevelUp_Implementation();

		if(HasAuthority())
		{
			AddAbilityPoint();
			SyncAutoAbilityLevels();
		}
	}
}

void AAbilityUnit::BeginPlay()
{
	Super::BeginPlay();

	SyncUnitRoleMirror();

	if (HasAuthority() && UnitRole == EUnitRole::Logistics)
	{
		if (ULogisticsSubsystem* Logistics = GetWorld() ? GetWorld()->GetSubsystem<ULogisticsSubsystem>() : nullptr)
		{
			Logistics->RefreshLogisticsUnit(this);
		}
	}

	// Server-side fallback: in case PossessedBy isn't called for some units, ensure grant + activation is scheduled
	if (HasAuthority())
	{
		if (!bAbilitiesGranted)
		{
			GetAbilitiesArrays();
		}

		if (!bStartAbilitiesActivationScheduled)
		{
			if (UWorld* World = GetWorld())
			{
				float EffectiveDelay = FMath::Max(0.0f, StartAbilitiesActivationDelay);
				const float WorldSeconds = World->GetTimeSeconds();
				if (ARTSGameModeBase* GM = World->GetAuthGameMode<ARTSGameModeBase>())
				{
					if (WorldSeconds < GM->GatherControllerTimer)
					{
						EffectiveDelay += static_cast<float>(GM->GatherControllerTimer*2.f)+2.f;
					}
				}
				else if (WorldSeconds < 15.f)
				{
					EffectiveDelay += 20.f;
				}

				bStartAbilitiesActivationScheduled = true;
				FTimerDelegate Delegate;
				Delegate.BindUFunction(this, FName("ActivateStartAbilitiesOnSpawn"));
				World->GetTimerManager().SetTimer(StartAbilitiesActivationTimer, Delegate, EffectiveDelay, false);
			}
		}
	}
}

void AAbilityUnit::TeleportToValidLocation_Implementation(const FVector& Destination, float MaxZDifference, float ZOffset)
{
	FVector Start = Destination + FVector(0.f, 0.f, 1000.f);
	FVector End = Destination - FVector(0.f, 0.f, 200.f);
	FHitResult HitResult;

	// Perform a line trace to check if the location is valid
	if (GetWorld()->LineTraceSingleByChannel(HitResult, Start, End, ECC_Visibility))
	{
		// If the hit location is valid (e.g., on the ground), teleport to that location
		if (HitResult.bBlockingHit && abs(GetActorLocation().Z-HitResult.Location.Z) < MaxZDifference)
		{
			// Optionally, you might want to add additional checks on HitResult to ensure it's a valid surface
			FVector TeleportLocation = FVector(HitResult.Location.X, HitResult.Location.Y, HitResult.Location.Z + ZOffset);
			SetActorLocation(TeleportLocation);

			// If this unit is a Mass unit, sync translation and update prediction after teleport
			if (AMassUnitBase* MassUnit = Cast<AMassUnitBase>(this))
			{
				MassUnit->SyncTranslation();
				//MassUnit->UpdatePredictionFragment(TeleportLocation, MassUnit->Attributes->GetBaseRunSpeed());
				MassUnit->StopMassMovement();
				
			}
			
			     // 1. Get the Mass Entity Subsystem and Entity Manager
		          if (const UWorld* World = GetWorld())
		          {
		             if (UMassEntitySubsystem* EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>())
		             {
		                FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

		                // 2. Get the Mass Entity Handle from the unloaded unit
		                //    (Assuming your AUnitBase has a function like this)
		             	AUnitBase* UnitBase = Cast<AUnitBase>(this);

		             	if (!UnitBase) return;
		             	
		                const FMassEntityHandle MassEntityHandle = UnitBase->MassActorBindingComponent->GetEntityHandle();

		                if (MassEntityHandle.IsValid())
		                {
		                   // 3. Get the FMassAIStateFragment data pointer
		                   FMassAIStateFragment* AiStatePtr = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(MassEntityHandle);

		                   if (AiStatePtr)
		                   {
		                      // 4. Set the StoredLocation to the unit's new location
		                      AiStatePtr->StoredLocation = TeleportLocation;
		                      
		                      // Optional: You might want to update other state properties here too,
		                      // for example, to tell the AI it's no longer being transported.
		                      // AiStatePtr->CurrentState = EUnitState::Idle; // Or whatever is appropriate
		                   }
		                   else
		                   {
		                   }

                			// Allow the unit to move again by removing the tag.
		                	EntityManager.Defer().RemoveTag<FMassStateStopMovementTag>(MassEntityHandle);
		                	// The MoveTarget is already in a clean "Stand" state, so we don't need
                			// to do much, but you could update its location if desired.
                			if (FMassMoveTargetFragment* MoveTarget = EntityManager.GetFragmentDataPtr<FMassMoveTargetFragment>(MassEntityHandle))
                			{
                				MoveTarget->Center = TeleportLocation;
                			}
		                }
		             }
		          }
			return;
		}
	}

	
	//SetActorLocation(GetActorLocation());
}


void AAbilityUnit::Accelerate()
{
	if (GetUnitState() == UnitData::Dead)
		return;
	// If the actor is close enough to the destination, stop accelerating
	if(FVector::Dist(GetActorLocation(), ChargeDestination) <= Attributes->Range.GetCurrentValue()) //Attributes->Range.GetCurrentValue()+10.f
	{
		// Stop the character if it's past the destination
		//LaunchCharacter(FVector::ZeroVector, false, false);
		GetWorld()->GetTimerManager().ClearTimer(AccelerationTimerHandle);
	}else if (FVector::Dist(GetActorLocation(), ChargeDestination) <= RequiredDistanceToStart)
	{
		// Gradually increase CurrentVelocity towards TargetVelocity
		CurrentVelocity = FMath::VInterpTo(CurrentVelocity, TargetVelocity, GetWorld()->DeltaTimeSeconds, AccelerationRate);

		// Launch character with the current velocity
		LaunchCharacter(CurrentVelocity, true, true);
	}
	

	// If the current velocity is approximately equal to the target velocity, clear the timer
	if (CurrentVelocity.Equals(TargetVelocity, 1.0f))
	{
		GetWorld()->GetTimerManager().ClearTimer(AccelerationTimerHandle);
	}
}

void AAbilityUnit::StartAcceleratingFromDestination(const FVector& NewDestination, const FVector& NewTargetVelocity, float NewAccelerationRate, float NewRequiredDistanceToStart)
{
	if (GetUnitState() == UnitData::Dead && FVector::Dist(GetActorLocation(), ChargeDestination) >= RequiredDistanceToStart && FVector::Dist(GetActorLocation(), ChargeDestination) <= Attributes->Range.GetCurrentValue())
		return;
	
	ChargeDestination = NewDestination;
	TargetVelocity = NewTargetVelocity;
	AccelerationRate = NewAccelerationRate;
	RequiredDistanceToStart = NewRequiredDistanceToStart;
	CurrentVelocity = FVector::ZeroVector;
	
	// Start a repeating timer which calls the Accelerate function
	GetWorld()->GetTimerManager().SetTimer(AccelerationTimerHandle, this, &AAbilityUnit::AccelerateFrom, 0.1f, true);
}

void AAbilityUnit::AccelerateFrom()
{
	if (GetUnitState() == UnitData::Dead || !RequiredDistanceToStart)
		return;
	// If the actor is close enough to the destination, stop accelerating
	if(FVector::Dist(GetActorLocation(), ChargeDestination) <= 10.f) //Attributes->Range.GetCurrentValue()+10.f
	{
		// Stop the character if it's past the destination
		//LaunchCharacter(FVector::ZeroVector, false, false);
		GetWorld()->GetTimerManager().ClearTimer(AccelerationTimerHandle);
	}else if (FVector::Dist(GetActorLocation(), ChargeDestination) <= RequiredDistanceToStart)
	{
		// Gradually increase CurrentVelocity towards TargetVelocity
		CurrentVelocity = FMath::VInterpTo(CurrentVelocity, TargetVelocity, GetWorld()->DeltaTimeSeconds, AccelerationRate);

		// Launch character with the current velocity
		LaunchCharacter(CurrentVelocity, true, true);
	}
	

	// If the current velocity is approximately equal to the target velocity, clear the timer
	if (CurrentVelocity.Equals(TargetVelocity, 1.0f))
	{
		GetWorld()->GetTimerManager().ClearTimer(AccelerationTimerHandle);
	}
}

void AAbilityUnit::Tick(float DeltaTime)
{
	Super::Tick(DeltaTime);
	if (RegenerationTimer >= RegenerationDelayTime)
	{
		if (AutoApplyAbility && HasAuthority()) 
		{
			AutoAbility(); // Assuming AutoAbility is called here
		}
		RegenerationTimer = 0.f;
	}
	

}
void AAbilityUnit::GetSelectedAbilitiesArray(TSubclassOf<UGameplayAbilityBase>& SAbility)
{
	AbilitySystemComponent->GiveAbility(FGameplayAbilitySpec(SAbility, 1, static_cast<int32>(SAbility.GetDefaultObject()->AbilityInputID), this));
}


void AAbilityUnit::GetAbilitiesArrays()
{
	if (!HasAuthority() || !AbilitySystemComponent)
	{
		return;
	}

	if (bAbilitiesGranted)
	{
		return;
	}

	// Give Start Abilities
	if (StartAbilities.Num())
	{
		for (TSubclassOf<UGameplayAbilityBase>& StartupAbility : StartAbilities)
		{
			if (StartupAbility)
			{
				AbilitySystemComponent->GiveAbility(FGameplayAbilitySpec(StartupAbility, 1, static_cast<int32>(StartupAbility.GetDefaultObject()->AbilityInputID), this));
			}
		}
	}

	// Give other predefined abilities
	if(SelectableAbilities.Num())
		for(TSubclassOf<UGameplayAbilityBase>& StartupAbility : SelectableAbilities)
		{
			if(StartupAbility)
				AbilitySystemComponent->GiveAbility(FGameplayAbilitySpec(StartupAbility, 1, static_cast<int32>(StartupAbility.GetDefaultObject()->AbilityInputID), this));
		}
	
	if(OffensiveAbilities.Num())
	for(TSubclassOf<UGameplayAbilityBase>& StartupAbility : OffensiveAbilities)
	{
		if(StartupAbility)
		AbilitySystemComponent->GiveAbility(FGameplayAbilitySpec(StartupAbility, 1, static_cast<int32>(StartupAbility.GetDefaultObject()->AbilityInputID), this));
	}

	if(DefensiveAbilities.Num())
	for(TSubclassOf<UGameplayAbilityBase>& StartupAbility : DefensiveAbilities)
	{
		if(StartupAbility)
		AbilitySystemComponent->GiveAbility(FGameplayAbilitySpec(StartupAbility, 1, static_cast<int32>(StartupAbility.GetDefaultObject()->AbilityInputID), this));
	}

	if(AttackAbilities.Num())
	for(TSubclassOf<UGameplayAbilityBase>& StartupAbility : AttackAbilities)
	{
		if(StartupAbility)
		AbilitySystemComponent->GiveAbility(FGameplayAbilitySpec(StartupAbility, 1, static_cast<int32>(StartupAbility.GetDefaultObject()->AbilityInputID), this));
	}

	if(ThrowAbilities.Num())
	for(TSubclassOf<UGameplayAbilityBase>& StartupAbility : ThrowAbilities)
	{
		if(StartupAbility)
		AbilitySystemComponent->GiveAbility(FGameplayAbilitySpec(StartupAbility, 1, static_cast<int32>(StartupAbility.GetDefaultObject()->AbilityInputID), this));
	}

	bAbilitiesGranted = true;
}


namespace
{
	/**
	 * Diagnostic: how often do AI workers lose their job, and what do they switch to?
	 *
	 * Reported is the switch OUT of a work state (ResourceExtraction, GoToResourceExtraction,
	 * Build, GoToBuild) into something else. The target state is the actual information: Run means
	 * a move order, Idle means "somebody dropped them", Dead means died and is not an
	 * interruption.
	 *
	 * The time is logged as well so the thirds of the match can be separated afterwards -
	 * it was reported as especially noticeable in the last third.
	 *
	 * Deliberately accumulated counters with a report on WORLD TIME, but with reset: a
	 * process-lifetime static against a world time that restarts per PIE session otherwise hangs
	 * forever in the future and never fires again.
	 */
	struct FWorkerAbortDiag
	{
		float NextReport = 0.f;
		int32 OffResource = 0;
		int32 OffBuild = 0;
		int32 AfterRun = 0;
		int32 AfterIdle = 0;
		int32 AfterOther = 0;
		int32 AfterDeath = 0;
		/** Target state -> count. Without this breakdown "other" stays a black box. */
		TMap<uint8, int32> Targets;
	};
	static FWorkerAbortDiag GWorkerAbort;

	/**
	 * Switch for the cross-check: 0 = worker build protection completely off.
	 *
	 * Needed because build protection (invisible + invulnerable while building) was added the same
	 * night the user reports hanging build processes. A suspicion against one's own latest
	 * change should be ruled out BEFORE looking elsewhere - and that
	 * is faster and cleaner with a switch than with a Blueprint change.
	 */
	static int32 GWorkerBuildProtection = 1;
	static FAutoConsoleVariableRef CVarWorkerBuildProtection(
		TEXT("rts.worker.buildprotection"),
		GWorkerBuildProtection,
		TEXT("Bauschutz des Arbeiters (unsichtbar + unverwundbar waehrend Build). 0 = aus."),
		ECVF_Default);

	/**
	 * GoToBase ALSO belongs to the work cycle - the way back with the full load.
	 *
	 * The first version left it out and thereby counted the normal round trip as work interruption:
	 * 6399 of 7495 switches landed in the "other" bucket. A diagnostic that counts the normal case
	 * says nothing about the fault.
	 */
	static bool IsWorkState(TEnumAsByte<UnitData::EState> Z)
	{
		return Z == UnitData::ResourceExtraction || Z == UnitData::GoToResourceExtraction
			|| Z == UnitData::Build || Z == UnitData::GoToBuild
			|| Z == UnitData::GoToBase;
	}

	/** A team counts as AI as soon as ONE of its controllers is bIsAi - it can have several. */
	static bool BelongsToKiTeam(const UWorld* World, int32 TeamId)
	{
		if (!World) return false;
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			if (const AControllerBase* PC = Cast<AControllerBase>(It->Get()))
			{
				if (PC->SelectableTeamId == TeamId && PC->bIsAi) return true;
			}
		}
		return false;
	}
}

void AAbilityUnit::SetUnitState(TEnumAsByte<UnitData::EState> NewUnitState)
{
	// Avoid executing Blueprint events on dedicated servers to prevent crashes from server-side BP-only logic
	const ENetMode NetMode = GetNetMode();
	const bool bCanCallBPEvents = (NetMode != NM_DedicatedServer);

	// [False-death fix] SINGLE CHOKEPOINT for every Dead transition. UnitState (and, on authority, the
	// replicated StoredUnitState that the client's UnitClientTagSyncProcessor re-applies as FMassStateDeadTag)
	// is written below. A unit that is genuinely ALIVE -- GAS initialized (MaxHealth>0) and Health>0 -- must
	// never enter Dead: such a call is an initialization / replication artifact (e.g. a stale or transient
	// StoredUnitState) and would hide/freeze a full-HP unit. Real deaths set Health to 0 *before* calling
	// SetUnitState(Dead), so they pass. EffectAreas (MaxHealth==0) are not gated.
	if (NewUnitState == UnitData::Dead && Attributes &&
		Attributes->GetHealth() > 0.f && Attributes->GetMaxHealth() > 0.f)
	{
		return;
	}

	// [Cargo] A loaded worker must not receive a new state. It is invisible and
	// sits in the transporter - whoever gives it an order here sends a ghost across the map.
	// The flag alone was not enough: there were SEVERAL paths that reschedule workers
	// (the AI's return pass, the resource reassignment in ABuildingBase, the WorkArea
	// itself), and sealing each one individually is a race you cannot win. So here,
	// at the single point they all have to pass.
	//
	// Dead stays allowed: cargo dies with its transporter (KillLoadedUnits). The unload path
	// clears the flag BEFORE it resets the state, and therefore gets through.
	if (IsOrderLocked() && NewUnitState != UnitData::Dead)
	{
		return;
	}


	if (NewUnitState == UnitData::Run ||
		NewUnitState == UnitData::Chase ||
		NewUnitState == UnitData::Patrol ||
		NewUnitState == UnitData::PatrolRandom ||
		NewUnitState == UnitData::GoToBase ||
		NewUnitState == UnitData::GoToResourceExtraction ||
		NewUnitState == UnitData::GoToBuild)
	{
		if (bCanCallBPEvents)
		{
			StartedMoving();
		}
	}
	else if (NewUnitState == UnitData::Idle ||
			 NewUnitState == UnitData::PatrolIdle ||
			 NewUnitState == UnitData::Attack ||
			 NewUnitState == UnitData::Pause ||
			 NewUnitState == UnitData::Build ||
			 NewUnitState == UnitData::ResourceExtraction ||
			 NewUnitState == UnitData::Healing)
	{
		if (bCanCallBPEvents)
		{
			StoppedMoving();
		}
	}
	else if (NewUnitState == UnitData::IsAttacked)
	{
		if (bCanCallBPEvents)
		{
			GotAttacked();
		}
	}
	else if (NewUnitState == UnitData::Dead)
	{
		// if (bCanCallBPEvents) { IsDead(); }
	}

	// THIS IS NOT SAFE FOR MASS
	if (IsWorker)
	{
		// A worker is only meant to stand still while it is actually building. The Xeno Brood-Mite freezes
		// itself in EventStartBuild (hidden, immobile, unselectable) and treats EventFinishedBuild - which
		// kills it - as the only way out, so every interrupted build left a permanently paralysed husk: it
		// still counted as a worker and still held its mining slot, but never moved again. That is what
		// "the Xeno run out of workers" actually was. Reaching any other state means the build is over one
		// way or another, so lift the freeze here rather than trusting each faction's Blueprint to do it.
		// CanMove/CanBeSelected live on AUnitBase, several levels below this class, hence the cast.
		if (AUnitBase* SelfUnit = Cast<AUnitBase>(this))
		{
			if (NewUnitState != UnitData::Build && NewUnitState != UnitData::Casting &&
				NewUnitState != UnitData::Dead && !SelfUnit->bIsBuilding)
			{
				SelfUnit->CanMove = true;
				SelfUnit->CanBeSelected = true;

				// The same Blueprint hides the mesh with SetHiddenInGame, which SetCharacterVisibility
				// does NOT undo - that one works on bVisible - so a recovered worker would walk around
				// invisible. Only touched here, for a worker coming out of a build; fog of war uses
				// bVisible and the ISM path, so neither is disturbed.
				if (USkeletalMeshComponent* SkelMesh = GetMesh())
				{
					if (SkelMesh->bHiddenInGame)
					{
						SkelMesh->SetHiddenInGame(false, true);
					}
				}
			}
		}

		if (NewUnitState == UnitData::GoToResourceExtraction)
		{
			if (bCanCallBPEvents) { GoToResource(); }
		}
		else if (NewUnitState == UnitData::Build)
		{
			if (bCanCallBPEvents) { GoToBuild(); }
		}
		else if (NewUnitState == UnitData::GoToBase)
		{
			if (bCanCallBPEvents) { GoToBase(); }
		}
		else
		{
			if (bCanCallBPEvents) { WorkerGoToOther(); }
		}
	}
	
	if (NewUnitState == UnitData::Idle && UnitState == UnitData::PatrolRandom)
	{
		return;
	}
	
	if (bCanCallBPEvents && NewUnitState != UnitState)
	{
		ChangedUnitState(UnitState, NewUnitState);
	}
	
	// ---- Diagnostic: AI worker loses its job --------------------------------------
	// Evaluated before writing UnitState, because the OLD state is still there.
	if (IsWorker && HasAuthority() && IsWorkState(UnitState) && !IsWorkState(NewUnitState))
	{
		const UWorld* DiagWorld = GetWorld();
		AUnitBase* AsUnitBase = Cast<AUnitBase>(this);
		if (DiagWorld && AsUnitBase && BelongsToKiTeam(DiagWorld, AsUnitBase->TeamId))
		{
			if (UnitState == UnitData::ResourceExtraction || UnitState == UnitData::GoToResourceExtraction)
			{
				++GWorkerAbort.OffResource;
			}
			else
			{
				++GWorkerAbort.OffBuild;
			}

			switch (NewUnitState.GetValue())
			{
			case UnitData::Run:   ++GWorkerAbort.AfterRun; break;
			case UnitData::Idle:  ++GWorkerAbort.AfterIdle; break;
			case UnitData::Dead:  ++GWorkerAbort.AfterDeath; break;
			default:              ++GWorkerAbort.AfterOther; break;
			}
			GWorkerAbort.Targets.FindOrAdd(static_cast<uint8>(NewUnitState.GetValue()))++;

			const float NowSeconds = DiagWorld->GetTimeSeconds();
			if (NowSeconds < GWorkerAbort.NextReport - 40.f)
			{
				GWorkerAbort.NextReport = 0.f;   // new PIE session
			}
			if (NowSeconds >= GWorkerAbort.NextReport)
			{
				GWorkerAbort.NextReport = NowSeconds + 20.f;
				FString Breakdown;
				for (const TPair<uint8, int32>& PairEntry : GWorkerAbort.Targets)
				{
					Breakdown += FString::Printf(TEXT(" Z%d=%d"), PairEntry.Key, PairEntry.Value);
				}

				// Additionally an INVENTORY of all AI workers per state. The event counters
				// above say how often they switch - they do not say whether any get stuck.
				// That is exactly the question for "worker stuck in casting": a state whose
				// population only grows and never falls is a hang.
				if (const ARTSGameModeBase* DiagGameMode = Cast<ARTSGameModeBase>(DiagWorld->GetAuthGameMode()))
				{
					TMap<uint8, int32> Inventory;
					int32 WorkerTotal = 0;
					for (AActor* ActorRef : DiagGameMode->AllUnits)
					{
						const AUnitBase* WorkerUnit = Cast<AUnitBase>(ActorRef);
						if (!IsValid(WorkerUnit) || !WorkerUnit->IsWorker) continue;
						if (!BelongsToKiTeam(DiagWorld, WorkerUnit->TeamId)) continue;
						Inventory.FindOrAdd(static_cast<uint8>(WorkerUnit->GetUnitState().GetValue()))++;
						++WorkerTotal;
					}
					FString InventoryText;
					for (const TPair<uint8, int32>& PairEntry : Inventory)
					{
						InventoryText += FString::Printf(TEXT(" Z%d=%d"), PairEntry.Key, PairEntry.Value);
					}
					UE_LOG(LogRTSUnit, Warning, TEXT("[ArbeiterBestand] t=%.0f  Arbeiter=%d  Zustaende:%s"),
						NowSeconds, WorkerTotal, *InventoryText);
				}
				UE_LOG(LogRTSUnit, Warning,
					TEXT("[ArbeitAbgebrochen] t=%.0f  ausRessource=%d ausBau=%d  ->Run=%d ->Idle=%d ->Tod=%d ->sonst=%d  Ziele:%s"),
					NowSeconds, GWorkerAbort.OffResource, GWorkerAbort.OffBuild,
					GWorkerAbort.AfterRun, GWorkerAbort.AfterIdle,
					GWorkerAbort.AfterDeath, GWorkerAbort.AfterOther, *Breakdown);
			}
		}
	}
	// ---- End diagnostic ---------------------------------------------------------------------

	UnitState = NewUnitState;

	// Handover of the build to the ConstructionUnit - HERE, at the single bottleneck every
	// state change has to pass.
	//
	// The first attempt hung off AWorkArea::HandleBuildArea and NEVER fired: measured over several
	// matches zero handovers, although 32 Xeno buildings were finished. There are three ways into the
	// Build state (HandleBuildArea, AExtendedControllerBase line 4732 on drop, and line 6625),
	// and the AI does not take the one I had secured. Patching three call sites individually
	// is a race you cannot win - hence the bottleneck.
	if (NewUnitState == UnitData::Build && !bHandoverRuns)
	{
		if (AWorkingUnitBase* Builder = Cast<AWorkingUnitBase>(this))
		{
			if (AWorkArea* PlacedArea = Builder->BuildArea)
			{
				if (PlacedArea->bConstructionUnitBuildsAlone && HasAuthority())
				{
					// Guards against re-entry: the handover kills the worker via
					// SetHealth(0), which calls SetUnitState(Dead) - i.e. this function again.
					TGuardValue<bool> Guard(bHandoverRuns, true);
					if (PlacedArea->HandOverToConstructionUnit(Builder))
					{
						// The worker is dead, it no longer gets the Build state.
						return;
					}
				}
			}
		}
	}

	// Build protection for workers that are consumed by their own build (Xeno Brood-Mite).
	// Effectively made pointless by the handover above - the worker no longer reaches the Build state
	// at all. Remains for factions without a handover.
	if (AWorkingUnitBase* SelfWorker = Cast<AWorkingUnitBase>(this))
	{
		if (SelfWorker->bProtectedWhileBuilding && GWorkerBuildProtection != 0)
		{
			const bool bShouldProtect = (NewUnitState == UnitData::Build);
			if (bShouldProtect != SelfWorker->bBuildProtectionActive)
			{
				SelfWorker->bBuildProtectionActive = bShouldProtect;

				// Reuses the existing stealth mechanic: bCanBeInvisible lets UUnitSightProcessor
				// keep the unit invisible for everyone without a detector, and UDetectionProcessor
				// then skips it as a target. Setting bIsInvisible alone would not survive - that
				// processor recomputes it every tick.
				if (AMassUnitBase* SelfMass = Cast<AMassUnitBase>(this))
				{
					SelfMass->SetInvisibility(bShouldProtect);
				}

				// Invisible alone is not enough: an enemy WITH a detector sees the worker and
				// may then also kill it. The damage guard sits in the attribute set - the
				// previously used one in AUnitBase::SetHealth was bypassed by combat damage.
				if (AUnitBase* SelfUnit = Cast<AUnitBase>(this))
				{
					SelfUnit->bIsInvulnerable = bShouldProtect;
				}
			}
		}
	}

	if (HasAuthority())
	{
		StoredUnitState = NewUnitState;
	}
}

TEnumAsByte<UnitData::EState> AAbilityUnit::GetUnitState() const
{
	return UnitState;
}

void AAbilityUnit::SetAutoAbilitySequence(int Index, int32 Value)
{
	AutoAbilitySequence[Index] = Value;
}

bool AAbilityUnit::IsAbilityAllowed(EGASAbilityInputID AbilityID, int AbilityIndex)
{

		switch (AbilityID)
		{
		case EGASAbilityInputID::AbilityOne:
		case EGASAbilityInputID::AbilityTwo:
		case EGASAbilityInputID::AbilityThree:
		case EGASAbilityInputID::AbilityFour:
		case EGASAbilityInputID::AbilityFive:
		case EGASAbilityInputID::AbilitySix:
			return LevelData.UsedAbilityPointsArray[AbilityIndex] < MaxAbilityPointsToInvest;
		default:
			return false;
		}

}

void AAbilityUnit::SpendAbilityPoints(EGASAbilityInputID AbilityID, int AbilityIndex)
{
	// Ensure the AbilityIndex is within the expected range before proceeding
	if (AbilityIndex < 0 || AbilityIndex >= LevelData.UsedAbilityPointsArray.Num())
	{
		return; // Exit the function as we have an invalid index
	}
	

	int32 AbilityIDIndex = static_cast<int32>(AbilityID) - static_cast<int32>(EGASAbilityInputID::AbilityOne);
	int32 AbilityCost = (1 + AbilityCostIncreaser*AbilityIDIndex);
	if (LevelData.AbilityPoints <= 0 || !IsAbilityAllowed(AbilityID, AbilityIndex) || LevelData.AbilityPoints < AbilityCost) return;

	
	switch (AbilityIndex)
	{
	case 0:
		if(OffensiveAbilityID == EGASAbilityInputID::None) OffensiveAbilityID = AbilityID;
		else if(OffensiveAbilityID != AbilityID) return;
		break;
	case 1:
		if(DefensiveAbilityID == EGASAbilityInputID::None) DefensiveAbilityID = AbilityID;
		else if(DefensiveAbilityID != AbilityID) return;
		break;
	case 2:
		if(AttackAbilityID == EGASAbilityInputID::None) AttackAbilityID = AbilityID;
		else if(AttackAbilityID != AbilityID) return;
		break;
	case 3:
		if(ThrowAbilityID == EGASAbilityInputID::None) ThrowAbilityID = AbilityID;
		else if(ThrowAbilityID != AbilityID) return;
		break;

	default:
		return;
	}

	LevelData.AbilityPoints -= AbilityCost;
	LevelData.UsedAbilityPoints += AbilityCost;

	if(AbilityIndex <= 3)
		LevelData.UsedAbilityPointsArray[AbilityIndex] += AbilityCost;
}


bool AAbilityUnit::ApplyAbilityFromTemplate(EGASAbilityInputID AbilityID, int32 AbilityIndex)
{
	if (AbilityIndex < 0 || AbilityIndex > 3)
	{
		return false;
	}

	// Only allow real ability ids. The point check from IsAbilityAllowed is deliberately
	// omitted here - the template applies regardless of the point score.
	switch (AbilityID)
	{
	case EGASAbilityInputID::AbilityOne:
	case EGASAbilityInputID::AbilityTwo:
	case EGASAbilityInputID::AbilityThree:
	case EGASAbilityInputID::AbilityFour:
	case EGASAbilityInputID::AbilityFive:
	case EGASAbilityInputID::AbilitySix:
		break;
	default:
		return false;
	}

	EGASAbilityInputID* GoalLocation = nullptr;
	switch (AbilityIndex)
	{
	case 0:  GoalLocation = &OffensiveAbilityID; break;
	case 1:  GoalLocation = &DefensiveAbilityID; break;
	case 2:  GoalLocation = &AttackAbilityID;    break;
	default: GoalLocation = &ThrowAbilityID;     break;
	}

	if (*GoalLocation == AbilityID)
	{
		return false; // already set this way
	}
	*GoalLocation = AbilityID;
	return true;
}

int32 AAbilityUnit::DetermineAbilityID(int32 Level)
{

	int returnState = 99;
	const int32 X = LevelUpData.AbilityPointsEveryXLevel; // The interval for determining abilities
	if (Level % X == 0 && Level / X > 0)
	{
		returnState =  (Level / X) - 1;
	
		return AutoAbilitySequence[returnState];
	}

	return returnState;
}


void AAbilityUnit::AutoAbility()
{
	// Since 14.11.2026: the automatic abilities come from UAutoAbilitySubsystem (SyncAutoAbilityLevels).
	// The old slots (Offensive ...) only if there is no pool for them (no AutoAbilityCardSets).
	if (SyncAutoAbilityLevels())
	{
		return;
	}

	if((LevelData.CharacterLevel % LevelUpData.AbilityPointsEveryXLevel) == 0) // Every 5 levels
	{
		int Ability = DetermineAbilityID(LevelData.CharacterLevel);
		SpendAbilityPoints(EGASAbilityInputID::AbilityOne, Ability);
	}
}



bool AAbilityUnit::SyncAutoAbilityLevels()
{
	// At every AutoAbilityEveryXLevels-th level (5, 10, 15, 20) another random automatic
	// ability of the unit's own type. Runs on creation (AutoAbility) and on every level-up - the tick path
	// in AAbilityUnit::Tick is never reached, ALevelUnit::Tick resets the shared interval first.
	if (!HasAuthority() || AutoAbilityEveryXLevels <= 0)
	{
		return false;
	}
	AUnitBase* AsUnit = Cast<AUnitBase>(this);
	UAutoAbilitySubsystem* AutoAbilities = GetWorld() ? GetWorld()->GetSubsystem<UAutoAbilitySubsystem>() : nullptr;
	return AsUnit && AutoAbilities && AutoAbilities->SyncLevelAbilities(AsUnit, LevelData.CharacterLevel / AutoAbilityEveryXLevels);
}

void AAbilityUnit::AddAbilityPoint()
{
	if((LevelData.CharacterLevel % LevelUpData.AbilityPointsEveryXLevel) == 0) // Every 5 levels
	{
		LevelData.AbilityPoints++;
	}
}


void AAbilityUnit::SaveAbilityAndLevelData(const FString& SlotName)
{
	UTalentSaveGame* SaveGameInstance = Cast<UTalentSaveGame>(UGameplayStatics::CreateSaveGameObject(UTalentSaveGame::StaticClass()));

	if (SaveGameInstance)
	{
		SaveGameInstance->OffensiveAbilityID = OffensiveAbilityID;
		SaveGameInstance->DefensiveAbilityID = DefensiveAbilityID;
		SaveGameInstance->AttackAbilityID = AttackAbilityID;
		SaveGameInstance->ThrowAbilityID = ThrowAbilityID;
		/// LEVEL DATA ///
		SaveGameInstance->LevelData = LevelData;
		SaveGameInstance->LevelUpData = LevelUpData;
		SaveGameInstance->PopulateAttributeSaveData(Attributes);
		/////////////////////
		UGameplayStatics::SaveGameToSlot(SaveGameInstance, SlotName+"Ability", 0);
	}
}

void AAbilityUnit::LoadAbilityAndLevelData(const FString& SlotName)
{

	FString LoadSlot = SlotName+"Ability";
	UTalentSaveGame* SaveGameInstance = Cast<UTalentSaveGame>(UGameplayStatics::LoadGameFromSlot(LoadSlot, 0));

	if (SaveGameInstance)
	{
		OffensiveAbilityID = SaveGameInstance->OffensiveAbilityID;
		DefensiveAbilityID = SaveGameInstance->DefensiveAbilityID;
		AttackAbilityID = SaveGameInstance->AttackAbilityID;
		ThrowAbilityID = SaveGameInstance->ThrowAbilityID;
		LevelData = SaveGameInstance->LevelData;
		LevelUpData = SaveGameInstance->LevelUpData;
		Attributes->UpdateAttributes(SaveGameInstance->AttributeSaveData);
	}
	
}

void AAbilityUnit::ResetAbility()
{
	OffensiveAbilityID = EGASAbilityInputID::None;
	DefensiveAbilityID = EGASAbilityInputID::None;
	AttackAbilityID = EGASAbilityInputID::None;
	ThrowAbilityID = EGASAbilityInputID::None;
	LevelData.AbilityPoints = LevelData.UsedAbilityPoints+LevelData.AbilityPoints-AbilityResetPenalty;
	LevelData.UsedAbilityPoints = 0;
	LevelData.UsedAbilityPointsArray = { 0, 0, 0, 0, 0 };
}


void AAbilityUnit::RollRandomAbilitys()
{
	// Create an array of ability IDs
	TArray<EGASAbilityInputID> AbilityIDs = {
		EGASAbilityInputID::AbilityOne,
		EGASAbilityInputID::AbilityTwo,
		EGASAbilityInputID::AbilityThree,
		EGASAbilityInputID::AbilityFour
	};
	
	OffensiveAbilityID =  AbilityIDs[FMath::RandRange(0, AbilityIDs.Num() - 1)];
	DefensiveAbilityID = AbilityIDs[FMath::RandRange(0, AbilityIDs.Num() - 1)];
	AttackAbilityID = AbilityIDs[FMath::RandRange(0, AbilityIDs.Num() - 1)];
	ThrowAbilityID = AbilityIDs[FMath::RandRange(0, AbilityIDs.Num() - 1)];
}

bool AAbilityUnit::AreStartAbilitiesPending() const
{
	// Without StartAbilities there is nothing to wait for.
	if (StartAbilities.Num() == 0)
	{
		return false;
	}

	// Retrying has given up - then there is nothing left to wait for.
	if (bStartAbilitiesGaveUp)
	{
		return false;
	}

	// Not started yet - the timer is still pending or all attempts have failed so far.
	if (!bStartAbilitiesLaunched)
	{
		if (StartAbilitiesBlockTimeout <= 0.f)
		{
			return true;   // explicitly block without limit
		}

		const float NowSeconds = GetGameTimeSinceCreation();

		// The clock runs from the FIRST attempt, not from creation: PossessedBy and
		// BeginPlay add GatherControllerTimer to the delay, so the first attempt
		// may only come after 20 s.
		if (StartAbilitiesFirstAttemptTime >= 0.f)
		{
			return (NowSeconds - StartAbilitiesFirstAttemptTime) <= StartAbilitiesBlockTimeout;
		}

		// No attempt has run at all yet. Safety net against a timer that never fires:
		// after one minute there is no more blocking. The number is deliberately generous - it
		// is only meant to catch a total failure, not to govern the normal case.
		return NowSeconds <= 60.f;
	}

	// Started: it is only finished when no ability is active anymore.
	return ActivatedAbilityInstance != nullptr;
}

void AAbilityUnit::ActivateStartAbilitiesOnSpawn()
{
	// Server only
	if (!HasAuthority() || !AbilitySystemComponent)
	{
		return;
	}

	// Check if the unit is currently busy with another ability. Start abilities that run beside the slot
	// (bRunsBesideAbilitySlot, e.g. the research unlocks) do not need it, so they do not wait for production either.
	bool bAllBesideSlot = StartAbilities.Num() > 0;
	for (const TSubclassOf<UGameplayAbilityBase>& StartClass : StartAbilities)
	{
		const UGameplayAbilityBase* StartCDO = StartClass ? StartClass->GetDefaultObject<UGameplayAbilityBase>() : nullptr;
		if (StartCDO && !StartCDO->bRunsBesideAbilitySlot)
		{
			bAllBesideSlot = false;
			break;
		}
	}
	if (ActivatedAbilityInstance != nullptr && !bAllBesideSlot)
	{
		// Reschedule the activation to try again after a delay
		if (UWorld* World = GetWorld())
		{
			float RetryDelay = FMath::Max(0.1f, StartAbilitiesActivationDelay);
			FTimerDelegate Delegate;
			Delegate.BindUFunction(this, FName("ActivateStartAbilitiesOnSpawn"));
			World->GetTimerManager().SetTimer(StartAbilitiesActivationTimer, Delegate, RetryDelay, false);
		}
		return;
	}

	// Starting point for both clocks (retry window and AI lock) - see the explanation at
	// StartAbilitiesFirstAttemptTime. Set only on the very first attempt.
	if (StartAbilitiesFirstAttemptTime < 0.f)
	{
		StartAbilitiesFirstAttemptTime = GetGameTimeSinceCreation();
	}

	int32 Attempts = 0;
	int32 Success = 0;

	for (TSubclassOf<UGameplayAbilityBase>& AbilityClass : StartAbilities)
	{
		if (!AbilityClass)
		{
			continue;
		}

		Attempts++;
		bActivatingStartAbility = true;
		const bool bActivated = AbilitySystemComponent->TryActivateAbilityByClass(AbilityClass);
		bActivatingStartAbility = false;

		if (bActivated)
		{
			Success++;
			// From here on AreStartAbilitiesPending() may report "done" at all.
			bStartAbilitiesLaunched = true;
		}
	}

	// Nothing activated? Then keep trying until it works - time limited.
	//
	// There used to be EXACTLY ONE retry here (bStartAbilitiesRetryScheduled). The assumption was
	// that the ability specs are granted after one more delay. That is
	// a bet on the clock: StartAbilitiesActivationDelay is set to 0.1 s, two
	// attempts therefore cover 0.2 s. If game start takes longer - many units, a
	// client joining later, a slow machine - both attempts were used up and
	// the StartAbility NEVER ran. For GA_ActivateAbilities_Build_Barracks that means: the
	// abilities are not unlocked, for all of them.
	//
	// Now it keeps trying until StartAbilitiesRetryWindow seconds after creation. The
	// interval stays StartAbilitiesActivationDelay, so nothing changes in the normal case - only the
	// exception is caught. If it does not work by then, it is logged instead of failing
	// silently.
	if (Success == 0 && StartAbilities.Num() > 0)
	{
		const float RetryDelay = FMath::Max(0.05f, StartAbilitiesActivationDelay);
		// Counted from the FIRST attempt, not from creation - otherwise the window would already be
		// closed before the first attempt even ran (GatherControllerTimer).
		const float SinceFirstAttempt = GetGameTimeSinceCreation() - StartAbilitiesFirstAttemptTime;
		const bool bInWindow = (StartAbilitiesRetryWindow <= 0.f)
			|| (SinceFirstAttempt + RetryDelay <= StartAbilitiesRetryWindow);

		if (bInWindow)
		{
			if (UWorld* World = GetWorld())
			{
				FTimerDelegate Delegate;
				Delegate.BindUFunction(this, FName("ActivateStartAbilitiesOnSpawn"));
				World->GetTimerManager().SetTimer(StartAbilitiesActivationTimer, Delegate, RetryDelay, false);
			}
		}
		else
		{
			// Gave up: release the lock for the AI, otherwise this building would stay locked for the
			// rest of the match.
			bStartAbilitiesGaveUp = true;
		}
	}
}
