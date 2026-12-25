// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// UUnitStateProcessor: spawning units/buildings, unit spawned signal, loading units (split from UnitStateProcessor.cpp, 22.12.2026 - no logic change).

#include "Mass/Signals/UnitStateProcessor.h"
#include "Core/RTSLog.h"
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
        // Processor alive, EntitySubsystem present, world not tearing down (CanRunGameThreadTask).
        UWorld* GTWorld = nullptr;
        if (!CanRunGameThreadTask(WeakThis, GTWorld))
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

								// [Bauweg] stage 3 of 3: the area becomes a building. Together with stage 2
								// this shows whether orders are lost at placement or only at completion of construction.
								UE_LOG(LogRTSMass, Warning,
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
								bool bConstructionSiteWasSelected = false;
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

									// If the construction site was selected, the BUILDING should be selected afterwards.
									// This has to be remembered HERE: the site is about to disappear, and
									// AWorkArea::Building is only set further below - so at the time of
									// cleanup there is nothing yet to move the selection to.
									if (ControllerBase && ControllerBase->HUDBase)
									{
										bConstructionSiteWasSelected = ControllerBase->HUDBase->SelectedUnits.Contains(CU);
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

								if (NewUnit && bConstructionSiteWasSelected && ControllerBase)
								{
									// The construction site is already gone at this point; the flag above
									// carries the information over.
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
								// which workers to take in instead of grabbing the four nearest ones. The whole
								// crew of the construction site is passed along, not only the last one - whoever sends three
								// workers there expects three inside.
								if (SpawnedBuilding)
								{
									SpawnedBuilding->BuilderWorker = UnitBase;
									SpawnedBuilding->BuilderWorkers.Reset();
									if (UnitBase->BuildArea)
									{
										for (AWorkingUnitBase* Builder : UnitBase->BuildArea->Workers)
										{
											if (AUnitBase* AsUnit = Cast<AUnitBase>(Builder))
											{
												SpawnedBuilding->BuilderWorkers.AddUnique(AsUnit);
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
									   // Do not destroy immediately (02.10.2026): on the client the destruction arrived
									   // right away, but the new building still needs replication, Mass init and
									   // ISM - in between there was nothing. Every machine hides the area as soon as
									   // FinishedBuilding is drawn visibly there (AWorkArea::Tick); the
									   // life span is only the safety deadline for the destruction.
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
    // 4) Here comes the part with the LineTrace
    // --------------------------------------------

	FVector FinalLocation = Location;

	if (bDoGroundTrace)
	{
		// We try to get the mesh (if present)
		// to determine its bounds and height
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
			// We do a very simple trace from "high up" to "far down"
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
		// If no GroundTrace is done, it is probably an extension in the air
		if (BuildArea && BuildArea->IsExtensionArea)
		{
			// We compute the FlyHeight for the client (distance to the ground)
			FHitResult HitResult;
			FCollisionObjectQueryParams ObjectParams;
			ObjectParams.AddObjectTypesToQuery(ECC_WorldStatic);
			FCollisionQueryParams TraceParams(FName(TEXT("UnitFlyHeightTrace")), true, UnitBase);
			TraceParams.AddIgnoredActor(UnitBase);
            
			// Trace far down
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
    // 6) Now the actor is finally placed into the world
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


				// --- Get required fragments for THIS entity ---
				FMassAIStateFragment* StateFragPtr = EntityManager.GetFragmentDataPtr<FMassAIStateFragment>(E);
				FMassPatrolFragment* PatrolFragPtr = EntityManager.GetFragmentDataPtr<FMassPatrolFragment>(E);
				FMassMoveTargetFragment* MoveTargetPtr = EntityManager.GetFragmentDataPtr<FMassMoveTargetFragment>(E);
				const FMassCombatStatsFragment* StatsFragPtr = EntityManager.GetFragmentDataPtr<FMassCombatStatsFragment>(E);

				// Check whether all required fragments are present
				if (!StateFragPtr || !MoveTargetPtr || !StatsFragPtr)
				{
					continue;
				}

				// Dereference pointers for easier access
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
							// Fallback: if there is no waypoint, use the just set StoredLocation (spawn point)
							PatrolFrag.TargetWaypointLocation = StateFrag.StoredLocation;
						}
						SetNewRandomPatrolTarget(PatrolFrag, MoveTarget, StateFragPtr, NavSys, World, StatsFrag.RunSpeed, E);
						// Do NOT forward to the clients here anymore.
						//
						// This used to be here (CL 433) and was wrong: the point was written exactly once,
						// when it was rolled. Measured on 14.09.2026, StoredLocation
						// and the server's actual intent of movement diverge - it stood
						// motionless for eight seconds with DesiredSpeed=0 and a MoveTarget.Center at
						// another point, while the replicated value showed the old target.
						//
						// The forwarding now sits in UUnitActorToFragmentSyncProcessor and reads
						// the REAL MoveTarget including speed every tick. Rolling still happens only
						// here, otherwise server and client would diverge.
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
				else
				{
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
}
