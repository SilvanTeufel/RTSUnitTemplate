// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/Signals/UnitStateProcessor.h"
#include "Core/RTSLog.h"

// Source: UnitStateProcessor.cpp
#include "AIController.h"
#include "CanvasTypes.h"
#include "MassSignalSubsystem.h"
#include "MassEntitySubsystem.h"
#include "MassEntityManager.h"
#include "MassActorSubsystem.h"
#include "MassNavigationSubsystem.h"
#include "Characters/Unit/UnitBase.h" // Include your AUnitBase header
#include "Mass/Signals/MySignals.h" // Include your signal definition header
#include "Characters/Unit/MassUnitBase.h"
#include "Mass/MassUnitVisualFragments.h"
#include "Widgets/UnitBaseHealthBar.h"
#include "MassMovementFragments.h"
#include "MassCommonFragments.h"
#include "Mass/UnitMassTag.h"
#include "Math/Vector2D.h"
#include "MassExecutionContext.h" 
#include "MassNavigationFragments.h"
#include "Characters/Unit/BuildingBase.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "Core/RTSFileMeasurement.h"
#include "Components/StaticMeshComponent.h"
#include "Actors/WorkArea.h"
#include "Actors/Waypoint.h"
#include "Actors/EnergyWall.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "GameModes/ResourceGameMode.h"
#include "System/ResourceVisualManager.h"
#include "GameModes/RTSGameModeBase.h"
#include "Engine/CanvasRenderTarget2D.h"
#include "Engine/Canvas.h"
#include "Engine/TextureRenderTarget2D.h"
#include "CanvasItem.h"
#include "CanvasTypes.h"
#include "NavModifierComponent.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "Engine/World.h"
#include "Engine/EngineTypes.h"
#include "Kismet/KismetRenderingLibrary.h"
#include "Engine/GameViewportClient.h"
#include "Mass/States/ChaseStateProcessor.h"
#include "Async/Async.h"
#include "NavigationSystem.h"
#include "Mass/Projectile/ProjectileVisualManager.h"
#include "NiagaraFunctionLibrary.h"
#include "Kismet/GameplayStatics.h"
#include "Characters/Unit/UnitBase.h"
#include "StructUtils/InstancedStruct.h"
#include "Mass/Signals/MySignals.h"
#include "Actors/Projectile.h"
#include "Actors/EffectArea.h"
#include "NavAreas/NavArea_Obstacle.h"
#include "EngineUtils.h"
#include "MassReplicationFragments.h"
#include "Mass/Replication/UnitClientBubbleInfo.h"
#include "Mass/Replication/UnitRegistryReplicator.h"
#include "Mass/Replication/ReplicationSettings.h"
#include "Characters/Unit/PerformanceUnit.h"
#include "Characters/Unit/TransportUnit.h"
#include "Characters/Unit/BuildingBase.h"
#include "Components/CapsuleComponent.h"
#include "Core/CollisionUtils.h"
#include "Core/RTSUnitUtils.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "System/AutoAbilitySubsystem.h"
using namespace RTSUnitUtils;

UUnitStateProcessor::UUnitStateProcessor(): EntityQuery()
{
	ExecutionFlags = (int32)EProcessorExecutionFlags::Server | (int32)EProcessorExecutionFlags::Standalone;
    ProcessingPhase = EMassProcessingPhase::PostPhysics; // Run fairly late
	bRequiresGameThreadExecution = true;
    bAutoRegisterWithProcessingPhases = true; // Don't need ticking execute
}

void UUnitStateProcessor::InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager)
{
    Super::InitializeInternal(Owner, EntityManager);
    // Get subsystems
	World = Owner.GetWorld();

	if (!World) return;
	
    SignalSubsystem = World->GetSubsystem<UMassSignalSubsystem>();
    EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>();

	if (EntitySubsystem)
	{
		//UE_LOG(LogRTSMass, Warning, TEXT("EntitySubsystem FOUND!!!!!!"));
	}
	
	if (SignalSubsystem)
	{
		// Binding order = handler order on shared signals; keep it (it is the order the handlers were bound in before 22.12.2026).
		for (const FName& SignalName : StateChangeSignals)
		{
			AddSignalBinding(SignalName, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, ChangeUnitState));
		}
		AddSignalBinding(UnitSignals::SyncUnitBase, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, SyncUnitBase));
		AddSignalBinding(UnitSignals::SetUnitToChase, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, SetUnitToChase));
		AddSignalBinding(UnitSignals::UseRangedAbilitys, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, UnitActivateRangedAbilities));
		AddSignalBinding(UnitSignals::MeleeAttack, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, UnitMeeleAttack));
		AddSignalBinding(UnitSignals::RangedAttack, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, UnitRangedAttack));
		AddSignalBinding(UnitSignals::StartDead, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, HandleStartDead));
		AddSignalBinding(UnitSignals::EndDead, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, HandleEndDead));
		AddSignalBinding(UnitSignals::PISwitcher, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, IdlePatrolSwitcher));
		AddSignalBinding(UnitSignals::SetUnitStatePlaceholder, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, SetToUnitStatePlaceholder));
		AddSignalBinding(UnitSignals::EndCast, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, EndCast));
		AddSignalBinding(UnitSignals::SyncCastTime, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, SyncCastTime));
		AddSignalBinding(UnitSignals::SyncRepairTime, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, SyncRepairTime));
		AddSignalBinding(UnitSignals::ReachedBase, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, HandleReachedBase));
		AddSignalBinding(UnitSignals::GetResource, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, HandleGetResource));
		AddSignalBinding(UnitSignals::GetClosestBase, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, HandleGetClosestBaseArea));
		AddSignalBinding(UnitSignals::SpawnBuildingRequest, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, HandleSpawnBuildingRequest));
		AddSignalBinding(UnitSignals::UnitSpawned, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, HandleUnitSpawnedSignal));
		AddSignalBinding(UnitSignals::UpdateWorkerMovement, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, UpdateWorkerMovement));
		AddSignalBinding(UnitSignals::LoadUnit, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, HandleLoadUnit));
	}
}

void UUnitStateProcessor::AddSignalBinding(FName SignalName, FName HandlerName)
{
	FSignalBinding& Binding = SignalBindings.AddDefaulted_GetRef();
	Binding.SignalName = SignalName;
	Binding.Handle = SignalSubsystem->GetSignalDelegateByName(SignalName).AddUFunction(this, HandlerName);
}


void UUnitStateProcessor::UnbindDelegates_Internal()
{
	if (bDelegatesUnbound)
	{
		return;
	}
	bDelegatesUnbound = true;

	if (SignalSubsystem)
	{
		for (FSignalBinding& Binding : SignalBindings)
		{
			if (Binding.Handle.IsValid())
			{
				SignalSubsystem->GetSignalDelegateByName(Binding.SignalName).Remove(Binding.Handle);
				Binding.Handle.Reset();
			}
		}
	}
	SignalBindings.Reset();

	SignalSubsystem = nullptr;
	EntitySubsystem = nullptr;
}

void UUnitStateProcessor::UnbindDelegates_GameThread()
{
	// Always defer to the next GameThread tick to avoid removing delegates while they may be broadcasting
	TWeakObjectPtr<UUnitStateProcessor> WeakThis(this);
	AsyncTask(ENamedThreads::GameThread, [WeakThis]()
	{
		if (UUnitStateProcessor* StrongThis = WeakThis.Get())
		{
			if (StrongThis->World)
			{
				FTimerDelegate TimerDel;
				TWeakObjectPtr<UUnitStateProcessor> InnerWeak = StrongThis;
				TimerDel.BindLambda([InnerWeak]()
				{
					if (UUnitStateProcessor* InnerStrong = InnerWeak.Get())
					{
						InnerStrong->UnbindDelegates_Internal();
					}
				});
				StrongThis->World->GetTimerManager().SetTimerForNextTick(TimerDel);
			}
			else
			{
				StrongThis->UnbindDelegates_Internal();
			}
		}
	});
}

void UUnitStateProcessor::BeginDestroy()
{
	// Mark shutting down so incoming signals early-out
	bIsShuttingDown = true;
	// Ensure delegate unbinding happens on the game thread and deferred to next tick to avoid races
	UnbindDelegates_GameThread();
	Super::BeginDestroy();
}

void UUnitStateProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.Initialize(EntityManager);
	EntityQuery.AddTagRequirement<FMassIsEffectAreaTag>(EMassFragmentPresence::None);
    EntityQuery.RegisterWithProcessor(*this);
}

void UUnitStateProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{
	// Siehe mass_scopes: macht diesen Prozessor als Spalte Exclusive/UUnitStateProcessor im CSV sichtbar.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UUnitStateProcessor);


  
}

bool UUnitStateProcessor::CanRunGameThreadTask(const TWeakObjectPtr<UUnitStateProcessor>& WeakThis, UWorld*& OutWorld)
{
	OutWorld = nullptr;
	const UUnitStateProcessor* Processor = WeakThis.Get();
	if (!Processor || Processor->bIsShuttingDown || !Processor->EntitySubsystem)
	{
		return false;
	}
	OutWorld = Processor->EntitySubsystem->GetWorld();
	return OutWorld && !OutWorld->bIsTearingDown;
}
