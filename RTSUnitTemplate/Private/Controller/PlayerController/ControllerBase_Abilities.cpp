// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AControllerBase: effect spawns and ability cancel/queue (split from ControllerBase.cpp, 22.12.2026 - no logic change).

#include "Controller/PlayerController/ControllerBase.h"
#include "Core/RTSLog.h"
#include "Controller/Input/RTSKeyBindings.h"
#include "UnrealClient.h"
#include "NavigationSystem.h" // Include this for navigation functions
#include "Controller/PlayerController/CameraControllerBase.h"
#include "Core/UnitData.h"
#include "AIController.h"
#include "EngineUtils.h"
#include "Landscape.h"
#include "NavModifierVolume.h"
#include "Actors/EffectArea.h"
#include "Actors/MissileRain.h"
#include "Actors/UnitSpawnPlatform.h"
#include "Characters/Camera/ExtendedCameraBase.h"
#include "Characters/Unit/BuildingBase.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "Actors/WorkArea.h"
#include "Actors/Waypoint.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "Kismet/GameplayStatics.h"
#include "Navigation/PathFollowingComponent.h"
#include "Net/UnrealNetwork.h"
#include "NavMesh/NavMeshPath.h"
#include "Components/SkeletalMeshComponent.h"
#include "GameModes/ResourceGameMode.h"
#include "System/StoryTriggerQueueSubsystem.h"
#include "Engine/GameInstance.h"
#include "NavAreas/NavArea_Obstacle.h"
#include "NavMesh/RecastNavMesh.h"
#include "NavFilters/NavigationQueryFilter.h"
#include "AI/Navigation/NavQueryFilter.h"
#include "System/PlayerTeamSubsystem.h"
#include "MassEntitySubsystem.h"
#include "Mass/UnitMassTag.h"
#include "Mass/Abilities/CastingFallBackProcessor.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Controller/PlayerController/ExtendedControllerBase.h"
#include "GAS/GameplayAbilityBase.h"
#include "Characters/Unit/GASUnit.h"
#include "Widgets/RTSMouseCursorWidget.h"
#include "Blueprint/UserWidget.h"
#include "Engine/GameViewportClient.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"



void AControllerBase::SpawnMissileRain(int TeamId, FVector Location) // FVector TargetLocation
{
	if (!MissileRainClass) return;

		FTransform Transform;
		Transform.SetLocation(Location);
		Transform.SetRotation(FQuat(FRotator::ZeroRotator)); // FRotator::ZeroRotator

		
		const auto MyMissileRain = Cast<AMissileRain>
							(UGameplayStatics::BeginDeferredActorSpawnFromClass
							(this, MissileRainClass, Transform,  ESpawnActorCollisionHandlingMethod::AlwaysSpawn));

	if (MyMissileRain != nullptr)
	{
			MyMissileRain->TeamId = TeamId;

			UGameplayStatics::FinishSpawningActor(MyMissileRain, Transform);
	}
	
}

AEffectArea* AControllerBase::SpawnEffectArea(int TeamId, FVector Location, FVector Scale, TSubclassOf<class AEffectArea> EAClass, AUnitBase* ActorToLockOn)
{
	if (!EAClass) return nullptr;
	
	FQuat VisualRotationOffset = FQuat::Identity;
	FVector AreaSpawnLocation = Location;

	UWorld* World = GetWorld();
	if (World)
	{
		FHitResult HitResult;
		FVector TraceStart = Location + FVector(0, 0, 1000);
		FVector TraceEnd = Location - FVector(0, 0, 1000);
		FCollisionQueryParams TraceParams(SCENE_QUERY_STAT(EffectAreaTrace), true);

		if (World->LineTraceSingleByChannel(HitResult, TraceStart, TraceEnd, ECC_WorldStatic, TraceParams))
		{
			AreaSpawnLocation.Z = HitResult.ImpactPoint.Z;
			VisualRotationOffset = AEffectArea::CalculateGroundRotationOffset(HitResult.ImpactNormal, FVector::ForwardVector);
		}
	}

	FTransform Transform;
	Transform.SetLocation(AreaSpawnLocation);
	Transform.SetRotation(FQuat::Identity);

		
	const auto MyEffectArea = Cast<AEffectArea>
						(UGameplayStatics::BeginDeferredActorSpawnFromClass
						(this, EAClass, Transform,  ESpawnActorCollisionHandlingMethod::AlwaysSpawn));
	
	if (MyEffectArea != nullptr)
	{
		MyEffectArea->TeamId = TeamId;
		MyEffectArea->VisualRotationOffset = VisualRotationOffset;

		if(ActorToLockOn)
		{
			MyEffectArea->AttachToComponent(ActorToLockOn->GetMesh(), FAttachmentTransformRules::SnapToTargetNotIncludingScale, FName("rootSocket"));
		}
		
		UGameplayStatics::FinishSpawningActor(MyEffectArea, Transform);
	}
	
	return MyEffectArea;
}

void AControllerBase::DeQueAbility_Implementation(AUnitBase* UnitBase, int ButtonIndex)
{
	UnitBase->DequeueAbility(ButtonIndex);
}

void AControllerBase::CancelCurrentAbility_Implementation(AUnitBase* UnitBase)
{
    // Indicator Cleanup (Server-side)
    if (AExtendedControllerBase* ExtPC = Cast<AExtendedControllerBase>(this))
    {
        if (AGASUnit* GASUnit = Cast<AGASUnit>(UnitBase))
        {
            if (GASUnit->CurrentSnapshot.AbilityClass)
            {
                UGameplayAbilityBase* AbilityCDO = GASUnit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
                if (AbilityCDO && AbilityCDO->AbilityIndicatorClass)
                {
                    ExtPC->HandleAbilityIndicatorEnd(UnitBase);
                }
            }
        }
    }

    // Mass-specific cleanup
    if (AMassUnitBase* MassUnit = Cast<AMassUnitBase>(UnitBase))
    {
        FMassEntityManager* EntityManager;
        FMassEntityHandle EntityHandle;
        if (MassUnit->GetMassEntityData(EntityManager, EntityHandle))
        {
            // Remove the fallback tag first, so the watchdog doesn't interfere
            EntityManager->Defer().RemoveTag<FMassCastingFallbackTag>(EntityHandle);
        }
        
        // Use SwitchEntityTagByState to correctly swap all mass tags (Casting -> Idle)
        MassUnit->SwitchEntityTagByState(UnitData::Idle, MassUnit->UnitStatePlaceholder);
    }
    else
    {
        // Fallback for non-mass units
        UnitBase->SetUnitState(UnitData::Idle);
    }

	UnitBase->UnitControlTimer = 0;
	UnitBase->CancelCurrentAbility();
}
