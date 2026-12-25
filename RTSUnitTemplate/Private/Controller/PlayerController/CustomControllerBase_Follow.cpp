// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// ACustomControllerBase: follow orders and transport loading (split from CustomControllerBase.cpp, 22.12.2026 - no logic change).

#include "Controller/PlayerController/CustomControllerBase.h"
#include "Core/RTSLog.h"
#include "GameModes/RTSGameModeBase.h"
#include "System/AbilityTemplateSubsystem.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "EngineUtils.h"
#include "Landscape.h"
#include "Core/RTSGround.h"
#include "Characters/Camera/ExtendedCameraBase.h"
#include "AI/RLAgent.h"
#include "MassEntitySubsystem.h"     // Needed for FMassEntityManager, UMassEntitySubsystem
#include "MassNavigationFragments.h"
#include "ProfilingDebugging/CsvProfiler.h" // Needed for the engine's FMassMoveTargetFragment
#include "MassMovementFragments.h"  // Needed for EMassMovementAction, FMassVelocityFragment
#include "MassEntityManager.h"  // For FMassEntityManager::FlushCommands
#include "MassExecutor.h"          // Provides Defer() method context typically
#include "MassCommandBuffer.h"      // Needed for FMassDeferredSetCommand, AddFragmentInstance, PushCommand
#include "MassCommonFragments.h"
#include "Mass/UnitNavigationFragments.h"  // For FUnitNavigationPathFragment reset on client prediction
#include "Core/RTSUnitUtils.h"      // IsEntityUsable - guards the fragment access in RunUnitsAndSetWaypointsMass
#include "MassReplicationFragments.h" // For FMassNetworkIDFragment
#include "Mass/Replication/RTSWorldCacheSubsystem.h" // For MarkSkipMoveForNetID
#include "NavModifierVolume.h"
#include "Actors/FogActor.h"
#include "Engine/World.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/GameViewportClient.h" // UGameViewportClient, for the drag-release focus check
#include "UnrealClient.h"              // FViewport::HasFocus
#include "Mass/Signals/MySignals.h"
#include "Mass/UnitMassTag.h"
#include "Mass/Formation/UnitFormationSubsystem.h"
#include "Actors/MinimapActor.h"
#include "Actors/EffectArea.h"
#include "Characters/Unit/BuildingBase.h"
#include "NavigationSystem.h"
#include "NavFilters/NavigationQueryFilter.h"
#include "NavAreas/NavArea_Null.h"
#include "NavAreas/NavArea_Obstacle.h"
#include "NavMesh/RecastNavMesh.h"
#include "System/PlayerTeamSubsystem.h"
#include "System/LogisticsSubsystem.h"
#include "TimerManager.h"
#include "Templates/Function.h"
#include "GAS/GameplayAbilityBase.h"
#include "AbilitySystemComponent.h"
#include "Characters/Unit/UnitBase.h"
#include "Characters/Unit/SpeakingUnit.h"
#include "System/UnitVisualManager.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "GameplayTagContainer.h"
#include "Characters/Unit/ConstructionUnit.h"
#include "Characters/Unit/GASUnit.h"
#include "Actors/WorkArea.h"
#include "GAS/AttributeSetBase.h"
#include "Blueprint/UserWidget.h"
#include "Framework/Application/SlateApplication.h" // real modifier state for HealStaleModifierFlags
#include "Misc/App.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "HAL/FileManager.h"
#include "Widgets/UnitStatsTooltipWidget.h"
#include "Blueprint/WidgetLayoutLibrary.h"
#include "Blueprint/SlateBlueprintLibrary.h"
#include "Blueprint/GameViewportSubsystem.h"
#include "Widgets/TaggedUnitSelector.h"


void ACustomControllerBase::LoadUnitsMass_Implementation(const TArray<AUnitBase*>& UnitsToLoad, AUnitBase* Transporter)
{
	if (IsSpectatorController()) return; // Spectators may select, not command (IsSpectatorController).
		if (Transporter && Transporter->IsATransporter) // Transporter->IsATransporter
		{
			// Set up start and end points for the line trace (downward direction)
			FVector Start = Transporter->GetMassActorLocation();
			
			FVector End = Start - FVector(0.f, 0.f, 10000.f); // Trace far enough downwards

			FHitResult HitResult;
			FCollisionQueryParams QueryParams;
			// Ignore the transporter itself
			QueryParams.AddIgnoredActor(Transporter);

			// Perform the line trace on a suitable collision channel, e.g., ECC_Visibility or a custom one
			bool DidHit = GetWorld()->LineTraceSingleByChannel(HitResult, Start, End, ECC_Visibility, QueryParams);
			
			// Prepare batch arrays for mass units
			TArray<AUnitBase*> BatchUnits;
			TArray<FVector>    BatchLocations;
			TArray<float>      BatchSpeeds;
			
   for (int32 i = 0; i < UnitsToLoad.Num(); i++)
			{
				if (UnitsToLoad[i] && UnitsToLoad[i]->UnitState != UnitData::Dead && UnitsToLoad[i]->CanBeTransported)
				{
					// Bind this unit to the clicked transporter so it won't load into others en route
			
					UnitsToLoad[i]->RemoveFocusEntityTarget();
					// Calculate the distance between the selected unit and the transport unit in X/Y space only.

					FVector UnitToLoadLocation = UnitsToLoad[i]->GetMassActorLocation();

					float Distance = FVector::Dist2D(UnitToLoadLocation, Start);

					// If the unit is within 250 units, load it instantly.
					if (Distance <= Transporter->InstantLoadRange && !Transporter->LandsToLoad())
					{
						Transporter->LoadUnit(UnitsToLoad[i]);
					}
					else
					{
						// Otherwise, set it as ready for transport so it can move towards the transporter.
						UnitsToLoad[i]->SetRdyForTransport(true);
					}
					// Perform the line trace on a suitable collision channel, e.g., ECC_Visibility or a custom one
					if (DidHit)
					{
						// Use the hit location's Z coordinate and keep X and Y from the transporter
						FVector NewRunLocation = Start;

						
						NewRunLocation.Z = HitResult.Location.Z+50.f;
						UnitsToLoad[i]->RunLocation = NewRunLocation;
					}
					else
					{
						// Fallback: if no hit, subtract a default fly height
						UnitsToLoad[i]->RunLocation = Start;
					}
					

					bool UnitIsValid = true;
					
					if (!UnitsToLoad[i]->IsInitialized) UnitIsValid = false;
					if (!UnitsToLoad[i]->CanMove) UnitIsValid = false;
				
					if (UnitsToLoad[i]->CurrentSnapshot.AbilityClass)
					{
					
						UGameplayAbilityBase* AbilityCDO = UnitsToLoad[i]->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
						
						if (AbilityCDO && !AbilityCDO->AbilityCanBeCanceled) UnitIsValid = false;
						else CancelCurrentAbility(UnitsToLoad[i]);
					}

					if (UnitsToLoad[i]->bIsMassUnit && UnitIsValid)
					{
						float Speed = UnitsToLoad[i]->Attributes->GetRunSpeed();
						// Accumulate for batched RPC instead of sending one RPC per unit
						BatchUnits.Add(UnitsToLoad[i]);
						BatchLocations.Add(UnitsToLoad[i]->RunLocation);
						BatchSpeeds.Add(Speed);
						SetUnitState_Replication(UnitsToLoad[i], 1);
					}
					else
					{
						RightClickRunUEPF(UnitsToLoad[i], UnitsToLoad[i]->RunLocation, true);
					}
				}
			}

			// Send a single batched RPC for all valid mass units gathered above
			if (BatchUnits.Num() > 0)
			{
				TArray<float> BatchRadii;
				for (AUnitBase* Unit : BatchUnits)
				{
					BatchRadii.Add(Unit->MovementAcceptanceRadius);
				}
				Server_Batch_CorrectSetUnitMoveTargets(GetWorld(), BatchUnits, BatchLocations, BatchSpeeds, BatchRadii, false, true);
			}

			if (Transporter->GetUnitState() != UnitData::Casting)
				SetUnitState_Replication(Transporter,0);
			Transporter->BeginLandForLoad(UnitsToLoad);

		}else
		{
			for (int32 i = 0; i < UnitsToLoad.Num(); i++)
			{
				if (UnitsToLoad[i] && UnitsToLoad[i]->UnitState != UnitData::Dead && UnitsToLoad[i]->CanBeTransported)
				{
					UnitsToLoad[i]->SetRdyForTransport(false);
				}
			}
		}
	
}


void ACustomControllerBase::Server_SetUnitsFollowTarget_Implementation(const TArray<AUnitBase*>& InUnits, AUnitBase* FollowTarget, bool AttackT)
{
	if (IsSpectatorController()) return; // Spectators may select, not command (IsSpectatorController).
	// Authority-only: schedule retries if Mass or units are not ready yet
	if (!HasAuthority())
	{
		return;
	}

	// Logistics units right-clicked onto one of their team's bases go back to work instead of
	// following the building - the same gesture that sends a worker to its base.
	TArray<AUnitBase*> Units = InUnits;
	if (const ABuildingBase* ClickedBase = Cast<ABuildingBase>(FollowTarget))
	{
		if (ClickedBase->BaseType != EBaseType::None)
		{
			ULogisticsSubsystem* Logistics = GetWorld() ? GetWorld()->GetSubsystem<ULogisticsSubsystem>() : nullptr;
			Units.RemoveAll([&](AUnitBase* Unit)
			{
				if (Logistics && Unit && Unit->IsLogisticsUnit() && Unit->TeamId == ClickedBase->TeamId)
				{
					// A collecting base clicked: haul from that one (a storing base just resumes).
					Logistics->ResumeLogistics(Unit, const_cast<ABuildingBase*>(ClickedBase));
					return true;
				}
				return false;
			});
			if (Units.Num() == 0)
			{
				return;
			}
		}
	}

	for (AUnitBase* Unit : Units)
	{
		if (Unit && Unit->IsWorker && FollowTarget)
		{
			if (FollowTarget->bIsBuilding)
			{
				ABuildingBase* Building = static_cast<ABuildingBase*>(FollowTarget);
				// Only adopt it as the drop-off if it actually accepts this worker's load.
				if (Building->IsBase && Unit->CanDeliverToBase(Building))
				{
					Unit->Base = Building;
				}
			}
		}
	}

	if (IsFollowCommandReady(Units))
	{
		ExecuteFollowCommand(Units, FollowTarget, AttackT);
	}
	else
	{
		ScheduleFollowRetry(Units, FollowTarget, AttackT, 8, 0.5f);
	}
}

bool ACustomControllerBase::IsFollowCommandReady(const TArray<AUnitBase*>& Units)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return false;
	}
	UMassEntitySubsystem* MassSubsystem = World->GetSubsystem<UMassEntitySubsystem>();
	if (!MassSubsystem)
	{
		return false;
	}
	// Ensure units have Mass ready
	bool bAnyUnit = false;
	for (AUnitBase* Unit : Units)
	{
		if (!Unit) { continue; }
		bAnyUnit = true;
		if (!Unit->MassActorBindingComponent)
		{
			return false;
		}
		if (Unit->MassActorBindingComponent->bNeedsMassUnitSetup)
		{
			return false; // still setting up
		}
	}
	// If there are no valid units, consider ready (no-op)
	return true;
}

void ACustomControllerBase::ScheduleFollowRetry(const TArray<AUnitBase*>& Units, AUnitBase* FollowTarget, bool AttackT, int32 MaxAttempts, float DelaySeconds)
{
	if (!HasAuthority()) return;
	// Save pending parameters as weak pointers
	PendingFollowUnits.Reset();
	PendingFollowUnits.Reserve(Units.Num());
	for (AUnitBase* Unit : Units)
	{
		PendingFollowUnits.Add(Unit);
	}
	PendingFollowTarget = FollowTarget;
	PendingFollowAttackT = AttackT;
	FollowRetryRemaining = MaxAttempts;

	// Clear any existing timer and set a new one
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(FollowRetryTimerHandle);
		World->GetTimerManager().SetTimer(FollowRetryTimerHandle, this, &ACustomControllerBase::Retry_Server_SetUnitsFollowTarget, DelaySeconds, false);
	}
}

void ACustomControllerBase::Retry_Server_SetUnitsFollowTarget()
{
	if (!HasAuthority()) return;
	if (FollowRetryRemaining <= 0)
	{
		if (UWorld* World = GetWorld())
		{
			World->GetTimerManager().ClearTimer(FollowRetryTimerHandle);
		}
		return;
	}
	FollowRetryRemaining--;

	// Rebuild strong array from weaks
	TArray<AUnitBase*> StrongUnits;
	StrongUnits.Reserve(PendingFollowUnits.Num());
	for (const TWeakObjectPtr<AUnitBase>& WeakUnit : PendingFollowUnits)
	{
		if (AUnitBase* U = WeakUnit.Get())
		{
			StrongUnits.Add(U);
		}
	}
	AUnitBase* StrongTarget = PendingFollowTarget.Get();

	for (AUnitBase* Unit : StrongUnits)
	{
		if (Unit && Unit->IsWorker && StrongTarget)
		{
			if (StrongTarget->bIsBuilding)
			{
				ABuildingBase* Building = static_cast<ABuildingBase*>(StrongTarget);
				// Only adopt it as the drop-off if it actually accepts this worker's load.
				if (Building->IsBase && Unit->CanDeliverToBase(Building))
				{
					Unit->Base = Building;
				}
			}
		}
	}

	if (IsFollowCommandReady(StrongUnits))
	{
		ExecuteFollowCommand(StrongUnits, StrongTarget, PendingFollowAttackT);
		// Clear timer and pending state
		if (UWorld* World = GetWorld())
		{
			World->GetTimerManager().ClearTimer(FollowRetryTimerHandle);
		}
		PendingFollowUnits.Reset();
		PendingFollowTarget.Reset();
		PendingFollowAttackT = false;
		FollowRetryRemaining = 0;
	}
	else
	{
		// Schedule next attempt if any left
		if (UWorld* World = GetWorld())
		{
			World->GetTimerManager().SetTimer(FollowRetryTimerHandle, this, &ACustomControllerBase::Retry_Server_SetUnitsFollowTarget, 0.5f, false);
		}
	}
}

void ACustomControllerBase::ExecuteFollowCommand(const TArray<AUnitBase*>& Units, AUnitBase* FollowTarget, bool AttackT)
{
	UWorld* World = GetWorld();

	// Apply follow target immediately
	for (AUnitBase* Unit : Units)
	{
		if (!Unit) continue;
		
		if (FollowTarget) Unit->RemoveFocusEntityTarget();
		
		if (Unit != FollowTarget)
		{
			Unit->ApplyFollowTarget(FollowTarget);
		}
		else
		{
			Unit->ApplyFollowTarget(nullptr);
		}

		// Follow with attack command (summons): see FMassAITargetFragment::bFollowEngagesEnemies.
		Unit->bFollowAttacks = AttackT && FollowTarget && Unit != FollowTarget;
		if (World && Unit->MassActorBindingComponent)
		{
			if (UMassEntitySubsystem* FollowMassSubsystem = World->GetSubsystem<UMassEntitySubsystem>())
			{
				FMassEntityManager& FollowEntityManager = FollowMassSubsystem->GetMutableEntityManager();
				const FMassEntityHandle FollowHandle = Unit->MassActorBindingComponent->GetMassEntityHandle();
				if (FollowEntityManager.IsEntityValid(FollowHandle))
				{
					if (FMassAITargetFragment* FollowAITarget = FollowEntityManager.GetFragmentDataPtr<FMassAITargetFragment>(FollowHandle))
					{
						FollowAITarget->bFollowEngagesEnemies = Unit->bFollowAttacks;
					}
				}
			}
		}

		if (Unit->IsWorker && FollowTarget)
		{
			if (FollowTarget->bIsBuilding)
			{
				ABuildingBase* Building = static_cast<ABuildingBase*>(FollowTarget);
				// Only adopt it as the drop-off if it actually accepts this worker's load.
				if (Building->IsBase && Unit->CanDeliverToBase(Building))
				{
					Unit->Base = Building;
				}
			}
		}
	}

	ApplyTransportTags(Units, FollowTarget);

	if (FollowTarget)
	{
		FVector FollowLocation = FollowTarget->GetMassActorLocation();

		if (World)
		{
			FVector TraceStart = FollowLocation + FVector(0.f, 0.f, 5000.f);
			FVector TraceEnd = FollowLocation - FVector(0.f, 0.f, 5000.f);
			FHitResult HitResult;
			FCollisionQueryParams QueryParams;
			QueryParams.AddIgnoredActor(FollowTarget);
			for (AUnitBase* Unit : Units)
			{
				if (Unit) QueryParams.AddIgnoredActor(Unit);
			}

			if (World->LineTraceSingleByChannel(HitResult, TraceStart, TraceEnd, ECC_Visibility, QueryParams))
			{
				FollowLocation = HitResult.Location;
			}

			// Ensure follow point is on navmesh and not a dirty area (e.g., building obstacle)
			if (UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(World))
			{
				FNavLocation CenterNav;
				bool bOnNav = NavSys->ProjectPointToNavigation(FollowLocation, CenterNav, FVector(600.f, 600.f, 5000.f));
				bool bDirty = false;
				if (bOnNav)
				{
					const ANavigationData* NavData = NavSys->GetNavDataForProps(FNavAgentProperties());
					if (const ARecastNavMesh* Recast = Cast<ARecastNavMesh>(NavData))
					{
						const uint32 PolyAreaID = Recast->GetPolyAreaID(CenterNav.NodeRef);
						const UClass* PolyAreaClass = Recast->GetAreaClass(PolyAreaID);
						bDirty = PolyAreaClass && PolyAreaClass->IsChildOf(UNavArea_Obstacle::StaticClass());
					}
				}

				if (!bOnNav || bDirty)
				{
					// Radial search for nearest non-dirty projected point
					static const float Radii[] = {150.f, 300.f, 600.f, 900.f};
					static const int32 Slices = 12;
					bool bFound = false;
					for (float R : Radii)
					{
						for (int32 s = 0; s < Slices; ++s)
						{
							const float Angle = (2 * PI) * (float(s) / float(Slices));
							const FVector Candidate = FollowLocation + FVector(FMath::Cos(Angle), FMath::Sin(Angle), 0.f) * R;
							FNavLocation CandNav;
							if (NavSys->ProjectPointToNavigation(Candidate, CandNav, FVector(600.f, 600.f, 5000.f)))
							{
								bool bCandDirty = false;
								if (const ARecastNavMesh* Recast = Cast<ARecastNavMesh>(NavSys->GetNavDataForProps(FNavAgentProperties())))
								{
									const uint32 AreaID = Recast->GetPolyAreaID(CandNav.NodeRef);
									const UClass* AreaClass = Recast->GetAreaClass(AreaID);
									bCandDirty = AreaClass && AreaClass->IsChildOf(UNavArea_Obstacle::StaticClass());
								}
								if (!bCandDirty)
								{
									FollowLocation = CandNav.Location;
									bFound = true;
									break;
								}
							}
						}
						if (bFound) break;
					}
				}
			}
		}

		TArray<AUnitBase*> ValidUnits;
		TArray<FVector> NewTargetLocations;
		TArray<float> DesiredSpeeds;
		ValidUnits.Reserve(Units.Num() + 1);
		NewTargetLocations.Reserve(Units.Num() + 1);
		DesiredSpeeds.Reserve(Units.Num() + 1);

		// Derive authoritative FollowOffset from Proxy bounds > Capsule > Bbox
		float FollowOffset = 300.f;
		if (FollowTarget)
		{
			bool bFoundBounds = false;
			if (FollowTarget->NavObstacleProxy)
			{
				const FBox ProxyBox = FollowTarget->NavObstacleProxy->GetComponentsBoundingBox(true);
				if (ProxyBox.IsValid)
				{
					const FVector ProxyExt = ProxyBox.GetExtent();
					FollowOffset = FMath::Max(ProxyExt.X, ProxyExt.Y) + 50.f; // Buffer
					bFoundBounds = true;
				}
			}
			
			if (!bFoundBounds)
			{
				if (UCapsuleComponent* Cap = FollowTarget->FindComponentByClass<UCapsuleComponent>())
				{
					FollowOffset = Cap->GetScaledCapsuleRadius() * 2.f + 10.f;
				}
				else
				{
					const FBox B = FollowTarget->GetComponentsBoundingBox(true);
					if (B.IsValid)
					{
						const FVector Ext = B.GetExtent();
						FollowOffset = FMath::Max(Ext.X, Ext.Y) * 2.f + 10.f;
					}
				}
			}
		}

		// Compute group center of followers to determine approach direction
		FVector BldCenter = FollowTarget ? FollowTarget->GetMassActorLocation() : FollowLocation;
		FVector GroupCenter = FVector::ZeroVector;
		int32 GroupCount = 0;
		for (AUnitBase* U : Units)
		{
			if (!U || U == FollowTarget) continue;
			GroupCenter += U->GetActorLocation();
			++GroupCount;
		}
		if (GroupCount > 0)
		{
			GroupCenter /= float(GroupCount);
		}
		else
		{
			GroupCenter = FollowLocation;
		}

		FVector DirBG = (GroupCenter - BldCenter);
		DirBG.Z = 0.f;
		DirBG = DirBG.GetSafeNormal();
		if (DirBG.IsNearlyZero())
		{
			DirBG = FVector(1.f, 0.f, 0.f);
		}
		const float GroundZ = FollowLocation.Z;
		FollowLocation = BldCenter + DirBG * FollowOffset;
		FollowLocation.Z = GroundZ;

		for (AUnitBase* Unit : Units)
		{
			if (!Unit || Unit == FollowTarget) continue;
			// FIX: only exclude from the batch move when the worker actually WILL repair.
			// Must use the same complete condition as the GoToRepair trigger in
			// AMassUnitBase::ApplyFollowTargetForUnit (Health < MaxHealth). Otherwise the worker was also
			// skipped at FULL HP (no MoveTarget) while the state went to Run/GoToBase ->
			// it stood still instead of following/later being loaded.
			const bool bWantsRepair = (Unit->IsWorker && Unit->CanRepair && FollowTarget && FollowTarget->CanBeRepaired
				&& FollowTarget->Attributes && FollowTarget->Attributes->GetHealth() < FollowTarget->Attributes->GetMaxHealth());
			if (bWantsRepair)
			{
				continue;
			}
			ValidUnits.Add(Unit);
			NewTargetLocations.Add(FollowLocation);
			float Speed = 300.f;
			if (Unit->Attributes)
			{
				Speed = Unit->Attributes->GetRunSpeed();
			}
			DesiredSpeeds.Add(Speed);
		}

		if (ValidUnits.Num() > 0)
		{
			TArray<float> BatchRadii;
			for (AUnitBase* Unit : ValidUnits)
			{
				BatchRadii.Add(Unit->MovementAcceptanceRadius);
			}
   Server_Batch_CorrectSetUnitMoveTargets(GetWorld(), ValidUnits, NewTargetLocations, DesiredSpeeds, BatchRadii, AttackT, true, false);
		}
	}
}

void ACustomControllerBase::ApplyTransportTags(const TArray<AUnitBase*>& Units, AUnitBase* FollowTarget)
{
	UWorld* World = GetWorld();
	UMassEntitySubsystem* MassSubsystem = World ? World->GetSubsystem<UMassEntitySubsystem>() : nullptr;
	FMassEntityManager* EntityManager = MassSubsystem ? &MassSubsystem->GetMutableEntityManager() : nullptr;

	if (!EntityManager) return;

	ATransportUnit* Transporter = Cast<ATransportUnit>(FollowTarget);
	bool bTargetIsTransporter = Transporter && Transporter->IsATransporter;
	bool bAnyUnitTagged = false;

	for (AUnitBase* Unit : Units)
	{
		if (!Unit || !Unit->MassActorBindingComponent) continue;

	
		const FMassEntityHandle UnitHandle = Unit->MassActorBindingComponent->GetMassEntityHandle();
			/*if (EntityManager->IsEntityValid(UnitHandle))
			{
				// Clear any existing transport tag as we are issuing a new command
				EntityManager->RemoveTagFromEntity(UnitHandle, FMassTransportProcessorActiveTag::StaticStruct());
				//EntityManager->Defer().RemoveTag<FMassTransportProcessorActiveTag>(UnitHandle);
			}*/

		bool bShouldApplyToUnit = false;
		if (bTargetIsTransporter && Unit->CanBeTransported)
		{
			// Check space and transport IDs
			if ((Transporter->CurrentUnitsLoaded + Unit->UnitSpaceNeeded) <= Transporter->MaxTransportUnits)
			{
				if (Transporter->TransportId == 0 || Unit->TransportId == 0 || Transporter->TransportId == Unit->TransportId)
				{
					bShouldApplyToUnit = true;
				}
			}
		}

		// Repair-specific logic: only allow loading if target is full health OR unit is already in repair state.
		// FIX: only suppress if the target is also REALLY repairable (CanBeRepaired). Without this
		// condition the transport tag was wrongly removed for a NON-repairable but damaged building
		// -> the worker followed but was never loaded. The bIsAlreadyRepairing branch
		// stays unchanged -> the two-click flow (first repair, load on click while repairing)
		// still works.
		if (Unit->CanRepair && FollowTarget && FollowTarget->CanBeRepaired)
		{
			const bool bFollowTargetHasMaxHealth = FollowTarget->Attributes && FollowTarget->Attributes->GetHealth() >= FollowTarget->Attributes->GetMaxHealth();
			const bool bIsAlreadyRepairing = DoesEntityHaveTag(*EntityManager, UnitHandle, FMassStateRepairTag::StaticStruct());

			if (!bFollowTargetHasMaxHealth && !bIsAlreadyRepairing)
			{
				bShouldApplyToUnit = false;
			}
		}

		if (bShouldApplyToUnit)
		{
			if (EntityManager->IsEntityValid(UnitHandle))
			{
				// FIX: Use Defer().AddTag<T> instead of synchronous AddTagToEntity
				EntityManager->Defer().AddTag<FMassTransportProcessorActiveTag>(UnitHandle);
				bAnyUnitTagged = true;
			}
		}
	}

	if (bAnyUnitTagged && bTargetIsTransporter)
	{
		// A flying dropship (LandsToLoad) stops and lands for the units sent into it.
		if (Transporter->LandsToLoad() && Transporter->GetUnitState() != UnitData::Casting)
		{
			SetUnitState_Replication(FollowTarget, 0);
		}
		Transporter->BeginLandForLoad(Units);
		const FMassEntityHandle TransporterHandle = Transporter->MassActorBindingComponent->GetMassEntityHandle();
		if (EntityManager->IsEntityValid(TransporterHandle))
		{
			EntityManager->Defer().AddTag<FMassTransportProcessorActiveTag>(TransporterHandle);
			if (FMassTransportFragment* TransportFrag = EntityManager->GetFragmentDataPtr<FMassTransportFragment>(TransporterHandle))
			{
				TransportFrag->DeactivationTimer = 0.f;
			}
		}
	}
}

bool ACustomControllerBase::TryHandleFollowOnRightClick(const FHitResult& HitPawn)
{
	// Use the same fallback as the left-click selection (see
	// GetSelectableHitUnderCursor): first the unit that UMassUnitHoverProcessor has already
	// marked anyway.
	//
	// WHAT FOR: the processor checks the mouse ray at 10 Hz GEOMETRICALLY against capsule or box of every
	// Mass unit - completely without collision. Whoever only evaluates the pawn trace here needs a
	// collision shape on every unit just so a right-click hits it. With the fallback the
	// unit parents can be on NoCollision; collision is then only needed by whoever
	// really uses it - e.g. a hero unit that should trigger a MapSwitchActor.
	//
	// The ground point of the original trace is preserved: ground-targeting branches further below
	// read Location, and that should point to the unit on a unit hit, otherwise to the ground.
	FHitResult ResolvedHit = HitPawn;
	if (AUnitBase* HoveredMarked = HoveredUnit.Get())
	{
		if (IsValid(HoveredMarked))
		{
			ResolvedHit.HitObjectHandle = FActorInstanceHandle(HoveredMarked);
			ResolvedHit.Location = HoveredMarked->GetActorLocation();
			ResolvedHit.ImpactPoint = ResolvedHit.Location;
			ResolvedHit.bBlockingHit = true;
		}
	}


	// If we clicked on a unit while having a selection, assign follow or attack and early return
	if (SelectedUnits.Num() > 0 && ResolvedHit.bBlockingHit)
	{
		// Own construction sites: no following (the click belongs to the building plot). Enemy ones: attack.
		const AConstructionUnit* HitSite = Cast<AConstructionUnit>(ResolvedHit.GetActor());
		if (!HitSite || HitSite->TeamId != SelectableTeamId)
		{
			if (AUnitBase* HitUnit = GetUnitFromHitResult(ResolvedHit))
			{
				const bool bFriendly = (HitUnit->TeamId == SelectableTeamId);
				if (bFriendly)
				{
					Server_SetUnitsFollowTarget(SelectedUnits, HitUnit);

						// #2 Local instant follow prediction (client): set FollowUnit now so SyncAITarget writes
						// FriendlyTargetEntity THIS frame instead of waiting ~0.5s for FollowUnit to replicate, and
						// drop any lingering move prediction so the unit doesn't keep heading to its old target during
						// the gap (the "server follows, client goes elsewhere" symptom). Replicated FollowUnit +
						// SyncAITarget stay the authoritative confirmation (Fix #1, already present).
						if (!HasAuthority())
						{
							if (UMassEntitySubsystem* MassSub = GetWorld() ? GetWorld()->GetSubsystem<UMassEntitySubsystem>() : nullptr)
							{
								FMassEntityManager& EM = MassSub->GetMutableEntityManager();
								const FMassEntityHandle TgtH = HitUnit->MassActorBindingComponent ? HitUnit->MassActorBindingComponent->GetMassEntityHandle() : FMassEntityHandle();
								for (AUnitBase* U : SelectedUnits)
								{
									if (!U || U == HitUnit || !U->MassActorBindingComponent) continue;
									U->FollowUnit = HitUnit;
									const FMassEntityHandle H = U->MassActorBindingComponent->GetMassEntityHandle();
									if (!EM.IsEntityValid(H)) continue;
									if (FMassAITargetFragment* AIT = EM.GetFragmentDataPtr<FMassAITargetFragment>(H))
									{
										if (EM.IsEntityActive(TgtH))
										{
											AIT->FriendlyTargetEntity = TgtH;
											AIT->LastKnownFriendlyLocation = HitUnit->GetMassActorLocation();
										}
									}
									if (FMassClientPredictionFragment* Pred = EM.GetFragmentDataPtr<FMassClientPredictionFragment>(H))
									{
										//Pred->bHasData = false; // drop stale move prediction so follow takes over
									}
								}
							}
						}
					return true;
				}
				else
				{
					// If it's an enemy unit, issue an attack command (chase/focus logic)
					TArray<FVector> Locations;
					for (int32 i = 0; i < SelectedUnits.Num(); ++i)
					{
						Locations.Add(ResolvedHit.Location);
					}
					LeftClickAttackMass(SelectedUnits, Locations, false, HitUnit);

					// Play attack sound if available
					if (AttackSound)
					{
						UGameplayStatics::PlaySound2D(this, AttackSound, GetSoundMultiplier());
					}

					return true;
				}
			}
		}
	}
	
	if (SelectedUnits.Num() > 0)
	{
		Server_SetUnitsFollowTarget(SelectedUnits, nullptr);
	}
	
	return false;
}
