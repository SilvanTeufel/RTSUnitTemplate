// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AControllerBase: move/attack/run orders, run-location traces, Dijkstra (split from ControllerBase.cpp, 22.12.2026 - no logic change).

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


void AControllerBase::LeftClickAMoveUEPF_Implementation(AUnitBase* Unit, FVector Location)
{
	// Spectators may select but not command (see IsSpectatorController).
	if (IsSpectatorController()) return;

	if (!Unit) return;

	if (Unit->IsAnyAbilityActive())
	{
		if (Unit->CurrentSnapshot.AbilityClass)
		{
			UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
			if (AbilityCDO && !AbilityCDO->AbilityCanBeCanceled) return;
		}

		CancelCurrentAbility(Unit);
	}
	
	SetUnitState_Replication(Unit,1);
	MoveToLocationUEPathFinding(Unit, Location);
	Unit->SetRdyForTransport(false);
}

void AControllerBase::LeftClickAMove_Implementation(AUnitBase* Unit, FVector Location)
{
	// Spectators may select but not command (see IsSpectatorController).
	if (IsSpectatorController()) return;

	if (!Unit) return;

	if (Unit->IsAnyAbilityActive())
	{
		if (Unit->CurrentSnapshot.AbilityClass)
		{
			UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
			if (AbilityCDO && !AbilityCDO->AbilityCanBeCanceled) return;
		}

		CancelCurrentAbility(Unit);
	}
	
	SetUnitState_Replication(Unit,1);
	Unit->RunLocationArray.Empty();
	Unit->RunLocationArrayIterator = 0;
	SetRunLocation(Unit, Location);
	Unit->SetRdyForTransport(false);
}


void AControllerBase::LeftClickAttack_Implementation(AUnitBase* Unit, FVector Location, AUnitBase* TargetUnit)
{
	// Spectators may select but not command (see IsSpectatorController).
	if (IsSpectatorController()) return;

	if (Unit && Unit->UnitState != UnitData::Dead) {
	
		// The target resolved by the client takes precedence - see the parameter in the header. Only if
		// none came along does it stick to the old trace; that one however reads the server's cursor
		// here and is therefore only usable in single player or on the host.
		FHitResult Hit_Pawn;
		if (!TargetUnit)
		{
			GetHitResultUnderCursor(ECollisionChannel::ECC_Pawn, false, Hit_Pawn);
		}

		if (TargetUnit || Hit_Pawn.bBlockingHit)
		{
			AUnitBase* UnitBase = TargetUnit ? TargetUnit : Cast<AUnitBase>(Hit_Pawn.GetActor());
					
			if(UnitBase && !UnitBase->TeamId)
			{
				/// Focus Enemy Units ///
				Unit->UnitToChase = UnitBase;
				Unit->SetRdyForTransport(false);
				SetUnitState_Replication(Unit, 3);
				
			}else if(UseUnrealEnginePathFinding)
			{
					
				if (Unit && Unit->UnitState != UnitData::Dead)
				{
					LeftClickAMoveUEPF(Unit, Location);
				}
					
			}else
			{
				LeftClickAMove(Unit, Location);
			}
		}else if(UseUnrealEnginePathFinding)
		{
			if (Unit &&Unit->UnitState != UnitData::Dead)
			{
				/// A-Move Units ///
				LeftClickAMoveUEPF(Unit, Location);
			}
					
		}
			
	}
}


void AControllerBase::FireAbilityMouseHit_Implementation(AUnitBase* Unit, const FHitResult& InHitResult)
{
	// Spectators may select but not command (see IsSpectatorController).
	if (IsSpectatorController()) return;

	if (Unit)
	{
		if (AGASUnit* GASUnit = Cast<AGASUnit>(Unit))
		{
			// Use separate throttle for mouse hits to avoid blocking new activations
			if (!IsLocalController() && GetWorld()->GetTimeSeconds() - GASUnit->LastMouseHitRequestTime < GASUnit->AbilityReactivationThrottle)
			{
				return;
			}
			GASUnit->LastMouseHitRequestTime = GetWorld()->GetTimeSeconds();

			// The same constraint as for the target marker: bTargetLandscapeOnly pulls the click point
			// vertically onto the terrain. Without it the marker shows the ground, but the landing is
			// on the roof of the unit the mouse was over.
			FHitResult GoalLocation = InHitResult;
			if (AExtendedControllerBase* ExtPC = Cast<AExtendedControllerBase>(this))
			{
				if (Unit->CurrentSnapshot.AbilityClass)
				{
					if (const UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>())
					{
						FVector OnGround;
						if (AbilityCDO->bTargetLandscapeOnly && ExtPC->SnapPointToLandscape(InHitResult.Location, OnGround))
						{
							GoalLocation.Location = OnGround;
							GoalLocation.ImpactPoint = OnGround;
						}
					}
				}
			}
			GASUnit->FireMouseHitAbility(GoalLocation);
		}
	}
}

void AControllerBase::LeftClickSelect_Implementation()
{
	FHitResult Hit_IPoint;
	GetHitResultUnderCursor(ECollisionChannel::ECC_Visibility, false, Hit_IPoint);

	bool Deselect = true;
	for (int32 i = 0; i < SelectedUnits.Num(); i++)
	{
		if(SelectedUnits[i])
		{
			if (SelectedUnits[i]->IsAnyAbilityActive())
			{
				if (AGASUnit* GASUnit = Cast<AGASUnit>(SelectedUnits[i]))
				{
					// Client-side throttle to ensure consistency between host and client
					if (GetWorld()->GetTimeSeconds() - GASUnit->LastMouseHitRequestTime < GASUnit->AbilityReactivationThrottle)
					{
						Deselect = false;
						continue;
					}
					GASUnit->LastMouseHitRequestTime = GetWorld()->GetTimeSeconds();
				}
				FireAbilityMouseHit(SelectedUnits[i], Hit_IPoint);
				Deselect = false;
			}else
			{
				SelectedUnits[i]->SetDeselected();
			}
		}
	}

	if (Deselect)
		SelectedUnits.Empty();

}

void AControllerBase::SetRunLocation_Implementation(AUnitBase* Unit, const FVector& DestinationLocation)
{
	Unit->SetRunLocation(DestinationLocation);
}

void AControllerBase::MoveToLocationUEPathFinding_Implementation(AUnitBase* Unit, const FVector& DestinationLocation)
{
	
	if(!HasAuthority())
	{
		return;
	}
	
	if (!Unit)
	{
		return;
	}


	// Enable avoidance on the movement component
	UCharacterMovementComponent* MovementComp = Unit->GetCharacterMovement();

	if (!MovementComp)
	{
		return;
	}

	

	// Check if we have a valid AI controller for the unit
	AAIController* AIController = Cast<AAIController>(Unit->GetController());
	if (!AIController)
	{
		return;
	}

	// Check if we have a valid navigation system
	UNavigationSystemV1* NavSystem = UNavigationSystemV1::GetCurrent(GetWorld());
	if (!NavSystem)
	{
		return;
	}

	// Workaround because avoidance is not working.
	// Do a LineTrace to the Destination. If the Linetrace hits a Pawn then:
	// Start a Timer which executes the rest of the code NavPath + MoveRequest in 3 Seconds.
	// Calc a new Calculation 90° to the Location of the Destionation
	// and Execute the Rest of the Code with the Calculated Location
	
		
	SetRunLocation(Unit, DestinationLocation);
	Unit->UEPathfindingUsed = true;
	Unit->SetUEPathfinding = true;
	// Move the unit to the destination location using the navigation system
	/*
	FAIMoveRequest MoveRequest;
	MoveRequest.SetGoalLocation(DestinationLocation);
	MoveRequest.SetAcceptanceRadius(5.0f); // Set an acceptance radius for reaching the destination
	MoveRequest.SetUsePathfinding(true); // Ensure pathfinding is used
	MoveRequest.SetCanStrafe(false); // Example setting, adjust as needed
	MoveRequest.SetAllowPartialPath(false); // Example setting, adjust as needed


	FNavPathSharedPtr NavPath;
	
	AIController->MoveTo(MoveRequest, &NavPath);
	
	if(NavPath)
	{
		FNavMeshPath* NavMeshPath = NavPath->CastPath<FNavMeshPath>();
		if (NavMeshPath)
		{
			NavMeshPath->OffsetFromCorners(UEPathfindingCornerOffset);
		}
	}
	*/
}

void AControllerBase::SetUnitState_Multi_Implementation(AUnitBase* Unit, int State)
{
	if(Unit)
		switch (State)
		{
	case 0:
		Unit->SetUnitState(UnitData::Idle);
			break;

	case 1:
		Unit->SetUnitState(UnitData::Run);
			break;

	case 2:
		Unit->SetUnitState(UnitData::Attack);
			break;
		
	case 3:
		Unit->SetUnitState(UnitData::Chase);
			break;
			// ... other cases

	default:
		// Handle invalid state
			break;
		}
}

void AControllerBase::SetUnitState_Replication_Implementation(AUnitBase* Unit, int State)
{

	if(Unit)
	switch (State)
	{
	case 0:
		Unit->SetUnitState(UnitData::Idle);
		break;

	case 1:
		Unit->SetUnitState(UnitData::Run);
		break;

	case 2:
		Unit->SetUnitState(UnitData::Attack);
		break;
		
	case 3:
		Unit->SetUnitState(UnitData::Chase);
		break;
		// ... other cases

		default:
			// Handle invalid state
			break;
	}
}

void AControllerBase::SetToggleUnitDetection_Implementation(AUnitBase* Unit, bool State)
{
	Unit->SetToggleUnitDetection(State);
	//Unit->UnitsToChase.Empty();
	//Unit->UnitToChase = nullptr;
}
void AControllerBase::RightClickRunShift_Implementation(AUnitBase* Unit, FVector Location)
{
	if (IsSpectatorController()) return; // Spectators may select, not command (IsSpectatorController).
	if (!Unit) return;

	if (Unit->IsAnyAbilityActive())
	{
		if (Unit->CurrentSnapshot.AbilityClass)
		{
			UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
			if (AbilityCDO && !AbilityCDO->AbilityCanBeCanceled) return;
		}
		CancelCurrentAbility(Unit);
	}

	// Queue waypoint via Mass fragment for Mass units
	if (Unit->bIsMassUnit)
	{
		if (UMassEntitySubsystem* MassSubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>())
		{
			FMassEntityManager& EntityManager = MassSubsystem->GetMutableEntityManager();
			const FMassEntityHandle EHandle = Unit->MassActorBindingComponent ? Unit->MassActorBindingComponent->GetMassEntityHandle() : FMassEntityHandle();
			if (EntityManager.IsEntityValid(EHandle))
			{
				if (FMassUnitPathFragment* PathFrag = EntityManager.GetFragmentDataPtr<FMassUnitPathFragment>(EHandle))
				{
					if (PathFrag->Waypoints.Num() < 10)
					{
						PathFrag->Waypoints.Add(Location);
						PathFrag->bIgnoreEnemiesDuringPath = true;
						PathFrag->bAttackMoveDuringPath = false;
						PathFrag->bAttackToggled = false;
						EntityManager.Defer().RemoveTag<FMassStateDetectTag>(EHandle);
					}
					else
					{
					}
				}
			}
		}
		// Ensure state switches to Run (batch will set MoveTarget for first point if needed)
		SetUnitState_Replication(Unit, 1);
		Unit->SetToggleUnitDetection(false);
		return;
	}

	// Fallback for non-mass units: keep legacy immediate run behavior
	SetRunLocation(Unit, Location);
	Unit->UEPathfindingUsed = false;
	SetUnitState_Replication(Unit, 1);
	Unit->SetToggleUnitDetection(false);
}

void AControllerBase::RightClickRunUEPF_Implementation(AUnitBase* Unit, FVector Location, bool CancelAbility)
{
	// Spectators may select but not command (see IsSpectatorController).
	if (IsSpectatorController()) return;

	if (!Unit) return;
	
	if (Unit->IsAnyAbilityActive())
	{
		if (Unit->CurrentSnapshot.AbilityClass)
		{
			UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
			if (AbilityCDO && !AbilityCDO->AbilityCanBeCanceled) return;
		}

		if (CancelAbility) CancelCurrentAbility(Unit);
	}
	
	MoveToLocationUEPathFinding(Unit, Location);
	SetUnitState_Replication(Unit, 1);
	SetToggleUnitDetection(Unit, false);
	Unit->SetRdyForTransport(false);
}

void AControllerBase::RightClickRunDijkstraPF_Implementation(AUnitBase* Unit, FVector Location, int Counter)
{
	// Spectators may select but not command (see IsSpectatorController).
	if (IsSpectatorController()) return;


	if (!Unit) return;

	if (Unit->IsAnyAbilityActive())
	{
		if (Unit->CurrentSnapshot.AbilityClass)
		{
			UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
			if (AbilityCDO && !AbilityCDO->AbilityCanBeCanceled) return;
		}

		CancelCurrentAbility(Unit);
	}
	
	TArray<FPathPoint> PathPoints;

	FVector UnitLocation = Unit->GetMassActorLocation();
	
	if(Unit->GetUnitState() != UnitData::Run)
		Unit->SetWalkSpeed(0.f);

	Unit->UEPathfindingUsed = false;
	SetUnitState_Replication(Unit,1);
	Unit->RunLocationArray.Empty();
	Unit->RunLocationArrayIterator = 0;
	SetRunLocation(Unit, Location);
	Unit->SetToggleUnitDetection(false);
	Unit->SetRdyForTransport(false);

	float Range = FVector::Dist(UnitLocation, Location);
 
	if(!HUDBase->DisablePathFindingOnFriendly && Range >= HUDBase->RangeThreshold && !HUDBase->IsLocationInNoPathFindingAreas(Location))
		SetRunLocationUseDijkstra(Location, UnitLocation, SelectedUnits, PathPoints, Counter);
}
static TAutoConsoleVariable<int32> CVarRTS_TraceRunComplex(
	TEXT("RTS.TraceRunComplex"),
	0,
	TEXT("Bodenspur des Bewegungsbefehls gegen die KOMPLEXE Kollision fuehren (1) oder die einfache (0). ")
	TEXT("Die komplexe Stufe kostete gemessen ein Vielfaches; 0 ist die Vorgabe."),
	ECVF_Default);

void AControllerBase::UpdateTraceIgnoreList()
{
	UWorld* WorldPtr = GetWorld();
	if (!WorldPtr)
	{
		return;
	}

	const uint64 Image = GFrameCounter;
	if (TraceIgnoreListFrame == Image && TraceIgnoredActors.Num() > 0)
	{
		return;   // Already built in this frame.
	}

	TraceIgnoredActors.Reset();
	for (TActorIterator<AWorkArea> It(WorldPtr); It; ++It)
	{
		TraceIgnoredActors.Add(*It);
	}

	// The units are DELIBERATELY NOT in here anymore.
	//
	// The trace runs via LineTraceSingleByObjectType with only ECC_WorldStatic.
	// Units carry ECC_Pawn (AUnitBase constructor), so this query cannot
	// hit them at all - ignoring them was ineffective and still expensive: every
	// single trace had to check its hit candidates against all 510 entries, and the
	// trace runs once PER UNIT. Measured on 17.09.2026 on LevelSix with 510 units:
	// 212-248 ms just for the ground traces of a single right click, versus 1-2 ms
	// for the grid computation and 0.5 ms for everything else.
	TraceIgnoreListFrame = Image;
}

FVector AControllerBase::TraceRunLocation(FVector RunLocation, bool& HitNavModifier)
{
    // Setup trace start and end positions. A 2000-unit trace (1000 up, 1000 down) is robust.
    FVector TraceStart = RunLocation + FVector(0, 0, 1000.0f);
    FVector TraceEnd = RunLocation - FVector(0, 0, 1000.0f);

    // --- SETUP FOR OBJECT QUERY ---
    // This is the core change. We specify WHICH KINDS of objects we want to hit.
    FCollisionObjectQueryParams ObjectQueryParams;
    ObjectQueryParams.AddObjectTypesToQuery(ECC_WorldStatic);          // For Landscape, static meshes, etc.
   // ObjectQueryParams.AddObjectTypesToQuery(COLLISION_NAVMODIFIER);   // For our custom NavModifier volumes.
    // ---

    FCollisionQueryParams QueryParams;
    // Switchable via a CVar because the difference only shows on the landscape: there the
    // complex collision is the high-resolution heightfield level and costs a
    // multiple of the simple one. Default off - see the measurement in UpdateTraceIgnoreList().
    QueryParams.bTraceComplex = (CVarRTS_TraceRunComplex.GetValueOnAnyThread() != 0);

    // The list is built at most once per frame - see UpdateTraceIgnoreList().
    // Previously there were two TActorIterator loops here that walked the entire actor list of
    // the world on each of the 510 calls of a right click.
    UpdateTraceIgnoreList();
    QueryParams.AddIgnoredActors(TraceIgnoredActors);

    FHitResult HitResult;

    // Perform the trace using LineTraceSingleByObject with our combined object query.
    if (GetWorld()->LineTraceSingleByObjectType(HitResult, TraceStart, TraceEnd, ObjectQueryParams, QueryParams))
    {
        // The trace hit something. Set the location to the impact point.
        RunLocation = HitResult.ImpactPoint;

        // Now, we must identify WHAT we hit.
        ANavModifierVolume* NavModifierVolume = Cast<ANavModifierVolume>(HitResult.GetActor());
        if (NavModifierVolume)
        {
           // SUCCESS: We hit our specific volume.
           //UE_LOG(LogRTSController, Warning, TEXT("TraceRunLocation successfully hit a NavModifierVolume: %s"), *NavModifierVolume->GetName());
           HitNavModifier = true;
        }
        else
        {
           // The cast failed, so it must be a WorldStatic object (Landscape, etc.).
           //UE_LOG(LogRTSController, Log, TEXT("TraceRunLocation hit a WorldStatic object: %s"), *HitResult.GetActor()->GetName());
           HitNavModifier = false;
        }

        // Optional: Draw a debug line to see the successful trace
        //DrawDebugLine(GetWorld(), TraceStart, HitResult.ImpactPoint, FColor::Green, false, 4.0f, 0, 1.0f);
    }
    else
    {
        // The trace hit nothing (e.g., traced into an empty sky or pit).
        // The original RunLocation is returned, and HitNavModifier is false.
        HitNavModifier = false;
        //UE_LOG(LogRTSController, Warning, TEXT("TraceRunLocation failed to hit any valid object."));

        // Optional: Draw a debug line to see the failed trace
        //DrawDebugLine(GetWorld(), TraceStart, TraceEnd, FColor::Red, false, 4.0f, 0, 1.0f);
    }

    return RunLocation;
}

bool AControllerBase::IsLocationInDirtyArea(const FVector& Location) const
{
	UWorld* World = GetWorld();
	if (!World) return false;

	const UNavigationSystemV1* NavSys = FNavigationSystem::GetCurrent<UNavigationSystemV1>(World);
	if (!NavSys) return false;

	FNavLocation NavLoc;
	if (!NavSys->ProjectPointToNavigation(Location, NavLoc, FVector(10.f, 10.f, 100.f)))
	{
		return false; // separate "not on navmesh" handling lives at call sites
	}

	const ANavigationData* NavData = NavSys->GetNavDataForProps(FNavAgentProperties());
	const ARecastNavMesh* Recast = Cast<ARecastNavMesh>(NavData);
	if (!Recast)
	{
		return false;
	}

	const uint32 PolyAreaID = Recast->GetPolyAreaID(NavLoc.NodeRef);
	const UClass* PolyAreaClass = Recast->GetAreaClass(PolyAreaID);
	return PolyAreaClass && PolyAreaClass->IsChildOf(UNavArea_Obstacle::StaticClass());
}

/*
FVector AControllerBase::TraceRunLocation(FVector RunLocation, bool& HitNavModifier)
{
	// Setup trace start and end positions (adjust as needed).
	FVector TraceStart = RunLocation + FVector(0, 0, 1000);
	FVector TraceEnd = RunLocation - FVector(0, 0, 1000);

	FCollisionQueryParams QueryParams;
	
	// Add all AWorkArea actors to the ignore list.
	for (TActorIterator<AWorkArea> It(GetWorld()); It; ++It)
	{
		QueryParams.AddIgnoredActor(*It);
	}

	// Add all AUnitBase actors to the ignore list.
	for (TActorIterator<AUnitBase> It(GetWorld()); It; ++It)
	{
		QueryParams.AddIgnoredActor(*It);
	}

	FHitResult HitResult;
	QueryParams.bTraceComplex = true;
	
	if (GetWorld()->LineTraceSingleByChannel(HitResult, TraceStart, TraceEnd, ECC_Visibility, QueryParams))
	{
		// Set NewWPLocation to the impact point from the trace.
		RunLocation = HitResult.ImpactPoint;

		ANavModifierVolume* NavModifierVolume = Cast<ANavModifierVolume>(HitResult.GetActor());
		if (NavModifierVolume)
		{
			HitNavModifier = true;
		}
		else
		{
			HitNavModifier = false;
		}
	}

	return RunLocation;
}
*/

void AControllerBase::RunUnitsAndSetWaypoints(FHitResult Hit)
{
	int32 NumUnits = SelectedUnits.Num();
	//int32 GridSize = FMath::CeilToInt(FMath::Sqrt((float)NumUnits));
	const int32 GridSize = ComputeGridSize(NumUnits);
	AWaypoint* BWaypoint = nullptr;

	bool PlayWaypointSound = false;
	bool PlayRunSound = false;
	
	TArray<AUnitBase*> BuildingUnits;
	TArray<FVector>    BuildingLocs;

	for (int32 i = 0; i < SelectedUnits.Num(); i++) {
		if (SelectedUnits[i] != CameraUnitWithTag)
		if (SelectedUnits[i] && SelectedUnits[i]->UnitState != UnitData::Dead) {
			
			//FVector RunLocation = Hit.Location + FVector(i / 2 * 100, i % 2 * 100, 0.f);
			int32 Row = i / GridSize;     // Row index
			int32 Col = i % GridSize;     // Column index

			//FVector RunLocation = Hit.Location + FVector(Col * 100, Row * 100, 0.f);  // Adjust x and y positions equally for a square grid
			FVector RunLocation = Hit.Location + CalculateGridOffset(Row, Col);

			bool HitNavModifier;
			RunLocation = TraceRunLocation(RunLocation, HitNavModifier);
			if (HitNavModifier) continue;
			// If dirty, adjust to nearest projected non-dirty point instead of skipping
			// if (IsLocationInDirtyArea(RunLocation))
			{
				if (UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(GetWorld()))
				{
					FNavLocation CenterNav;
					bool bOnNav = NavSys->ProjectPointToNavigation(RunLocation, CenterNav, FVector(600.f, 600.f, 5000.f));
					bool bAdjusted = false;
					if (bOnNav)
					{
						static const float Radii[] = {150.f, 300.f, 600.f, 900.f};
						static const int32 Slices = 12;
						for (float R : Radii)
						{
							for (int32 s = 0; s < Slices; ++s)
							{
								const float Angle = (2 * PI) * (float(s) / float(Slices));
								const FVector Candidate = RunLocation + FVector(FMath::Cos(Angle), FMath::Sin(Angle), 0.f) * R;
								FNavLocation CandNav;
								if (NavSys->ProjectPointToNavigation(Candidate, CandNav, FVector(600.f, 600.f, 5000.f)))
								{
									// Accept first projected candidate that is not marked as obstacle area
									const ANavigationData* NavData = NavSys->GetNavDataForProps(FNavAgentProperties());
									if (const ARecastNavMesh* Recast = Cast<ARecastNavMesh>(NavData))
									{
										const uint32 AreaID = Recast->GetPolyAreaID(CandNav.NodeRef);
										const UClass* AreaClass = Recast->GetAreaClass(AreaID);
										if (!(AreaClass && AreaClass->IsChildOf(UNavArea_Obstacle::StaticClass())))
										{
											RunLocation = CandNav.Location;
											bAdjusted = true;
											break;
										}
									}
								}
							}
							if (bAdjusted == false)
							{
								continue; // give up this slot
							}
						}
					}
					else
					{
						continue; // cannot project at all
					}
				}
			}
			
			ABuildingBase* BuildingBase = (SelectedUnits[i] && SelectedUnits[i]->bIsBuilding) ? static_cast<ABuildingBase*>(SelectedUnits[i]) : nullptr;
			if (BuildingBase && !BuildingBase->CanMove)
			{
				BuildingUnits.Add(SelectedUnits[i]);
				BuildingLocs.Add(RunLocation);
				if (BuildingBase->HasWaypoint) PlayWaypointSound = true;
			}
			else if (IsShiftPressed) {
				DrawCircleAtLocation(GetWorld(), RunLocation, FColor::Green);
				RightClickRunShift(SelectedUnits[i], RunLocation); // _Implementation
				PlayRunSound = true;
			}else if(UseUnrealEnginePathFinding)
			{
				DrawCircleAtLocation(GetWorld(), RunLocation, FColor::Green);
				RightClickRunUEPF(SelectedUnits[i], RunLocation, true); // _Implementation
				PlayRunSound = true;
			}
			else {
				DrawCircleAtLocation(GetWorld(), RunLocation, FColor::Green);
				RightClickRunDijkstraPF(SelectedUnits[i], RunLocation, i); // _Implementation
				PlayRunSound = true;
			}
		}
	}

	if (BuildingUnits.Num() > 0)
	{
		Server_Batch_SetBuildingWaypoints(BuildingLocs, BuildingUnits);
	}

	if (WaypointSound && PlayWaypointSound)
	{
		UGameplayStatics::PlaySound2D(this, WaypointSound, GetSoundMultiplier());
	}

	if (RunSound && PlayRunSound)
	{
		const float CurrentTime = GetWorld()->GetTimeSeconds();
		if (CurrentTime - LastRunSoundTime >= RunSoundDelayTime) // Check if 3 seconds have passed
		{
			UGameplayStatics::PlaySound2D(this, RunSound, GetSoundMultiplier());
			LastRunSoundTime = CurrentTime; // Update the timestamp
		}
	}
}

void AControllerBase::SetRunLocationUseDijkstra(FVector HitLocation, FVector UnitLocation, TArray <AUnitBase*> Units, TArray<FPathPoint>& PathPoints, int i)
{
	HUDBase->SetNextDijkstraTo(Units, HitLocation);
	FHitResult LineHit;
	FVector LineEndLocation = FVector(HitLocation.X, HitLocation.Y, HitLocation.Z+10.f);
	GetWorld()->LineTraceSingleByChannel(LineHit, UnitLocation, LineEndLocation, HUDBase->TraceChannelProperty, HUDBase->QueryParams);
	
	float ZDistance_B = abs(Units[i]->Next_DijkstraPMatrixes.CenterPoint.Z - HitLocation.Z);
		
	if(LineHit.bBlockingHit && Units[i]->Next_DijkstraPMatrixes.Matrix.Num())
	{
		if(i == 0 && HUDBase->UseDijkstraOnlyOnFirstUnit)
		{
			if(ZDistance_B > 150.f) HUDBase->SetDijkstraWithClosestZDistance(Units[i], HitLocation.Z);
			PathPoints = HUDBase->GetPathReUseDijkstra( Units[i]->Next_DijkstraPMatrixes.Matrix, HitLocation, UnitLocation);
		}

		if(!HUDBase->UseDijkstraOnlyOnFirstUnit)
		{
			if(ZDistance_B > 150.f) HUDBase->SetDijkstraWithClosestZDistance(Units[i], HitLocation.Z);
			PathPoints = HUDBase->GetPathReUseDijkstra( Units[i]->Next_DijkstraPMatrixes.Matrix, HitLocation, UnitLocation);
		}
					
		if(PathPoints.Num())
		{
			SetRunLocation(Units[i], PathPoints[0].Point + FVector(i / 2 * 50, i % 2 * 50, 0.f));		
			for(int k = 1; k < PathPoints.Num(); k++)
			{
				Units[i]->RunLocationArray.Add(PathPoints[k].Point);
			}
						
			Units[i]->RunLocationArray.Add(HitLocation + FVector(i / 2 * 50, i % 2 * 50, 0.f));
		}
	}
}

void AControllerBase::SetRunLocationUseDijkstraForAI(FVector HitLocation, FVector UnitLocation, TArray <AUnitBase*> Units, TArray<FPathPoint>& PathPoints, int i)
{
	FHitResult LineHit;
	FVector LineEndLocation = FVector(HitLocation.X, HitLocation.Y, HitLocation.Z+10.f);
	GetWorld()->LineTraceSingleByChannel(LineHit, UnitLocation, LineEndLocation, HUDBase->TraceChannelProperty, HUDBase->QueryParams);
		
	if(LineHit.bBlockingHit && Units[i]->Next_DijkstraPMatrixes.Matrix.Num())
	{
		
		PathPoints = HUDBase->GetPathReUseDijkstra( Units[i]->Next_DijkstraPMatrixes.Matrix, HitLocation, UnitLocation);
					
		if(PathPoints.Num())
		{
			SetRunLocation(Units[i], PathPoints[0].Point);			
			for(int k = 1; k < PathPoints.Num(); k++)
			{
				Units[i]->RunLocationArray.Add(PathPoints[k].Point);
			}
						
			Units[i]->RunLocationArray.Add(HitLocation);
			Units[i]->FollowPath = true;
		}
	}else
	{
		Units[i]->FollowPath = false;
	}
}
