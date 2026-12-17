// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Mass/Signals/UnitStateProcessor.h"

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
#include "Core/RTSDateiMessung.h"
#include "Components/StaticMeshComponent.h"
#include "Actors/WorkArea.h"
#include "Actors/Waypoint.h"
#include "Actors/EnergyWall.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "GameModes/ResourceGameMode.h"
#include "Subsystems/ResourceVisualManager.h"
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

// Diagnostic: set `RTS.WorkerMineLog 1` in the console to trace why an idle worker does/doesn't
// switch to GoToResourceExtraction. Logs once per SynchronizeUnitState worker pass.
static TAutoConsoleVariable<int32> CVarRTS_WorkerMineLog(
	TEXT("RTS.WorkerMineLog"),
	0,
	TEXT("Log idle-worker auto-mining gating in UUnitStateProcessor::SynchronizeUnitState (0=off, 1=on)."),
	ECVF_Default);

namespace
{
	FVector ComputeImpactSurfaceXY(const AActor* Attacker, const AActor* Target)
	{
		return FCollisionUtils::ComputeImpactSurfaceXY(Attacker, Target);
	}
}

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
		//UE_LOG(LogTemp, Warning, TEXT("EntitySubsystem FOUND!!!!!!"));
	}
	
    if (SignalSubsystem)
    {
    	//UE_LOG(LogTemp, Warning, TEXT("SignalSubsystem FOUND!!!!!!"));
        // List of signal names that should trigger ChangeUnitState

        // Register the same handler function for each signal in the list
        for (const FName& SignalName : StateChangeSignals)
        {
            // Use AddUFunction since ChangeUnitState is a UFUNCTION
            FDelegateHandle NewHandle = SignalSubsystem->GetSignalDelegateByName(SignalName)
                .AddUFunction(this, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, ChangeUnitState));

            StateChangeSignalDelegateHandle.Add(NewHandle);
            // Optional: Store handles if you need precise unregistration later
            // if (NewHandle.IsValid()) { StateSignalDelegateHandles.Add(NewHandle); }
        }

   		// Sight change signals are now handled by UnitSightProcessor on both client and server.
   		// Intentionally not binding here to avoid server-only handling.
     if (GetWorld() && GetWorld()->IsNetMode(NM_Client))
     {
     }
    	
    	SyncUnitBaseDelegateHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::SyncUnitBase)
				.AddUFunction(this, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, SyncUnitBase));
    	
    	SetUnitToChaseSignalDelegateHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::SetUnitToChase)
				.AddUFunction(this, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, SetUnitToChase));


    
    	RangedAbilitySignalDelegateHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::UseRangedAbilitys)
		  .AddUFunction(this, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, UnitActivateRangedAbilities));
    	
    	MeleeAttackSignalDelegateHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::MeleeAttack)
				.AddUFunction(this, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, UnitMeeleAttack));

    	RangedAttackSignalDelegateHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::RangedAttack)
				.AddUFunction(this, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, UnitRangedAttack));

    	StartDeadSignalDelegateHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::StartDead)
				.AddUFunction(this, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, HandleStartDead));

    	EndDeadSignalDelegateHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::EndDead)
				.AddUFunction(this, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, HandleEndDead));
    	
    	IdlePatrolSwitcherDelegateHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::PISwitcher)
				.AddUFunction(this, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, IdlePatrolSwitcher));


    	UnitStatePlaceholderDelegateHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::SetUnitStatePlaceholder)
                    .AddUFunction(this, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, SetToUnitStatePlaceholder));
    	
    
    	EndCastDelegateHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::EndCast)
                    .AddUFunction(this, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, EndCast));
        
    	
    	SyncCastTimeDelegateHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::SyncCastTime)
				.AddUFunction(this, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, SyncCastTime));

     
    
    // Repair time sync
    if (SignalSubsystem)
    {
        FDelegateHandle NewRepairSyncHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::SyncRepairTime)
            .AddUFunction(this, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, SyncRepairTime));
        SightChangeRequestDelegateHandle.Add(NewRepairSyncHandle);
    }
    	


    	ReachedBaseDelegateHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::ReachedBase)
				.AddUFunction(this, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, HandleReachedBase));

    	GetResourceDelegateHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::GetResource)
				.AddUFunction(this, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, HandleGetResource));
    	
    	StartBuildActionDelegateHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::GetClosestBase)
				.AddUFunction(this, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, HandleGetClosestBaseArea));

    	SpawnBuildingRequestDelegateHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::SpawnBuildingRequest)
				.AddUFunction(this, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, HandleSpawnBuildingRequest));

    	SpawnSignalDelegateHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::UnitSpawned)
				.AddUFunction(this, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, HandleUnitSpawnedSignal));

		ProjectileImpactSignalDelegateHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::ProjectileImpact)
				.AddUFunction(this, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, HandleProjectileImpact));

   		UpdateWorkerMovementDelegateHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::UpdateWorkerMovement)
				.AddUFunction(this, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, UpdateWorkerMovement));

		LoadUnitDelegateHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::LoadUnit)
				.AddUFunction(this, GET_FUNCTION_NAME_CHECKED(UUnitStateProcessor, HandleLoadUnit));

		// Follow feature delegates removed: following now uses FriendlyTargetEntity on FMassAITargetFragment
		}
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
		// Unregister all signal handlers safely (must run on GameThread)
		for (int i = 0; i < StateChangeSignalDelegateHandle.Num(); i++)
		{
			if (StateChangeSignalDelegateHandle[i].IsValid())
			{
				auto& Delegate = SignalSubsystem->GetSignalDelegateByName(StateChangeSignals[i]);
				Delegate.Remove(StateChangeSignalDelegateHandle[i]);
				StateChangeSignalDelegateHandle[i].Reset();
			}
		}

		for (int i = 0; i < SightChangeRequestDelegateHandle.Num(); i++)
		{
			if (SightChangeRequestDelegateHandle[i].IsValid())
			{
				auto& Delegate = SignalSubsystem->GetSignalDelegateByName(SightChangeSignals[i]);
				Delegate.Remove(SightChangeRequestDelegateHandle[i]);
				SightChangeRequestDelegateHandle[i].Reset();
			}
		}
		
		if (FogParametersDelegateHandle.IsValid())
		{
			auto& Delegate = SignalSubsystem->GetSignalDelegateByName(UnitSignals::UpdateFogMask);
			Delegate.Remove(FogParametersDelegateHandle);
			FogParametersDelegateHandle.Reset();
		}

		if (SyncUnitBaseDelegateHandle.IsValid())
		{
			auto& Delegate = SignalSubsystem->GetSignalDelegateByName(UnitSignals::SyncUnitBase);
			Delegate.Remove(SyncUnitBaseDelegateHandle);
			SyncUnitBaseDelegateHandle.Reset();
		}
		
		if (SetUnitToChaseSignalDelegateHandle.IsValid())
		{
			auto& Delegate = SignalSubsystem->GetSignalDelegateByName(UnitSignals::SetUnitToChase);
			Delegate.Remove(SetUnitToChaseSignalDelegateHandle);
			SetUnitToChaseSignalDelegateHandle.Reset();
		}

		if (RangedAbilitySignalDelegateHandle.IsValid())
		{
			auto& Delegate = SignalSubsystem->GetSignalDelegateByName(UnitSignals::UseRangedAbilitys);
			Delegate.Remove(RangedAbilitySignalDelegateHandle);
			RangedAbilitySignalDelegateHandle.Reset();
		}
		
		if (MeleeAttackSignalDelegateHandle.IsValid())
		{
			auto& Delegate = SignalSubsystem->GetSignalDelegateByName(UnitSignals::MeleeAttack);
			Delegate.Remove(MeleeAttackSignalDelegateHandle);
			MeleeAttackSignalDelegateHandle.Reset();
		}
		
		if (RangedAttackSignalDelegateHandle.IsValid())
		{
			auto& Delegate = SignalSubsystem->GetSignalDelegateByName(UnitSignals::RangedAttack);
			Delegate.Remove(RangedAttackSignalDelegateHandle);
			RangedAttackSignalDelegateHandle.Reset();
		}

		if (StartDeadSignalDelegateHandle.IsValid())
		{
			auto& Delegate = SignalSubsystem->GetSignalDelegateByName(UnitSignals::StartDead);
			Delegate.Remove(StartDeadSignalDelegateHandle);
			StartDeadSignalDelegateHandle.Reset();
		}

		if (EndDeadSignalDelegateHandle.IsValid())
		{
			auto& Delegate = SignalSubsystem->GetSignalDelegateByName(UnitSignals::EndDead);
			Delegate.Remove(EndDeadSignalDelegateHandle);
			EndDeadSignalDelegateHandle.Reset();
		}
		
		if (IdlePatrolSwitcherDelegateHandle.IsValid())
		{
			auto& Delegate = SignalSubsystem->GetSignalDelegateByName(UnitSignals::PISwitcher);
			Delegate.Remove(IdlePatrolSwitcherDelegateHandle);
			IdlePatrolSwitcherDelegateHandle.Reset();
		}

		if (UnitStatePlaceholderDelegateHandle.IsValid())
		{
			auto& Delegate = SignalSubsystem->GetSignalDelegateByName(UnitSignals::SetUnitStatePlaceholder);
			Delegate.Remove(UnitStatePlaceholderDelegateHandle);
			UnitStatePlaceholderDelegateHandle.Reset();
		}

		if (EndCastDelegateHandle.IsValid())
		{
			auto& Delegate = SignalSubsystem->GetSignalDelegateByName(UnitSignals::EndCast);
			Delegate.Remove(EndCastDelegateHandle);
			EndCastDelegateHandle.Reset();
		}
		
		if (SyncCastTimeDelegateHandle.IsValid())
		{
			auto& Delegate = SignalSubsystem->GetSignalDelegateByName(UnitSignals::SyncCastTime);
			Delegate.Remove(SyncCastTimeDelegateHandle);
			SyncCastTimeDelegateHandle.Reset();
		}

		if (EndCastDelegateHandle.IsValid())
		{
			auto& Delegate = SignalSubsystem->GetSignalDelegateByName(UnitSignals::EndCast);
			Delegate.Remove(EndCastDelegateHandle);
			EndCastDelegateHandle.Reset();
		}

		if (ReachedBaseDelegateHandle.IsValid())
		{
			auto& Delegate = SignalSubsystem->GetSignalDelegateByName(UnitSignals::ReachedBase);
			Delegate.Remove(ReachedBaseDelegateHandle);
			ReachedBaseDelegateHandle.Reset();
		}

		if (GetResourceDelegateHandle.IsValid())
		{
			auto& Delegate = SignalSubsystem->GetSignalDelegateByName(UnitSignals::GetResource);
			Delegate.Remove(GetResourceDelegateHandle);
			GetResourceDelegateHandle.Reset();
		}
		
		if (StartBuildActionDelegateHandle.IsValid())
		{
			auto& Delegate = SignalSubsystem->GetSignalDelegateByName(UnitSignals::GetClosestBase);
			Delegate.Remove(StartBuildActionDelegateHandle);
			StartBuildActionDelegateHandle.Reset();
		}
		
		if (SpawnBuildingRequestDelegateHandle.IsValid())
		{
			auto& Delegate = SignalSubsystem->GetSignalDelegateByName(UnitSignals::SpawnBuildingRequest);
			Delegate.Remove(SpawnBuildingRequestDelegateHandle);
			SpawnBuildingRequestDelegateHandle.Reset();
		}

		if (SpawnSignalDelegateHandle.IsValid())
		{
			auto& Delegate = SignalSubsystem->GetSignalDelegateByName(UnitSignals::UnitSpawned);
			Delegate.Remove(SpawnSignalDelegateHandle);
			SpawnSignalDelegateHandle.Reset();
		}

		if (UpdateWorkerMovementDelegateHandle.IsValid())
		{
			auto& Delegate = SignalSubsystem->GetSignalDelegateByName(UnitSignals::UpdateWorkerMovement);
			Delegate.Remove(UpdateWorkerMovementDelegateHandle);
			UpdateWorkerMovementDelegateHandle.Reset();
		}

		if (LoadUnitDelegateHandle.IsValid())
		{
			auto& Delegate = SignalSubsystem->GetSignalDelegateByName(UnitSignals::LoadUnit);
			Delegate.Remove(LoadUnitDelegateHandle);
			LoadUnitDelegateHandle.Reset();
		}
	}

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

void UUnitStateProcessor::HandleUpdateFollowMovement(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
	// Deprecated: Follow movement is now handled directly by state processors via FriendlyTargetEntity.
	return;
}

void UUnitStateProcessor::HandleCheckFollowAssigned(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
	// Deprecated: Follow assignment check is now handled directly in state processors using FriendlyTargetEntity.
	return;
}

void UUnitStateProcessor::SwitchState(FName SignalName, FMassEntityHandle& Entity, const FMassEntityManager& EntityManager)
{
	
	        // Check entity validity *on the game thread*
            if (!EntityManager.IsEntityActive(Entity)) 
            {
                return;
            }
            // Get fragments and actors *on the game thread*
            FMassActorFragment* ActorFragPtr = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
			FMassAIStateFragment* StateFragment = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity);

	
			//FMassCombatStatsFragment* CombatStatsFrag = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(Entity);
			//if (CombatStatsFrag->TeamId == 3)
			//UE_LOG(LogTemp, Error, TEXT("SwitchState! %s"), *SignalName.ToString());
	
	
            if (ActorFragPtr)
            {
                if (StateFragment)
                {
                    StateFragment->SwitchingStateClient = false;
                }
                AActor* Actor = ActorFragPtr->GetMutable(); 
                if (IsValid(Actor)) 
                {
                    AUnitBase* UnitBase = Cast<AUnitBase>(Actor);
                    AEffectArea* EffectArea = Cast<AEffectArea>(Actor);
            
                    if (UnitBase)
                    {
                        // *** Mass Tag Modifications MUST be inside the Game Thread Task ***
                        // --- Remove old tags ---
                        // Note: Using EntityManager directly here, NOT a separate command buffer object usually.
                        if (SignalName != UnitSignals::Idle)EntityManager.Defer().RemoveTag<FMassStateIdleTag>(Entity);
                        if (SignalName != UnitSignals::Chase)EntityManager.Defer().RemoveTag<FMassStateChaseTag>(Entity);
                        if (SignalName != UnitSignals::Attack)EntityManager.Defer().RemoveTag<FMassStateAttackTag>(Entity);
                        if (SignalName != UnitSignals::Pause)EntityManager.Defer().RemoveTag<FMassStatePauseTag>(Entity);
                        //if (SignalName != UnitSignals::Dead)EntityManager.Defer().RemoveTag<FMassStateDeadTag>(Entity); 
                        if (SignalName != UnitSignals::Run)EntityManager.Defer().RemoveTag<FMassStateRunTag>(Entity);
                        if (SignalName != UnitSignals::PatrolRandom)EntityManager.Defer().RemoveTag<FMassStatePatrolRandomTag>(Entity);
                        if (SignalName != UnitSignals::PatrolIdle)EntityManager.Defer().RemoveTag<FMassStatePatrolIdleTag>(Entity);
                        if (SignalName != UnitSignals::Casting)EntityManager.Defer().RemoveTag<FMassStateCastingTag>(Entity);
                    	if (SignalName != UnitSignals::IsAttacked)EntityManager.Defer().RemoveTag<FMassStateIsAttackedTag>(Entity);

                    	if (SignalName != UnitSignals::GoToBase) EntityManager.Defer().RemoveTag<FMassStateGoToBaseTag>(Entity);
                    	if (SignalName != UnitSignals::GoToBuild) EntityManager.Defer().RemoveTag<FMassStateGoToBuildTag>(Entity);
						if (SignalName != UnitSignals::Build) EntityManager.Defer().RemoveTag<FMassStateBuildTag>(Entity);if (SignalName != UnitSignals::GoToResourceExtraction) EntityManager.Defer().RemoveTag<FMassStateGoToResourceExtractionTag>(Entity);
						if (SignalName != UnitSignals::ResourceExtraction) EntityManager.Defer().RemoveTag<FMassStateResourceExtractionTag>(Entity);
                        
						// Repair-specific
						if (SignalName != UnitSignals::GoToRepair) EntityManager.Defer().RemoveTag<FMassStateGoToRepairTag>(Entity);
						if (SignalName != UnitSignals::Repair) EntityManager.Defer().RemoveTag<FMassStateRepairTag>(Entity);
                        	
                     // --- Add new tag ---
                    	if (SignalName == UnitSignals::Idle)
                    	{
                    		if (StateFragment->CanAttack && StateFragment->IsInitialized)
                    		{
                    			EntityManager.Defer().AddTag<FMassStateDetectTag>(Entity);
                    		}
                    		
                    		EntityManager.Defer().AddTag<FMassStateIdleTag>(Entity);
                    		StateFragment->PlaceholderSignal = UnitSignals::Idle;
                    		UnitBase->UnitStatePlaceholder = UnitData::Idle;
         
                    	}
                        else if (SignalName == UnitSignals::Chase)
                        {
                        	if (StateFragment->CanAttack && StateFragment->IsInitialized) EntityManager.Defer().AddTag<FMassStateDetectTag>(Entity);

                        	// Neue Verfolgung, neue Messlatte: sonst zaehlt der Stall-Waechter die
                        	// Bestdistanz einer FRUEHEREN Jagd weiter und meldet sofort Stillstand.
                        	StateFragment->BestTargetDistance = TNumericLimits<float>::Max();
                        	StateFragment->BestTargetRefDestination = FVector::ZeroVector;
                        	StateFragment->NoProgressTimer = 0.f;

	                        EntityManager.Defer().AddTag<FMassStateChaseTag>(Entity);
                        }
                        else if (SignalName == UnitSignals::Attack)
                        {
                        	if (StateFragment->CanAttack && StateFragment->IsInitialized) EntityManager.Defer().AddTag<FMassStateDetectTag>(Entity);
                        	
	                        EntityManager.Defer().AddTag<FMassStateAttackTag>(Entity);
                        }
                        else if (SignalName == UnitSignals::Dead)
                        {
                        	StateFragment->DeathTime  = World->GetTimeSeconds();
	                        EntityManager.Defer().AddTag<FMassStateDeadTag>(Entity);

                            // If a ConstructionUnit dies: destroy its WorkArea and send its Worker back to placeholder
                            if (AConstructionUnit* CU = Cast<AConstructionUnit>(UnitBase))
                            {
                            	if (World && !World->IsNetMode(NM_Client))
                            	{
                         					// Destroy an orphaned rally waypoint the site carried but never handed off:
                         					// the site died before a building was spawned, so the waypoint was never
                         					// registered on a building and its AssignedUnitCount stays 0. The <=0 guard
                         					// protects a waypoint already handed to a finished building (count 1). The
                         					// success handoff destroys the CU via CU->Destroy, not this Dead signal.
                         					if (IsValid(CU->NextWaypoint) && CU->NextWaypoint->GetAssignedUnitCount() <= 0)
                         					{
                         						CU->NextWaypoint->Destroy(true, true);
                         					}
                         					CU->NextWaypoint = nullptr;
                         					if (CU->WorkArea)
                         					{
                         						// Clear back-reference and destroy the area
                         						if (CU->WorkArea->ConstructionUnit == CU)
                         						{
                         							CU->WorkArea->ConstructionUnit = nullptr;
                         						}
                         						CU->WorkArea->Destroy(false, true);
                         						CU->WorkArea = nullptr;
                         					}
                         					if (ABuildingBase* Host = Cast<ABuildingBase>(CU->Worker))
                         					{
                         						// A dead extension site frees its host again (the Blueprint IsDead unlock reads
                         						// the WorkArea/BuildArea pointers cleared right here).
                         						Host->RefreshExtensionBuildAbility();
                         					}
                         					if (CU->Worker)
                         					{
                         						// Optionally clear the worker's BuildArea to avoid dangling refs
                         						CU->Worker->BuildArea = nullptr;
                         						FMassEntityManager* WorkerMgr = nullptr;
                         						FMassEntityHandle WorkerEntity;
                         						if (CU->Worker->GetMassEntityData(WorkerMgr, WorkerEntity))
                         						{
                         							if (SignalSubsystem)
                         							{
                         								if (WorkerMgr && WorkerMgr->IsEntityValid(WorkerEntity))
                         								{
                         									// Split call to avoid macro parsing issues
                         									UMassSignalSubsystem* LocalSignalSubsystem = SignalSubsystem;
                         									LocalSignalSubsystem->SignalEntity(UnitSignals::SetUnitStatePlaceholder, WorkerEntity);
                         								}
                         							}
                         						}
                         					}
                            	}
                            }
                        }
                        else if (SignalName == UnitSignals::PatrolIdle)
                        {
                        	if (StateFragment->CanAttack && StateFragment->IsInitialized) EntityManager.Defer().AddTag<FMassStateDetectTag>(Entity);
                        	
	                        EntityManager.Defer().AddTag<FMassStatePatrolIdleTag>(Entity);
                        	StateFragment->PlaceholderSignal = UnitSignals::PatrolIdle;
                        	UnitBase->UnitStatePlaceholder = UnitData::PatrolIdle;
                        }
                       	else if (SignalName == UnitSignals::PatrolRandom)
                       	{
                       		if (StateFragment->CanAttack && StateFragment->IsInitialized)
                       		{
                       			EntityManager.Defer().AddTag<FMassStateDetectTag>(Entity);
                       		}

                        	EntityManager.Defer().AddTag<FMassStatePatrolRandomTag>(Entity);
                        	StateFragment->PlaceholderSignal = UnitSignals::PatrolRandom;
                        	UnitBase->UnitStatePlaceholder = UnitData::PatrolRandom;
                        }
                        else if (SignalName == UnitSignals::Pause)
                        {
                        	//if (!UnitBase->bUseSkeletalMovement) return;
                        	
                        	if (StateFragment->CanAttack && StateFragment->IsInitialized) EntityManager.Defer().AddTag<FMassStateDetectTag>(Entity);

                        	EntityManager.Defer().AddTag<FMassStatePauseTag>(Entity);
                        }
                        else if (SignalName == UnitSignals::Run)
                        {
                        	// Neuer Laufbefehl, neue Messlatte fuer den Stall-Waechter - sonst
                        	// zaehlt die Bestdistanz eines FRUEHEREN Ziels weiter und er meldet
                        	// sofort Stillstand.
                        	StateFragment->BestTargetDistance = TNumericLimits<float>::Max();
                        	StateFragment->BestTargetRefDestination = FVector::ZeroVector;
                        	StateFragment->NoProgressTimer = 0.f;

	                        EntityManager.Defer().AddTag<FMassStateRunTag>(Entity);
                        	StateFragment->PlaceholderSignal = UnitSignals::Run;
                        	UnitBase->UnitStatePlaceholder = UnitData::Run;
                        }
                        else if (SignalName == UnitSignals::Casting) { EntityManager.Defer().AddTag<FMassStateCastingTag>(Entity); }
                        else if (SignalName == UnitSignals::GoToRepair)
                        {
                            EntityManager.Defer().AddTag<FMassStateGoToRepairTag>(Entity);
                            StateFragment->PlaceholderSignal = UnitSignals::GoToRepair;
                            UnitBase->UnitStatePlaceholder = UnitData::GoToRepair;
                        }
                        else if (SignalName == UnitSignals::Repair)
                        {
                            EntityManager.Defer().AddTag<FMassStateRepairTag>(Entity);
                            StateFragment->PlaceholderSignal = UnitSignals::Repair;
                            UnitBase->UnitStatePlaceholder = UnitData::Repair;
                        }
                        else if (SignalName == UnitSignals::IsAttacked)
                        {
                        	if (StateFragment->CanAttack && StateFragment->IsInitialized) EntityManager.Defer().AddTag<FMassStateDetectTag>(Entity);

                        	EntityManager.Defer().AddTag<FMassStateIsAttackedTag>(Entity);
                        }else if (SignalName == UnitSignals::GoToBase)
                        {
                        	EntityManager.Defer().AddTag<FMassStateGoToBaseTag>(Entity);
                        	StateFragment->PlaceholderSignal = UnitSignals::GoToBase;
                        	UnitBase->UnitStatePlaceholder = UnitData::GoToBase;
                        }else if (SignalName == UnitSignals::GoToBuild)
                        {
                        	// Add worker to BuildArea worker list when starting to go build
                        	bool SetTag = false;
                        	if (UnitBase && UnitBase->IsWorker)
                        	{
                        		if (AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(UnitBase))
                        		{
                        			if (Worker->BuildArea && Worker->BuildArea->Workers.Num() > Worker->BuildArea->MaxWorkerCount)
                        			{
                        				EntityManager.Defer().AddTag<FMassStateGoToBaseTag>(Entity);
                        				Worker->BuildArea->RemoveWorkerFromArray(Worker);
                        				Worker->BuildArea = nullptr;
                        				SetTag = true;
                        			}
                        		}
                        	}

                        	if (!SetTag)
                        	{
                        		EntityManager.Defer().AddTag<FMassStateGoToBuildTag>(Entity);
                        		// Job memory for the way back after a fight (ResolvePlaceholderAfterCombat).
                        		StateFragment->PlaceholderSignal = UnitSignals::GoToBuild;
                        		UnitBase->UnitStatePlaceholder = UnitData::GoToBuild;
                        	}
                        	
                        }else if (SignalName == UnitSignals::Build)
                        {
                        	UnitBase->StartBuild();
                        	EntityManager.Defer().AddTag<FMassStateBuildTag>(Entity);
                        	// Job memory: after a fight walk back to the site first (GoToBuild), see ResolvePlaceholderAfterCombat.
                        	StateFragment->PlaceholderSignal = UnitSignals::GoToBuild;
                        	UnitBase->UnitStatePlaceholder = UnitData::GoToBuild;
                        	// Ensure worker is registered with the BuildArea while building
                        	
                        	if (UnitBase && UnitBase->IsWorker)
                        	{
                        		if (AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(UnitBase))
                        		{
                        			if (Worker->BuildArea)
                        			{
                        				Worker->BuildArea->AddWorkerToArray(Worker);
                        				// Baustart als replizierter Zustand (02.10.2026). Bisher setzte nur
                        				// AWorkArea::HandleBuildArea StartedBuilding - und dieser Weg feuert im
                        				// Mass-Bauablauf nie. Hier, im selben Moment wie StartBuild(), auf dem
                        				// Server; die Clients bekommen es ueber OnRep_StartedBuilding.
                        				Worker->BuildArea->SetStartedBuilding(true);
                        			}
                        		}
                        	}
                        }else if (SignalName == UnitSignals::GoToResourceExtraction)
                        {
                        	EntityManager.Defer().AddTag<FMassStateGoToResourceExtractionTag>(Entity);
                        	StateFragment->PlaceholderSignal = UnitSignals::GoToResourceExtraction;
                        	UnitBase->UnitStatePlaceholder = UnitData::GoToResourceExtraction;
                        }else if (SignalName == UnitSignals::ResourceExtraction)
                        {
                        	// Per-resource worker cap: an overflow worker is reassigned to a nearby same-type
                        	// resource (or idled) here instead of entering ResourceExtraction.
                        	bool bMayMine = true;
                        	// State to re-signal AFTER this command-buffer window closes. Anything we add
                        	// via Defer().AddTag here would be undone by the RemoveTag<...> calls queued at
                        	// the top of this function, leaving the entity with NO state tag - a worker that
                        	// simply freezes where it stands. Re-signalling gets a fresh buffer.
                        	FName OverflowFollowUpSignal = NAME_None;
                        	if (AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(UnitBase))
                        	{
                        		if (IsValid(Worker->ResourcePlace))
                        		{
                        			// Permission gate BEFORE the capacity gate: this is the live Mass entry into
                        			// ResourceExtraction and it does not pass through
                        			// AWorkArea::HandleResourceExtractionArea, so the check has to happen here too.
                        			// Drop a deposit this worker may not gather and idle out - SynchronizeUnitState's
                        			// rescan then re-assigns from the permission-filtered candidate list.
                        			if (!Worker->CanMineWorkArea(Worker->ResourcePlace))
                        			{
                        				Worker->ReleaseResourcePlace();
                        				Worker->SetUnitState(UnitData::Idle);
                        				OverflowFollowUpSignal = UnitSignals::Idle;
                        				bMayMine = false;
                        			}
                        			else
                        			{
                        				// Let the reserve call REPORT the state it wants instead of applying it,
                        				// for the same reason (see OverflowFollowUpSignal above).
                        				bMayMine = Worker->ResourcePlace->ReserveMiningSlotOrReassign(Worker, &OverflowFollowUpSignal);
                        			}
                        		}
                        	}
                        	if (bMayMine)
                        	{
                        		EntityManager.Defer().AddTag<FMassStateResourceExtractionTag>(Entity);
                        		TArray<FMassEntityHandle> CapturedEntitys;
                        		CapturedEntitys.Emplace(Entity);
                        		HandleGetClosestBaseArea(UnitSignals::GetClosestBase, CapturedEntitys);
                        	}
                        	else if (!OverflowFollowUpSignal.IsNone() && SignalSubsystem)
                        	{
                        		// Fresh buffer next signal pass -> the tag actually sticks.
                        		SignalSubsystem->SignalEntity(OverflowFollowUpSignal, Entity);
                        	}
                        }
                    	
						if (SignalName == UnitSignals::GoToBase)
                        {
                        	UpdateUnitMovement(Entity , UnitBase);
                        }
                    	else if (SignalName == UnitSignals::GoToBuild )
                    	{
                    		bool SetTag = false;
                    		if (UnitBase && UnitBase->IsWorker)
                    		{
                    			if (AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(UnitBase))
                    			{
                    				if (Worker->BuildArea && Worker->BuildArea->Workers.Num() > Worker->BuildArea->MaxWorkerCount)
                    				{
                    					UpdateUnitMovement(Entity , UnitBase);
                    					EntityManager.Defer().AddTag<FMassStateGoToBaseTag>(Entity);
                    					Worker->BuildArea->RemoveWorkerFromArray(Worker);
                    					Worker->BuildArea = nullptr;
                    					SetTag = true;
                    				}
                    			}
                    		}

                    		if (!SetTag)
                    		{
                    			UpdateUnitMovement(Entity , UnitBase);
                    		}
                    	}
                    	else if (SignalName == UnitSignals::GoToResourceExtraction)
                    	{
                    		UpdateUnitMovement(Entity , UnitBase);
                    	}
                  		else if (SignalName == UnitSignals::GoToRepair)
                  		{
                  			UpdateUnitMovement(Entity , UnitBase);
                  		}


                    }
                    else if (EffectArea)
                    {
                        if (SignalName == UnitSignals::Dead)
                        {
                            if (FMassVisibilityFragment* Visibility = EntityManager.GetFragmentDataPtr<FMassVisibilityFragment>(Entity))
                            {
                                bool bIsVisible = !Visibility->bAffectedByFogOfWar || Visibility->bIsMyTeam || Visibility->bIsVisibleEnemy;
                                EffectArea->HandleDeath(bIsVisible);
                            }
                            EntityManager.Defer().AddTag<FMassStateDeadTag>(Entity);
                        }
                    }

                }

            }

	//if (CombatStatsFrag->TeamId == 3)UE_LOG(LogTemp, Error, TEXT("Set StateFragment->SwitchingState to FALSE!"));
	StateFragment->StateTimer = 0.f;
	StateFragment->SwitchingState = false;
}

void UUnitStateProcessor::IdlePatrolSwitcher(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
    // Vorab-Check außerhalb des Tasks
    if (!EntitySubsystem)
    {
        return;
    }

    // Kopie der Entities für sichere asynchrone Verarbeitung
    TArray<FMassEntityHandle> EntitiesCopy = Entities;

    TWeakObjectPtr<UUnitStateProcessor> WeakThis(this);
    // An den Game Thread senden, da NavSys verwendet wird
    AsyncTask(ENamedThreads::GameThread, [this, WeakThis, EntitiesCopy]() mutable
    {
        if (!WeakThis.IsValid() || bIsShuttingDown)
        {
            return;
        }

        // --- Dieser Code läuft garantiert im Game Thread ---

        if (!EntitySubsystem) { return; }

        // Check if world is tearing down
        UWorld* GTWorld = EntitySubsystem->GetWorld();
        if (!GTWorld || GTWorld->bIsTearingDown)
        {
            return;
        }

        FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager(); // Mutable für Fragment-Zugriff
        UWorld* World = EntitySubsystem->GetWorld();
        if (!World) { return; }

        // Hole Subsysteme sicher im Game Thread
        UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(World);
        if (!NavSys) { return; }
        UMassSignalSubsystem* SignalSubsystem = World->GetSubsystem<UMassSignalSubsystem>();
        if (!SignalSubsystem) { return; }

        for (const FMassEntityHandle& Entity : EntitiesCopy)
        {
            if (!EntityManager.IsEntityActive(Entity))
            {
                continue;
            }

            // --- Hole benötigte Fragmente für DIESE Entity ---
            FMassAIStateFragment* StateFragPtr = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity);
            FMassPatrolFragment* PatrolFragPtr = EntityManager.GetFragmentDataPtr<FMassPatrolFragment>(Entity);
            FMassMoveTargetFragment* MoveTargetPtr = EntityManager.GetFragmentDataPtr<FMassMoveTargetFragment>(Entity);
            const FMassCombatStatsFragment* StatsFragPtr = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(Entity);

            // Prüfe, ob alle nötigen Fragmente vorhanden sind
            if (!StateFragPtr || !PatrolFragPtr || !MoveTargetPtr || !StatsFragPtr)
            {
                continue;
            }

            // Dereferenziere Pointer für einfacheren Zugriff
            FMassAIStateFragment& StateFrag = *StateFragPtr;
            FMassPatrolFragment& PatrolFrag = *PatrolFragPtr; // Mutable Referenz
            FMassMoveTargetFragment& MoveTarget = *MoveTargetPtr; // Mutable Referenz
            const FMassCombatStatsFragment& StatsFrag = *StatsFragPtr;

        	
                    SetNewRandomPatrolTarget(PatrolFrag, MoveTarget, StateFragPtr, NavSys, World, StatsFrag.RunSpeed, Entity);
            // Den gewuerfelten Punkt an die Clients weiterreichen. UPatrolRandomStateProcessor
            // laeuft mit `Server | Standalone`, auf dem Client verarbeitet also niemand das
            // PatrolRandom-Tag - dort fehlt nur dieses Ziel, sonst ist alles vorhanden.
            // Gewuerfelt wird weiterhin ALLEIN hier, sonst liefen Server und Client
            // auseinander. Der Punkt steht nach dem Aufruf in StoredLocation.
                    // Den gewuerfelten Punkt an die Clients weiterreichen. UPatrolRandomStateProcessor
                    // laeuft mit `Server | Standalone`, auf dem Client verarbeitet also niemand das
                    // PatrolRandom-Tag - dort fehlt nur dieses Ziel, sonst ist alles vorhanden.
                    // Gewuerfelt wird weiterhin ALLEIN hier, sonst liefen Server und Client
                    // auseinander. Der Punkt steht nach dem Aufruf in StoredLocation.
                    SignalSubsystem->SignalEntity(UnitSignals::PatrolRandom, Entity);
                    StateFrag.StateTimer = 0.f;
        } // Ende for each entity
    }); // Ende AsyncTask Lambda
}

void UUnitStateProcessor::ForceSetPatrolRandomTarget(FMassEntityHandle& Entity)
{
	 // Vorab-Check außerhalb des Tasks
    if (!EntitySubsystem)
    {
        return;
    }



    TWeakObjectPtr<UUnitStateProcessor> WeakThis(this);
    // An den Game Thread senden, da NavSys verwendet wird
    AsyncTask(ENamedThreads::GameThread, [this, WeakThis, Entity]() mutable
    {
        if (!WeakThis.IsValid() || bIsShuttingDown)
        {
            return;
        }

        // --- Dieser Code läuft garantiert im Game Thread ---

        if (!EntitySubsystem) { return; }

        // Check if world is tearing down
        UWorld* GTWorld = EntitySubsystem->GetWorld();
        if (!GTWorld || GTWorld->bIsTearingDown)
        {
            return;
        }

        FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
        UWorld* World = EntitySubsystem->GetWorld();
        if (!World) { return; }

        UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(World);
        if (!NavSys) {  return; }
        UMassSignalSubsystem* SignalSubsystem = World->GetSubsystem<UMassSignalSubsystem>();
        if (!SignalSubsystem) {  return; }

   
            if (!EntityManager.IsEntityActive(Entity))
            {
                return;
            }

            // --- Hole benötigte Fragmente für DIESE Entity ---
            FMassAIStateFragment* StateFragPtr = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity);
            FMassPatrolFragment* PatrolFragPtr = EntityManager.GetFragmentDataPtr<FMassPatrolFragment>(Entity);
            FMassMoveTargetFragment* MoveTargetPtr = EntityManager.GetFragmentDataPtr<FMassMoveTargetFragment>(Entity);
            const FMassCombatStatsFragment* StatsFragPtr = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(Entity);

            // Prüfe, ob alle nötigen Fragmente vorhanden sind
            if (!StateFragPtr || !PatrolFragPtr || !MoveTargetPtr || !StatsFragPtr)
            {
            	return;
            }

            // Dereferenziere Pointer
            FMassAIStateFragment& StateFrag = *StateFragPtr;
            FMassPatrolFragment& PatrolFrag = *PatrolFragPtr;
            FMassMoveTargetFragment& MoveTarget = *MoveTargetPtr;
            const FMassCombatStatsFragment& StatsFrag = *StatsFragPtr;
    	
            // Rufe die NavSys-abhängige Funktion sicher hier auf
            SetNewRandomPatrolTarget(PatrolFrag, MoveTarget, StateFragPtr, NavSys, World, StatsFrag.RunSpeed, Entity);

            // Signalisiere den Zustandswechsel
            // SignalSubsystem->SignalEntity(UnitSignals::PatrolRandom, Entity);

            // Setze den Timer für den *neuen* Zustand zurück.
            StateFrag.StateTimer = 0.f;

            // Keine weiteren Checks oder continue nötig, da wir immer wechseln wollen.

    
    }); // Ende AsyncTask Lambda
}


void UUnitStateProcessor::ChangeUnitState(FName SignalName, TArray<FMassEntityHandle>& Entities)
{

    if (!EntitySubsystem)
    {
        // UE_LOG(LogTemp, Error, TEXT("ChangeUnitState called but EntitySubsystem is null!"));
        return;
    }


    TArray<FMassEntityHandle> EntitiesCopy = Entities; 

    TWeakObjectPtr<UUnitStateProcessor> WeakThis(this);
    AsyncTask(ENamedThreads::GameThread, [this, WeakThis, SignalName, EntitiesCopy]() mutable // mutable if you modify captures (not needed here)
    {
        if (!WeakThis.IsValid() || bIsShuttingDown)
        {
            return;
        }

        // Re-check EntitySubsystem just in case? Usually fine if 'this' is valid.
        if (!EntitySubsystem) 
        {
             // UE_LOG(LogTemp, Error, TEXT("ChangeUnitState (GameThread): EntitySubsystem became null!"));
             return;
        }

        // Check if world is tearing down
        UWorld* GTWorld = EntitySubsystem->GetWorld();
        if (!GTWorld || GTWorld->bIsTearingDown)
        {
            return;
        }

        const FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

        for (FMassEntityHandle& Entity : EntitiesCopy) // Iterate the captured copy
        {
        	
            // Check entity validity *on the game thread*
            if (!EntityManager.IsEntityValid(Entity)) 
            {
                continue;
            }

        	SwitchState(SignalName, Entity, EntityManager);

        	FMassAIStateFragment* State = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity);
       
        	if (!DoesEntityHaveTag(EntityManager,Entity, FMassStateDeadTag::StaticStruct()))
        		State->StateTimer = 0.f;
        } // End For loop
    }); // End AsyncTask Lambda
}

void UUnitStateProcessor::SyncUnitBase(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
	// Gehe durch alle Entities, die mit dem Signal übergeben wurden
       		
	for (const FMassEntityHandle& Entity : Entities)
	{
		// Rufe die Funktion auf, die die eigentliche Arbeit für eine einzelne Entity macht
		// Die internen Checks (Subsystem, Validität etc.) sind in der Hilfsfunktion enthalten.
		SynchronizeStatsFromActorToFragment(Entity);
		SynchronizeUnitState(Entity);
	}
}

void UUnitStateProcessor::SynchronizeStatsFromActorToFragment(FMassEntityHandle Entity)
{
    // --- Vorab-Checks außerhalb des AsyncTasks ---
    if (!EntitySubsystem)
    {
        //UE_LOG(LogTemp, Error, TEXT("SynchronizeStatsFromActorToFragment: EntitySubsystem ist null!"));
        return;
    }

    // Const EntityManager für Read-Only Checks vor dem Task
    const FMassEntityManager& EntityManager = EntitySubsystem->GetEntityManager();

    if (!EntityManager.IsEntityValid(Entity))
    {
        //UE_LOG(LogTemp, Warning, TEXT("SynchronizeStatsFromActorToFragment: Entity %d:%d ist ungültig."), Entity.Index, Entity.SerialNumber);
        return;
    }

    // Den zugehörigen Actor holen (Read-Only Zugriff reicht hier)
    const FMassActorFragment* ActorFrag = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
    const AActor* Actor = ActorFrag ? ActorFrag->Get() : nullptr;
    const AUnitBase* UnitActor = Cast<AUnitBase>(Actor); // Const Cast genügt

    if (!IsValid(UnitActor) || !UnitActor->Attributes)
    {
        //UE_LOG(LogTemp, Warning, TEXT("SynchronizeStatsFromActorToFragment: Konnte keinen gültigen AUnitBase Actor oder Attributes für Entity %d:%d finden."), Entity.Index, Entity.SerialNumber);
        return;
    }


    TWeakObjectPtr<UUnitStateProcessor> WeakThis(this);
    TWeakObjectPtr<AUnitBase> WeakUnitActor(const_cast<AUnitBase*>(UnitActor));
    FMassEntityHandle CapturedEntity = Entity; // Handle per Wert kopieren

    // --- AsyncTask an den GameThread senden ---
    AsyncTask(ENamedThreads::GameThread, [this, WeakThis, WeakUnitActor, CapturedEntity]() mutable
    {
        if (!WeakThis.IsValid() || bIsShuttingDown)
        {
            return;
        }

        // --- Code in dieser Lambda läuft jetzt im GameThread ---
        AUnitBase* StrongUnitActor = WeakUnitActor.Get();

        // Subsystem-Validität im GameThread prüfen
        if (!EntitySubsystem)
        {
            //UE_LOG(LogTemp, Error, TEXT("SynchronizeStatsFromActorToFragment (GameThread): EntitySubsystem wurde null!"));
            return;
        }

        // Check if world is tearing down
        UWorld* GTWorld = EntitySubsystem->GetWorld();
        if (!GTWorld || GTWorld->bIsTearingDown)
        {
            return;
        }

        // Mutable EntityManager holen, um Fragment schreiben zu können
        FMassEntityManager& GTEntityManager = EntitySubsystem->GetMutableEntityManager();

        // Actor- und Entity-Validität erneut im GameThread prüfen
        if (StrongUnitActor && GTEntityManager.IsEntityValid(CapturedEntity))
        {
            // Das MUTABLE Combat Stats Fragment holen
            FMassCombatStatsFragment* CombatStatsFrag = GTEntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(CapturedEntity);
			FMassWorkerStatsFragment* WorkerStats = GTEntityManager.GetFragmentDataPtr<FMassWorkerStatsFragment>(CapturedEntity);
			FMassAIStateFragment* AIStateFragment = GTEntityManager.GetFragmentDataPtr<FMassAIStateFragment>(CapturedEntity);
        	FMassAgentCharacteristicsFragment* CharFragment = GTEntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(CapturedEntity);

            UAttributeSetBase* AttributeSet = StrongUnitActor->Attributes;
        	
        	if (StrongUnitActor && AIStateFragment && CharFragment)
        	{
        		// AIStateFragment->CanMove = StrongUnitActor->CanMove; // Synchronized locally via UUnitActorToFragmentSyncProcessor
        		bool bHasDeadTag = DoesEntityHaveTag(GTEntityManager,CapturedEntity, FMassStateDeadTag::StaticStruct());
        		
        		if (DoesEntityHaveTag(GTEntityManager,CapturedEntity, FMassStateDisableNavManipulationTag::StaticStruct()) || bHasDeadTag)
        		{
        			if (StrongUnitActor->HasAuthority() && StrongUnitActor->NavObstacleProxy) StrongUnitActor->Multicast_UnregisterObstacle();
        		} else if (StrongUnitActor->CanMove && !bHasDeadTag)
        		{
        			GTEntityManager.Defer().RemoveTag<FMassStateStopMovementTag>(CapturedEntity);
        			if (StrongUnitActor->HasAuthority() && StrongUnitActor->NavObstacleProxy) StrongUnitActor->Multicast_UnregisterObstacle();
        		} else if(!StrongUnitActor->CanMove && !bHasDeadTag)
        		{
        			GTEntityManager.Defer().AddTag<FMassStateStopMovementTag>(CapturedEntity);

        			if (CharFragment->CanManipulateNavMesh)
        			{
        				// Dirty-Flag setzen, um den korrigierenden Lauf des PlacementProcessors zu triggern
        				CharFragment->bTransformDirty = true;
                    
        				if (StrongUnitActor->HasAuthority() && !StrongUnitActor->NavObstacleProxy) StrongUnitActor->Multicast_RegisterBuildingAsObstacle();
        			}
        		}
        	}
        	
            if (CombatStatsFrag && AttributeSet)
            {
            	if (StrongUnitActor && StrongUnitActor->IsWorker) // Use config from Actor if available
            	{
            		if (ResourceGameMode && !StrongUnitActor->Base)
            		{
            			StrongUnitActor->Base = ResourceGameMode->GetClosestBaseFromArray(StrongUnitActor, ResourceGameMode->WorkAreaGroups.BaseAreas);
            		}
            		
            		if (StrongUnitActor->Base && StrongUnitActor->Base->GetUnitState() != UnitData::Dead)
            			WorkerStats->BaseAvailable = true;
            		else
            			WorkerStats->BaseAvailable = false;
            			
            		if (StrongUnitActor->Base)
            		{
            			FVector WorkerLoc = StrongUnitActor->GetMassActorLocation();
            			FVector BaseLoc = StrongUnitActor->Base->GetActorLocation();

            			// 2D Richtung von Basis zum Worker
            			FVector DirToWorker = (WorkerLoc - BaseLoc);
            			DirToWorker.Z = 0.f;
            			DirToWorker = DirToWorker.GetSafeNormal();

            			float BaseRadius = StrongUnitActor->Base->GetCollisionRadiusInDirection(DirToWorker);
            			float AgentRadius = CharFragment ? CharFragment->GetRadiusInDirection(-DirToWorker, StrongUnitActor->GetMassActorRotation()) : 0.f;

            			// Position am Rand der Basis extrapolieren
            			FVector TargetXY = BaseLoc + DirToWorker * (BaseRadius + AgentRadius);
            			TargetXY = ProjectLocationToNavMeshOnEdge(StrongUnitActor->GetWorld(), BaseLoc, TargetXY, BaseRadius + AgentRadius);

            			// Z-Höhe korrigieren (Trace am neuen Punkt)
            			WorkerStats->BasePosition = FindGroundLocationAtPosition(this, TargetXY, {StrongUnitActor, StrongUnitActor->Base});
            			WorkerStats->BaseArrivalDistance = ArrivalDistanceMultiplier * StrongUnitActor->MovementAcceptanceRadius;
            		}

            		WorkerStats->BuildingAreaAvailable = (StrongUnitActor->BuildArea && IsValid(StrongUnitActor->BuildArea)) ? true : false;
            		if (StrongUnitActor->BuildArea)
            		{
            			FVector WorkerLoc = StrongUnitActor->GetMassActorLocation();
            			FVector AreaLoc = StrongUnitActor->BuildArea->GetActorLocation();
            			FVector DirToWorker = (WorkerLoc - AreaLoc);
            			DirToWorker.Z = 0.f;
            			DirToWorker = DirToWorker.GetSafeNormal();

            			float AreaRadius = StrongUnitActor->BuildArea->GetCollisionRadiusInDirection(DirToWorker);
            			float AgentRadius = CharFragment ? CharFragment->GetRadiusInDirection(-DirToWorker, StrongUnitActor->GetMassActorRotation()) : 0.f;
            			
            			FVector TargetXY = AreaLoc + DirToWorker * (AreaRadius + AgentRadius);
            			TargetXY = ProjectLocationToNavMeshOnEdge(StrongUnitActor->GetWorld(), AreaLoc, TargetXY, AreaRadius + AgentRadius);
            			
            			WorkerStats->BuildAreaRadius = AreaRadius;
            			WorkerStats->BuildAreaArrivalDistance = ArrivalDistanceMultiplier * StrongUnitActor->MovementAcceptanceRadius; // Nutze konsistente Distanz
            			// A finished area (bFinalBuildingSpawned) counts as built: with DestroyAfterBuild, Building stays empty and
            			// GoToBase sent the other workers back to build until the area died (09.12.2026).
            			WorkerStats->BuildingAvailable = StrongUnitActor->BuildArea->Building || StrongUnitActor->BuildArea->bFinalBuildingSpawned;
            			WorkerStats->BuildAreaPosition = FindGroundLocationAtPosition(this, TargetXY, {StrongUnitActor, StrongUnitActor->BuildArea});
						WorkerStats->BuildTime = StrongUnitActor->BuildArea->BuildTime;
            		}

            		WorkerStats->ResourceAvailable = StrongUnitActor->ResourcePlace? true : false;
					if (StrongUnitActor->ResourcePlace && StrongUnitActor->ResourcePlace->AvailableResourceAmount <= 0.f)
					{
						WorkerStats->ResourceAvailable = false;
					}
            		
            		if (StrongUnitActor->ResourcePlace)
            		{
            			FVector WorkerLoc = StrongUnitActor->GetMassActorLocation();
            			FVector AreaLoc = StrongUnitActor->ResourcePlace->GetActorLocation();
            			FVector DirToWorker = (WorkerLoc - AreaLoc);
            			DirToWorker.Z = 0.f;
            			DirToWorker = DirToWorker.GetSafeNormal();

            			float AreaRadius = StrongUnitActor->ResourcePlace->GetCollisionRadiusInDirection(DirToWorker);
            			float AgentRadius = CharFragment ? CharFragment->GetRadiusInDirection(-DirToWorker, StrongUnitActor->GetMassActorRotation()) : 0.f;

            			FVector TargetXY = AreaLoc + DirToWorker * (AreaRadius + AgentRadius);
            			TargetXY = ProjectLocationToNavMeshOnEdge(StrongUnitActor->GetWorld(), AreaLoc, TargetXY, AreaRadius + AgentRadius);

            			WorkerStats->ResourceRadius = AreaRadius;
            			WorkerStats->ResourceArrivalDistance = ArrivalDistanceMultiplier * StrongUnitActor->MovementAcceptanceRadius; // Nutze konsistente Distanz
            			WorkerStats->ResourcePosition = FindGroundLocationAtPosition(this, TargetXY, {StrongUnitActor, StrongUnitActor->ResourcePlace});
            		}
            		
            		WorkerStats->ResourceExtractionTime = StrongUnitActor->ResourceExtractionTime;
            		if (const AWorkingUnitBase* WorkerActor = Cast<AWorkingUnitBase>(StrongUnitActor))
            		{
            			WorkerStats->RepairDistance = WorkerActor->RepairDistance;
            		}
            		
            		if (WorkerStats->BaseAvailable && WorkerStats->ResourceAvailable)
            		{
            			WorkerStats->AutoMining	= StrongUnitActor->AutoMining;
            		}
		            else
		            {
		            	WorkerStats->AutoMining	= false;
		            }
            	}
            }
        }
    }); 
}

void UUnitStateProcessor::SynchronizeUnitState(FMassEntityHandle Entity)
{
    if (!EntitySubsystem)
    {
        UE_LOG(LogTemp, Error, TEXT("SynchronizeUnitState: EntitySubsystem ist null!"));
        return;
    }

    const FMassEntityManager& EntityManager = EntitySubsystem->GetEntityManager(); // Für Read-Only Checks

    if (!EntityManager.IsEntityValid(Entity))
    {
        return;
    }

    const FMassActorFragment* ActorFrag = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
    const AActor* Actor = ActorFrag ? ActorFrag->Get() : nullptr;
    const AUnitBase* UnitActor = Cast<AUnitBase>(Actor);


    if (!IsValid(UnitActor))
    {
        return;
    }
	
    TWeakObjectPtr<UUnitStateProcessor> WeakThis(this);
    TWeakObjectPtr<AUnitBase> WeakUnitActor(const_cast<AUnitBase*>(UnitActor));
    FMassEntityHandle CapturedEntity = Entity;
	
    AsyncTask(ENamedThreads::GameThread, [this, WeakThis, WeakUnitActor, CapturedEntity]() mutable
    {
        if (!WeakThis.IsValid() || bIsShuttingDown)
        {
            return;
        }

        AUnitBase* StrongUnitActor = WeakUnitActor.Get();

    	if (!StrongUnitActor) return;

        // Subsystem-Validität im GameThread prüfen
        if (!EntitySubsystem)
        {
            return;
        }

        // Check if world is tearing down
        UWorld* GTWorld = EntitySubsystem->GetWorld();
        if (!GTWorld || GTWorld->bIsTearingDown)
        {
            return;
        }

    	FMassEntityManager& GTEntityManager = EntitySubsystem->GetMutableEntityManager();
    	
    	
    	if( StrongUnitActor->GetUnitState() == UnitData::PatrolRandom && !DoesEntityHaveTag(GTEntityManager,CapturedEntity, FMassStatePatrolRandomTag::StaticStruct())){
    		SwitchState(UnitSignals::PatrolRandom, CapturedEntity, GTEntityManager);
		}
    	
    	UpdateUnitArrayMovement(CapturedEntity , StrongUnitActor);


    	if(StrongUnitActor->GetUnitState() == UnitData::Casting && !DoesEntityHaveTag(GTEntityManager,CapturedEntity, FMassStateCastingTag::StaticStruct())){
						SwitchState(UnitSignals::Casting, CapturedEntity, GTEntityManager);
		}

    	if(StrongUnitActor->GetUnitState() == UnitData::Idle && DoesEntityHaveTag(GTEntityManager,CapturedEntity, FMassStateRunTag::StaticStruct())){
    		if (FMassAIStateFragment* StateFrag = GTEntityManager.GetFragmentDataPtr<FMassAIStateFragment>(CapturedEntity))
    		{
    			StateFrag->SyncIdleCount++;
    			if (StateFrag->SyncIdleCount >= 3)
    			{
    				//SwitchState(UnitSignals::Idle, CapturedEntity, GTEntityManager);
    				StateFrag->SyncIdleCount = 0;
    			}
    		}
    	}
    	else
    	{
    		if (FMassAIStateFragment* StateFrag = GTEntityManager.GetFragmentDataPtr<FMassAIStateFragment>(CapturedEntity))
    		{
    			StateFrag->SyncIdleCount = 0;
    		}
    	}
    	
    	if (!StrongUnitActor->IsWorker) return;
    		
        if (!EntitySubsystem)
        {
            //UE_LOG(LogTemp, Error, TEXT("SynchronizeUnitState (GameThread): EntitySubsystem wurde null!"));
            return;
        }
        
    	FMassAIStateFragment* State = GTEntityManager.GetFragmentDataPtr<FMassAIStateFragment>(CapturedEntity);
    	FMassWorkerStatsFragment* WorkerStats = GTEntityManager.GetFragmentDataPtr<FMassWorkerStatsFragment>(CapturedEntity);

				TArray<FMassEntityHandle> CapturedEntitys;
				CapturedEntitys.Emplace(CapturedEntity);

    	if (CVarRTS_WorkerMineLog.GetValueOnGameThread() != 0)
    	{
    		const bool bIdleTag = DoesEntityHaveTag(GTEntityManager, CapturedEntity, FMassStateIdleTag::StaticStruct());
    		const bool bPatrolIdleTag = DoesEntityHaveTag(GTEntityManager, CapturedEntity, FMassStatePatrolIdleTag::StaticStruct());
    		const bool bRunTag = DoesEntityHaveTag(GTEntityManager, CapturedEntity, FMassStateRunTag::StaticStruct());
    		const UEnum* UnitStateEnum = StaticEnum<UnitData::EState>();
    		const FString StateName = UnitStateEnum ? UnitStateEnum->GetNameStringByValue((int64)StrongUnitActor->GetUnitState()) : FString::FromInt((int32)StrongUnitActor->GetUnitState());
    		UE_LOG(LogTemp, Warning,
    			TEXT("[WorkerMineLog] %s NM=%d State=%s | Tags(Idle=%d PatrolIdle=%d Run=%d) | Actor(AutoMining=%d Follow=%d Hold=%d) | Base(valid=%d flying=%d) | Resource(valid=%d amt=%.1f) | WorkerStats(AutoMining=%d BaseAvail=%d ResAvail=%d) | RGM=%d"),
    			*StrongUnitActor->GetName(),
    			(int32)(GTWorld ? GTWorld->GetNetMode() : NM_Standalone),
    			*StateName,
    			bIdleTag, bPatrolIdleTag, bRunTag,
    			StrongUnitActor->AutoMining ? 1 : 0,
    			StrongUnitActor->FollowUnit ? 1 : 0,
    			StrongUnitActor->bHoldPosition ? 1 : 0,
    			IsValid(StrongUnitActor->Base) ? 1 : 0,
    			(IsValid(StrongUnitActor->Base) && StrongUnitActor->Base->IsFlying) ? 1 : 0,
    			IsValid(StrongUnitActor->ResourcePlace) ? 1 : 0,
    			IsValid(StrongUnitActor->ResourcePlace) ? StrongUnitActor->ResourcePlace->AvailableResourceAmount : -1.f,
    			(WorkerStats && WorkerStats->AutoMining) ? 1 : 0,
    			(WorkerStats && WorkerStats->BaseAvailable) ? 1 : 0,
    			(WorkerStats && WorkerStats->ResourceAvailable) ? 1 : 0,
    			ResourceGameMode ? 1 : 0);
    	}

    	// --- AutoMining strand recovery (server-only) ---
    	// A worker whose ResourcePlace got depleted/destroyed (HandleGetResource nulls it) has its
    	// WorkerStats->AutoMining force-gated to false in SynchronizeStatsFromActorToFragment
    	// (BaseAvailable && ResourceAvailable). The idle->GoToResourceExtraction trigger below requires
    	// that gated flag, so it can never re-fire and the worker is stranded in Idle forever.
    	// Re-scan for a fresh base/resource area in place. Needs the auth GameMode (null on clients).
    	{
    		const bool bWorkerIdleLike =
    			(DoesEntityHaveTag(GTEntityManager, CapturedEntity, FMassStateIdleTag::StaticStruct())
    			 && StrongUnitActor->GetUnitState() == UnitData::Idle)
    			|| DoesEntityHaveTag(GTEntityManager, CapturedEntity, FMassStatePatrolIdleTag::StaticStruct());

    		const bool bHasUsableResource =
    			StrongUnitActor->ResourcePlace && StrongUnitActor->ResourcePlace->AvailableResourceAmount > 0.f;

    		if (State && StrongUnitActor->AutoMining && bWorkerIdleLike && !bHasUsableResource
    			&& !StrongUnitActor->FollowUnit && !StrongUnitActor->bHoldPosition)
    		{
    			{
    				if (!ResourceGameMode)
    					ResourceGameMode = Cast<AResourceGameMode>(GTWorld->GetAuthGameMode());

    				if (ResourceGameMode)
    				{
    					// Ensure a living base to scan from.
    					if (!StrongUnitActor->Base || StrongUnitActor->Base->GetUnitState() == UnitData::Dead)
    					{
    						StrongUnitActor->Base = ResourceGameMode->GetClosestBaseFromArray(StrongUnitActor, ResourceGameMode->WorkAreaGroups.BaseAreas);
    					}

    					if (IsValid(StrongUnitActor->Base) && !StrongUnitActor->Base->IsFlying)
    					{
    						bool CanAffordConstruction = false;
    						if (StrongUnitActor->BuildArea && StrongUnitActor->BuildArea->IsPaid)
    							CanAffordConstruction = true;
    						else if (StrongUnitActor->BuildArea)
    							CanAffordConstruction = ResourceGameMode->CanAffordConstruction(StrongUnitActor->BuildArea->ConstructionCost, StrongUnitActor->TeamId);

    						// In-place rescan: assigns a fresh ResourcePlace/Base and switches the actor state.
    						// The state-mirror block + UpdateUnitMovement tail below propagate it to Mass tags
    						// and kick movement; next SyncUnitBase re-arms WorkerStats->AutoMining.
    						StrongUnitActor->Base->HandleBaseArea(StrongUnitActor, ResourceGameMode, CanAffordConstruction);
    					}
    				}
    			}
    		}
    	}

    			// Key off the ACTOR flag (source of truth), NOT the gated WorkerStats->AutoMining fragment.
    			// Requires an already-assigned, live deposit; the no-resource case is handled by the
    			// rescan block above (which calls HandleBaseArea to acquire one).
    			if (StrongUnitActor->AutoMining
						   && IsValid(StrongUnitActor->Base) && !StrongUnitActor->Base->IsFlying
						   && IsValid(StrongUnitActor->ResourcePlace) && StrongUnitActor->ResourcePlace->AvailableResourceAmount > 0.f
						   && !StrongUnitActor->FollowUnit
						   && !StrongUnitActor->bHoldPosition
						   && ((DoesEntityHaveTag(GTEntityManager,CapturedEntity, FMassStateIdleTag::StaticStruct())
						   && StrongUnitActor->GetUnitState() == UnitData::Idle) || (DoesEntityHaveTag(GTEntityManager,CapturedEntity, FMassStatePatrolIdleTag::StaticStruct())))){
    				//StrongUnitActor->SetUnitState(UnitData::GoToResourceExtraction);
    				SwitchState(UnitSignals::GoToResourceExtraction, CapturedEntity, GTEntityManager);
				}
    	
   				UpdateUnitMovement(CapturedEntity , StrongUnitActor); 
   	}); // Ende AsyncTask Lambda
}

void UUnitStateProcessor::UnitActivateRangedAbilities(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
    if (!EntitySubsystem)
    {
        // UE_LOG(LogTemp, Error, TEXT("UnitActivateRangedAbilities called but EntitySubsystem is null!"));
        return;
    }

    FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

    for (const FMassEntityHandle& Entity : Entities)
    {
        if (!EntityManager.IsEntityValid(Entity))
        {
            continue;
        }

        FMassActorFragment* ActorFragPtr = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
        if (ActorFragPtr)
        {
            AActor* Actor = ActorFragPtr->GetMutable(); // GetMutable if you might change actor state directly, Get if just reading
            if (IsValid(Actor))
            {
                AUnitBase* UnitBase = Cast<AUnitBase>(Actor);
                if (UnitBase)
                {
                    // At this point, UnitBase is valid.
                    // If your abilities require specific conditions checkable here (e.g., has a target, enough mana),
                    // you could read other fragments (like FMassAITargetFragment, FMassCombatStatsFragment)
                    // and perform those checks before dispatching the AsyncTask.

                    // For simplicity, this example proceeds directly to attempting activation on the GameThread.

                    TWeakObjectPtr<AUnitBase> WeakAttacker(UnitBase);
                    FMassEntityHandle AttackerEntity = Entity; // Capture for potential signals or logging

                    TWeakObjectPtr<UUnitStateProcessor> WeakThis(this);
                    // Dispatch to GameThread for ability activation as it involves Actor UFUNCTIONs
                    AsyncTask(ENamedThreads::GameThread, [this, WeakThis, AttackerEntity, WeakAttacker]() mutable
                    {
                        if (!WeakThis.IsValid() || bIsShuttingDown)
                        {
                            return;
                        }

                        AUnitBase* StrongAttacker = WeakAttacker.Get();

                        if (!EntitySubsystem) // Re-check EntitySubsystem on GameThread
                        {
                            // UE_LOG(LogTemp, Error, TEXT("UnitActivateRangedAbilities (GameThread): EntitySubsystem became null!"));
                            return;
                        }

                        // Check if world is tearing down
                        UWorld* GTWorld = EntitySubsystem->GetWorld();
                        if (!GTWorld || GTWorld->bIsTearingDown)
                        {
                            return;
                        }
                        // No need for GTEntityManager if not accessing fragments here, but good practice if you might add it later
                        // FMassEntityManager& GTEntityManager = EntitySubsystem->GetMutableEntityManager();

                        if (StrongAttacker /*&& GTEntityManager.IsEntityValid(AttackerEntity)*/) // Ensure Attacker is valid
                        {
                            bool bIsActivated = false;
                            UAutoAbilitySubsystem::NotifyTrigger(StrongAttacker, EAutoAbilityTrigger::OnEngage);
                            // Attempt to activate Throw Ability
                            // Add any prerequisite checks for ThrowAbility here if needed
                            if (StrongAttacker->ThrowAbilityID != EGASAbilityInputID::None && StrongAttacker->ThrowAbilities.Num() > 0) // Good practice: check if ID is set
                            {
                                bIsActivated = StrongAttacker->ActivateAbilityByInputID(StrongAttacker->ThrowAbilityID, StrongAttacker->ThrowAbilities);
                            }

                            // If Throw Ability was not activated, attempt Offensive Ability.
                            // bFireOffensiveAbilityOnce latches after the first engagement so
                            // one-shot toggles (Siege) are not re-triggered every attack.
                            const bool bOffensiveAllowed = !StrongAttacker->bFireOffensiveAbilityOnce || !StrongAttacker->bOffensiveAbilityFired;
                            if (!bIsActivated && bOffensiveAllowed && StrongAttacker->OffensiveAbilityID != EGASAbilityInputID::None && StrongAttacker->OffensiveAbilities.Num() > 0) // Good practice: check if ID is set
                            {
                                bIsActivated = StrongAttacker->ActivateAbilityByInputID(StrongAttacker->OffensiveAbilityID, StrongAttacker->OffensiveAbilities);
                                if (bIsActivated)
                                {
                                    StrongAttacker->bOffensiveAbilityFired = true;
                                }
                            }

                        }
                    }); // End AsyncTask Lambda
                } // End if (UnitBase)
            } // End if (IsValid(Actor))
        } // End if (ActorFragPtr)
    } // End loop through Entities
}

void UUnitStateProcessor::UnitMeeleAttack(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
    if (!EntitySubsystem || (World && World->GetNetMode() == NM_Client)) return;

    FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

    for (const FMassEntityHandle& Entity : Entities)
    {
        if (!EntityManager.IsEntityValid(Entity)) continue;

        FMassActorFragment* ActorFragPtr = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
        // Retrieve fragments needed for logic immediately
        const FMassCombatStatsFragment* AttackerStats = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(Entity);
        FMassCombatStatsFragment* TargetStatsFrag = nullptr; // Will fetch below
        FMassAITargetFragment* TargetFrag = EntityManager.GetFragmentDataPtr<FMassAITargetFragment>(Entity);

        if (ActorFragPtr && AttackerStats && TargetFrag && TargetFrag->bHasValidTarget && TargetFrag->TargetEntity.IsSet())
        {
             AUnitBase* UnitBase = Cast<AUnitBase>(ActorFragPtr->GetMutable());
             FMassEntityHandle TargetEntity = TargetFrag->TargetEntity;

             // Getroffen wird das Ziel, das Mass angreift (TargetEntity), nicht UnitToChase: die
             // Detection setzt UnitToChase nicht, solange SwitchingState laeuft. Dann bekam das
             // Fragment des neuen Ziels (z.B. das DataCenter) den Schaden, Aktor und Ability aber das
             // alte - und der Aktor-Sync stellte die Gesundheit wieder her (02.11.2026, Kraken).
             AActor* HitActor = UnitBase ? UnitBase->UnitToChase : nullptr;
             if (EntityManager.IsEntityValid(TargetEntity))
             {
                 if (FMassActorFragment* TargetActorFrag = EntityManager.GetFragmentDataPtr<FMassActorFragment>(TargetEntity))
                 {
                     if (AActor* EntityActor = TargetActorFrag->GetMutable(); IsValid(EntityActor))
                     {
                         HitActor = EntityActor;
                     }
                 }
             }

             if (UnitBase && IsValid(HitActor) && !UnitBase->UsesProjectileAgainstCurrentTarget() && EntityManager.IsEntityValid(TargetEntity))
             {
                // 1. HANDLE MATH & LOGIC HERE (While pointers are valid)
                TargetStatsFrag = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(TargetEntity);
                if (!TargetStatsFrag) continue;

                // Melee hit: widen the victim's detection range for a few seconds, but only while it
                // has no target of its own (the helper enforces that).
                if (FMassAIStateFragment* TargetAIStateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(TargetEntity))
                {
                    if (const FMassAITargetFragment* VictimTargetFrag = EntityManager.GetFragmentDataPtr<FMassAITargetFragment>(TargetEntity))
                    {
                        ApplyAttackedDetectionBonus(*TargetAIStateFrag, *VictimTargetFrag, *TargetStatsFrag);
                    }
                }
                
                bool bIsMagicDamage = UnitBase->IsDoingMagicDamage;
                float BaseDamage = AttackerStats->AttackDamage;
                float Defense = bIsMagicDamage ? TargetStatsFrag->MagicResistance : TargetStatsFrag->Armor;
                float DamageAfterDefense = FMath::Max(0.0f, BaseDamage - Defense);
                
                float DamageToApply = DamageAfterDefense;
                float ShieldDamage = 0.0f;
                float HealthDamage = 0.0f;

                // Calculate Shield/Health splits
                if (TargetStatsFrag->Shield > 0)
                {
                    ShieldDamage = FMath::Min(TargetStatsFrag->Shield, DamageToApply);
                    TargetStatsFrag->Shield -= ShieldDamage;
                    DamageToApply -= ShieldDamage;
                }
                if (DamageToApply > 0)
                {
                    HealthDamage = FMath::Min(TargetStatsFrag->Health, DamageToApply);
                    TargetStatsFrag->Health -= HealthDamage;
                }
                
                // Clamp Health
                TargetStatsFrag->Health = FMath::Max(0.0f, TargetStatsFrag->Health);

                // 2. PREPARE ASYNC DATA
                // We capture VALUES (HealthDamage, ShieldDamage), not pointers to fragments.
                TWeakObjectPtr<AUnitBase> WeakAttacker(UnitBase);
                TWeakObjectPtr<AActor> WeakTarget(HitActor);
                int32 TargetTeamId = TargetStatsFrag->TeamId;
                
                // Capture Tag requirement logic as a bool or ID, don't pass the StateFragment pointer
                bool bShouldApplyRootReduction = false; // Logic for this needs to stay on game thread or be pre-calculated
                // Note: Updating StateTimer is complex across threads. It's safer to defer a Command or use a Signal.

                // 3. DISPATCH GAME THREAD TASK (Visuals & Actor Updates only)
                AsyncTask(ENamedThreads::GameThread, [WeakAttacker, WeakTarget, HealthDamage, ShieldDamage, TargetTeamId]()
                {
                    AUnitBase* StrongAttacker = WeakAttacker.Get();
                    AActor* StrongTarget = WeakTarget.Get();

                    if (StrongAttacker && StrongTarget)
                    {
                        AUnitBase* TargetUnit = Cast<AUnitBase>(StrongTarget);

                        // Update Actor specific attributes (Syncing Mass data to Actor)
                        if (TargetUnit)
                        {
                            if (ShieldDamage > 0)
                            {
                                TargetUnit->SetShield_Implementation(TargetUnit->Attributes->GetShield() - ShieldDamage);
                            }
                            if (HealthDamage > 0)
                            {
                                TargetUnit->SetHealth_Implementation(TargetUnit->Attributes->GetHealth() - HealthDamage);
                            }

                            // UI Update
                            if(TargetUnit->HealthWidgetComp)
                            {
                                if (UUnitBaseHealthBar* HealthBarWidget = Cast<UUnitBaseHealthBar>(TargetUnit->HealthWidgetComp->GetUserWidgetObject()))
                                {
                                    HealthBarWidget->UpdateWidget();
                                }
                            }

                            // Notify Blueprint
                            TargetUnit->Attacked(StrongAttacker);
                        }

                        // GAS / Abilities
                        StrongAttacker->ServerStartAttackEvent_Implementation();

                        // Automatic abilities: the attacker attacks, the target is hit (melee).
                        UAutoAbilitySubsystem::NotifyTrigger(StrongAttacker, EAutoAbilityTrigger::OnAttack, TargetUnit);
                        UAutoAbilitySubsystem::NotifyTrigger(TargetUnit, EAutoAbilityTrigger::OnHit, StrongAttacker);

                        // --- THIS LINE SHOULD NOW BE SAFE ---
                        // Because we didn't corrupt memory with invalid fragment pointers earlier
                        if (StrongAttacker->AttackAbilityID != EGASAbilityInputID::None && StrongAttacker->AttackAbilities.Num() > 0)
                        {
                            StrongAttacker->ActivateAbilityByInputID(StrongAttacker->AttackAbilityID, StrongAttacker->AttackAbilities);
                        }
                        
                        StrongAttacker->ServerMeeleImpactEvent();

                        if (StrongAttacker->TeamId != TargetTeamId)
                        {
                            StrongAttacker->IncreaseExperience();
                        }
                        
                        // Fire melee impact VFX/SFX at the target's location via multicast RPC
                        if (APerformanceUnit* PerfAttacker = Cast<APerformanceUnit>(StrongAttacker))
                        {
                            if (PerfAttacker->HasAuthority())
                            {
                                const FVector ImpactLocation = ComputeImpactSurfaceXY(StrongAttacker, StrongTarget);

                                const float KillDelay = 2.0f; // Reasonable lifetime for spawned components
                                PerfAttacker->FireEffectsAtLocation(
                                    PerfAttacker->MeleeImpactVFX,
                                    PerfAttacker->MeleeImpactSound,
                                    PerfAttacker->ScaleImpactVFX,
                                    PerfAttacker->ScaleImpactSound,
                                    ImpactLocation,
                                    KillDelay,
                                    PerfAttacker->RotateImpactVFX,
                                    PerfAttacker->MeeleImpactVFXDelay,
                                    PerfAttacker->MeleeImpactSoundDelay);
                            }
                        }
                    }
                });
             }
        }
    }
}

void UUnitStateProcessor::UnitRangedAttack(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
    if (!EntitySubsystem || (World && World->GetNetMode() == NM_Client)) return;

    // Use Mutable immediately as we might change State tags/fragments
    FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager(); 

    for (FMassEntityHandle& Entity : Entities)
    {
        if (!EntityManager.IsEntityValid(Entity)) continue;

        // 1. Access Fragments Needed for Logic
        FMassActorFragment* ActorFragPtr = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
        FMassAITargetFragment* TargetFrag = EntityManager.GetFragmentDataPtr<FMassAITargetFragment>(Entity);
        const FTransformFragment* AttackerTransformFrag = EntityManager.GetFragmentDataPtr<FTransformFragment>(Entity);
        const FMassAgentCharacteristicsFragment* CharFrag = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(Entity);
        FMassAIStateFragment* AttackerStateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity);
    	
        // 2. Validate Prereqs
        if (ActorFragPtr && TargetFrag && TargetFrag->bHasValidTarget && TargetFrag->TargetEntity.IsSet() &&
            AttackerTransformFrag && CharFrag && AttackerStateFrag)
        {
             AUnitBase* AttackerUnitBase = Cast<AUnitBase>(ActorFragPtr->GetMutable());
             FMassEntityHandle TargetEntity = TargetFrag->TargetEntity;

             if (AttackerUnitBase && IsValid(AttackerUnitBase->UnitToChase) && AttackerUnitBase->UsesProjectileAgainstCurrentTarget() && EntityManager.IsEntityValid(TargetEntity))
             {
                // 3. CHECK RANGE HERE (In Mass Thread)
                // Checking range inside the Async task is risky and inefficient. Do it now.
                const FTransformFragment* TargetTransformFrag = EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetEntity);
                const FMassAgentCharacteristicsFragment* TargetCharFrag = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(TargetEntity);
                FMassCombatStatsFragment* TargetStatsFrag = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(TargetEntity);
                const FMassCombatStatsFragment* AttackerStats = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(Entity);

                if (!TargetTransformFrag || !TargetCharFrag || !TargetStatsFrag || !AttackerStats) continue;

                // Ranged attack started: same treatment as the melee path. The hardcoded 2.0 factor /
                // 2.0 s that used to live here are now the per-unit LoseSightRadiusFaktor and
                // LoseSightRadiusFaktorTimer properties, applied by the shared helper.
                if (FMassAIStateFragment* TargetAIStateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(TargetEntity))
                {
                    if (const FMassAITargetFragment* VictimTargetFrag = EntityManager.GetFragmentDataPtr<FMassAITargetFragment>(TargetEntity))
                    {
                        ApplyAttackedDetectionBonus(*TargetAIStateFrag, *VictimTargetFrag, *TargetStatsFrag);
                    }
                }
                
                float AttackerRange = AttackerUnitBase->Attributes ? AttackerUnitBase->Attributes->GetRange() : 0.0f;
                
                float AttackerRadius = CharFrag->CapsuleRadius;
                float TargetRadius = TargetCharFrag->CapsuleRadius;

                FVector AttackerLoc = AttackerTransformFrag->GetTransform().GetLocation();
                FVector TargetLoc = TargetTransformFrag->GetTransform().GetLocation();

                if (CharFrag->bUseBoxComponent || TargetCharFrag->bUseBoxComponent)
                {
                    FVector Dir = (TargetLoc - AttackerLoc);
                    Dir.Z = 0.f;
                    if (!Dir.IsNearlyZero())
                    {
                        Dir.Normalize();
                        AttackerRadius = CharFrag->GetRadiusInDirection(Dir, AttackerTransformFrag->GetTransform().GetRotation().Rotator());
                        TargetRadius = TargetCharFrag->GetRadiusInDirection(-Dir, TargetTransformFrag->GetTransform().GetRotation().Rotator());
                    }
                }
                
                float RangeWithCapsule = AttackerRange + AttackerRadius + TargetRadius;
                // Drittes Tor auf dem Weg zum Schuss - und bis hierher hat die Einheit ihre
                // volle PauseDuration abgewartet. Eine strikte Pruefung verwirft den Schuss
                // dann noch im letzten Moment, wenn das Ziel waehrend der Pause ein Stueck
                // weggelaufen ist. Dieselbe Hysterese wie in Attack- und PauseStateProcessor,
                // damit der Zyklus nicht kurz vor dem Abschuss verfaellt.
                RangeWithCapsule *= RangedAttackRangeHysteresis;
                float AttackRangeSquared = FMath::Square(RangeWithCapsule);

                float DistSquared = FVector::DistSquared2D(AttackerLoc, TargetLoc);

                // If out of range, cancel attack and stop here
                if (DistSquared > AttackRangeSquared)
                {
                    AttackerStateFrag->SwitchingState = false;
                    continue;
                }
             	
                // 4. CAPTURE DATA FOR ASYNC
                // We know we are in range and valid. Capture what we need for the Visuals/Gameplay.
                TWeakObjectPtr<AUnitBase> WeakAttacker(AttackerUnitBase);
                TWeakObjectPtr<AActor> WeakTarget(AttackerUnitBase->UnitToChase); // Explicitly use the Actor we verified
                
                // Capture IDs by value (safer than checking StrongTarget->ID inside the lambda)
                EGASAbilityInputID AttackAbilityID = AttackerUnitBase->AttackAbilityID;
                EGASAbilityInputID ThrowAbilityID = AttackerUnitBase->ThrowAbilityID;
                EGASAbilityInputID OffensiveAbilityID = AttackerUnitBase->OffensiveAbilityID;
                
                // Copy arrays (Heavy operation, but required if accessing on another thread safely)
                TArray<TSubclassOf<UGameplayAbilityBase>> AttackAbilities = AttackerUnitBase->AttackAbilities;
                TArray<TSubclassOf<UGameplayAbilityBase>> ThrowAbilities = AttackerUnitBase->ThrowAbilities;
                TArray<TSubclassOf<UGameplayAbilityBase>> OffensiveAbilities = AttackerUnitBase->OffensiveAbilities;

                // 5. HANDLE MASS STATE CHANGE
                // Ideally, you switch state here in the processor, not in the async task.
                // However, based on your flow, we will signal the state change in the lambda context 
                // ONLY because we need to pass the entity handle safely. 
                
                TWeakObjectPtr<UUnitStateProcessor> WeakThis(this);
                // 6. DISPATCH VISUAL/GAMEPLAY TASK
                AsyncTask(ENamedThreads::GameThread, [this, WeakThis, Entity, TargetEntity, WeakAttacker, WeakTarget,
                    AttackAbilityID, ThrowAbilityID, OffensiveAbilityID,
                    AttackAbilities, ThrowAbilities, OffensiveAbilities]() mutable
                {
                    if (!WeakThis.IsValid() || bIsShuttingDown)
                    {
                        return;
                    }

                    if (!EntitySubsystem) return; // Safety Check

                    // Check if world is tearing down
                    UWorld* GTWorld = EntitySubsystem->GetWorld();
                    if (!GTWorld || GTWorld->bIsTearingDown)
                    {
                        return;
                    }

                    AUnitBase* StrongAttacker = WeakAttacker.Get();
                    AActor* StrongTarget = WeakTarget.Get();
                    
                    if (StrongAttacker && StrongTarget)
                    {
                        AUnitBase* TargetUnit = Cast<AUnitBase>(StrongTarget);

                        // UI Update
                        if(TargetUnit && TargetUnit->HealthWidgetComp)
                        {
                            if (UUnitBaseHealthBar* HealthBarWidget = Cast<UUnitBaseHealthBar>(TargetUnit->HealthWidgetComp->GetUserWidgetObject()))
                            {
                                HealthBarWidget->UpdateWidget();
                            }
                        }

                        // --- Core Actor Actions ---
                        StrongAttacker->ServerStartAttackEvent_Implementation();
                        // Automatic abilities on a shot (the hit itself is AProjectile::Impact).
                        UAutoAbilitySubsystem::NotifyTrigger(StrongAttacker, EAutoAbilityTrigger::OnAttack, TargetUnit);
                        
                        if (TargetUnit && IsValid(TargetUnit))
                        {
                            TargetUnit->Attacked(StrongAttacker);
                        }

                        bool bIsActivated = false;

                        // --- FIX: Use Captured IDs, don't check StrongTarget for Attacker's ID ---
                        if(AttackAbilityID != EGASAbilityInputID::None && AttackAbilities.Num() > 0)
                        {
                           bIsActivated = StrongAttacker->ActivateAbilityByInputID(AttackAbilityID, AttackAbilities);
                        }
                    
                        if (!bIsActivated && ThrowAbilityID != EGASAbilityInputID::None && ThrowAbilities.Num() > 0)
                        {
                           bIsActivated = StrongAttacker->ActivateAbilityByInputID(ThrowAbilityID, ThrowAbilities);
                        }
                        
                        const bool bOffensiveAllowed = !StrongAttacker->bFireOffensiveAbilityOnce || !StrongAttacker->bOffensiveAbilityFired;
                        if (!bIsActivated && bOffensiveAllowed && OffensiveAbilityID != EGASAbilityInputID::None && OffensiveAbilities.Num() > 0)
                        {
                            // Range check already passed in Processor
                            bIsActivated = StrongAttacker->ActivateAbilityByInputID(OffensiveAbilityID, OffensiveAbilities);
                            if (bIsActivated)
                            {
                                StrongAttacker->bOffensiveAbilityFired = true;
                            }
                        }

                        // Access Entity Manager on GameThread safely
                        FMassEntityManager& GTEntityManager = EntitySubsystem->GetMutableEntityManager();
                        if (!GTEntityManager.IsEntityValid(Entity)) return;

                        if (bIsActivated)
                        {
                           FMassAIStateFragment* AsyncStateFrag = GTEntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity);
                           if (AsyncStateFrag) AsyncStateFrag->SwitchingState = false;
                           return;
                        }

                        // Fallback: Spawn Projectile manually if no ability activated
                        // A bunker fires the projectiles of its loaded units in turn (bFireLoadedUnitsProjectiles).
                        // A flamethrower fires none: its flame does the damage (UFlamethrowerProcessor).
                        if (!StrongAttacker->Flamethrower.bEnabled)
                        {
                            StrongAttacker->SpawnProjectileWithEntities(StrongTarget, StrongAttacker, Entity, TargetEntity, StrongAttacker->PickLoadedShooter());
                        }
                        
                        // Switch State (assuming UnitSignals::Attack moves to Cooldown or similar)
                        SwitchState(UnitSignals::Attack, Entity, GTEntityManager);
                    }
                });
             }
        }
    }
}

void UUnitStateProcessor::SetUnitToChase(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
    if (!EntitySubsystem) return; // Early exit if subsystem is invalid

    // Use GetMutableEntityManager to allow getting mutable fragment data/actor pointers
    FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

    for (FMassEntityHandle& DetectorEntity : Entities)
    {
        // Minimal validation for the detector entity itself
            if (!EntityManager.IsEntityActive(DetectorEntity)) continue;
    	
        FMassActorFragment* DetectorActorFrag = EntityManager.GetFragmentDataPtr<FMassActorFragment>(DetectorEntity);
        // Use GetMutable() to get AActor* instead of const AActor*
        AUnitBase* DetectorUnitBase = DetectorActorFrag ? Cast<AUnitBase>(DetectorActorFrag->GetMutable()) : nullptr;

        // We MUST have the detector's AUnitBase to proceed
        if (!IsValid(DetectorUnitBase)) continue;

        // --- Core Logic: Get Target from Detector's Fragment ---
        // Target Fragment is read-only here, so GetFragmentDataPtr (const) is fine
        const FMassAITargetFragment* TargetFrag = EntityManager.GetFragmentDataPtr<FMassAITargetFragment>(DetectorEntity);

        AActor* TargetActorToChase = nullptr; // Assume no valid target initially

        // Check if fragment exists and indicates a valid target entity
        if (TargetFrag && TargetFrag->bHasValidTarget && TargetFrag->TargetEntity.IsSet())
        {
            const FMassEntityHandle TargetEntity = TargetFrag->TargetEntity;

            // Validate the target entity and get its Actor (non-const)
            if (EntityManager.IsEntityActive(TargetEntity))
            {
                // Use GetMutableFragmentDataPtr to potentially get a non-const Actor pointer
                FMassActorFragment* TargetActorFrag = EntityManager.GetFragmentDataPtr<FMassActorFragment>(TargetEntity);
                // Use GetMutable() to get AActor* instead of const AActor*
                AActor* TargetActor = TargetActorFrag ? TargetActorFrag->GetMutable() : nullptr;

                if (IsValid(TargetActor) && TargetActor != DetectorUnitBase)
                {
                    TargetActorToChase = TargetActor;
                }
            }
            // If TargetEntity is invalid, TargetActorFrag is null, or TargetActor is invalid/self, TargetActorToChase remains nullptr.
        }

        if (DetectorUnitBase->UnitToChase != TargetActorToChase)
        {
            DetectorUnitBase->UnitToChase = TargetActorToChase;
        }
    }
}


void UUnitStateProcessor::HandleStartDead(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
    // **Keep initial checks outside AsyncTask if possible and thread-safe**
    if (!EntitySubsystem)
    {
        // Log error - This check itself is generally safe
        return;
    }

    TArray<FMassEntityHandle> EntitiesCopy = Entities; 

    TWeakObjectPtr<UUnitStateProcessor> WeakThis(this);
    AsyncTask(ENamedThreads::GameThread, [this, WeakThis, SignalName, EntitiesCopy]() mutable // mutable if you modify captures (not needed here)
    {
        if (!WeakThis.IsValid() || bIsShuttingDown)
        {
            return;
        }

        // **Code inside this lambda now runs on the Game Thread**

        // Re-check EntitySubsystem just in case? Usually fine if 'this' is valid.
        if (!EntitySubsystem) 
        {
             return;
        }

        // Check if world is tearing down
        UWorld* GTWorld = EntitySubsystem->GetWorld();
        if (!GTWorld || GTWorld->bIsTearingDown)
        {
            return;
        }

        FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
    	
    	
        for (const FMassEntityHandle& Entity : EntitiesCopy) // Iterate the captured copy
        {
            // Check entity validity *on the game thread*
            if (!EntityManager.IsEntityActive(Entity))
            {
                continue;
            }

            // Get fragments and actors *on the game thread*
            FMassActorFragment* ActorFragPtr = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
        	FMassAgentCharacteristicsFragment* CharFragPtr = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(Entity);
        	if (ActorFragPtr)
            {
                AActor* Actor = ActorFragPtr->GetMutable(); 
                if (IsValid(Actor)) 
                {
                    AUnitBase* UnitBase = Cast<AUnitBase>(Actor);
                    if (UnitBase)
                    {
                        if (ABuildingBase* BuildingBase = Cast<ABuildingBase>(UnitBase))
                        {
                            // A dead extension frees its host's extension build ability (server, from the state).
                            BuildingBase->NotifyOriginExtensionGone();
                            for (AEnergyWall* Wall : BuildingBase->EnergyWallArray)
                            {
                                if (IsValid(Wall))
                                {
                                    Wall->StartDespawn(BuildingBase);
                                    if (BuildingBase->Origin) BuildingBase->Origin->EnergyWallArray.Remove(Wall);
                                    if (BuildingBase->Extension) BuildingBase->Extension->EnergyWallArray.Remove(Wall);

                                    // Auch beim Turm am anderen Ende austragen: ein Turm kann zwei Tuerme
                                    // gebaut haben (Extension merkt sich nur einen) oder per Einrasten
                                    // verbunden sein. Sonst zaehlte die tote Wand dort weiter mit.
                                    ABuildingBase* Gegenueber = Wall->GetBuildingA() == BuildingBase ? Wall->GetBuildingB() : Wall->GetBuildingA();
                                    if (IsValid(Gegenueber) && Gegenueber != BuildingBase)
                                    {
                                        Gegenueber->EnergyWallArray.Remove(Wall);
                                        Gegenueber->RefreshEnergyWallBuildAbility();
                                    }
                                }
                            }
                            BuildingBase->EnergyWallArray.Empty();
                        }

                    	if (UnitBase->HasAuthority() && UnitBase->NavObstacleProxy) UnitBase->Multicast_UnregisterObstacle();
                    	UnitBase->KillLoadedUnits();
                    	UnitBase->CanActivateAbilities = false;
                    	UnitBase->GetMesh()->SetCollisionEnabled(ECollisionEnabled::NoCollision);

                    	if (UnitBase->WorkResource)
                    	{
                    		UnitBase->WorkResource->Destroy(true,true);
                    		UnitBase->WorkResource = nullptr;
                    	}


                    	ARTSGameModeBase* RTSGameMode = Cast<ARTSGameModeBase>(GetWorld()->GetAuthGameMode());
						

							if(RTSGameMode)
							{
								RTSGameMode->AllUnits.Remove(UnitBase);
							}
	
                    	UnitBase->SpawnPickupsArray();
                        
                        if (AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(UnitBase))
                        {
                            if (Worker->BuildArea)
                            {
                                Worker->BuildArea->RemoveWorkerFromArray(Worker);
                                if (Worker->BuildArea->Workers.Num() == 0 && !Worker->BuildArea->StartedBuilding)
                                {
                                    Worker->BuildArea->PlannedBuilding = false;
                                    Worker->BuildArea->ControlTimer = 0.f;
                                }
                                Worker->BuildArea = nullptr;
                            }

                            // Release the mining slot on death too. Only BuildArea was freed here; the
                            // deposit was left occupied until AWorkingUnitBase::Destroyed() ran - which
                            // never happens for a Blueprint with DestroyAfterDeath = false, so its
                            // corpse kept a slot (and a phantom "N/Max") for the rest of the match.
                            Worker->ReleaseResourcePlace();
                        }
                    }
                    else if (AEffectArea* Area = Cast<AEffectArea>(Actor))
                    {
                        Area->HandleDeath(Area->ComputeLocalVisibility());
                    }
                }
            }
        } // End For loop
    }); // End AsyncTask Lambda
}

void UUnitStateProcessor::HandleEndDead(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
    // **Keep initial checks outside AsyncTask if possible and thread-safe**
    if (!EntitySubsystem)
    {
        // Log error - This check itself is generally safe
        return;
    }

    TArray<FMassEntityHandle> EntitiesCopy = Entities; 

    TWeakObjectPtr<UUnitStateProcessor> WeakThis(this);
    AsyncTask(ENamedThreads::GameThread, [this, WeakThis, SignalName, EntitiesCopy]() mutable // mutable if you modify captures (not needed here)
    {
        if (!WeakThis.IsValid() || bIsShuttingDown)
        {
            return;
        }

        // **Code inside this lambda now runs on the Game Thread**

        // Re-check EntitySubsystem just in case? Usually fine if 'this' is valid.
        if (!EntitySubsystem) 
        {
             return;
        }

        // Check if world is tearing down
        UWorld* GTWorld = EntitySubsystem->GetWorld();
        if (!GTWorld || GTWorld->bIsTearingDown)
        {
            return;
        }

        FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

        for (const FMassEntityHandle& Entity : EntitiesCopy) // Iterate the captured copy
        {
            // Check entity validity *on the game thread*
            if (!EntityManager.IsEntityValid(Entity)) 
            {
                continue;
            }
            
            // Get fragments and actors *on the game thread*
            FMassActorFragment* ActorFragPtr = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
        	if (ActorFragPtr)
            {
                AActor* Actor = ActorFragPtr->GetMutable(); 
                if (IsValid(Actor)) 
                {
                    if (AUnitBase* UnitBase = Cast<AUnitBase>(Actor))
                    {
                    	
                    		if (UnitBase->DestroyAfterDeath)
                    		{
                    			UnitBase->Destroy(true, false);
							}
                    }
                    else if (AEffectArea* EffectArea = Cast<AEffectArea>(Actor))
                    {
                        EffectArea->Destroy();
                    }
                }
            }
        } // End For loop
    }); // End AsyncTask Lambda
}


void UUnitStateProcessor::HandleGetResource(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
	// **Keep initial checks outside AsyncTask if possible and thread-safe**
	if (!EntitySubsystem)
	{
		// Log error - This check itself is generally safe
		return;
	}
    
	TArray<FMassEntityHandle> EntitiesCopy = Entities; 
    
    TWeakObjectPtr<UUnitStateProcessor> WeakThis(this);
	AsyncTask(ENamedThreads::GameThread, [this, WeakThis, SignalName, EntitiesCopy]() mutable // mutable if you modify captures (not needed here)
	{
        if (!WeakThis.IsValid() || bIsShuttingDown)
        {
            return;
        }

		if (!EntitySubsystem) 
		{
			 return;
		}

        // Check if world is tearing down
        UWorld* GTWorld = EntitySubsystem->GetWorld();
        if (!GTWorld || GTWorld->bIsTearingDown)
        {
            return;
        }
    
		FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

		//HandleGetClosestBaseArea(UnitSignals::GetClosestBase,  EntitiesCopy);
		for (FMassEntityHandle& Entity : EntitiesCopy) // Iterate the captured copy
		{
			// Check entity validity *on the game thread*
			if (!EntityManager.IsEntityValid(Entity)) 
			{
				continue;
			}
			// 4. Call the target method. This is now safe because:
			//    - We are on the Game Thread.
			//    - We have validated Worker and Worker->ResourcePlace pointers.
			FMassActorFragment* ActorFragPtr = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
			if (ActorFragPtr)
			{
				AActor* Actor = ActorFragPtr->GetMutable(); 
				if (IsValid(Actor))
				{
					AUnitBase* UnitBase = Cast<AUnitBase>(Actor);
					if (UnitBase && UnitBase->ResourcePlace && IsValid(UnitBase->ResourcePlace) && UnitBase->ResourcePlace->WorkResourceClass)
					{
						WorkAreaData::WorkAreaType PlaceType = UnitBase->ResourcePlace->Type;
						EResourceType CorrectResourceType = ConvertToResourceType(PlaceType);
						UnitBase->ExtractingWorkResourceType = CorrectResourceType;
						// SpawnWorkResource(CorrectResourceType, UnitBase->GetActorLocation(), UnitBase->ResourcePlace->WorkResourceClass, UnitBase);
						
						if (UResourceVisualManager* VisualManager = World->GetSubsystem<UResourceVisualManager>())
						{
							VisualManager->AssignResource(Entity, CorrectResourceType, UnitBase->ResourcePlace->WorkResourceClass);
						}

						if (AWorkingUnitBase* WorkingUnit = Cast<AWorkingUnitBase>(UnitBase))
						{
							WorkingUnit->CarryingResourceType = CorrectResourceType;
						}
						
						// Resource Depletion Logic (moved from SpawnWorkResource)
						float AmountTaken = 10.0f;
						if (UnitBase->ResourcePlace->WorkResourceClass)
						{
							if (AWorkResource* WRDefault = UnitBase->ResourcePlace->WorkResourceClass->GetDefaultObject<AWorkResource>())
							{
								AmountTaken = WRDefault->Amount;
							}
						}

						FMassCarriedResourceFragment* CarriedFrag = EntityManager.GetFragmentDataPtr<FMassCarriedResourceFragment>(Entity);
						if (CarriedFrag)
						{
							CarriedFrag->ResourceType = CorrectResourceType;
							CarriedFrag->MinedAmount = AmountTaken;
							CarriedFrag->bIsCarrying = true;
						}
						
						float& Remaining = UnitBase->ResourcePlace->AvailableResourceAmount;
						const float MaxRemain = UnitBase->ResourcePlace->MaxAvailableResourceAmount;
						Remaining = FMath::Max(0.f, Remaining - AmountTaken);
						
						if (Remaining <= KINDA_SMALL_NUMBER)
						{
							// Release this worker's slot before the node dies so counts stay symmetric.
							if (AWorkingUnitBase* DepletingWorker = Cast<AWorkingUnitBase>(UnitBase))
							{
								UnitBase->ResourcePlace->RemoveWorkerFromArray(DepletingWorker);
							}
							// Destroyed - or, if it grows back, hidden until it has grown.
							UnitBase->ResourcePlace->HandleDepleted();
							UnitBase->ResourcePlace = nullptr;
						}
 					else
						{
							// Scale update is handled by ResourceExtractionStateProcessor signal
						}
						
						SwitchState(UnitSignals::GoToBase, Entity, EntityManager);
					}
				}
			}
		}
    }); 
}

void UUnitStateProcessor::HandleReachedBase(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
	// **Keep initial checks outside AsyncTask if possible and thread-safe**
	if (!EntitySubsystem)
	{
		// Log error - This check itself is generally safe
		return;
	}
    
	TArray<FMassEntityHandle> EntitiesCopy = Entities; 
    
    TWeakObjectPtr<UUnitStateProcessor> WeakThis(this);
	AsyncTask(ENamedThreads::GameThread, [this, WeakThis, SignalName, EntitiesCopy]() mutable // mutable if you modify captures (not needed here)
	{
        if (!WeakThis.IsValid() || bIsShuttingDown)
        {
            return;
        }

		if (!EntitySubsystem) 
		{
			 return;
		}

        // Check if world is tearing down
        UWorld* GTWorld = EntitySubsystem->GetWorld();
        if (!GTWorld || GTWorld->bIsTearingDown)
        {
            return;
        }
    
		FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

		for (FMassEntityHandle& Entity : EntitiesCopy) // Iterate the captured copy
		{
			// Check entity validity *on the game thread*
			if (!EntityManager.IsEntityValid(Entity)) 
			{
				continue;
			}
			// 4. Call the target method. This is now safe because:
			//    - We are on the Game Thread.
			//    - We have validated Worker and Worker->ResourcePlace pointers.
			FMassActorFragment* ActorFragPtr = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
			FMassAIStateFragment* StateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity);
			if (ActorFragPtr)
			{
				AActor* Actor = ActorFragPtr->GetMutable(); 
				if (IsValid(Actor))
				{
					AUnitBase* UnitBase = Cast<AUnitBase>(Actor);
					
						if (UnitBase && UnitBase->IsWorker)
						{
							if (!ResourceGameMode)
								ResourceGameMode = Cast<AResourceGameMode>(GetWorld()->GetAuthGameMode());

							FMassCarriedResourceFragment* CarriedFrag = EntityManager.GetFragmentDataPtr<FMassCarriedResourceFragment>(Entity);
							if (CarriedFrag && CarriedFrag->bIsCarrying && ResourceGameMode)
							{
								// The base we arrived at may refuse this cargo (ABuildingBase::AcceptsResourceType).
								// Then do NOT credit it here - look for a base of our team that does take it and
								// walk on, still carrying. If none exists anywhere (e.g. the player re-configured
								// the bases while this worker was already loaded), fall through and credit as
								// before, so a full worker can never get stuck in an endless delivery loop.
								// A CollectOnly base with a full store refuses too - the worker then tries a base
								// that still has room, exactly like a base that rejects the type.
								const bool bBaseAcceptsCargo =
									IsValid(UnitBase->Base) && UnitBase->Base->AcceptsResourceType(CarriedFrag->ResourceType)
									&& !UnitBase->Base->IsStorageFull();

								if (!bBaseAcceptsCargo)
								{
									ABuildingBase* AcceptingBase =
										ResourceGameMode->GetClosestBaseFromArray(UnitBase, ResourceGameMode->WorkAreaGroups.BaseAreas);

									if (IsValid(AcceptingBase) && AcceptingBase != UnitBase->Base)
									{
										UnitBase->Base = AcceptingBase;
										UnitBase->SetUEPathfinding = true;
										UnitBase->SetUnitState(UnitData::GoToBase);
										UnitBase->SwitchEntityTagByState(UnitData::GoToBase, UnitBase->UnitStatePlaceholder);
										if (StateFrag)
										{
											StateFrag->SwitchingState = false;
										}
										continue;
									}
								}

								// Through the base, which credits the team or - for a CollectOnly base - keeps it
								// in storage for the logistics units. bForce: if we got here, no other base can
								// take it, and the load must never be lost or leave the worker stuck.
								if (IsValid(UnitBase->Base))
								{
									UnitBase->Base->ReceiveResource(CarriedFrag->ResourceType, CarriedFrag->MinedAmount, UnitBase->TeamId, /*bForce=*/true);
								}
								else
								{
									ResourceGameMode->ModifyResource(CarriedFrag->ResourceType, UnitBase->TeamId, CarriedFrag->MinedAmount);
								}
								// Income for the spawn pressure: counted here, where it is mined, not where
								// logistics later moves it on (that would count it twice).
								ResourceGameMode->NoteGatheredResources(UnitBase->TeamId, CarriedFrag->MinedAmount);
								CarriedFrag->bIsCarrying = false;
								CarriedFrag->MinedAmount = 0.f;
							}

							if (UResourceVisualManager* VisualManager = World->GetSubsystem<UResourceVisualManager>())
							{
								VisualManager->RemoveResource(Entity);
							}

							if (AWorkingUnitBase* WorkingUnit = Cast<AWorkingUnitBase>(UnitBase))
							{
								WorkingUnit->CarryingResourceType = EResourceType::MAX;
							}

						bool CanAffordConstruction = false;

						if(UnitBase->BuildArea && UnitBase->BuildArea->IsPaid)
							CanAffordConstruction = true;
						else	
							CanAffordConstruction = UnitBase->BuildArea? ResourceGameMode->CanAffordConstruction(UnitBase->BuildArea->ConstructionCost, UnitBase->TeamId) : false; //Worker->BuildArea->CanAffordConstruction(Worker->TeamId, ResourceGameMode->NumberOfTeams,ResourceGameMode->TeamResources) : false;

						// Base can legitimately be null here (no base of this team is registered, or the
						// only ones left reject this worker) - the two dereferences below used to assume
						// otherwise. Idle out instead of crashing.
						if (!IsValid(UnitBase->Base))
						{
							UnitBase->SwitchEntityTagByState(UnitData::Idle, UnitData::Idle);
							if (StateFrag)
							{
								StateFrag->SwitchingState = false;
							}
							continue;
						}

						if (UnitBase->Base->IsFlying)
						{
							UnitBase->Multicast_SwitchToIdle();
							// 'continue', not 'return': this loop body handles ONE entity of the signal batch.
							// Returning here aborted the whole AsyncTask, so every worker later in the same
							// ReachedBase batch was silently never credited nor re-dispatched.
							continue;
						}

						if (ResourceGameMode)
							UnitBase->Base->HandleBaseArea(UnitBase, ResourceGameMode, CanAffordConstruction);

						
						if (!UnitBase->ResourcePlace && !UnitBase->BuildArea)
						{
							UnitBase->SwitchEntityTagByState(UnitData::Idle, UnitData::Idle);
							if (StateFrag)
							{
								StateFrag->SwitchingState = false;
							}
							// See above: 'continue' so the rest of the batch is still processed. With the
							// per-worker resource permissions this branch is reached more often (a worker whose
							// only candidates were filtered out ends up here), which made the old 'return'
							// starve the remaining workers of the batch.
							continue;
						}

						if (UnitBase->WorkResource)
						{
							UnitBase->WorkResource = nullptr;
						}
						
						UpdateUnitMovement(Entity , UnitBase);
						//SwitchState( UnitSignals::GoToBase, Entity, EntityManager);
						UnitBase->SwitchEntityTagByState(UnitBase->UnitState, UnitBase->UnitStatePlaceholder);
						StateFrag->SwitchingState = false;
						
						
					}
				}
			}
		}
	}); 
}

void UUnitStateProcessor::HandleReachedBaseClient(FMassEntityHandle Entity, FMassAIStateFragment& StateFrag, FMassEntityManager& EntityManager)
{
	if (StateFrag.PlaceholderSignal != NAME_None)
	{
		SwitchState(StateFrag.PlaceholderSignal, Entity, EntityManager);
	}
	else
	{
		SwitchState(UnitSignals::Idle, Entity, EntityManager);
	}
	StateFrag.SwitchingState = false;
}

void UUnitStateProcessor::HandleGetClosestBaseArea(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
	// **Keep initial checks outside AsyncTask if possible and thread-safe**
	if (!EntitySubsystem)
	{
		// Log error - This check itself is generally safe
		return;
	}
    
	TArray<FMassEntityHandle> EntitiesCopy = Entities; 
    
    TWeakObjectPtr<UUnitStateProcessor> WeakThis(this);
	AsyncTask(ENamedThreads::GameThread, [this, WeakThis, SignalName, EntitiesCopy]() mutable // mutable if you modify captures (not needed here)
	{
        if (!WeakThis.IsValid() || bIsShuttingDown)
        {
            return;
        }

		if (!EntitySubsystem) 
		{
			 return;
		}

        // Check if world is tearing down
        UWorld* GTWorld = EntitySubsystem->GetWorld();
        if (!GTWorld || GTWorld->bIsTearingDown)
        {
            return;
        }
    
		FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

		for (const FMassEntityHandle& Entity : EntitiesCopy) // Iterate the captured copy
		{
			// Check entity validity *on the game thread*
			if (!EntityManager.IsEntityValid(Entity)) 
			{
				continue;
			}
			// 4. Call the target method. This is now safe because:
			//    - We are on the Game Thread.
			//    - We have validated Worker and Worker->ResourcePlace pointers.
			FMassActorFragment* ActorFragPtr = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
			FMassAIStateFragment* StateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity);
			if (ActorFragPtr)
			{
				AActor* Actor = ActorFragPtr->GetMutable(); 
				if (IsValid(Actor))
				{
					AUnitBase* UnitBase = Cast<AUnitBase>(Actor);
					if (UnitBase && ResourceGameMode)
					{
						UnitBase->Base = ResourceGameMode->GetClosestBaseFromArray(UnitBase, ResourceGameMode->WorkAreaGroups.BaseAreas);
						StateFrag->SwitchingState = false;
					}
				}
			}
		}
	}); 
}


namespace
{
	/** 1 = a finished AI building gets a rally point in front of it. 0 = old behaviour. */
	static int32 GRTSAiRallyPoints = 1;
	static FAutoConsoleVariableRef CVarRTSAiRallyPoints(
		TEXT("rts.ai.rallypoints"),
		GRTSAiRallyPoints,
		TEXT("Give AI buildings a rally point away from their base so produced units gather in front instead of between the buildings. 0 = off."),
		ECVF_Default);

	/** How far in front of the building the rally point sits, on top of the building's own radius. */
	static float GRTSAiRallyDistance = 600.f;
	static FAutoConsoleVariableRef CVarRTSAiRallyDistance(
		TEXT("rts.ai.rallydistance"),
		GRTSAiRallyDistance,
		TEXT("Distance from the building hull to its AI rally point, in unreal units."),
		ECVF_Default);

	/** A team counts as AI if ANY of its controllers is one - a team can carry more than one. */
	static bool IsAiTeam(const UWorld* World, int32 TeamId)
	{
		if (!World) return false;
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			if (const AControllerBase* PC = Cast<AControllerBase>(It->Get()))
			{
				if (PC->SelectableTeamId == TeamId && PC->bIsAi)
				{
					return true;
				}
			}
		}
		return false;
	}
}

void UUnitStateProcessor::EnsureAiRallyPoint(ABuildingBase* Building)
{
	if (GRTSAiRallyPoints == 0) return;
	if (!IsValid(Building) || !Building->HasAuthority()) return;

	// A rally point the player or the build site already set is left alone.
	if (!Building->HasWaypoint || IsValid(Building->NextWaypoint)) return;

	UWorld* RallyWorld = Building->GetWorld();
	if (!IsAiTeam(RallyWorld, Building->TeamId)) return;   // the human sets their own

	if (!ControllerBase)
	{
		ControllerBase = Cast<AExtendedControllerBase>(RallyWorld->GetFirstPlayerController());
	}
	if (!ControllerBase) return;   // CreateAWaypoint needs the controller's WaypointClass

	const FVector BuildingLocation = Building->GetActorLocation();

	// Direction: away from the team's own base. That is what pushes fresh units OUT of the built-up
	// area instead of leaving them standing between the buildings. The building's forward vector is
	// only the fallback - it points wherever the placement code happened to rotate the mesh.
	//
	// The nearest base is searched here rather than through GetClosestBaseFromArray: that helper
	// takes a worker, and it would also hand back bases of other teams.
	FVector Direction = FVector::ZeroVector;
	if (AResourceGameMode* ResourceGM = Cast<AResourceGameMode>(RallyWorld->GetAuthGameMode()))
	{
		const ABuildingBase* NearestBase = nullptr;
		float NearestDistSq = TNumericLimits<float>::Max();
		for (const ABuildingBase* Base : ResourceGM->WorkAreaGroups.BaseAreas)
		{
			if (!IsValid(Base) || Base == Building || Base->TeamId != Building->TeamId) continue;
			const float DistSq = FVector::DistSquared2D(Base->GetActorLocation(), BuildingLocation);
			if (DistSq < NearestDistSq)
			{
				NearestDistSq = DistSq;
				NearestBase = Base;
			}
		}
		if (NearestBase)
		{
			Direction = (BuildingLocation - NearestBase->GetActorLocation()).GetSafeNormal2D();
		}
	}
	if (Direction.IsNearlyZero()) Direction = Building->GetActorForwardVector().GetSafeNormal2D();
	if (Direction.IsNearlyZero()) Direction = FVector(1.f, 0.f, 0.f);

	float Radius = 0.f;
	if (const UCapsuleComponent* Capsule = Building->GetCapsuleComponent())
	{
		Radius = Capsule->GetScaledCapsuleRadius();
	}

	FVector RallyLocation = BuildingLocation + Direction * (Radius + FMath::Max(0.f, GRTSAiRallyDistance));

	// Pull it onto the navigation mesh. A rally point in a hole is worse than none at all: every
	// produced unit would path towards something it can never reach and keep asking.
	if (UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(RallyWorld))
	{
		FNavLocation Projected;
		if (NavSys->ProjectPointToNavigation(RallyLocation, Projected, FVector(600.f, 600.f, 600.f)))
		{
			RallyLocation = Projected.Location;
		}
	}

	if (AWaypoint* NewWaypoint = ControllerBase->CreateAWaypoint(RallyLocation, Building))
	{
		UE_LOG(LogTemp, Log,
			TEXT("[KiSammelpunkt] Team=%d %s Gebaeude(%.0f,%.0f) -> Sammelpunkt(%.0f,%.0f) Abstand=%.0f"),
			Building->TeamId, *GetNameSafe(Building->GetClass()),
			BuildingLocation.X, BuildingLocation.Y,
			NewWaypoint->GetActorLocation().X, NewWaypoint->GetActorLocation().Y,
			FVector::Dist2D(BuildingLocation, NewWaypoint->GetActorLocation()));
	}
}

void UUnitStateProcessor::HandleSpawnBuildingRequest(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
	// **Keep initial checks outside AsyncTask if possible and thread-safe**
	if (!EntitySubsystem)
	{
		// Log error - This check itself is generally safe
		return;
	}
    
	TArray<FMassEntityHandle> EntitiesCopy = Entities; 
    
    TWeakObjectPtr<UUnitStateProcessor> WeakThis(this);
	AsyncTask(ENamedThreads::GameThread, [this, WeakThis, SignalName, EntitiesCopy]() mutable // mutable if you modify captures (not needed here)
	{
        if (!WeakThis.IsValid() || bIsShuttingDown)
        {
            return;
        }

		if (!EntitySubsystem) 
		{
			 return;
		}

        // Check if world is tearing down
        UWorld* GTWorld = EntitySubsystem->GetWorld();
        if (!GTWorld || GTWorld->bIsTearingDown)
        {
            return;
        }
    
		FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
    
    		for (FMassEntityHandle& Entity : EntitiesCopy) // Iterate the captured copy
    		{
    			// Check entity validity *on the game thread*
    			if (!EntityManager.IsEntityValid(Entity)) 
    			{
    				continue;
    			}
    			// 4. Call the target method. This is now safe because:
    			//    - We are on the Game Thread.
    			//    - We have validated Worker and Worker->ResourcePlace pointers.
    			FMassActorFragment* ActorFragPtr = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
    			//FMassAIStateFragment* StateFragment = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity);
    			if (ActorFragPtr)
    			{
    				AActor* Actor = ActorFragPtr->GetMutable(); 
    				if (IsValid(Actor))
    				{
    					AUnitBase* UnitBase = Cast<AUnitBase>(Actor);
   						if (UnitBase && UnitBase->BuildArea)
   						{
   							// Ensure the WorkArea is valid and not already finalized for spawning
   							if (IsValid(UnitBase->BuildArea) && !UnitBase->BuildArea->bFinalBuildingSpawned && !UnitBase->BuildArea->Building)
   			   				{
   			   							// Mark as spawned to prevent duplicate spawns from multiple workers
   								UnitBase->BuildArea->bFinalBuildingSpawned = true;

								// [Bauweg] Stufe 3 von 3: aus der Flaeche wird ein Gebaeude. Zusammen mit Stufe 2
								// zeigt das, ob Auftraege an der Platzierung oder erst am Bauabschluss verloren gehen.
								UE_LOG(LogTemp, Warning,
									TEXT("[Bauweg] Team=%d GEBAEUDE FERTIG: %s bei (%.0f, %.0f)"),
									UnitBase->TeamId,
									*GetNameSafe(UnitBase->BuildArea->BuildingClass),
									UnitBase->BuildArea->GetActorLocation().X,
									UnitBase->BuildArea->GetActorLocation().Y);
   			   							// If a construction site exists, remove it now
   								// The building takes over the construction site's share of health / shield (damage
   								// taken while building stays), see AUnitBase::ApplySpawnHealthFraction.
   								float SavedHealth = -1.f;
   								float SavedShield = -1.f;
   								bool bHasSavedStats = false;
								bool bBaustelleWarAusgewaehlt = false;
								if (AConstructionUnit* CU = Cast<AConstructionUnit>(UnitBase->BuildArea->ConstructionUnit))
								{
									if (CU->Attributes)
									{
										const float CUMaxHealth = CU->Attributes->GetMaxHealth();
										const float CUMaxShield = CU->Attributes->GetMaxShield();
										SavedHealth = CUMaxHealth > 0.f ? CU->Attributes->GetHealth() / CUMaxHealth : -1.f;
										SavedShield = CUMaxShield > 0.f ? CU->Attributes->GetShield() / CUMaxShield : -1.f;
										bHasSavedStats = true;
									}

									// War die Baustelle ausgewaehlt, soll danach das GEBAEUDE ausgewaehlt sein.
									// Das muss HIER gemerkt werden: die Baustelle verschwindet gleich, und
									// AWorkArea::Building wird erst weiter unten gesetzt - zum Zeitpunkt des
									// Abraeumens gibt es also noch nichts, worauf man umhaengen koennte.
									if (ControllerBase && ControllerBase->HUDBase)
									{
										bBaustelleWarAusgewaehlt = ControllerBase->HUDBase->SelectedUnits.Contains(CU);
									}

									if (CU->DroneBehavior)
									{
										CU->SetLifeSpan(4.0f);
										CU->SetActorEnableCollision(false);
									}
									else
									{
										CU->Destroy(false, true);
									}
									UnitBase->BuildArea->ConstructionUnit = nullptr;
								}
   								FUnitSpawnParameter SpawnParameter;
								SpawnParameter.UnitBaseClass = UnitBase->BuildArea->BuildingClass;
								SpawnParameter.UnitOffset = FVector(0.f, 0.f, UnitBase->BuildArea->BuildZOffset);
								SpawnParameter.UnitMinRange = FVector(0.f);
								SpawnParameter.UnitMaxRange = FVector(0.f);
								SpawnParameter.ServerMeshRotation = UnitBase->BuildArea->ServerMeshRotationBuilding;
								// Deliberate rotation from the caller - mark it so the spawn path applies it.
								SpawnParameter.bOverrideServerMeshRotation = true;
								SpawnParameter.State = UnitData::Idle;
								SpawnParameter.StatePlaceholder = UnitData::Idle;
								SpawnParameter.Material = nullptr;

								FVector ActorLocation = UnitBase->BuildArea->GetActorLocation();

								bool bDoGroundTrace = true;
   								
   								if (UnitBase->BuildArea && UnitBase->BuildArea->Origin)
   								{
   									ABuildingBase* BuildingBase = Cast<ABuildingBase>(UnitBase->BuildArea->Origin);
									if (BuildingBase)
									{
										if (!BuildingBase->ExtensionGroundTrace)
										{
											bDoGroundTrace = false;
										}
									}
   								}
   								
    							if(!ControllerBase)
    							{
									ControllerBase = Cast<AExtendedControllerBase>(GetWorld()->GetFirstPlayerController());
								}

								AUnitBase* NewUnit = SpawnSingleUnit(SpawnParameter, ActorLocation, nullptr, UnitBase->TeamId, nullptr, bDoGroundTrace, UnitBase->BuildArea);

								if (NewUnit && bBaustelleWarAusgewaehlt && ControllerBase)
								{
									// Die Baustelle ist zu diesem Zeitpunkt schon weg; der Merker oben
									// traegt die Information herueber.
									ControllerBase->ReplaceSelectedUnit(nullptr, NewUnit);
								}

								// If spawn failed, allow future attempts (keep single-spawn guarantee only on success)
								if (!NewUnit)
								{
									if (UnitBase->BuildArea)
									{
										UnitBase->BuildArea->bFinalBuildingSpawned = false;
									}
								}

								// After InitializeAttributes() inside SpawnSingleUnit, apply preserved stats to the spawned building
   								ABuildingBase* SpawnedBuilding = Cast<ABuildingBase>(NewUnit);

								// UnitBase IS the worker that just finished this building. Hand it over before the
								// building's auto-load timer fires (BeginPlay, >=0.1s), so a player's reactor knows
								// which workers to take in instead of grabbing the four nearest ones. Die ganze
								// Mannschaft der Baustelle wird mitgegeben, nicht nur der letzte - wer drei
								// Arbeiter hinschickt, erwartet drei drin.
								if (SpawnedBuilding)
								{
									SpawnedBuilding->BuilderWorker = UnitBase;
									SpawnedBuilding->BuilderWorkers.Reset();
									if (UnitBase->BuildArea)
									{
										for (AWorkingUnitBase* Bauarbeiter : UnitBase->BuildArea->Workers)
										{
											if (AUnitBase* AlsUnit = Cast<AUnitBase>(Bauarbeiter))
											{
												SpawnedBuilding->BuilderWorkers.AddUnique(AlsUnit);
											}
										}
									}
									SpawnedBuilding->BuilderWorkers.AddUnique(UnitBase);

									// A building that extracts by itself takes over the resource place its BuildArea
									// was dropped on. The area releases the place in its EndPlay; the building holds it.
									if (UnitBase->BuildArea && IsValid(UnitBase->BuildArea->TargetResourcePlace)
										&& SpawnedBuilding->ExtractsByItself())
									{
										SpawnedBuilding->SetExtractionResourcePlace(UnitBase->BuildArea->TargetResourcePlace);
									}
								}
   									
								if (bHasSavedStats && NewUnit && SpawnedBuilding)
								{
									SpawnedBuilding->ApplySpawnHealthFraction(SavedHealth, SavedShield);
								}

								if (NewUnit && ControllerBase)
								{
									NewUnit->IsMyTeam = true;
									UnitBase->FinishedBuild();
								}
		
			
								if(NewUnit)
								{
						
									if (SpawnedBuilding && UnitBase->BuildArea && UnitBase->BuildArea->NextWaypoint)
										// SetWaypoint (not a raw assign) so the finished building registers in
										// the waypoint's AssignedUnits set — keeps the waypoint's lifetime
										// correct after the construction site that carried it is destroyed.
										SpawnedBuilding->SetWaypoint(UnitBase->BuildArea->NextWaypoint);

									// Only now, once the handoff above had its chance: an AI building that
									// still has no rally point gets one in front of itself.
									EnsureAiRallyPoint(SpawnedBuilding);

									if (SpawnedBuilding && UnitBase->BuildArea && !UnitBase->BuildArea->DestroyAfterBuild)
										UnitBase->BuildArea->Building = SpawnedBuilding;

									if (NewUnit->HasAuthority() && !NewUnit->NavObstacleProxy) NewUnit->Multicast_RegisterBuildingAsObstacle();

									if (NewUnit->bUseSkeletalMovement)
									{
										NewUnit->InitializeUnitMode();
									}

									if (UnitBase->BuildArea->IsExtensionArea && SpawnedBuilding)
									{
										if (UnitBase->BuildArea->KillOrigin && SpawnedBuilding->Origin)
										{
											SpawnedBuilding->Origin->Destroy(false, true);
										}
									}
								}
   								
   								if(UnitBase->BuildArea && SpawnedBuilding)
   								{
   									SpawnedBuilding->CanBeSelected = UnitBase->BuildArea->ResultCanBeSelected;
   								}
   								
   								if(UnitBase->BuildArea && UnitBase->BuildArea->DestroyAfterBuild && NewUnit)
   								{
									   UnitBase->BuildArea->RemoveAreaFromGroup();
									   // Nicht sofort zerstoeren (02.10.2026): auf dem Client kam die Zerstoerung
									   // sofort an, das neue Gebaeude braucht aber noch Replikation, Mass-Init und
									   // ISM - dazwischen stand nichts. Jede Maschine blendet die Flaeche aus, sobald
									   // FinishedBuilding dort sichtbar gezeichnet ist (AWorkArea::Tick); die
									   // Lebensdauer ist nur die Sicherheitsfrist fuer die Zerstoerung.
									   UnitBase->BuildArea->FinishedBuilding = NewUnit;
									   if (UnitBase->BuildArea->DestroyAfterBuildDelay > 0.f)
									   {
										   UnitBase->BuildArea->SetLifeSpan(UnitBase->BuildArea->DestroyAfterBuildDelay);
									   }
									   else
									   {
										   UnitBase->BuildArea->Destroy(false, true);
									   }
									   UnitBase->BuildArea = nullptr;
								}
							}
    					}
    					// Another worker already finished this building (09.12.2026: several EchoNodes flipped between
    					// Build and GoToBase for the area's remaining life time): detach, so GoToBase does not send this
    					// worker back to the still living area.
    					if (UnitBase && IsValid(UnitBase->BuildArea) && UnitBase->BuildArea->bFinalBuildingSpawned)
    					{
    						if (AWorkingUnitBase* AsWorker = Cast<AWorkingUnitBase>(UnitBase))
    						{
    							UnitBase->BuildArea->RemoveWorkerFromArray(AsWorker);
    						}
    						UnitBase->BuildArea = nullptr;
    					}
    					// StateFragment->PlaceholderSignal
    					SwitchState(UnitSignals::GoToBase, Entity, EntityManager);
    				}
    			}
    		}
    	}); 
}

AUnitBase* UUnitStateProcessor::SpawnSingleUnit(
    FUnitSpawnParameter SpawnParameter,
    FVector Location,
    AUnitBase* UnitToChase,
    int TeamId,
    AWaypoint* Waypoint,
	bool bDoGroundTrace,
	AWorkArea* BuildArea)
{
    // 1) Transformation with preliminary spawn location and desired rotation
    FTransform EnemyTransform;
    EnemyTransform.SetLocation(Location); // Preliminary
    EnemyTransform.SetRotation(FQuat(SpawnParameter.ServerMeshRotation));

    // 2) Deferrten Actor-Spawn starten
    AUnitBase* UnitBase = Cast<AUnitBase>(
        UGameplayStatics::BeginDeferredActorSpawnFromClass(
            this,
            SpawnParameter.UnitBaseClass,
            EnemyTransform,
            ESpawnActorCollisionHandlingMethod::AlwaysSpawn
        )
    );

   	if (!UnitBase)
   	{
   		return nullptr;
   	}

   	UnitBase->SetCharacterVisibility(false);
	
   	if (TeamId)
	{
		UnitBase->TeamId = TeamId;
	}

    // --------------------------------------------
    // 4) Hier folgt nun der Part mit dem LineTrace
    // --------------------------------------------

	FVector FinalLocation = Location;

	if (bDoGroundTrace)
	{
		// Wir versuchen, das Mesh zu holen (falls vorhanden),
		// um dessen Bounds und Höhe zu bestimmen
		FBoxSphereBounds MeshBounds = FBoxSphereBounds(FVector::ZeroVector, FVector::ZeroVector, 0.0f);
		bool bBoundsFound = false;

		if (BuildArea && IsValid(BuildArea) && BuildArea->Mesh)
		{
			MeshBounds = BuildArea->Mesh->Bounds;
			bBoundsFound = true;
		}
		else
		{
			UPrimitiveComponent* SelectedComponent = nullptr;
			if (UnitBase->bUseSkeletalMovement)
			{
				SelectedComponent = UnitBase->GetMesh();
			}
			else
			{
				SelectedComponent = UnitBase->ISMComponent;
			}

			if (SelectedComponent)
			{
				MeshBounds = SelectedComponent->Bounds;
				bBoundsFound = true;
			}
		}
		
		if (bBoundsFound)
		{
			// Wir machen einen sehr simplen Trace von "hoch oben" nach "weit unten"
			FVector TraceStart = Location + BuildingSpawnTrace;
			FVector TraceEnd   = Location - BuildingSpawnTrace;

			FHitResult HitResult;
			FCollisionQueryParams TraceParams(FName(TEXT("UnitSpawnTrace")), true, UnitBase);
			TraceParams.bTraceComplex = true;
			TraceParams.AddIgnoredActor(UnitBase);
    	
			if (ControllerBase)
				TraceParams.AddIgnoredActor(ControllerBase->GetPawn());

			// Use an object-type trace that only considers WorldStatic geometry (e.g., terrain, static meshes)
			// to avoid hitting Pawns or other dynamic actors which can make buildings spawn mid-air.
			FCollisionObjectQueryParams ObjectParams;
			ObjectParams.AddObjectTypesToQuery(ECC_WorldStatic);
			bool bHit = GetWorld()->LineTraceSingleByObjectType(
				HitResult,
				TraceStart,
				TraceEnd,
				ObjectParams,
				TraceParams
			);

			if (bHit)
			{
				if (UCapsuleComponent* Capsule = UnitBase->FindComponentByClass<UCapsuleComponent>())
				{
					FinalLocation.Z = HitResult.ImpactPoint.Z + Capsule->GetScaledCapsuleHalfHeight();
				}
				else
				{
					FinalLocation.Z = HitResult.ImpactPoint.Z + MeshBounds.BoxExtent.Z - MeshBounds.Origin.Z;
				}
			}
		}
	}
	else
	{
		// Wenn kein GroundTrace gemacht wird, ist es wahrscheinlich eine Extension in der Luft
		if (BuildArea && BuildArea->IsExtensionArea)
		{
			// Wir berechnen die FlyHeight fuer den Client (Abstand zum Boden)
			FHitResult HitResult;
			FCollisionObjectQueryParams ObjectParams;
			ObjectParams.AddObjectTypesToQuery(ECC_WorldStatic);
			FCollisionQueryParams TraceParams(FName(TEXT("UnitFlyHeightTrace")), true, UnitBase);
			TraceParams.AddIgnoredActor(UnitBase);
            
			// Trace weit nach unten
			if (GetWorld()->LineTraceSingleByObjectType(HitResult, Location, Location - FVector(0, 0, 20000), ObjectParams, TraceParams))
			{
				UnitBase->FlyHeight = Location.Z - HitResult.ImpactPoint.Z;
			}
			else
			{
				UnitBase->FlyHeight = 0.f;
			}
		}
	}

	// 5) Always add SpawnParameter.UnitOffset at the end (Requirement #4)
	FinalLocation += SpawnParameter.UnitOffset;
	EnemyTransform.SetLocation(FinalLocation);
	
    // --------------------------------------------
    // 6) Jetzt wird der Actor final in die Welt gesetzt
    // --------------------------------------------
	ABuildingBase* BuildingBase = Cast<ABuildingBase>(UnitBase);
	if (BuildArea && BuildArea->IsExtensionArea)
	{
		if (BuildingBase)
		{
			BuildingBase->Origin = Cast<ABuildingBase>(BuildArea->Origin);
			if (BuildingBase->Origin) 
			{
				BuildingBase->Origin->Extension = BuildingBase;
			}
		}
	}
	
    UGameplayStatics::FinishSpawningActor(UnitBase, EnemyTransform);
	

    if (TeamId)
    {
        UnitBase->TeamId = TeamId;
    }

    // Rows only dictate the mesh rotation when they say so; otherwise the unit's own
    // class default stands, exactly as it does for hand-placed units.
    // A building from a construction site: the site's rotation already turned the ACTOR (step 1) - the mesh
    // keeps the building's own designed rotation. Setting it here too turned it twice, and only on the server
    // (SetMeshRotationServer), while clients kept the class default: e.g. ThresherRoot (mesh -90) stood 90
    // degrees off on the server.
    if (SpawnParameter.bOverrideServerMeshRotation && !BuildArea)
    {
    	UnitBase->ServerMeshRotation = SpawnParameter.ServerMeshRotation;
    }
    UnitBase->OnRep_MeshAssetPath();
    UnitBase->OnRep_MeshMaterialPath();
	

    // Meshrotation-Server
    UnitBase->SetMeshRotationServer();

    UnitBase->UnitState = SpawnParameter.State;
    UnitBase->UnitStatePlaceholder = SpawnParameter.StatePlaceholder;

    // Attribute & GameMode-Handling
    UnitBase->InitializeAttributes();
    AResourceGameMode* GameMode = Cast<AResourceGameMode>(GetWorld()->GetAuthGameMode());
    if (!GameMode)
    {
        return nullptr;
    }

    GameMode->AddUnitIndexAndAssignToAllUnitsArray(UnitBase);
	UnitBase->ScheduleDelayedNavigationUpdate();
	UnitBase->SyncTranslation();
	UnitBase->SyncRotation();
    return UnitBase;
}

void UUnitStateProcessor::SpawnWorkResource(
    EResourceType ResourceType,
    FVector Location,
    TSubclassOf<AWorkResource>   WRClass,
    AUnitBase*                   ActorToLockOn)
{
    if (!WRClass)
    {
        UE_LOG(LogTemp, Warning, TEXT("SpawnWorkResource: no WRClass!"));
        return;
    }

    if (!ActorToLockOn)
    {
        UE_LOG(LogTemp, Warning, TEXT("SpawnWorkResource: ActorToLockOn == nullptr!"));
        return;
    }

    AWorkingUnitBase* WorkingUnit = Cast<AWorkingUnitBase>(ActorToLockOn);
    if (!WorkingUnit)
    {
        UE_LOG(LogTemp, Warning, TEXT("SpawnWorkResource: ActorToLockOn is not a WorkingUnitBase!"));
        return;
    }

    if (!WorkingUnit->ResourcePlace || !WorkingUnit->ResourcePlace->Mesh)
    {
        UE_LOG(LogTemp, Warning, TEXT("SpawnWorkResource: WorkingUnit->ResourcePlace or Mesh is null!"));
        return;
    }
	
    if (!World)
    {
        UE_LOG(LogTemp, Error, TEXT("SpawnWorkResource: GetWorld() == nullptr!"));
        return;
    }

    AWorkResource* Res = WorkingUnit->WorkResource;

    if (Res)
    {
        // Reuse existing resource
        Res->SetResourceActive(true, ResourceType, Res->Amount, Res->SocketOffset);
        Res->IsAttached = true;
    }
    else
    {
        // -- SETUP TRANSFORM --
        FTransform SpawnTransform;
        SpawnTransform.SetLocation(Location);
        SpawnTransform.SetRotation(FQuat::Identity);

        // -- DEFERRED SPAWN --
        Res = Cast<AWorkResource>(
            UGameplayStatics::BeginDeferredActorSpawnFromClass(
                World,
                WRClass,
                SpawnTransform,
                ESpawnActorCollisionHandlingMethod::AlwaysSpawn));

        if (!Res)
        {
            UE_LOG(LogTemp, Error, TEXT("SpawnWorkResource: BeginDeferredActorSpawnFromClass returned null!"));
            return;
        }

        // Initialize properties *before* finishing spawn
        Res->IsAttached   = true;
        Res->ResourceType = ResourceType;

        UGameplayStatics::FinishSpawningActor(Res, SpawnTransform);
        
        // Initial configuration from maps
        Res->SetResourceActive(true, ResourceType, Res->Amount, Res->SocketOffset);

        // -- ASSIGN the freshly spawned resource to the unit --
        WorkingUnit->WorkResource = Res;
    }

    // -- ATTACH --
    static const FName SocketName(TEXT("ResourceSocket"));
    if (WorkingUnit->bUseSkeletalMovement && WorkingUnit->GetMesh() && WorkingUnit->GetMesh()->DoesSocketExist(SocketName))
    {
        Res->AttachToComponent(
            WorkingUnit->GetMesh(),
            FAttachmentTransformRules::SnapToTargetNotIncludingScale,
            SocketName);

        // Offset if needed
        Res->SetActorRelativeLocation(Res->SocketOffset, false, nullptr, ETeleportType::TeleportPhysics);
    }
    else 
    {
        // For ISMs/VAT: No physical attachment needed. 
        // The MassResourcePlacementProcessor will use the entity's transform + offset.
    }

    // Visibility of carried resource is controlled per-client in UnitVisibilityProcessor (mesh only)
    // Res->SetActorHiddenInGame(!WorkingUnit->ComputeLocalVisibility());

    // -- UPDATE the place’s remaining amount --
    float& Remaining     = WorkingUnit->ResourcePlace->AvailableResourceAmount;
    const float MaxRemain = WorkingUnit->ResourcePlace->MaxAvailableResourceAmount;

    Remaining = FMath::Max(0.f, Remaining - Res->Amount);

    // If we’ve completely depleted it, destroy the place after we've attached the resource
    if (Remaining <= KINDA_SMALL_NUMBER)
    {
        WorkingUnit->ResourcePlace->HandleDepleted();
        WorkingUnit->ResourcePlace = nullptr;
    }
    else if (WorkingUnit->ResourcePlace->ShrinkResource)
    {
        // Otherwise, update the visual scale of the “ResourcePlace” mesh
        float Ratio    = MaxRemain > KINDA_SMALL_NUMBER ? Remaining / MaxRemain : 0.f;
        float NewScale = FMath::Lerp(0.4f, 1.0f, FMath::Clamp(Ratio, 0.f, 1.f));
        WorkingUnit->ResourcePlace->Multicast_SetScale(FVector(NewScale));
    }
}

void UUnitStateProcessor::DespawnWorkResource(AWorkResource* WorkResource)
{
	if (WorkResource != nullptr)
	{
		WorkResource->SetResourceActive(false);
	}
}



void UUnitStateProcessor::SyncCastTime(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
	// **Keep initial checks outside AsyncTask if possible and thread-safe**
	if (!EntitySubsystem)
	{
		// Log error - This check itself is generally safe
		return;
	}
    
	TArray<FMassEntityHandle> EntitiesCopy = Entities; 
    
    TWeakObjectPtr<UUnitStateProcessor> WeakThis(this);
	AsyncTask(ENamedThreads::GameThread, [this, WeakThis, SignalName, EntitiesCopy]() mutable // mutable if you modify captures (not needed here)
	{
        if (!WeakThis.IsValid() || bIsShuttingDown)
        {
            return;
        }

		if (!EntitySubsystem) 
		{
				UE_LOG(LogTemp, Warning, TEXT("Early Return 1"));
			 return;
		}

        // Check if world is tearing down
        UWorld* GTWorld = EntitySubsystem->GetWorld();
        if (!GTWorld || GTWorld->bIsTearingDown)
        {
            return;
        }
    
		FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
    
		for (const FMassEntityHandle& Entity : EntitiesCopy) // Iterate the captured copy
		{
			// Check entity validity *on the game thread*
			if (!EntityManager.IsEntityValid(Entity)) 
			{
				continue;
			}
			// 4. Call the target method. This is now safe because:
			//    - We are on the Game Thread.
			//    - We have validated Worker and Worker->ResourcePlace pointers.
			FMassActorFragment* ActorFragPtr = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
			FMassAIStateFragment* StateFrag =  EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity);

			if (ActorFragPtr)
			{
				AActor* Actor = ActorFragPtr->GetMutable(); 
				if (IsValid(Actor))
				{
					AUnitBase* UnitBase = Cast<AUnitBase>(Actor);
					if (UnitBase )
					{
						UnitBase->UnitControlTimer = StateFrag->StateTimer;

						// Extension path handled via helper when the Mass entity is the ConstructionUnit
							if (AConstructionUnit* Construction = Cast<AConstructionUnit>(UnitBase))
							{
								if (HandleExtensionCastForConstructionUnit(EntityManager, Entity, StateFrag, Construction))
								{
									continue;
								}
							}

						// Allow workers in Build state and non-worker buildings in Casting state to progress build
						if (!UnitBase->IsWorker && (!UnitBase->BuildArea || !DoesEntityHaveTag(EntityManager, Entity, FMassStateCastingTag::StaticStruct())))
						{
							continue;
						}
						
						if (!UnitBase->BuildArea || (!DoesEntityHaveTag(EntityManager, Entity, FMassStateBuildTag::StaticStruct()) && !DoesEntityHaveTag(EntityManager, Entity, FMassStateCastingTag::StaticStruct()))) continue;
						// Worker/building path handled via helper for clean code
						HandleWorkerOrBuildingCastProgress(EntityManager, Entity, StateFrag, UnitBase);
						
					}
				}
			}
		}
	}); 
}


 void UUnitStateProcessor::EndCast(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
	// **Keep initial checks outside AsyncTask if possible and thread-safe**
	if (!EntitySubsystem)
	{
		// Log error - This check itself is generally safe
		return;
	}
    
	TArray<FMassEntityHandle> EntitiesCopy = Entities; 
    
    TWeakObjectPtr<UUnitStateProcessor> WeakThis(this);
	AsyncTask(ENamedThreads::GameThread, [this, WeakThis, SignalName, EntitiesCopy]() mutable // mutable if you modify captures (not needed here)
	{
        if (!WeakThis.IsValid() || bIsShuttingDown)
        {
            return;
        }

		if (!EntitySubsystem) 
		{
			 return;
		}

        // Check if world is tearing down
        UWorld* GTWorld = EntitySubsystem->GetWorld();
        if (!GTWorld || GTWorld->bIsTearingDown)
        {
            return;
        }
    
		FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
    
		for (FMassEntityHandle& Entity : EntitiesCopy) // Iterate the captured copy
		{
			// Check entity validity *on the game thread*
			if (!EntityManager.IsEntityValid(Entity)) 
			{
				continue;
			}
			// 4. Call the target method. This is now safe because:
			//    - We are on the Game Thread.
			//    - We have validated Worker and Worker->ResourcePlace pointers.
			FMassActorFragment* ActorFragPtr = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
			FMassAIStateFragment* StateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity);
			if (ActorFragPtr)
			{
				AActor* Actor = ActorFragPtr->GetMutable(); 
				if (IsValid(Actor))
				{
					AUnitBase* UnitBase = Cast<AUnitBase>(Actor);
					if (UnitBase )
					{
									// Der EINZIGE regulaere Weg, auf dem ein Cast fertig wird. Fehlt die Zeile,
									// hat der Cast seine CastTime nie erreicht.

									if (UnitBase->ActivatedAbilityInstance)
									{
										UnitBase->ActivatedAbilityInstance->HandleCastComplete();
									}
									StateFrag->StateTimer = 0.f;
									UnitBase->UnitControlTimer = 0.f;

									if (UnitBase->BuildArea)
									{
										UnitBase->BuildArea->Workers.Empty();
									}

									// Stop ConstructionUnit pulsation when casting ends
									if (UnitBase->BuildArea && UnitBase->BuildArea->ConstructionUnit)
									{
										if (AConstructionUnit* CU_Stop = Cast<AConstructionUnit>(UnitBase->BuildArea->ConstructionUnit))
										{
											CU_Stop->MulticastPulsateScale(CU_Stop->PulsateMinMultiplier, CU_Stop->PulsateMaxMultiplier, CU_Stop->PulsateTimeMinToMax, false);
										}
									}

									// If this was a non-worker building casting to build an extension, trigger final spawn now
									if (!UnitBase->IsWorker && UnitBase->BuildArea && DoesEntityHaveTag(EntityManager, Entity, FMassStateCastingTag::StaticStruct()))
									{
										if (SignalSubsystem)
										{
											SignalSubsystem->SignalEntity(UnitSignals::SpawnBuildingRequest, Entity);
										}
									}

									SwitchState(StateFrag->PlaceholderSignal, Entity, EntityManager);
					}
				}
			}
		}
	}); 
}


 void UUnitStateProcessor::SetToUnitStatePlaceholder(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
	// **Keep initial checks outside AsyncTask if possible and thread-safe**
	if (!EntitySubsystem)
	{
		// Log error - This check itself is generally safe
		return;
	}
    
	TArray<FMassEntityHandle> EntitiesCopy = Entities; 
    
    TWeakObjectPtr<UUnitStateProcessor> WeakThis(this);
	AsyncTask(ENamedThreads::GameThread, [this, WeakThis, SignalName, EntitiesCopy]() mutable // mutable if you modify captures (not needed here)
	{
        if (!WeakThis.IsValid() || bIsShuttingDown)
        {
            return;
        }

		if (!EntitySubsystem) 
		{
			 return;
		}

        // Check if world is tearing down
        UWorld* GTWorld = EntitySubsystem->GetWorld();
        if (!GTWorld || GTWorld->bIsTearingDown)
        {
            return;
        }
    
		FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
    
		for (FMassEntityHandle& Entity : EntitiesCopy) // Iterate the captured copy
		{
			// Check entity validity *on the game thread*
			if (!EntityManager.IsEntityValid(Entity)) 
			{
				continue;
			}
			// 4. Call the target method. This is now safe because:
			//    - We are on the Game Thread.
			//    - We have validated Worker and Worker->ResourcePlace pointers.
			FMassActorFragment* ActorFragPtr = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
			FMassAIStateFragment* StateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity);
			if (ActorFragPtr)
			{
				AActor* Actor = ActorFragPtr->GetMutable(); 
				if (IsValid(Actor))
				{
					AUnitBase* UnitBase = Cast<AUnitBase>(Actor);
					if (UnitBase )
					{
						StateFrag->StateTimer = 0.f;
						UnitBase->UnitControlTimer = 0.f;
						
						SwitchState(StateFrag->PlaceholderSignal, Entity, EntityManager);
					}
				}
			}
		}
	});
}

void UUnitStateProcessor::HandleUnitSpawnedSignal(
	FName SignalName,
	TArray<FMassEntityHandle>& Entities)
{
	const float Now = World->GetTimeSeconds();
	
	if (!EntitySubsystem)
	{ 
		return; 
	}

	if (!ResourceGameMode)
		ResourceGameMode = Cast<AResourceGameMode>(GetWorld()->GetAuthGameMode());
	
	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();


	//TArray<FMassEntityHandle> Worker;
	for (FMassEntityHandle& E : Entities)
	{
		// Grab the *target* fragment on that entity and stamp it
		FMassAIStateFragment* StateFragment = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(E);
		FTransformFragment* TransformFragPtr = EntityManager.GetFragmentDataPtr<FTransformFragment>(E);
		if (StateFragment)
		{
			
			FMassActorFragment* ActorFragPtr = EntityManager.GetFragmentDataPtr<FMassActorFragment>(E);
	
			if (ActorFragPtr)
			{
				AActor* TargetActor = ActorFragPtr->GetMutable();
				AUnitBase* Unit = Cast<AUnitBase>(TargetActor);

				if (!Unit || !IsValid(TargetActor)) 
				{
					return;
				}


				// --- Hole benötigte Fragmente für DIESE Entity ---
				FMassAIStateFragment* StateFragPtr = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(E);
				FMassPatrolFragment* PatrolFragPtr = EntityManager.GetFragmentDataPtr<FMassPatrolFragment>(E);
				FMassMoveTargetFragment* MoveTargetPtr = EntityManager.GetFragmentDataPtr<FMassMoveTargetFragment>(E);
				const FMassCombatStatsFragment* StatsFragPtr = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(E);

				// Prüfe, ob alle nötigen Fragmente vorhanden sind
				if (!StateFragPtr || !MoveTargetPtr || !StatsFragPtr)
				{
					continue;
				}

				// Dereferenziere Pointer für einfacheren Zugriff
				FMassAIStateFragment& StateFrag = *StateFragPtr;
				FMassMoveTargetFragment& MoveTarget = *MoveTargetPtr; // Mutable Referenz
				const FMassCombatStatsFragment& StatsFrag = *StatsFragPtr;
				
				StateFrag.CanMove = Unit->CanMove;
				StateFrag.CanAttack = Unit->CanAttack;
				StateFrag.IsInitialized = Unit->IsInitialized;
				// Only seed from the actor when nothing has claimed the anchor yet - see
				// UMassActorBindingComponent, which fills it from SpawnStoredLocation.
				if (StateFrag.StoredLocation.IsNearlyZero())
				{
					StateFrag.StoredLocation = Unit->GetMassActorLocation();
				}

				if (PatrolFragPtr && Unit->UnitState == UnitData::PatrolRandom)
				{
					FMassPatrolFragment& PatrolFrag = *PatrolFragPtr; // Mutable Referenz
					if (!EntityManager.IsEntityValid(E))
					{
						continue;
					}

					UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(World);
					if (NavSys)
					{
						if (IsValid(Unit->NextWaypoint))
						{
							PatrolFrag.TargetWaypointLocation = Unit->NextWaypoint->GetActorLocation();
						}
						else
						{
							// Fallback: Wenn kein Wegpunkt da ist, nutze die gerade gesetzte StoredLocation (Spawn-Punkt)
							PatrolFrag.TargetWaypointLocation = StateFrag.StoredLocation;
						}
						SetNewRandomPatrolTarget(PatrolFrag, MoveTarget, StateFragPtr, NavSys, World, StatsFrag.RunSpeed, E);
						// Hier NICHT mehr an die Clients weiterreichen.
						//
						// Das stand frueher hier (CL 433) und war falsch: der Punkt wurde genau einmal
						// geschrieben, beim Auswuerfeln. Gemessen am 14.09.2026 laufen StoredLocation
						// und der tatsaechliche Bewegungswille des Servers aber auseinander - er stand
						// acht Sekunden bewegungslos mit DesiredSpeed=0 und einem MoveTarget.Center auf
						// einem anderen Punkt, waehrend der replizierte Wert das alte Ziel zeigte.
						//
						// Die Weitergabe sitzt jetzt in UUnitActorToFragmentSyncProcessor und liest
						// jeden Takt das ECHTE MoveTarget samt Tempo. Gewuerfelt wird weiterhin allein
						// hier, sonst liefen Server und Client auseinander.
					}
				}
				
				Unit->SwitchEntityTagByState(Unit->UnitState, Unit->UnitStatePlaceholder);

				if (Unit->IsWorker && ResourceGameMode)
				{
					FMassWorkerStatsFragment* WorkerStatsFrag = EntityManager.GetFragmentDataPtr<FMassWorkerStatsFragment>(E);
					ResourceGameMode->AssignWorkAreasToWorker(Unit);
					if (Unit->GetUnitState() == UnitData::PatrolRandom)
					{
						SwitchState(UnitSignals::PatrolRandom, E, EntityManager);
						Unit->SetUnitState(UnitData::PatrolRandom);
					}
					else if (Unit->ResourcePlace)
					{
						FVector ResourcePosition = FindGroundLocationForActor(this, Unit->ResourcePlace, {Unit, Unit->ResourcePlace});
						WorkerStatsFrag->ResourcePosition = ResourcePosition;
					      StateFrag.StoredLocation = ResourcePosition;
						
					    UpdateMoveTarget(MoveTarget, StateFrag.StoredLocation, StatsFrag.RunSpeed, World);
						SwitchState(UnitSignals::GoToResourceExtraction, E, EntityManager);
						Unit->SetUnitState(UnitData::GoToResourceExtraction);
					}else if (Unit->Base)
					{
						FVector BasePosition = FindGroundLocationForActor(this, Unit->Base, {Unit, Unit->Base});
						WorkerStatsFrag->ResourcePosition = BasePosition;
					    StateFrag.StoredLocation = BasePosition;
						
					    UpdateMoveTarget(MoveTarget, StateFrag.StoredLocation, StatsFrag.RunSpeed, World);
						SwitchState(UnitSignals::GoToBase, E, EntityManager);
						Unit->SetUnitState(UnitData::GoToBase);
					}else
					{
						SwitchState(UnitSignals::Idle, E, EntityManager);
						Unit->SetUnitState(UnitData::Idle);
					}
					//Worker.Emplace(E);
				}
				
				if (TransformFragPtr)
				{
					if (Unit) 
					{
						const FVector ActorInitialLocation = Unit->GetMassActorLocation();
						FTransform MyTransform = TransformFragPtr->GetMutableTransform();
						MyTransform.SetLocation(ActorInitialLocation);
					}
				}
			}
		}
	}
	
	//HandleGetClosestBaseArea(UnitSignals::GetClosestBase,  Worker);
}


void UUnitStateProcessor::HandleProjectileImpact(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
	if (!EntitySubsystem || !World) return;

	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

	for (FMassEntityHandle TargetEntity : Entities)
	{
		if (!EntityManager.IsEntityValid(TargetEntity)) continue;

		FMassActorFragment* TargetActorFrag = EntityManager.GetFragmentDataPtr<FMassActorFragment>(TargetEntity);
		if (TargetActorFrag)
		{
			AUnitBase* TargetUnit = Cast<AUnitBase>(TargetActorFrag->GetMutable());
			if (TargetUnit)
			{
				// On client, we could trigger local effects if needed
				// But we handle this via NetMulticast or Server RPC usually
			}
		}
	}
}

void UUnitStateProcessor::HandleLoadUnit(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
	if (!EntitySubsystem) return;
	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

	for (FMassEntityHandle Entity : Entities)
	{
		if (FMassAITargetFragment* TargetFrag = EntityManager.GetFragmentDataPtr<FMassAITargetFragment>(Entity))
		{
			if (EntityManager.IsEntityValid(TargetFrag->FriendlyTargetEntity))
			{
				if (FMassActorFragment* TransporterActorFrag = EntityManager.GetFragmentDataPtr<FMassActorFragment>(TargetFrag->FriendlyTargetEntity))
				{
					if (ATransportUnit* Transporter = Cast<ATransportUnit>(TransporterActorFrag->GetMutable()))
					{
						// A landing dropship takes nobody on board while it is still in the air - the unit keeps
						// following and the transport processor signals again once it is down.
						if (Transporter->WantsToLandForLoad())
						{
							continue;
						}
						if (FMassActorFragment* UnitActorFrag = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity))
						{
							if (AUnitBase* UnitToLoad = Cast<AUnitBase>(UnitActorFrag->GetMutable()))
							{
								if (UnitToLoad->HasAuthority())
								{
									Transporter->LoadUnit(UnitToLoad);
								}
								
								// Reset friendly target and stop following since we are now loaded
								TargetFrag->FriendlyTargetEntity.Reset();
								UnitToLoad->FollowUnit = nullptr;
								
								// Remove the active transport tag from the loaded unit
								EntityManager.Defer().RemoveTag<FMassTransportProcessorActiveTag>(Entity);

								// If the transporter is now full, remove the active tag from it as well
								if (Transporter->CurrentUnitsLoaded >= Transporter->MaxTransportUnits)
								{
									EntityManager.Defer().RemoveTag<FMassTransportProcessorActiveTag>(TargetFrag->FriendlyTargetEntity);
								}
							}
							else
							{
								UE_LOG(LogTemp, Warning, TEXT("[UnitStateProcessor] Entity [%d:%d] UnitActorFrag found but cast to AUnitBase failed"), Entity.Index, Entity.SerialNumber);
							}
						}
						else
						{
							UE_LOG(LogTemp, Warning, TEXT("[UnitStateProcessor] Entity [%d:%d] FMassActorFragment NOT found for Unit"), Entity.Index, Entity.SerialNumber);
						}
					}
					else
					{
						UE_LOG(LogTemp, Warning, TEXT("[UnitStateProcessor] Entity [%d:%d] TransporterActorFrag found but cast to ATransportUnit failed"), Entity.Index, Entity.SerialNumber);
					}
				}
				else
				{
					UE_LOG(LogTemp, Warning, TEXT("[UnitStateProcessor] Entity [%d:%d] FMassActorFragment NOT found for FriendlyTargetEntity [%d:%d]"), 
						Entity.Index, Entity.SerialNumber, TargetFrag->FriendlyTargetEntity.Index, TargetFrag->FriendlyTargetEntity.SerialNumber);
				}
			}
			else
			{
				UE_LOG(LogTemp, Warning, TEXT("[UnitStateProcessor] Entity [%d:%d] FriendlyTargetEntity [%d:%d] is NOT valid"), 
					Entity.Index, Entity.SerialNumber, TargetFrag->FriendlyTargetEntity.Index, TargetFrag->FriendlyTargetEntity.SerialNumber);
			}
		}
		else
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnitStateProcessor] Entity [%d:%d] FMassAITargetFragment NOT found"), Entity.Index, Entity.SerialNumber);
		}
	}
}

void UUnitStateProcessor::UpdateWorkerMovement(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
	// Helper to always send signals on the next GameThread tick to avoid re-entrancy in MassSignals
	auto SendSignalSafe = [this](const FName InSignal, const FMassEntityHandle InEntity)
	{
		TWeakObjectPtr<UMassSignalSubsystem> WeakSignal = SignalSubsystem;
		AsyncTask(ENamedThreads::GameThread, [WeakSignal, InSignal, InEntity]()
		{
			if (UMassSignalSubsystem* Strong = WeakSignal.Get())
			{
				Strong->SignalEntity(InSignal, InEntity);
			}
		});
	};

	// **Keep initial checks outside AsyncTask if possible and thread-safe**
	if (!EntitySubsystem)
	{
		// Log error - This check itself is generally safe
		return;
	}
    
	TArray<FMassEntityHandle> EntitiesCopy = Entities; 
    
	//AsyncTask(ENamedThreads::GameThread, [this, SignalName, EntitiesCopy]() mutable // mutable if you modify captures (not needed here)
	//{
		if (!EntitySubsystem) 
		{
			 return;
		}
    
		FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
    
		for (FMassEntityHandle& Entity : EntitiesCopy) // Iterate the captured copy
		{
			// Check entity validity *on the game thread*
			if (!EntityManager.IsEntityValid(Entity)) 
			{
				continue;
			}
			
			
			SynchronizeStatsFromActorToFragment(Entity);
			// 4. Call the target method. This is now safe because:
			//    - We are on the Game Thread.
			//    - We have validated Worker and Worker->ResourcePlace pointers.
			FMassActorFragment* ActorFragPtr = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
			if (ActorFragPtr)
			{
				AActor* Actor = ActorFragPtr->GetMutable(); 
				if (IsValid(Actor))
				{
					AUnitBase* UnitBase = Cast<AUnitBase>(Actor);
					if (UnitBase && UnitBase->IsWorker)
					{
						FMassWorkerStatsFragment* WorkerStatsFrag = EntityManager.GetFragmentDataPtr<FMassWorkerStatsFragment>(Entity);
						FMassMoveTargetFragment* MoveTargetPtr = EntityManager.GetFragmentDataPtr<FMassMoveTargetFragment>(Entity);
						FMassAIStateFragment* StateFragPtr = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity);
						const FMassCombatStatsFragment* StatsFragPtr = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(Entity);

						if (!WorkerStatsFrag || !MoveTargetPtr || !StatsFragPtr || !StateFragPtr) return;
						
						FMassMoveTargetFragment& MoveTarget = *MoveTargetPtr;
						FMassAIStateFragment& StateFrag = *StateFragPtr;
						const FMassCombatStatsFragment& StatsFrag = *StatsFragPtr;
				
						if (UnitBase->UnitState == UnitData::GoToResourceExtraction)
						{
							StateFrag.StoredLocation = WorkerStatsFrag->ResourcePosition;
							UpdateMoveTarget(MoveTarget, StateFrag.StoredLocation, StatsFrag.RunSpeed, World);
						}
						else if (UnitBase->UnitState == UnitData::GoToBase)
						{
							TArray<FMassEntityHandle> CapturedEntitys;
							CapturedEntitys.Emplace(Entity);
							HandleGetClosestBaseArea(UnitSignals::GetClosestBase, CapturedEntitys);
							
							if (UnitBase->WorkResource)
							{
								StateFrag.StoredLocation = WorkerStatsFrag->BasePosition;
								UpdateMoveTarget(MoveTarget, StateFrag.StoredLocation, StatsFrag.RunSpeed, World);
							}
						}
						else if (UnitBase->UnitState == UnitData::GoToBuild)
						{
							StateFrag.StoredLocation = WorkerStatsFrag->BuildAreaPosition;
							UpdateMoveTarget(MoveTarget, StateFrag.StoredLocation, StatsFrag.RunSpeed, World);
						}
					}
				}
			}
		}
	//});
}


void UUnitStateProcessor::UpdateUnitArrayMovement(FMassEntityHandle& Entity, AUnitBase* UnitBase)
{
	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

	if (!EntityManager.IsEntityValid(Entity) || !UnitBase)
	{
		return;
	}

	// Early exit if the unit is not in an idle or running state, preventing waypoint updates during combat or other actions.
	if (!DoesEntityHaveTag(EntityManager, Entity, FMassStateIdleTag::StaticStruct()) &&
		!DoesEntityHaveTag(EntityManager, Entity, FMassStateRunTag::StaticStruct()))
	{
		return;
	}

	// Read queued path from fragment
	FMassUnitPathFragment* PathFrag = EntityManager.GetFragmentDataPtr<FMassUnitPathFragment>(Entity);
	if (!PathFrag)
	{
		return; // no queued waypoints fragment present
	}

	const int32 NumWPs = PathFrag->Waypoints.Num();
	if (NumWPs <= 0 || PathFrag->CurrentIndex >= NumWPs)
	{
		return; // nothing queued
	}

	// Get the required fragments from the entity
	const FTransformFragment* TransformFrag = EntityManager.GetFragmentDataPtr<FTransformFragment>(Entity);
	FMassMoveTargetFragment* MoveTargetFrag = EntityManager.GetFragmentDataPtr<FMassMoveTargetFragment>(Entity);
	const FMassCombatStatsFragment* StatsFrag = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(Entity);
	FMassAIStateFragment* StateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity);
	const FMassAgentCharacteristicsFragment* CharFrag = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(Entity);
	const FAgentRadiusFragment* RadiusFrag = EntityManager.GetFragmentDataPtr<FAgentRadiusFragment>(Entity);

	if (!TransformFrag || !MoveTargetFrag || !StatsFrag || !StateFrag)
	{
		return;
	}

	const bool bFlying = CharFrag && CharFrag->bIsFlying;
	const float AgentR = RadiusFrag ? RadiusFrag->Radius : 0.f;

	// Unified acceptance (consistent with SlackRadius and reach check)
	const float Acceptance = FMath::Max3(UnitBase->MovementAcceptanceRadius, AgentR + 20.f, 10.f);

	FVector TargetWP = PathFrag->Waypoints[PathFrag->CurrentIndex];
	if (bFlying)
	{
		// Normalize target Z for flying units to cruise height
		const float GroundZ = CharFrag ? CharFrag->LastGroundLocation : TargetWP.Z;
		TargetWP.Z = GroundZ + (CharFrag ? CharFrag->FlyHeight : 0.f);
	}

	// Detect tag enforcement based on path flags while waypoints remain
	if (PathFrag->bIgnoreEnemiesDuringPath)
	{
		EntityManager.Defer().RemoveTag<FMassStateDetectTag>(Entity);
	}
	else if (PathFrag->bAttackMoveDuringPath)
	{
		EntityManager.Defer().AddTag<FMassStateDetectTag>(Entity);
	}

	const FVector CurrentLocation = TransformFrag->GetTransform().GetLocation();
	float DistLeft = FVector::Dist2D(CurrentLocation, TargetWP);

	// Arrival FIRST, before the kickoff below. The run state does not only stop exactly inside the acceptance
	// radius: near the goal it also goes Idle when the unit no longer closes in (crowd settle / velocity near
	// zero - always the case in a formation, where the units push each other). The unit then stood just
	// outside Acceptance, the kickoff sent it back to Run, Run stopped it again at once - an endless
	// Run/Idle loop at the first waypoint, the path never advanced. A unit the run state stopped on THIS
	// waypoint (StoredLocation) close to it has arrived.
	const bool bStoppedOnThisWaypoint = DoesEntityHaveTag(EntityManager, Entity, FMassStateIdleTag::StaticStruct())
		&& FVector::DistSquared2D(StateFrag->StoredLocation, TargetWP) <= FMath::Square(1.f);
	const float SettleRadius = FMath::Max(Acceptance * 3.f, 300.f);
	const bool bReached = DistLeft <= Acceptance || (bStoppedOnThisWaypoint && DistLeft <= SettleRadius);

	// Kickoff or retarget guard: only (re)assign if not already pursuing this WP
	const bool bCenterMatches = FVector::DistSquared2D(MoveTargetFrag->Center, TargetWP) <= 1.0f; 
	if (!bReached && (MoveTargetFrag->GetCurrentAction() != EMassMovementAction::Move || !bCenterMatches))
	{
		if (Debug) UE_LOG(LogTemp, Warning, TEXT("[UnitStateProcessor][Path] Kickoff/Retarget to WP[%d/%d]=%s Speed=%.1f"), PathFrag->CurrentIndex, NumWPs, *TargetWP.ToString(), StatsFrag->RunSpeed);
		StateFrag->StoredLocation = TargetWP;
		UpdateMoveTarget(*MoveTargetFrag, TargetWP, StatsFrag->RunSpeed, GetWorld());
		MoveTargetFrag->SlackRadius = Acceptance;
		SwitchState(UnitSignals::Run, Entity, EntityManager);
		return; // evaluate progress on next tick
	}

	if (bReached)
	{
		if (Debug) UE_LOG(LogTemp, Warning, TEXT("[UnitStateProcessor][Path] Reached WP[%d/%d] Dist=%.1f Acc=%.1f"), PathFrag->CurrentIndex, NumWPs, DistLeft, Acceptance);
		
		PathFrag->CurrentIndex++;
		PathFrag->StuckTimer = 0.f; // Reset timer when waypoint reached

		if (PathFrag->CurrentIndex < PathFrag->Waypoints.Num())
		{
			FVector NextWP = PathFrag->Waypoints[PathFrag->CurrentIndex];
			if (bFlying)
			{
				const float GroundZ = CharFrag ? CharFrag->LastGroundLocation : NextWP.Z;
				NextWP.Z = GroundZ + (CharFrag ? CharFrag->FlyHeight : 0.f);
			}
			StateFrag->StoredLocation = NextWP;
			UpdateMoveTarget(*MoveTargetFrag, NextWP, StatsFrag->RunSpeed, GetWorld());
			MoveTargetFrag->SlackRadius = Acceptance;
			SwitchState(UnitSignals::Run, Entity, EntityManager);
		}
		else
		{
			if (Debug) UE_LOG(LogTemp, Warning, TEXT("[UnitStateProcessor][Path] Finished path."));
			StopMovement(*MoveTargetFrag, GetWorld());
			SwitchState(UnitSignals::Idle, Entity, EntityManager);
			
			// Clear path flags when done
			PathFrag->bIgnoreEnemiesDuringPath = false;
			PathFrag->bAttackMoveDuringPath = false;
			PathFrag->bAttackToggled = false;
		}
	}
	else
	{
		// Fallback for stuck units: if we are moving but haven't progressed for a while
		const float MoveDistSq = FVector::DistSquared(CurrentLocation, PathFrag->LastLocation);
		
		// If moving very slowly or stuck
		if (MoveDistSq < FMath::Square(1.0f)) // Moved less than 1cm
		{
			PathFrag->StuckTimer += GetWorld()->GetDeltaSeconds();
		}
		else
		{
			PathFrag->StuckTimer = 0.f;
		}
		PathFrag->LastLocation = CurrentLocation;

		// Belegzeile fuer die Haenger-Messung: genau EINMAL je Steckenbleiben, naemlich in dem
		// Takt, in dem die Schwelle ueberschritten wird. So zaehlt jede Zeile ein Ereignis und
		// nicht die Dauer - eine lang feststeckende Einheit wuerde sonst hundert Zeilen
		// schreiben und die Statistik nach oben ziehen.
		if (PathFrag->StuckTimer > 2.0f && (PathFrag->StuckTimer - GetWorld()->GetDeltaSeconds()) <= 2.0f)
		{
			UE_LOG(LogTemp, Warning, TEXT("[Haenger] Einheit kommt seit %.1f s nicht voran bei %s"),
				PathFrag->StuckTimer, *CurrentLocation.ToCompactString());
		}

		if (PathFrag->StuckTimer > 2.0f)
		{
			if (Debug) UE_LOG(LogTemp, Warning, TEXT("[UnitStateProcessor][Path] Unit stuck for %.1fs. Attempting fallback/nudge."), PathFrag->StuckTimer);
			
			UNavigationSystemV1* NavSys = FNavigationSystem::GetCurrent<UNavigationSystemV1>(GetWorld());
			if (NavSys && !bFlying) // Only project ground units
			{
				FNavLocation ProjectedLocation;
				// Try a larger radius for projection if stuck
				if (NavSys->ProjectPointToNavigation(TargetWP, ProjectedLocation, FVector(500.f, 500.f, 500.f)))
				{
					TargetWP = ProjectedLocation.Location;
					// Save the projected location back to the fragment so it persists
					PathFrag->Waypoints[PathFrag->CurrentIndex] = TargetWP;
					
					if (Debug) UE_LOG(LogTemp, Warning, TEXT("[UnitStateProcessor][Path] TargetWP projected to NavMesh: %s"), *TargetWP.ToString());
				}
			}

			// FORCE a new action to kickstart movement, even if center matches
			MoveTargetFrag->CreateNewAction(EMassMovementAction::Move, *GetWorld());
			StateFrag->StoredLocation = TargetWP;
			UpdateMoveTarget(*MoveTargetFrag, TargetWP, StatsFrag->RunSpeed, GetWorld());
			MoveTargetFrag->SlackRadius = Acceptance;
			SwitchState(UnitSignals::Run, Entity, EntityManager);
			
			PathFrag->StuckTimer = 0.f; // Reset timer after nudge
		}

		if (Debug)
		{
			// Periodic verbose log
			UE_LOG(LogTemp, VeryVerbose, TEXT("[UnitStateProcessor][Path] %s idx=%d/%d DistLeft=%.1f Acc=%.1f Action=%d Stuck=%.1f"), 
				*UnitBase->GetName(), PathFrag->CurrentIndex, NumWPs, DistLeft, Acceptance, (int)MoveTargetFrag->GetCurrentAction(), PathFrag->StuckTimer);
		}
	}
}


void UUnitStateProcessor::UpdateUnitMovement(FMassEntityHandle& Entity, AUnitBase* UnitBase)
{
	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

	// Helper to route Mass signals to the Game Thread to avoid MTAccessDetector re-entrancy
	auto SendSignalSafe = [this](const FName InSignal, const FMassEntityHandle InEntity)
	{
		TWeakObjectPtr<UMassSignalSubsystem> WeakSignal = SignalSubsystem;
		AsyncTask(ENamedThreads::GameThread, [WeakSignal, InSignal, InEntity]()
		{
			if (UMassSignalSubsystem* Strong = WeakSignal.Get())
			{
				Strong->SignalEntity(InSignal, InEntity);
			}
		});
	};

	if (!EntityManager.IsEntityValid(Entity) || !UnitBase)
	{
		if (World && UnitBase)
		{
			if (World->IsNetMode(NM_Client))
			{
			//UE_LOG(LogTemp, Warning, TEXT("[RTS.Replication] UpdateUnitMovement: Invalid Mass entity or UnitBase for %s on client. Destroying local actor to clean up zombie."), *UnitBase->GetName());
			TWeakObjectPtr<AUnitBase> WeakUnit(UnitBase);
			AsyncTask(ENamedThreads::GameThread, [WeakUnit]()
			{
				if (AUnitBase* Strong = WeakUnit.Get())
				{
					Strong->Destroy();
				}
			});
			}
		}
		return;
	}
	
	if (UnitBase->IsWorker)
	{
		FMassWorkerStatsFragment* WorkerStatsFrag = EntityManager.GetFragmentDataPtr<FMassWorkerStatsFragment>(Entity);
		FMassMoveTargetFragment* MoveTargetPtr = EntityManager.GetFragmentDataPtr<FMassMoveTargetFragment>(Entity);
		FMassAIStateFragment* StateFraggPtr = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity);
		const FMassCombatStatsFragment* StatsFragPtr = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(Entity);

		if (!WorkerStatsFrag || !MoveTargetPtr || !StatsFragPtr) return;

		SynchronizeStatsFromActorToFragment(Entity);
		
		FMassMoveTargetFragment& MoveTarget = *MoveTargetPtr;
		const FMassCombatStatsFragment& StatsFrag = *StatsFragPtr;
				
		if (UnitBase->UnitState == UnitData::GoToResourceExtraction) // DoesEntityHaveTag(EntityManager,Entity, FMassStateGoToResourceExtractionTag::StaticStruct()) - UnitBase->UnitState == UnitData::GoToResourceExtraction
		{
			StateFraggPtr->StoredLocation = WorkerStatsFrag->ResourcePosition;
			UpdateMoveTarget(MoveTarget, WorkerStatsFrag->ResourcePosition, StatsFrag.RunSpeed, World);
			// Denselben Wert merken, gegen den der GoToResourceExtractionStateProcessor prueft.
			// Ohne das haelt er den frisch gesetzten Befehl faelschlich fuer veraltet und setzt
			// ihn sofort noch einmal - ein ueberfluessiges CreateNewAction gleich beim Start.
			StateFraggPtr->LastCommandedResourcePosition = WorkerStatsFrag->ResourcePosition;
		}
		else if (UnitBase->UnitState == UnitData::GoToBase)
		{
			StateFraggPtr->StoredLocation = WorkerStatsFrag->BasePosition;
			UpdateMoveTarget(MoveTarget, WorkerStatsFrag->BasePosition, StatsFrag.RunSpeed, World);
		}
		else if (UnitBase->UnitState == UnitData::GoToBuild)
		{
			StateFraggPtr->StoredLocation = WorkerStatsFrag->BuildAreaPosition;
			UpdateMoveTarget(MoveTarget, WorkerStatsFrag->BuildAreaPosition, StatsFrag.RunSpeed, World);
		}
		else if (UnitBase->UnitState == UnitData::GoToRepair)
		{
			// Move towards the friendly repair target if available; otherwise use last known friendly location
			if (const FMassAITargetFragment* TargetFrag = EntityManager.GetFragmentDataPtr<FMassAITargetFragment>(Entity))
			{
				FVector Goal = TargetFrag->LastKnownFriendlyLocation;
				if (EntityManager.IsEntityValid(TargetFrag->FriendlyTargetEntity))
				{
					if (const FTransformFragment* FriendlyXform = EntityManager.GetFragmentDataPtr<FTransformFragment>(TargetFrag->FriendlyTargetEntity))
					{
						Goal = FriendlyXform->GetTransform().GetLocation();
					}
					
					if (const FMassAgentCharacteristicsFragment* TargetCharFrag = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(TargetFrag->FriendlyTargetEntity))
					{
						Goal.Z = TargetCharFrag->LastGroundLocation;
					}
				}
				StateFraggPtr->StoredLocation = Goal;
				UpdateMoveTarget(MoveTarget, Goal, StatsFrag.RunSpeed, World);
			}
		}
		/*else if (UnitBase->UnitState == UnitData::Idle)
		{
			StopMovement(MoveTarget, World);
		}*/
	}
}


void UUnitStateProcessor::SyncRepairTime(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
	if (!EntitySubsystem)
	{
		return;
	}

	TArray<FMassEntityHandle> EntitiesCopy = Entities;
	AsyncTask(ENamedThreads::GameThread, [this, EntitiesCopy]() mutable
	{
		if (!EntitySubsystem) { return; }
		FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

		for (const FMassEntityHandle& Entity : EntitiesCopy)
		{
			if (!EntityManager.IsEntityValid(Entity)) { continue; }
			FMassActorFragment* ActorFragPtr = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
			FMassAIStateFragment* StateFrag = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(Entity);
			if (!ActorFragPtr || !StateFrag) { continue; }

			AUnitBase* UnitBase = Cast<AUnitBase>(ActorFragPtr->GetMutable());
			if (!UnitBase) { continue; }

			// Only workers can repair
			if (!UnitBase->IsWorker) { continue; }

			// Require a valid repair target and not building
			if (UnitBase->BuildArea || !UnitBase->FollowUnit || !UnitBase->CanRepair || !UnitBase->FollowUnit->CanBeRepaired)
			{
				continue;
			}

			AUnitBase* Target = UnitBase->FollowUnit;
			
			FVector Dir = (Target->GetMassActorLocation() - UnitBase->GetMassActorLocation());
			Dir.Z = 0.f;
			float MyRadius = UnitBase->GetCollisionRadiusInDirection(Dir);
			float TargetRadius = Target->GetCollisionRadiusInDirection(-Dir);

			const AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(UnitBase);
			const float RepairReach = MyRadius + TargetRadius + (Worker ? Worker->RepairDistance : 50.f);
			const float Dist2D = FVector::Dist2D(UnitBase->GetMassActorLocation(), Target->GetMassActorLocation());

			// If out of range while repairing, go back to GoToRepair to re-approach (with hysteresis). Not while the worker
			// stands on its repair slot - see URepairStateProcessor (slots may lie beyond the plain reach).
			const float ExitBuffer = 40.f;
			const FMassWorkerStatsFragment* SlotStats = EntityManager.GetFragmentDataPtr<FMassWorkerStatsFragment>(Entity);
			const FMassAITargetFragment* SlotTarget = EntityManager.GetFragmentDataPtr<FMassAITargetFragment>(Entity);
			const bool bOnSlot = SlotStats && SlotTarget && SlotStats->RepairSlotTarget == SlotTarget->FriendlyTargetEntity
				&& FVector::Dist2D(UnitBase->GetMassActorLocation(), SlotStats->RepairSlot) <= 100.f;
			if (Dist2D > (RepairReach + ExitBuffer) && !bOnSlot)
			{
				FMassEntityHandle MutableEntity = Entity;
				SwitchState(UnitSignals::GoToRepair, MutableEntity, EntityManager);
				continue;
			}

			// Compute CastTime and progress from target health
			const float RepairRate = FMath::Max((Worker ? Worker->RepairHealth : 10.f), 0.001f);
			if (Target->Attributes)
			{
				const float MaxHP = Target->Attributes->GetMaxHealth();
				if (MaxHP > 0.f)
				{
					UnitBase->CastTime = MaxHP / RepairRate;
					if (FMassCombatStatsFragment* StatsFrag = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(Entity))
					{
						StatsFrag->CastTime = UnitBase->CastTime;
					}
				}
				const float CurrHPNow = Target->Attributes->GetHealth();
				const float Elapsed = CurrHPNow / RepairRate;
				UnitBase->UnitControlTimer = Elapsed;
				StateFrag->StateTimer = Elapsed;
			}

			// Apply heal once per second
			static TMap<AUnitBase*, float> LastRepairTick;
			const float Now = World ? World->GetTimeSeconds() : 0.f;
			float& LastTick = LastRepairTick.FindOrAdd(UnitBase);
			if (World && (Now - LastTick) >= 1.0f)
			{
				LastTick = Now;
				if (Target->Attributes)
				{
					const float MaxHP = Target->Attributes->GetMaxHealth();
					const float CurrHP = Target->Attributes->GetHealth();
					const float HealAmt = Worker ? Worker->RepairHealth : 10.f;
					const float NewHP = FMath::Clamp(CurrHP + HealAmt, 0.f, MaxHP);
					Target->SetHealth(NewHP);
				}
			}

			// If target fully repaired: clear follow and return to Idle
			if (!Target->Attributes || Target->Attributes->GetHealth() >= Target->Attributes->GetMaxHealth())
			{
				UnitBase->FollowUnit = nullptr;
				FMassEntityHandle MutableEntity = Entity;
				SwitchState(UnitSignals::GoToBase, MutableEntity, EntityManager);
				continue;
			}
		}
	});
}


// === Extracted helper: handles casting/build progress for ConstructionUnit path ===
bool UUnitStateProcessor::HandleExtensionCastForConstructionUnit(FMassEntityManager& EntityManager, const FMassEntityHandle& Entity, FMassAIStateFragment* StateFrag, AConstructionUnit* Construction)
{
	if (!Construction || !StateFrag)
	{
		return false; // not handled
	}
	AWorkArea* WA = Construction->BuildArea ? Construction->BuildArea : Construction->WorkArea;
	float BuildTimeLimit = WA ? WA->BuildTime : Construction->CastTime;

	// For construction units, we always skip the worker path regardless
	if (!WA && BuildTimeLimit <= 0.f)
	{
		return true; // handled (skip worker path)
	}

	// Ensure visibility while construction is active
	Construction->OpenHealthWidget = true;
	Construction->bShowLevelOnly = false;

	// Keep timers in sync with WA if present
	if (WA)
	{
		if (WA->CurrentBuildTime > Construction->UnitControlTimer)
		{
			StateFrag->StateTimer = WA->CurrentBuildTime;
			Construction->UnitControlTimer = WA->CurrentBuildTime;
		}
		else
		{
			WA->CurrentBuildTime = Construction->UnitControlTimer;
		}
	}

	// Drone Behavior Stage 6 (Despawn) trigger
	if (Construction->DroneBehavior)
	{
		const float Remaining = BuildTimeLimit - Construction->UnitControlTimer;
		if (Construction->Rep_DroneStage < 5 && BuildTimeLimit > 0.f && (Construction->UnitControlTimer > BuildTimeLimit * 0.9f || Remaining < 2.0f)) // 10% before end or 2s before end
		{
			Construction->Rep_DroneStage = 5;
			Construction->ForceNetUpdate();
		}
	}
	// If CU died, hide and lock out respawn
	if (Construction->Attributes)
	{
		if (Construction->Attributes->GetHealth() <= 0.f)
		{
			Construction->SetHidden(true);
			if (WA)
			{
				WA->bConstructionUnitSpawned = true;
			}
			return true; // handled
		}
	}
	// Health/shield growth based on progress
	const float Progress = FMath::Clamp(Construction->UnitControlTimer / FMath::Max(0.001f, BuildTimeLimit), 0.f, 1.f);
	if (Construction->Attributes)
	{
		const float MaxHP = Construction->Attributes->GetMaxHealth();
		const float MaxShield = Construction->Attributes->GetMaxShield();
		// FIRST sync (LastAppliedBuildProgress <= 0): SET health/shield to the progress fraction so a CU that
		// spawned at FULL health (the target building's DefaultAttributeEffect) drops to the correct low start
		// value instead of the additive ramp seeing full health and adding nothing. AFTER that use the ADDITIVE
		// step so damage taken during construction is preserved.
		const float PreviousProgress = WA ? WA->LastAppliedBuildProgress : 0.f;

		// MESSUNG (bleibt stehen bis abbestellt) -> Saved/Bauprozess.csv
		//
		// Nutzerbefund vom 24.09.2026: im SHIPPING zeigt die ConstructionUnit immer VOLLE Health,
		// im Dev-Build nicht. Ueber das Log ist das dort nicht messbar (UE_LOG ist im Shipping
		// wegkompiliert, siehe AstraHelix.Target.cs), deshalb ueber FFileHelper.
		//
		// Die Zeile trennt drei Faelle: laeuft diese Rechnung im Shipping ueberhaupt; rechnet sie
		// mit anderen Werten; oder rechnet sie richtig und nur die ANZEIGE bleibt voll.
		// MESSUNG AUSKOMMENTIERT (24.09.2026, Nutzerwunsch) - zum Wiedereinschalten die
		// folgenden Zeilen entkommentieren. Sie schreiben nach Saved/*.csv und ueberleben
		// als einzige Messung den Shipping-Build (UE_LOG ist dort wegkompiliert).
//		RTSDateiMessung::Schreibe(TEXT("Bauprozess.csv"), FString::Printf(
//			TEXT("Extension;%s;Timer=%.2f;Limit=%.2f;Progress=%.3f;Vorher=%.3f;MaxHP=%.1f;HP_vor=%.1f"),
//			*Construction->GetName(), Construction->UnitControlTimer, BuildTimeLimit,
//			Progress, PreviousProgress, MaxHP, Construction->Attributes->GetHealth()));

		if (PreviousProgress <= 0.f)
		{
			Construction->ApplySpawnHealthFraction(FMath::Max(Progress, 0.05f), FMath::Max(Progress, 0.05f));
			Construction->UpdateWidget();
			// MESSUNG AUSKOMMENTIERT (24.09.2026, Nutzerwunsch) - zum Wiedereinschalten die
			// folgenden Zeilen entkommentieren. Sie schreiben nach Saved/*.csv und ueberleben
			// als einzige Messung den Shipping-Build (UE_LOG ist dort wegkompiliert).
//			RTSDateiMessung::Schreibe(TEXT("Bauprozess.csv"), FString::Printf(
//				TEXT("Extension_ERST;%s;gesetzt=%.1f;HP_nach=%.1f"),
//				*Construction->GetName(), MaxHP * FMath::Max(Progress, 0.05f),
//				Construction->Attributes->GetHealth()));
			if (WA) { WA->LastAppliedBuildProgress = FMath::Max(Progress, 0.05f); }
		}
		else
		{
			const float StepProgress = FMath::Max(0.f, Progress - PreviousProgress);
			if (StepProgress > 0.f || Construction->Attributes->GetHealth() > MaxHP * FMath::Max(Progress, 0.05f) + 1.f)
			{
				// Capped at the build progress - see the worker path in HandleWorkerOrBuildingCastProgress.
				const float Cap = FMath::Max(Progress, 0.05f);
				const float NewHealth = FMath::Min(FMath::Clamp(Construction->Attributes->GetHealth() + MaxHP * StepProgress, 0.f, MaxHP), MaxHP * Cap);
				const float NewShield = FMath::Min(FMath::Clamp(Construction->Attributes->GetShield() + MaxShield * StepProgress, 0.f, MaxShield), MaxShield * Cap);
				Construction->ApplySpawnHealthFraction(
					MaxHP > KINDA_SMALL_NUMBER ? NewHealth / MaxHP : -1.f,
					MaxShield > KINDA_SMALL_NUMBER ? NewShield / MaxShield : 0.f);
				Construction->UpdateWidget();
				// MESSUNG AUSKOMMENTIERT (24.09.2026, Nutzerwunsch) - zum Wiedereinschalten die
				// folgenden Zeilen entkommentieren. Sie schreiben nach Saved/*.csv und ueberleben
				// als einzige Messung den Shipping-Build (UE_LOG ist dort wegkompiliert).
//				RTSDateiMessung::Schreibe(TEXT("Bauprozess.csv"), FString::Printf(
//					TEXT("Extension_SCHRITT;%s;Schritt=%.3f;HP_nach=%.1f"),
//					*Construction->GetName(), StepProgress, Construction->Attributes->GetHealth()));
				if (WA) { WA->LastAppliedBuildProgress = Progress; }
			}
		}
	}
	return true; // handled
}

// === Extracted helper: worker/building path to progress build and manage optional construction site ===
void UUnitStateProcessor::HandleWorkerOrBuildingCastProgress(FMassEntityManager& EntityManager, const FMassEntityHandle& Entity, FMassAIStateFragment* StateFrag, AUnitBase* UnitBase)
{
	if (!UnitBase || !StateFrag) return;

	if (!UnitBase->BuildArea || (!UnitBase->BuildArea->AllowAddingWorkers && UnitBase->BuildArea->Origin != UnitBase))
	{
		if (DoesEntityHaveTag(EntityManager, Entity, FMassStateRunTag::StaticStruct()))
		{
			return;
		}
		UnitBase->SwitchEntityTag(FMassStateGoToBaseTag::StaticStruct());
		return;
	}

	//if (UnitBase->BuildArea->IsExtensionArea && UnitBase->BuildArea->Origin == UnitBase)
	//{
		// For extension areas, the Origin building does NOT progress the build itself.
		// The spawned ConstructionUnit handles the build progress via HandleExtensionCastForConstructionUnit.
		// We only need to keep the Origin's state timer at 0 so it doesn't interfere with future actions (like building workers).
		//StateFrag->StateTimer = 0.f;
		//UnitBase->UnitControlTimer = 0.f;
		//return;
	//}

	// Ensure worker is registered in the WorkArea while building
	if (AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(UnitBase))
	{
		if (Worker->BuildArea && Worker->IsWorker)
		{
			// Check capacity to prevent overcrowding
			if (Worker->BuildArea->Workers.Num() >= Worker->BuildArea->MaxWorkerCount && !Worker->BuildArea->Workers.Contains(Worker))
			{
				FMassEntityHandle MutableEntity = Entity;
				SwitchState(UnitSignals::GoToBase, MutableEntity, EntityManager);
				Worker->BuildArea = nullptr;
				return;
			}
			Worker->BuildArea->AddWorkerToArray(Worker);
		}
	}
	// If more than one worker is currently building at this area (clamped by MaxWorkerCount),
	// increase this worker's build timer additively by 0.5x per second using stored DeltaTime.
	if (UnitBase->BuildArea && !UnitBase->BuildArea->IsExtensionArea)
	{
		const int32 MaxAllowed = UnitBase->BuildArea->MaxWorkerCount > 0 ? UnitBase->BuildArea->MaxWorkerCount : UnitBase->BuildArea->Workers.Num();
		const int32 EffectiveWorkers = FMath::Min(UnitBase->BuildArea->Workers.Num(), MaxAllowed);
		if (EffectiveWorkers > 1)
		{
			StateFrag->StateTimer += 0.5f * StateFrag->DeltaTime*(EffectiveWorkers-1.f);
			UnitBase->UnitControlTimer = StateFrag->StateTimer;
		}
	}
	if (UnitBase->BuildArea->CurrentBuildTime > UnitBase->UnitControlTimer && !UnitBase->BuildArea->IsExtensionArea)
	{
		StateFrag->StateTimer = UnitBase->BuildArea->CurrentBuildTime;
		UnitBase->UnitControlTimer = UnitBase->BuildArea->CurrentBuildTime;
	}
	else if (!UnitBase->BuildArea->IsExtensionArea)
	{
		UnitBase->BuildArea->CurrentBuildTime = UnitBase->UnitControlTimer;
	}

	// Construction site handling (optional)
	if (UnitBase->BuildArea && UnitBase->BuildArea->ConstructionUnitClass && !UnitBase->BuildArea->IsExtensionArea)
	{
		const float Progress = FMath::Clamp(UnitBase->UnitControlTimer / UnitBase->BuildArea->BuildTime, 0.f, 1.f);
		// Early safeguard: if a construction unit exists but is dead, hide and prevent any respawn
		if (UnitBase->BuildArea->ConstructionUnit && UnitBase->BuildArea->ConstructionUnit->Attributes)
		{
			const float CurrHP = UnitBase->BuildArea->ConstructionUnit->Attributes->GetHealth();
			if (CurrHP <= 0.f)
			{
				UnitBase->BuildArea->ConstructionUnit->SetHidden(true);
				UnitBase->BuildArea->bConstructionUnitSpawned = true; // lock out respawn
				return;
			}
		}
		// spawn at 5-10% only once
		if (!UnitBase->BuildArea->ConstructionUnit && !UnitBase->BuildArea->bConstructionUnitSpawned && Progress >= 0.05f && Progress <= 0.10f)
		{
			const FVector BaseLoc = UnitBase->BuildArea->GetActorLocation();
			const FTransform SpawnTM(FRotator::ZeroRotator, BaseLoc);
			AUnitBase* NewConstruction = GetWorld()->SpawnActorDeferred<AUnitBase>(UnitBase->BuildArea->ConstructionUnitClass, SpawnTM, nullptr, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
			if (NewConstruction)
			{
				NewConstruction->SetCharacterVisibility(false);
				// Ground trace at the WorkArea ACTOR pivot — the same XY reference
				// SpawnSingleUnit later uses for the finished building. (The channels still
				// differ: this traces ECC_Visibility, the building trace is WorldStatic-only —
				// left as-is to not change existing grounding behavior.) AreaBox still provides
				// the footprint size for the fit scale below.
				FHitResult Hit;
				const FBox AreaBox = UnitBase->BuildArea->Mesh ? UnitBase->BuildArea->Mesh->Bounds.GetBox() : UnitBase->BuildArea->GetComponentsBoundingBox(true);
				const FVector AreaSize = AreaBox.GetSize();
				FVector Start = BaseLoc + FVector(0, 0, 10000.f);
				FVector End   = BaseLoc - FVector(0, 0, 10000.f);
				FCollisionQueryParams Params;
				Params.AddIgnoredActor(UnitBase->BuildArea);
				Params.AddIgnoredActor(NewConstruction);
				const bool bHit = GetWorld()->LineTraceSingleByChannel(Hit, Start, End, ECC_Visibility, Params);
				const float GroundZ = bHit ? Hit.Location.Z : BaseLoc.Z;

				// Assign critical properties BEFORE finishing spawn so they're valid during BeginPlay/replication
				NewConstruction->FlyHeight = BaseLoc.Z - GroundZ; 
				NewConstruction->TeamId = UnitBase->TeamId;

				// Ensure every runtime-spawned construction unit gets a unique UnitIndex on the server.
				// Without this, registry/linking can become unstable under lag.
				if (ARTSGameModeBase* GM = GetWorld() ? GetWorld()->GetAuthGameMode<ARTSGameModeBase>() : nullptr)
				{
					if (NewConstruction->UnitIndex <= 0)
					{
						GM->AddUnitIndexAndAssignToAllUnitsArrayWithIndex(NewConstruction, INDEX_NONE, FUnitSpawnParameter());
					}
					else
					{
						if (!GM->AllUnits.Contains(NewConstruction))
						{
							GM->AllUnits.Add(NewConstruction);
						}
					}
				}

				// Assign the BuildingClass DefaultAttributeEffect to the ConstructionUnit so it gets the same attributes
				if (UnitBase->BuildArea && UnitBase->BuildArea->BuildingClass)
				{
					if (ABuildingBase* BuildingCDO = UnitBase->BuildArea->BuildingClass->GetDefaultObject<ABuildingBase>())
					{
						NewConstruction->DefaultAttributeEffect = BuildingCDO->DefaultAttributeEffect;
						// The building's talent effects too: the team's attribute tree hands the site a point right
						// after spawn - with the site's own (soldier) Stamina effect its MaxHealth ended at 510
						// while the finished building had 600 (12.11.2026).
						NewConstruction->StaminaInvestmentEffect = BuildingCDO->StaminaInvestmentEffect;
						NewConstruction->AttackPowerInvestmentEffect = BuildingCDO->AttackPowerInvestmentEffect;
						NewConstruction->WillpowerInvestmentEffect = BuildingCDO->WillpowerInvestmentEffect;
						NewConstruction->HasteInvestmentEffect = BuildingCDO->HasteInvestmentEffect;
						NewConstruction->ArmorInvestmentEffect = BuildingCDO->ArmorInvestmentEffect;
						NewConstruction->MagicResistanceInvestmentEffect = BuildingCDO->MagicResistanceInvestmentEffect;
					}
				}
				// Assign pointers if it is a AConstructionUnit
				if (AConstructionUnit* CU = Cast<AConstructionUnit>(NewConstruction))
				{
					CU->Worker = UnitBase;
					CU->WorkArea = UnitBase->BuildArea;
					CU->CastTime = UnitBase->CastTime;

					// Seed the HUD-indicator footprint from the finished building BEFORE
					// FinishSpawning, so the values ride in the initial spawn bunch to clients.
					CU->SeedIndicatorFootprint(UnitBase->BuildArea);
					CU->ApplyBuildingFootprintScale(UnitBase->BuildArea);

					if (UnitBase->BuildArea->IsExtensionArea)
					{
						CU->UnitState = UnitData::Casting;
						CU->UnitStatePlaceholder = UnitData::Idle;
						CU->StoredUnitState = UnitData::Casting;
						CU->SwitchEntityTagByState(UnitData::Casting, UnitData::Idle);
					}
					else
					{
						CU->UnitState = UnitData::Idle;
						CU->UnitStatePlaceholder = UnitData::Idle;
						CU->StoredUnitState = UnitData::Idle;
						CU->SwitchEntityTagByState(UnitData::Idle, UnitData::Idle);
					}

					if (CU->SetOffsetsDueToWorkAreaBounds && UnitBase->BuildArea->Mesh)
					{
						const FBoxSphereBounds MeshBounds = UnitBase->BuildArea->Mesh->CalcBounds(UnitBase->BuildArea->Mesh->GetRelativeTransform());
						CU->DefaultOscOffsetA.Z = MeshBounds.Origin.Z - MeshBounds.BoxExtent.Z;
						CU->DefaultOscOffsetB.Z = MeshBounds.Origin.Z + MeshBounds.BoxExtent.Z;
					}
				}
				// Step 1: Compute the target scale BEFORE FinishSpawning
				// so that when RegisterVisualsToMass captures BaseOffset, it gets the correct scale
				{
					NewConstruction->GetRootComponent()->UpdateComponentToWorld(); // ensure bounds are valid pre-spawn
					FBox PreBox = NewConstruction->GetComponentsBoundingBox(true);
					FVector UnitSize = PreBox.GetSize();
					bool bIsDrone = false;
					if (const AConstructionUnit* CU_DroneCheck = Cast<AConstructionUnit>(NewConstruction))
					{
						bIsDrone = CU_DroneCheck->DroneBehavior;
					}

					if (!bIsDrone && !UnitSize.IsNearlyZero(1e-3f) && AreaSize.X > KINDA_SMALL_NUMBER && AreaSize.Y > KINDA_SMALL_NUMBER)
					{
						const float Margin = 0.98f;
						const float ScaleX = (AreaSize.X * Margin) / UnitSize.X;
						const float ScaleY = (AreaSize.Y * Margin) / UnitSize.Y;
						const float ScaleZ = (AreaSize.Z * Margin) / UnitSize.Z;
						const float Uniform = FMath::Max(FMath::Min(ScaleX, ScaleY), 0.1f);
						FVector NewScale = NewConstruction->GetActorScale3D();
						NewScale.X = Uniform;
						NewScale.Y = Uniform;
						NewScale.Z = Uniform;
						if (const AConstructionUnit* CU_ScaleCheck = Cast<AConstructionUnit>(NewConstruction))
						{
							if (CU_ScaleCheck->ScaleZ)
							{
								NewScale.Z = ScaleZ;
							}
						}
						// Grenzen der Baustelle (MinConstructionScale/MaxConstructionScale), wie im BuildStateProcessor.
						FVector BauScale = NewScale * 2.f * UnitBase->BuildArea->ScaleConstructionUnit;
						if (const AConstructionUnit* GrenzCU = Cast<AConstructionUnit>(NewConstruction))
						{
							BauScale = GrenzCU->ClampConstructionScale(BauScale);
						}
						NewConstruction->SetActorScale3D(BauScale);

						// Blockierende Kapsel getrennt von der Optik verkleinern.
						//
						// Die Skalierung oben vergroessert die Kapsel mit: aus Radius 50 werden bei
						// Faktor 7 schon 350. Der Ankunftsabstand beim Bauen ist aber ein fester Wert
						// (5 x MovementAcceptanceRadius = 250 bei Vorgabe) - ist die Kapsel groesser,
						// steht der Arbeiter davor und kommt nie nah genug heran. GoToBuildStateProcessor
						// rechnet den Radius jetzt zwar auf den Ankunftsabstand drauf, aber ein Bauplatz,
						// der halb so gross ist wie sein Sperrkreis, bleibt trotzdem unschoen.
						// Dieser Regler schrumpft NUR die Kollision, nicht das Modell.
						if (UCapsuleComponent* CUKapsel = NewConstruction->GetCapsuleComponent())
						{
							// Die Kollision waechst NICHT mehr voll mit der Optik.
							//
							// Gemessen: die ConstructionUnit wird auf die Grundflaeche skaliert (Faktor
							// bis 7,2), ihre Kapsel waechst mit - aus Radius 50 werden 420. Der
							// Ankunftsabstand beim Bauen liegt aber bei 125. Ein Hindernis, das groesser
							// ist als der Abstand, den der Arbeiter unterschreiten muss, macht das Bauen
							// unmoeglich: er laeuft hin, stoesst an und bleibt stehen. Genau das Bild.
							//
							// ConstructionUnitCollisionScale sagt jetzt, welcher ANTEIL des Groessen-
							// zuwachses auf die Kollision durchschlaegt. 0 = Kapsel bleibt bei ihrem
							// Grundmass, 1 = alles wie zuvor. Bei 0,25 und Skalierung 7,2 ergibt sich
							// ein Weltradius von rund 127 - knapp unter dem Ankunftsabstand, die
							// ConstructionUnit bleibt also ein spuerbares Hindernis, ohne zu sperren.
							const float Anteil = FMath::Clamp(UnitBase->BuildArea->ConstructionUnitCollisionScale, 0.f, 1.f);
							const float Skalierung = FMath::Max(0.01f, NewConstruction->GetActorScale3D().X);
							const float Grundradius = CUKapsel->GetUnscaledCapsuleRadius();
							const float Grundhoehe = CUKapsel->GetUnscaledCapsuleHalfHeight();
							const float ZielWeltRadius = Grundradius * (1.f + (Skalierung - 1.f) * Anteil);
							const float ZielWeltHoehe = Grundhoehe * (1.f + (Skalierung - 1.f) * Anteil);
							CUKapsel->SetCapsuleRadius(ZielWeltRadius / Skalierung, false);
							CUKapsel->SetCapsuleHalfHeight(ZielWeltHoehe / Skalierung, false);
						}
					}
					else if (bIsDrone && AreaSize.X > KINDA_SMALL_NUMBER && AreaSize.Y > KINDA_SMALL_NUMBER)
					{
						// Drones intentionally keep ActorScale = 1: the Mass drone simulation (orbit radius,
						// spawn/cruise heights, offsets) is authored in unscaled actor-local space, so scaling
						// the actor would inflate the entire flight path by ActorScale. Instead size ONLY the
						// CapsuleComponent so the clickable/collision volume matches the WorkArea, leaving the
						// drone mesh, projection, and flight untouched. Living flying units derive their Z from
						// FlyHeight (NOT the capsule half-height — see UActorTransformSyncProcessor::
						// HandleGroundAndHeight), so growing the capsule does not lift the orbiting drone.
						if (UCapsuleComponent* Capsule = NewConstruction->GetCapsuleComponent())
						{
							const float CapMargin = 0.98f;
							const float NewRadius = FMath::Max(AreaSize.X, AreaSize.Y) * 0.5f * CapMargin;
							// SetCapsuleSize requires HalfHeight >= Radius; clamp up so a flat WorkArea stays valid.
							const float NewHalfHeight = FMath::Max(AreaSize.Z * 0.5f, NewRadius);
							Capsule->SetCapsuleSize(NewRadius, NewHalfHeight, true);
						}
					}
				}

				// Step 2: Finish spawning — BeginPlay/RegisterVisualsToMass will now see the correct scale
				NewConstruction->FinishSpawning(SpawnTM);
				if (NewConstruction->AbilitySystemComponent)
				{
					NewConstruction->AbilitySystemComponent->InitAbilityActorInfo(NewConstruction, NewConstruction);
					NewConstruction->InitializeAttributes();
				}

				// Step 3: Position/center and ground-align (scale is already applied).
				// Anchor the VISUAL bounds on the WorkArea actor pivot — the finished building
				// spawns at exactly that pivot (SpawnSingleUnit), so site and building share one
				// reference point. The previous whole-actor box (widgets/Niagara/BP ISM
				// instances) pulled the mesh off-center whenever a component was asymmetric,
				// and the old mesh-bounds-center anchor diverged from the building's pivot.
				AConstructionUnit::AlignConstructionToArea(NewConstruction, BaseLoc, GroundZ);

				// Step 4: Safety net — re-sync VisualISM BaseOffset after final transform
				if (AMassUnitBase* MassUnit = Cast<AMassUnitBase>(NewConstruction))
				{
					if (FMassUnitVisualFragment* VF = MassUnit->GetMutableVisualFragment())
					{
						for (FMassUnitVisualInstance& Inst : VF->VisualInstances)
						{
							if (Inst.TemplateISM.IsValid())
							{
								Inst.BaseOffset = Inst.TemplateISM->GetRelativeTransform();
								Inst.CurrentRelativeTransform = Inst.BaseOffset;
							}
						}
					}
				}
		// store pointer on area
		UnitBase->BuildArea->ConstructionUnit = NewConstruction;
		UnitBase->BuildArea->bConstructionUnitSpawned = true;

		// start construction animations (rotate + oscillate) for remaining build time (95%)
		if (AConstructionUnit* CU_Anim = Cast<AConstructionUnit>(NewConstruction))
				{
					if (!CU_Anim->DroneBehavior)
					{
						const float AnimDuration = UnitBase->BuildArea->BuildTime * 0.95f; // BuildTime minus 5%
						CU_Anim->MulticastStartRotateVisual(CU_Anim->DefaultRotateAxis, CU_Anim->DefaultRotateDegreesPerSecond, AnimDuration);
						CU_Anim->MulticastStartOscillateVisual(CU_Anim->DefaultOscOffsetA, CU_Anim->DefaultOscOffsetB, CU_Anim->DefaultOscillationCyclesPerSecond, AnimDuration);
						// Start multiplicative pulsating scale around base (configured on construction unit)
						if (CU_Anim->bPulsateScaleDuringBuild)
						{
							CU_Anim->MulticastPulsateScale(CU_Anim->PulsateMinMultiplier, CU_Anim->PulsateMaxMultiplier, CU_Anim->PulsateTimeMinToMax, true);
						}
					}
				}
				// set initial health (>=5%)
				if (NewConstruction->Attributes)
				{
					const float MaxHP = NewConstruction->Attributes->GetMaxHealth();
					const float MaxShield = NewConstruction->Attributes->GetMaxShield();
					// Not SetHealth: the Mass binding runs InitializeAttributes once more AFTER this spawn and put
					// the site back to the building's FULL health (12.11.2026). The fraction survives that reset.
					NewConstruction->ApplySpawnHealthFraction(FMath::Max(Progress, 0.05f), FMath::Max(Progress, 0.05f));
					// MESSUNG AUSKOMMENTIERT (24.09.2026, Nutzerwunsch) - zum Wiedereinschalten die
					// folgenden Zeilen entkommentieren. Sie schreiben nach Saved/*.csv und ueberleben
					// als einzige Messung den Shipping-Build (UE_LOG ist dort wegkompiliert).
//					RTSDateiMessung::Schreibe(TEXT("Bauprozess.csv"), FString::Printf(
//						TEXT("Start;%s;Progress=%.3f;MaxHP=%.1f;gesetzt=%.1f;HP_nach=%.1f"),
//						*NewConstruction->GetName(), Progress, MaxHP,
//						MaxHP * FMath::Max(Progress, 0.05f),
//						NewConstruction->Attributes->GetHealth()));
					NewConstruction->OpenHealthWidget = true;
					NewConstruction->bShowLevelOnly = false;
					NewConstruction->UpdateWidget();
					UnitBase->BuildArea->LastAppliedBuildProgress = FMath::Max(Progress, 0.05f);
				}
			}
		}
		// Drone Stage 5 Trigger for normal builds
		if (UnitBase->BuildArea->ConstructionUnit)
		{
			if (AConstructionUnit* CU_Drone = Cast<AConstructionUnit>(UnitBase->BuildArea->ConstructionUnit))
			{
				if (CU_Drone->DroneBehavior && CU_Drone->Rep_DroneStage < 5)
				{
					const float BuildTimeLimit = UnitBase->BuildArea->BuildTime;
					const float Remaining = BuildTimeLimit - UnitBase->UnitControlTimer;
					if (UnitBase->UnitControlTimer > BuildTimeLimit * 0.9f || Remaining < 2.0f)
					{
						CU_Drone->Rep_DroneStage = 5;
						CU_Drone->ForceNetUpdate();
					}
				}
			}
		}

		// Update health and shield over time additively based on progress delta
		if (UnitBase->BuildArea->ConstructionUnit && UnitBase->BuildArea->ConstructionUnit->Attributes)
		{
			const float MaxHP = UnitBase->BuildArea->ConstructionUnit->Attributes->GetMaxHealth();
			const float MaxShield = UnitBase->BuildArea->ConstructionUnit->Attributes->GetMaxShield();
			float PreviousProgress = UnitBase->BuildArea->LastAppliedBuildProgress;
			const float CurrentHealth = UnitBase->BuildArea->ConstructionUnit->Attributes->GetHealth();
			const float CurrentShield = UnitBase->BuildArea->ConstructionUnit->Attributes->GetShield();
			if (CurrentHealth <= 0.f)
			{
				UnitBase->BuildArea->ConstructionUnit->SetHidden(true);
				UnitBase->BuildArea->bConstructionUnitSpawned = true;
				return;
			}
			if (PreviousProgress <= 0.f && MaxHP > KINDA_SMALL_NUMBER)
			{
				PreviousProgress = FMath::Clamp(CurrentHealth / MaxHP, 0.f, 1.f);
			}
			const float StepProgress = FMath::Max(0.f, Progress - PreviousProgress);
			if (StepProgress > 0.f || CurrentHealth > MaxHP * FMath::Max(Progress, 0.05f) + 1.f)
			{
				// Never above the build progress: something refills a fresh site (the team's attribute-tree
				// Stamina point right after spawn, regeneration, an attribute re-init) and the additive step then
				// kept it at FULL health (12.11.2026). The cap only limits upwards - damage taken stays.
				const float Cap = FMath::Max(Progress, 0.05f);
				const float StepHealth = MaxHP * StepProgress;
				const float NewHealth = FMath::Min(FMath::Clamp(CurrentHealth + StepHealth, 0.f, MaxHP), MaxHP * Cap);
				const float StepShield = MaxShield * StepProgress;
				const float NewShield = FMath::Min(FMath::Clamp(CurrentShield + StepShield, 0.f, MaxShield), MaxShield * Cap);
				// As a fraction, so a step that lands before the Mass binding is re-applied after its reset.
				UnitBase->BuildArea->ConstructionUnit->ApplySpawnHealthFraction(
					MaxHP > KINDA_SMALL_NUMBER ? NewHealth / MaxHP : -1.f,
					MaxShield > KINDA_SMALL_NUMBER ? NewShield / MaxShield : 0.f);
				UnitBase->BuildArea->ConstructionUnit->OpenHealthWidget = true;
				UnitBase->BuildArea->ConstructionUnit->bShowLevelOnly = false;
				UnitBase->BuildArea->ConstructionUnit->UpdateWidget();
				UnitBase->BuildArea->LastAppliedBuildProgress = Progress;
			}
		}
	}
}
