// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.


#include "Controller/PlayerController/ExtendedControllerBase.h"
#include "Core/RTSLog.h"
#include "HAL/IConsoleManager.h"
#include "LandscapeProxy.h"
#include "System/RTSBeaconSubsystem.h"
#include "Controller/PlayerController/CameraControllerBase.h" // LUX-ANPASSUNG (16.08.2026): for the direct-control exception on FMassStopWhileAimingTag

#include "EngineUtils.h"
#include "GameplayTagsManager.h"
#include "Landscape.h"
#include "Core/RTSGround.h"
#include "MassSignalSubsystem.h"
#include "Characters/Camera/ExtendedCameraBase.h"
#include "AI/RLAgent.h"
#include "Characters/Unit/BuildingBase.h"
#include "Actors/EnergyWall.h"
#include "Actors/WorkArea.h"
#include "Actors/AbilityIndicator.h"
#include "Kismet/KismetSystemLibrary.h"  
#include "GameModes/ResourceGameMode.h"
#include "Mass/Signals/MySignals.h"
#include "Mass/MassActorBindingComponent.h"
#include "Hud/HUDBase.h"
#include "GameModes/RTSGameModeBase.h"
#include "Characters/Unit/UnitBase.h"
#include "Characters/Unit/GASUnit.h"
#include "AbilitySystemComponent.h"
#include "GameplayAbilitySpec.h"
#include "GAS/GameplayAbilityBase.h"
#include "Components/PrimitiveComponent.h"
#include "Components/ChildActorComponent.h"
#include "Components/CapsuleComponent.h"
#include "Components/BoxComponent.h"
#include "NavigationSystem.h"
#include "NavigationData.h"   // FPathFindingQuery / IsPartial - only for the building-site diagnostics
#include "NavMesh/RecastNavMesh.h"
#include "NavAreas/NavArea_Default.h"
#include "Engine/EngineTypes.h"
#include "Kismet/GameplayStatics.h"
#include "Net/UnrealNetwork.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "GameFramework/PlayerState.h"
#include "Mass/UnitMassTag.h"
#include "MassEntitySubsystem.h"
#include "Mass/Abilities/CastingFallBackProcessor.h"
#include "MassCommandBuffer.h"
#include "MassCommonFragments.h"
#include "MassNavigationFragments.h"
#include "MassReplicationFragments.h"
#include "MassMovementFragments.h"
#include "MassActorSubsystem.h"
#include "Mass/MassUnitVisualFragments.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Actors/AIExpansionSite.h"
#include "System/UnitVisualManager.h"
#include "Core/UnitData.h"
#include "Components/BuildPlacementPreviewComponent.h"
#include "Core/RTSUnitUtils.h"
#include "Core/RTSUnitGeometry.h"

using namespace RTSUnitUtils;

// A dead building keeps its actor, bounds and EnergyWallArray (emptied) until EndDead destroys it
// DespawnTime + 1 s later. It must not block a drop, snap a wall or count as a wall target:
// players rebuild on the spot of a destroyed tower, and the corpse despawns anyway.
#include "ExtendedControllerPlacementHelpers.h"
using namespace ExtendedControllerPlacement;

void AExtendedControllerBase::BeginPlay()
{
	Super::BeginPlay();

	if (IsLocalController())
	{
		if (UMassSignalSubsystem* SignalSubsystem = GetWorld()->GetSubsystem<UMassSignalSubsystem>())
		{
			ExtractionSignalHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::ResourceExtraction)
				.AddUFunction(this, GET_FUNCTION_NAME_CHECKED(AExtendedControllerBase, HandleExtractionSignal));
		}

		// Placement preview only for the player in front of this screen - never for a remote controller.
		if (bShowBuildPlacementPreview && !BuildPlacementPreview)
		{
			UClass* PreviewClass = BuildPlacementPreviewClass ? *BuildPlacementPreviewClass : UBuildPlacementPreviewComponent::StaticClass();
			BuildPlacementPreview = NewObject<UBuildPlacementPreviewComponent>(this, PreviewClass, TEXT("BuildPlacementPreview"));
			BuildPlacementPreview->RegisterComponent();
		}
	}


}

void AExtendedControllerBase::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	LogSelectedUnitsMassTags();

	MoveDraggedUnit_Implementation(DeltaSeconds);
	MoveWorkArea_Local(DeltaSeconds);
	ShowWorkAreaPlacementHookFeedback();

	if (IsLocalController())
	{
		FVector MouseGround;
		FHitResult Hit;
		if (TraceMouseToGround(MouseGround, Hit))
		{
			UpdateMouseLocationWithThrottling(MouseGround);
		}

		// Call every frame for maximum responsiveness
		ProcessHeldAbilities();
	}

	// Held ability inputs are processed every frame

	// Cleanup indicator if everything is deselected
	if (IsLocalController() && SelectedUnits.IsEmpty() && AbilityIndicatorRefCount > 0)
	{
		while (AbilityIndicatorRefCount > 0)
		{
			HandleAbilityIndicatorEnd();
		}
		Server_ClearAbilityIndicator();
	}

	// Safety Loop: Verify if units associated with the indicator are still valid and aiming
	if (CurrentDraggedAbilityIndicator && !CurrentDraggedAbilityIndicator->AssociatedUnits.IsEmpty())
	{
		TArray<AGASUnit*> UnitsToCleanup;
		for (AGASUnit* Unit : CurrentDraggedAbilityIndicator->AssociatedUnits)
		{
			bool bValid = IsValid(Unit);
			bool bStillAiming = false;
			
			if (bValid)
			{
				// Check if the unit still has an active ability snapshot that matches this indicator class
				if (Unit->CurrentSnapshot.AbilityClass)
				{
					if (UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>())
					{
						if (AbilityCDO->AbilityIndicatorClass == CurrentDraggedAbilityIndicator->GetClass())
						{
							bStillAiming = true;
						}
					}
				}
				else if (GetWorld()->GetTimeSeconds() - Unit->LastAbilitySafetyWindowTime < Unit->AbilityReplicationTolerance)
				{
					// We just pressed it. We hold the indicator active while we wait for the replication from the server.
					bStillAiming = true;
				}
			}

			if (!bValid || !bStillAiming)
			{
				UnitsToCleanup.Add(Unit);
			}
		}

		for (AGASUnit* Unit : UnitsToCleanup)
		{
			HandleAbilityIndicatorEnd(Unit);
		}
	}


	MoveAbilityIndicator_Local(DeltaSeconds);
	UpdateExtractionSounds(DeltaSeconds);
}


void AExtendedControllerBase::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(AExtendedControllerBase, ReplicatedMouseLocation);
}

void AExtendedControllerBase::Server_UpdateMouseLocation_Implementation(FVector NewLocation)
{
	ReplicatedMouseLocation = NewLocation;
}

void AExtendedControllerBase::UpdateMouseLocationWithThrottling(FVector NewLocation)
{
	const float CurrentTime = GetWorld()->GetTimeSeconds();
	const float DeltaTime = CurrentTime - LastMouseRPCTime;
	const float DistSq = FVector::DistSquared(NewLocation, LastSentMouseLocation);

	if (DeltaTime >= 0.05f || DistSq >= 225.f) // 20Hz or > 15 units movement
	{
		Server_UpdateMouseLocation(NewLocation);
		LastMouseRPCTime = CurrentTime;
		LastSentMouseLocation = NewLocation;
	}
}

void AExtendedControllerBase::BatchSetRotateToMouseTagLocally(const TArray<AUnitBase*>& Units, bool bAdd, bool bIsContinuous)
{
	UMassEntitySubsystem* MassSubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>();
	if (!MassSubsystem)
	{
		return;
	}

	int32 CurrentPlayerId = (PlayerState) ? PlayerState->GetPlayerId() : -1;

	FMassEntityManager& EntityManager = MassSubsystem->GetMutableEntityManager();
	for (AUnitBase* Unit : Units)
	{
		if (Unit && Unit->MassActorBindingComponent)
		{
			FMassEntityHandle Entity = Unit->MassActorBindingComponent->GetMassEntityHandle();
			if (Entity.IsValid())
			{
				if (bAdd)
				{
					if (ASpawnerUnit* SpawnerUnit = Cast<ASpawnerUnit>(Unit))
					{
						SpawnerUnit->ActiveRotationPlayerId = CurrentPlayerId;
					}

					EntityManager.Defer().AddTag<FMassRotateToMouseTag>(Entity);

					// LUX-ANPASSUNG (16.08.2026): movement block while aiming, see
					// FMassStopWhileAimingTag in UnitMassTag.h. Exception only for the directly
					// controlled CameraUnit whose running ability permits movement.
					{
						bool bLuxStopWhileAiming = true;
						const UGameplayAbilityBase* LuxRunning = Unit ? Unit->ActivatedAbilityInstance : nullptr;
						if (LuxRunning && !LuxRunning->bStopMovementOnActivation)
						{
							const ACameraControllerBase* LuxPC = Cast<ACameraControllerBase>(this);
							if (LuxPC && LuxPC->bUnitDirectControl && !LuxPC->CameraUnitMouseFollow
								&& LuxPC->CameraUnitWithTag == Unit)
							{
								bLuxStopWhileAiming = false;
							}
						}
						if (bLuxStopWhileAiming)
						{
							EntityManager.Defer().AddTag<FMassStopWhileAimingTag>(Entity);
						}
					}

					if (bIsContinuous)
					{
						if (FMassAIStateFragment* StateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity))
						{
							StateFrag->StateTimerClient = 0.f;
						}
						EntityManager.Defer().AddTag<FMassStateContinuousAttackTag>(Entity);
					}
					
					FMassRotateToMouseFragment RTM;
					EntityManager.Defer().PushCommand<FMassCommandAddFragmentInstances<FMassRotateToMouseFragment>>(Entity, RTM);
				}
				else
				{
					if (ASpawnerUnit* SpawnerUnit = Cast<ASpawnerUnit>(Unit))
					{
						SpawnerUnit->ActiveRotationPlayerId = -1;
					}

					// DIAGNOSTIC [TagDiag] (17.08.2026) - second possible remover (see below
					// ApplyRunAnimationTag and AUnitBase::SetDeselected).
					if (!HasAuthority()
						&& DoesEntityHaveTag(EntityManager, Entity, FMassRotateToMouseTag::StaticStruct()))
					{
					}

					EntityManager.Defer().RemoveTag<FMassRotateToMouseTag>(Entity);
	// LUX-ANPASSUNG (16.08.2026): remove the block tag together with the target tag.
	EntityManager.Defer().RemoveTag<FMassStopWhileAimingTag>(Entity);
					EntityManager.Defer().RemoveTag<FMassStateContinuousAttackTag>(Entity);
					EntityManager.Defer().RemoveFragment<FMassRotateToMouseFragment>(Entity);
				}
			}
		}
	}
}

void AExtendedControllerBase::Server_BatchSetRotateToMouseTag_Implementation(const TArray<AUnitBase*>& Units, bool bAdd, bool bIsContinuous)
{
	BatchSetRotateToMouseTagLocally(Units, bAdd, bIsContinuous);
}

void AExtendedControllerBase::BatchSetRunAnimationTagLocally(const TArray<AUnitBase*>& Units, float Duration, bool bAdd)
{
	UMassEntitySubsystem* MassSubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>();
	if (!MassSubsystem)
	{
		return;
	}

	FMassEntityManager& EntityManager = MassSubsystem->GetMutableEntityManager();
	for (AUnitBase* Unit : Units)
	{
		if (Unit && Unit->MassActorBindingComponent)
		{
			FMassEntityHandle Entity = Unit->MassActorBindingComponent->GetMassEntityHandle();
			if (Entity.IsValid())
			{
				if (bAdd)
				{
					if (DoesEntityHaveTag(EntityManager, Entity, FMassStateContinuousAttackTag::StaticStruct()))
					{
						continue;
					}
					ApplyRunAnimationTag(EntityManager, Entity, Duration, UnitData::Attack);
				}
				else
				{
					EntityManager.Defer().RemoveTag<FRunAnimationTag>(Entity);
					EntityManager.Defer().RemoveFragment<FRunAnimationFragment>(Entity);
				}
			}
		}
	}

	if (IsLocalPlayerController() && !HasAuthority())
	{
		Server_BatchSetRunAnimationTag(Units, Duration, bAdd);
	}
}

void AExtendedControllerBase::Server_BatchSetRunAnimationTag_Implementation(const TArray<AUnitBase*>& Units, float Duration, bool bAdd)
{
	BatchSetRunAnimationTagLocally(Units, Duration, bAdd);
}

void AExtendedControllerBase::ApplyRunAnimationTag(FMassEntityManager& EntityManager, FMassEntityHandle Entity, float Duration, UnitData::EState State)
{
	if (!Entity.IsValid()) return;

	// DIAGNOSTIC [TagDiag] (17.08.2026) - third possible remover of the mouse-target tag.
	// If this path runs on the CLIENT while the server keeps the tag, both sides rotate
	// by different rules - that is the measured jitter during casting.
	if (const UWorld* DiagWorld = EntityManager.GetWorld())
	{
		if (DiagWorld->GetNetMode() == NM_Client
			&& DoesEntityHaveTag(EntityManager, Entity, FMassRotateToMouseTag::StaticStruct()))
		{
		}
	}

	// 1. Transition: Remove RotateToMouse
	EntityManager.Defer().RemoveTag<FMassRotateToMouseTag>(Entity);
	// LUX-ANPASSUNG (16.08.2026): remove the block tag together with the target tag.
	EntityManager.Defer().RemoveTag<FMassStopWhileAimingTag>(Entity);
	EntityManager.Defer().RemoveFragment<FMassRotateToMouseFragment>(Entity);

	if (FMassActorFragment* ActorFrag = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity))
	{
		if (ASpawnerUnit* SpawnerUnit = Cast<ASpawnerUnit>(ActorFrag->GetMutable()))
		{
			SpawnerUnit->ActiveRotationPlayerId = -1;
		}
	}

	// 2. Add RunAnimation
	EntityManager.Defer().AddTag<FRunAnimationTag>(Entity);
	
	FRunAnimationFragment RAF;
	RAF.Duration = Duration; 
	RAF.AnimationState = State;
	EntityManager.Defer().PushCommand<FMassCommandAddFragmentInstances<FRunAnimationFragment>>(Entity, RAF);
	
	// Reset StateTimer for the new state
	if (FMassAIStateFragment* StateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity))
	{
		StateFrag->StateTimer = 0.f;
	}
}

void AExtendedControllerBase::Client_ApplyCustomizations_Implementation(USoundBase* InWaypointSound,
	USoundBase* InRunSound, USoundBase* InAbilitySound, USoundBase* InAttackSound,
	USoundBase* InDropWorkAreaFailedSound, USoundBase* InDropWorkAreaSound)
{
	WaypointSound = InWaypointSound;
	RunSound = InRunSound;
	AbilitySound = InAbilitySound;
	AttackSound = InAttackSound;
	DropWorkAreaFailedSound = InDropWorkAreaFailedSound;
	DropWorkAreaSound = InDropWorkAreaSound;
}

void AExtendedControllerBase::Client_PlaySound2D_Implementation(USoundBase* Sound, float VolumeMultiplier, float PitchMultiplier)
{
	if (Sound)
	{
		UGameplayStatics::PlaySound2D(this, Sound, VolumeMultiplier * GetSoundMultiplier(), PitchMultiplier);
	}
}

void AExtendedControllerBase::FlushPressedKeys()
{
	ClearHeldAbilityInputs();
	Super::FlushPressedKeys();
}
