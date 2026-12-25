// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AExtendedControllerBase: resource extraction signal and sounds (split from ExtendedControllerBase.cpp, 22.12.2026 - no logic change).

#include "Controller/PlayerController/ExtendedControllerBase.h"
#include "Core/RTSLog.h"
#include "HAL/IConsoleManager.h"
#include "LandscapeProxy.h"
#include "System/RTSBeaconSubsystem.h"
#include "Controller/PlayerController/CameraControllerBase.h" // LUX-ANPASSUNG (16.08.2026): for the direct control exception on FMassStopWhileAimingTag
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
#include "NavigationData.h"   // FPathFindingQuery / IsPartial - only for the building site diagnostic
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
#include "ExtendedControllerPlacementHelpers.h"
using namespace RTSUnitUtils;
using namespace ExtendedControllerPlacement;



void AExtendedControllerBase::HandleExtractionSignal(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
	if (!IsLocalController()) return;

	APawn* CurrentPawn = GetPawn();
	FVector CameraLocation = FVector::ZeroVector;
	if (CurrentPawn)
	{
		CameraLocation = CurrentPawn->GetActorLocation();
	}
	else
	{
		FRotator CameraRotation = FRotator::ZeroRotator;
		GetPlayerViewPoint(CameraLocation, CameraRotation);
	}

	UMassEntitySubsystem* EntitySubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>();
	if (!EntitySubsystem) return;

	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
	const float CurrentTime = GetWorld()->GetTimeSeconds();

	// Temporary map to find the best (closest) source in this specific signal batch
	TMap<EResourceType, FExtractionAudioData> BestInThisSignal;

	for (const FMassEntityHandle& Entity : Entities)
	{
		if (!EntityManager.IsEntityValid(Entity)) continue;

		FMassActorFragment* ActorFrag = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
		if (!ActorFrag) continue;

		AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(ActorFrag->GetMutable());
		if (!Worker || !Worker->ResourcePlace) continue;

		AWorkArea* Area = Worker->ResourcePlace;
		EResourceType ResType = Area->ConvertWorkAreaTypeToResourceType(Area->Type);
		if (ResType == EResourceType::MAX) continue;

		float Distance = FVector::Dist(CameraLocation, Area->GetActorLocation());
		
		float DistanceMultiplier = FMath::Clamp(1.0f - (Distance / ExtractionSoundDistance), 0.0f, 1.0f);
		float Volume = Area->ExtractionSoundVolume * DistanceMultiplier;

		FExtractionAudioData* ExistingBest = BestInThisSignal.Find(ResType);
		if (!ExistingBest || Distance < ExistingBest->Distance)
		{
			BestInThisSignal.Add(ResType, FExtractionAudioData(Area, Distance, Volume, CurrentTime));
		}
	}
	
	// Update the persistent signaled extractions map with results from this signal batch
	// This ensures LastSignalTime is updated for all active resource types, preventing premature timeouts.
	for (auto& Entry : BestInThisSignal)
	{
		SignaledExtractions.Add(Entry.Key, Entry.Value);
	}
}

void AExtendedControllerBase::UpdateExtractionSounds(float DeltaSeconds)
{
	if (!IsLocalController()) return;

	UWorld* World = GetWorld();
	if (!World) return;

	float CurrentSoundMultiplier = GetSoundMultiplier();
	const float CurrentTime = World->GetTimeSeconds();
	const float SignalTimeout = 0.5f; // Keep the sound for a bit longer than the signal interval

	// Now handle the audio components
	for (uint8 i = 0; i < (uint8)EResourceType::MAX; ++i)
	{
		EResourceType Type = (EResourceType)i;
		FExtractionAudioData* SignaledData = SignaledExtractions.Find(Type);
		UAudioComponent* AudioComp = ExtractionAudioComponents.FindRef(Type);

		// Check if we have recent signaled data
		bool bIsRecentlySignaled = SignaledData && (CurrentTime - SignaledData->LastSignalTime) < SignalTimeout;

		if (bIsRecentlySignaled && IsValid(SignaledData->WorkArea) && IsValid(SignaledData->WorkArea->ExtractionSound))
		{
			float FinalVolume = CurrentSoundMultiplier * SignaledData->Volume;
			AWorkArea* WorkArea = SignaledData->WorkArea;
			USoundBase* Sound = WorkArea->ExtractionSound;

			if (!IsValid(AudioComp))
			{
				AudioComp = UGameplayStatics::SpawnSound2D(this, Sound, 0.f, 1.f, 0.f, nullptr, false, true);
				if (AudioComp)
				{
					ExtractionAudioComponents.Add(Type, AudioComp);
					AudioComp->FadeIn(ExtractionSoundFadeInDuration, FinalVolume);
				}
			}
			else
			{
				if (AudioComp->Sound != Sound)
				{
					AudioComp->FadeOut(WorkArea->ExtractionSoundFadeOutDuration, 0.f);
					AudioComp = UGameplayStatics::SpawnSound2D(this, Sound, 0.f, 1.f, 0.f, nullptr, false, true);
					if (AudioComp)
					{
						ExtractionAudioComponents.Add(Type, AudioComp);
						AudioComp->FadeIn(ExtractionSoundFadeInDuration, FinalVolume);
					}
				}
				else if (!AudioComp->IsPlaying())
				{
					AudioComp->FadeIn(ExtractionSoundFadeInDuration, FinalVolume);
				}
				else
				{
					AudioComp->SetVolumeMultiplier(FinalVolume);
				}
			}
		}
		else if (IsValid(AudioComp))
		{
			// If we don't have signaled data, fade out if playing and then remove from management
			if (AudioComp->IsPlaying())
			{
				AudioComp->FadeOut(1.0f, 0.f);
			}
			ExtractionAudioComponents.Remove(Type);
		}
	}

	// We don't empty SignaledExtractions here because it's used as a cache across frames 
	// until SignalTimeout is reached.
}
