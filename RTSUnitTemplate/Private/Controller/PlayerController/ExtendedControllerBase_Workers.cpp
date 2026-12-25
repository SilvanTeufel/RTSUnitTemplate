// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AExtendedControllerBase: worker/construction orders, transport loading, dragging units (split from ExtendedControllerBase.cpp, 22.12.2026 - no logic change).

#include "Controller/PlayerController/ExtendedControllerBase.h"
#include "Core/RTSLog.h"
#include "HAL/IConsoleManager.h"
#include "LandscapeProxy.h"
#include "System/RTSBeaconSubsystem.h"
#include "Controller/PlayerController/CameraControllerBase.h" // LUX-ANPASSUNG (16.08.2026): for the direct control exception for FMassStopWhileAimingTag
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
#include "NavigationData.h"   // FPathFindingQuery / IsPartial - only for the build site diagnostics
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


void AExtendedControllerBase::Server_SpawnExtensionConstructionUnit_Implementation(AUnitBase* Unit, AWorkArea* WA)
{
	if (!WA || !Unit) return;
	if (!WA->IsExtensionArea) return;
	
	UWorld* World = GetWorld();
	if (!World) return;

	if (WA->ConstructionUnitClass)
	{
 	// Determine desired yaw for extension based on WA position relative to the initiating Unit
	FRotator DesiredRot = WA->ServerMeshRotationBuilding;
	if (Unit)
	{
		const FVector UnitLoc = Unit->GetMassActorLocation();
		const FVector WLoc = WA->GetActorLocation();
		const FVector2D Delta2D(WLoc.X - UnitLoc.X, WLoc.Y - UnitLoc.Y);
		if (FMath::Abs(Delta2D.X) >= FMath::Abs(Delta2D.Y))
		{
			DesiredRot = FRotator(0.f, (Delta2D.X >= 0.f) ? 0.f : 180.f, 0.f);
		}
		else
		{
			DesiredRot = FRotator(0.f, (Delta2D.Y >= 0.f) ? 90.f : 270.f, 0.f);
		}
	}
	WA->ServerMeshRotationBuilding = DesiredRot;

		FVector CASpawnLoc = WA->GetActorLocation();
	const FTransform SpawnTM(DesiredRot, CASpawnLoc);
	AUnitBase* NewConstruction = World->SpawnActorDeferred<AUnitBase>(WA->ConstructionUnitClass, SpawnTM, nullptr, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
	if (NewConstruction)
	{
		NewConstruction->SetCharacterVisibility(false);
		// Ground trace at the area center to find floor Z
		FBox AreaBox = WA->Mesh ? WA->Mesh->Bounds.GetBox() : WA->GetComponentsBoundingBox(true);
		const FVector AreaSize = AreaBox.GetSize();
		FHitResult Hit;
		// Ground trace at the WA actor pivot — the same reference the finished building
		// spawns at — so site and building derive one GroundZ (mirrors the worker path).
		FVector Start = CASpawnLoc + FVector(0, 0, 10000.f);
		FVector End = CASpawnLoc - FVector(0, 0, 10000.f);
		FCollisionQueryParams Params;
		Params.AddIgnoredActor(WA);
		Params.AddIgnoredActor(NewConstruction);
		Params.AddIgnoredActor(Unit);
		bool bHit = GetWorld()->LineTraceSingleByChannel(Hit, Start, End, ECC_Visibility, Params);
		float GroundZ = bHit ? Hit.Location.Z : WA->GetActorLocation().Z;

		NewConstruction->FlyHeight = WA->GetActorLocation().Z - GroundZ;
		NewConstruction->TeamId = Unit->TeamId;

		// Ensure every runtime-spawned construction unit gets a unique UnitIndex on the server
		// (level-placed units are assigned in ARTSGameModeBase::FillUnitArrays).
		if (ARTSGameModeBase* GM = World->GetAuthGameMode<ARTSGameModeBase>())
		{
			if (NewConstruction->UnitIndex <= 0)
			{
				GM->AddUnitIndexAndAssignToAllUnitsArrayWithIndex(NewConstruction, INDEX_NONE, FUnitSpawnParameter());
			}
			else
			{
				// Make sure the unit is tracked by the authoritative unit list as well
				if (!GM->AllUnits.Contains(NewConstruction))
				{
					GM->AllUnits.Add(NewConstruction);
				}
			}
		}

		if (WA->BuildingClass)
		{
			if (ABuildingBase* BuildingCDO = WA->BuildingClass->GetDefaultObject<ABuildingBase>())
			{
				NewConstruction->DefaultAttributeEffect = BuildingCDO->DefaultAttributeEffect;
				// The building's talent effects too (see UUnitStateProcessor::HandleWorkerOrBuildingCastProgress).
				NewConstruction->StaminaInvestmentEffect = BuildingCDO->StaminaInvestmentEffect;
				NewConstruction->AttackPowerInvestmentEffect = BuildingCDO->AttackPowerInvestmentEffect;
				NewConstruction->WillpowerInvestmentEffect = BuildingCDO->WillpowerInvestmentEffect;
				NewConstruction->HasteInvestmentEffect = BuildingCDO->HasteInvestmentEffect;
				NewConstruction->ArmorInvestmentEffect = BuildingCDO->ArmorInvestmentEffect;
				NewConstruction->MagicResistanceInvestmentEffect = BuildingCDO->MagicResistanceInvestmentEffect;
			}
		}
		if (AConstructionUnit* CU = Cast<AConstructionUnit>(NewConstruction))
		{
			CU->Worker = Unit;
			CU->WorkArea = WA;
			CU->CastTime = WA->BuildTime;

			// Seed the HUD-indicator footprint from the finished building BEFORE
			// FinishSpawning, so the values ride in the initial spawn bunch to clients.
			CU->SeedIndicatorFootprint(WA);

			// Right after that and also BEFORE FinishSpawning: scale the construction site to the footprint
			// of the future building. Reads the values the line above sets.
			CU->ApplyBuildingFootprintScale(WA);

			if (CU->SetOffsetsDueToWorkAreaBounds && WA->Mesh)
			{
				const FBoxSphereBounds MeshBounds = WA->Mesh->CalcBounds(WA->Mesh->GetRelativeTransform());
				CU->DefaultOscOffsetA.Z = MeshBounds.Origin.Z - MeshBounds.BoxExtent.Z;
				CU->DefaultOscOffsetB.Z = MeshBounds.Origin.Z + MeshBounds.BoxExtent.Z;
			}
		}
		NewConstruction->ServerMeshRotation = DesiredRot;
		NewConstruction->FinishSpawning(SpawnTM);
		if (NewConstruction->AbilitySystemComponent)
		{
			NewConstruction->AbilitySystemComponent->InitAbilityActorInfo(NewConstruction, NewConstruction);
			NewConstruction->InitializeAttributes();
			
			// Start construction with minimal health/shield so it progresses over time
			if (NewConstruction->Attributes)
			{
				// As a fraction: the Mass binding resets the attributes to the building's full values later.
				NewConstruction->ApplySpawnHealthFraction(0.05f, 0.05f);
				NewConstruction->OpenHealthWidget = true;
				NewConstruction->bShowLevelOnly = false;
				NewConstruction->UpdateWidget();
			}
		}
		NewConstruction->SetMeshRotationServer();
		// Fit/ground-align and visuals same as before
			{
				FBox PreBox = NewConstruction->GetComponentsBoundingBox(true);
				FVector UnitSize = PreBox.GetSize();
				if (/* drones must NOT be area-fit-scaled: a large/non-uniform base scale applied after FinishSpawning with replication off races the client-side drone-param capture and destabilizes the orbiting ISM */ (!Cast<AConstructionUnit>(NewConstruction) || !Cast<AConstructionUnit>(NewConstruction)->DroneBehavior) && !UnitSize.IsNearlyZero(1e-3f) && AreaSize.X > KINDA_SMALL_NUMBER && AreaSize.Y > KINDA_SMALL_NUMBER)
				{
					const float Margin = 0.98f;
					const float ScaleX = (AreaSize.X * Margin) / FMath::Max(KINDA_SMALL_NUMBER, UnitSize.X);
					const float ScaleY = (AreaSize.Y * Margin) / FMath::Max(KINDA_SMALL_NUMBER, UnitSize.Y);
					const float ScaleZComp = (AreaSize.Z * Margin) / FMath::Max(KINDA_SMALL_NUMBER, UnitSize.Z);
					const float Uniform = FMath::Max(FMath::Min(ScaleX, ScaleY), 0.1f);
					FVector NewScale = NewConstruction->GetActorScale3D();
					NewScale.X = Uniform;
					NewScale.Y = Uniform;
					NewScale.Z = Uniform;
					if (AConstructionUnit* CU_ScaleCheck = Cast<AConstructionUnit>(NewConstruction))
					{
						if (CU_ScaleCheck->ScaleZ)
						{
							NewScale.Z = ScaleZComp;
						}
					}
					// Limits of the construction site (MinConstructionScale/MaxConstructionScale), as in BuildStateProcessor.
					FVector BuildScale = NewScale * 2.f * WA->ScaleConstructionUnit;
					if (const AConstructionUnit* LimitCU = Cast<AConstructionUnit>(NewConstruction))
					{
						BuildScale = LimitCU->ClampConstructionScale(BuildScale);
					}
					NewConstruction->SetActorScale3D(BuildScale);
				}
				else if (Cast<AConstructionUnit>(NewConstruction) && Cast<AConstructionUnit>(NewConstruction)->DroneBehavior && AreaSize.X > KINDA_SMALL_NUMBER && AreaSize.Y > KINDA_SMALL_NUMBER)
				{
					if (UCapsuleComponent* Capsule = Cast<AConstructionUnit>(NewConstruction)->GetCapsuleComponent())
					{
						const float CapMargin = 0.98f;
						const float NewRadius = FMath::Max(AreaSize.X, AreaSize.Y) * 0.5f * CapMargin;
						const float NewHalfHeight = FMath::Max(AreaSize.Z * 0.5f, NewRadius);
						Capsule->SetCapsuleSize(NewRadius, NewHalfHeight, true);
					}

					// Impact-VFX surface fix: the resized capsule is a large CIRCLE (radius = half the
					// WorkArea's LONGEST side). Projecting the projectile impact onto that circle put the VFX
					// ~100-500u off the actual (thin) wall mesh -- and because the drone's effective capsule
					// radius (GetScaledCapsuleRadius + AdditionalCapsuleRadius) came out NEGATIVE, the point
					// even flipped to the FAR side. Fix: give the drone CU a tagged BoxCollision component
					// matching the WorkArea mesh's ORIENTED bounds. ComputeImpactSurfaceXY then takes the box
					// branch, which clamps the impact onto the NEAREST wall face (correct side + wall shape).
					// Server-only is sufficient: the impact is computed server-side (MassProjectileImpactProcessor
					// -> HandleProjectileImpact is a Server RPC) and the final VFX position is multicast with the
					// baked location (FireEffectsAtLocation is NetMulticast). NoCollision so it never perturbs
					// the physics/projectile hit detection -- it's purely a geometry marker for the surface math.
					AConstructionUnit* DroneCU = Cast<AConstructionUnit>(NewConstruction);
					if (WA->Mesh)
					{
						FVector BoxHalfExtent(FMath::Max(AreaSize.X, 1.f) * 0.5f, FMath::Max(AreaSize.Y, 1.f) * 0.5f, FMath::Max(AreaSize.Z, 1.f) * 0.5f);
						FVector BoxWorldLoc = WA->Mesh->GetComponentLocation();
						const FRotator BoxWorldRot = WA->Mesh->GetComponentRotation();
						if (const UStaticMesh* WASM = WA->Mesh->GetStaticMesh())
						{
							const FBoxSphereBounds LocalB = WASM->GetBounds();
							BoxHalfExtent = LocalB.BoxExtent * WA->Mesh->GetComponentScale();
							BoxWorldLoc = WA->Mesh->GetComponentTransform().TransformPosition(LocalB.Origin);
						}
						if (UBoxComponent* ImpactBox = NewObject<UBoxComponent>(DroneCU))
						{
							ImpactBox->RegisterComponent();
							ImpactBox->AttachToComponent(DroneCU->GetRootComponent(), FAttachmentTransformRules::KeepWorldTransform);
							ImpactBox->SetBoxExtent(BoxHalfExtent, false);
							ImpactBox->SetWorldLocationAndRotation(BoxWorldLoc, BoxWorldRot);
							ImpactBox->SetCollisionEnabled(ECollisionEnabled::NoCollision);
							ImpactBox->ComponentTags.Add(AUnitBase::BoxCollisionTag);
							DroneCU->BoxCollisionComponent = ImpactBox;
						}
					}
				}

				// Recenter (was disabled here, making extension sites the one path that never
				// centered): anchor the VISUAL bounds on the WA actor pivot — the same reference
				// the finished building spawns at — mirroring the worker-build path
				// (UnitStateProcessor). Runs in the spawn frame, so the corrected location still
				// rides in the initial replication bunch. Drones stay exempt like the fit-scale
				// above: they never moved in this path before, and post-FinishSpawning transform
				// changes race the client-side drone-param capture.
				if (!Cast<AConstructionUnit>(NewConstruction) || !Cast<AConstructionUnit>(NewConstruction)->DroneBehavior)
				{
					AConstructionUnit::AlignConstructionToArea(NewConstruction, CASpawnLoc, GroundZ);
				}
			}
			if (AConstructionUnit* CU_Anim = Cast<AConstructionUnit>(NewConstruction))
			{
				if (!CU_Anim->DroneBehavior)
				{
					const float AnimDuration = WA->BuildTime * 0.95f;
					CU_Anim->MulticastStartRotateVisual(CU_Anim->DefaultRotateAxis, CU_Anim->DefaultRotateDegreesPerSecond, AnimDuration);
					CU_Anim->MulticastStartOscillateVisual(CU_Anim->DefaultOscOffsetA, CU_Anim->DefaultOscOffsetB, CU_Anim->DefaultOscillationCyclesPerSecond, AnimDuration);
					if (CU_Anim->bPulsateScaleDuringBuild)
					{
						CU_Anim->MulticastPulsateScale(CU_Anim->PulsateMinMultiplier, CU_Anim->PulsateMaxMultiplier, CU_Anim->PulsateTimeMinToMax, true);
					}
				}
			}
			// Reconcile the Mass base transform (PositionedTransform) to the final actor transform
				// and re-capture the ISM BaseOffset, mirroring the proven-stable normal WorkArea path
				// (UnitStateProcessor.cpp). Without this the drone's frozen base and captured BaseOffset
				// can stay stale/un-scaled on the client, so the orbiting ISM composes against a wrong
				// base. SyncTranslation does not move the actor; it only writes the current actor
				// loc/rot/scale into the transform fragment + PositionedTransform.
				NewConstruction->SyncTranslation();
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
				WA->ConstructionUnit = NewConstruction;
			WA->bConstructionUnitSpawned = true;
			NewConstruction->BuildArea = WA;
			if (AConstructionUnit* CU = Cast<AConstructionUnit>(NewConstruction))
			{
				// The CU's Mass entity may not be bound yet here (esp. on a ListenServer), so
				// SwitchEntityTagByState below can no-op; set the persistent state so the post-binding
				// UnitSpawned handler (UnitClientTagSyncProcessor) applies Casting once the entity is valid.
				CU->UnitState = UnitData::Casting;
				CU->UnitStatePlaceholder = UnitData::Idle;
				CU->StoredUnitState = UnitData::Casting;
				CU->SwitchEntityTagByState(UnitData::Casting, UnitData::Idle);

				// Extension builds are driven by THIS ConstructionUnit sitting in Casting (not via a GAS
				// ability), so it never receives the casting-watchdog tag the GAS path adds. Give it
				// FMassCastingFallbackTag so UCastingFallBackProcessor re-forces Casting each tick until the
				// cast completes (the processor self-removes the tag near completion), so the server "initial
				// kick" (Batch_KickUnits) stripping FMassStateCastingTag can't lock the site into Idle before
				// the cast finishes. Scoped to this path: server authority, extension WorkArea, CU-driven.
				if (CU->MassActorBindingComponent)
				{
					const FMassEntityHandle CUEntity = CU->MassActorBindingComponent->GetMassEntityHandle();
					if (CUEntity.IsValid())
					{
						if (UMassEntitySubsystem* MassSubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>())
						{
							MassSubsystem->GetMutableEntityManager().Defer().AddTag<FMassCastingFallbackTag>(CUEntity);
						}
					}
				}
			}
			
				if (!Unit->CurrentDraggedWorkArea)
				{
					return;
				}
				
					// Third and last assignment path that handed out a BuildArea raw. Like the other two it
					// has to give the deposit its slot back and register on the site, otherwise the node keeps
					// counting a worker that is off building an extension.
					if (AWorkingUnitBase* WorkerUnit = Cast<AWorkingUnitBase>(Unit))
					{
						WorkerUnit->ReleaseResourcePlace();
					}

					Unit->BuildArea = Unit->CurrentDraggedWorkArea;
					Unit->BuildArea->TeamId = Unit->TeamId;
					Unit->BuildArea->PlannedBuilding = true;
					Unit->BuildArea->ControlTimer = 0.f;
					if (AWorkingUnitBase* WorkerUnit = Cast<AWorkingUnitBase>(Unit))
					{
						Unit->BuildArea->AddWorkerToArray(WorkerUnit);
					}
					Unit->BuildArea->AddAreaToGroup();
					AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(RTSGameMode);

					if(ResourceGameMode && Unit->BuildArea->IsPaid)
					{
						ResourceGameMode->ModifyResource(EResourceType::Primary, Unit->TeamId, -Unit->BuildArea->ConstructionCost.PrimaryCost);
						ResourceGameMode->ModifyResource(EResourceType::Secondary, Unit->TeamId, -Unit->BuildArea->ConstructionCost.SecondaryCost);
						ResourceGameMode->ModifyResource(EResourceType::Tertiary, Unit->TeamId, -Unit->BuildArea->ConstructionCost.TertiaryCost);
						ResourceGameMode->ModifyResource(EResourceType::Rare, Unit->TeamId, -Unit->BuildArea->ConstructionCost.RareCost);
						ResourceGameMode->ModifyResource(EResourceType::Epic, Unit->TeamId, -Unit->BuildArea->ConstructionCost.EpicCost);
						ResourceGameMode->ModifyResource(EResourceType::Legendary, Unit->TeamId, -Unit->BuildArea->ConstructionCost.LegendaryCost);
					}
				 Unit->CurrentDraggedWorkArea = nullptr;
		}
	}
}

void AExtendedControllerBase::SendWorkerToWork_Implementation(AUnitBase* Worker)
{

	if (!Worker)
	{
		UE_LOG(LogRTSController, Error, TEXT("Worker is null! Cannot proceed."));
		return;
	}

	if (!Worker->CurrentDraggedWorkArea)
	{
		UE_LOG(LogRTSController, Error, TEXT("Worker->CurrentDraggedWorkArea is null! Cannot assign to Worker."));
		return;
	}
	
		// Switching to construction duty: give the deposit's mining slot back (see SendWorkerToWorkArea).
		Worker->ReleaseResourcePlace();

		Worker->BuildArea = Worker->CurrentDraggedWorkArea;
		Worker->BuildArea->TeamId = Worker->TeamId;
		Worker->BuildArea->PlannedBuilding = true;
		Worker->BuildArea->ControlTimer = 0.f;
		Worker->BuildArea->AddAreaToGroup();

		// PURE DIAGNOSTICS, no intervention - user items 2 and 4.
		//
		// The check set in DropWorkAreaForUnit (line ~5241 ff.) inspects exclusively the
		// BUILD SITE ITSELF: navmesh, slope, cliff proximity, no-build zone, resource proximity,
		// overlap. What it does NOT check is REACHABILITY from the worker. A site
		// can pass all checks and still lie on a navmesh island to which there is
		// no way - or the way has since been built over. These are two different
		// errors, and this line separates them:
		//   Ergebnis=Fehlgeschlagen -> no path at all (island / cut off)
		//   Ergebnis=Teilweise      -> path ends on the way, RemainingToSlot shows how far short
		//   Ergebnis=Voll           -> site is reachable, the problem lies elsewhere
		if (UWorld* DiagWorld = GetWorld())
		{
			if (UNavigationSystemV1* NavSys = FNavigationSystem::GetCurrent<UNavigationSystemV1>(DiagWorld))
			{
				const FVector FromPoint = Worker->GetMassActorLocation();
				const FVector After = Worker->BuildArea->GetActorLocation();
				if (const ANavigationData* NavData = NavSys->GetDefaultNavDataInstance())
				{
					FPathFindingQuery Query(nullptr, *NavData, FromPoint, After);
					Query.SetAllowPartialPaths(true);
					const FPathFindingResult ResultValue = NavSys->FindPathSync(Query, EPathFindingMode::Regular);

					const TCHAR* Pose = TEXT("Fehlgeschlagen");
					float RemainingToSlot = -1.f;
					if (ResultValue.IsSuccessful() && ResultValue.Path.IsValid())
					{
						const FVector SegmentEnd = ResultValue.Path->GetEndLocation();
						RemainingToSlot = FVector::Dist2D(SegmentEnd, After);
						Pose = ResultValue.Path->IsPartial() ? TEXT("Teilweise") : TEXT("Voll");
					}

					// Measure BOTH ENDS, not only the result.
					//
					// In round 94 I concluded from failed paths that the BUILD SITES
					// were unreachable and rejected them on that basis - the Xeno collapsed
					// completely (165 rejections, 0 buildings). In fact the WORKER was standing
					// next to the navmesh, and from there every path fails, wherever it goes.
					// A path search always measures BOTH ends. Hence separated here:
					//   WorkerDev large -> the worker stands beside it, the site is innocent
					//   SlotDev large    -> the build site lies beside it
					//   both small       -> both on the navmesh, there simply is no connection
					const FVector SearchBox(500.f, 500.f, 500.f);
					FNavLocation ProjWorker, ProjSlot;
					const bool bWorkerOnNav = NavSys->ProjectPointToNavigation(FromPoint, ProjWorker, SearchBox);
					const bool bSlotOnNav   = NavSys->ProjectPointToNavigation(After, ProjSlot, SearchBox);
					const float WorkerDev = bWorkerOnNav ? FVector::Dist(FromPoint, ProjWorker.Location) : -1.f;
					const float SlotDev    = bSlotOnNav   ? FVector::Dist(After, ProjSlot.Location)   : -1.f;

				}
			}
		}
		// Register on the site like the other two dispatch paths do (SendWorkerToWorkArea, SwitchBuildArea).
		// Without it the area reports zero workers while someone is walking to it, so it reads as unmanned
		// and other logic that counts Workers.Num() treats the site as free.
		Worker->BuildArea->AddWorkerToArray(Worker);
		AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(RTSGameMode);

		if(ResourceGameMode && Worker->BuildArea->IsPaid)
		{
			ResourceGameMode->ModifyResource(EResourceType::Primary, Worker->TeamId, -Worker->BuildArea->ConstructionCost.PrimaryCost);
			ResourceGameMode->ModifyResource(EResourceType::Secondary, Worker->TeamId, -Worker->BuildArea->ConstructionCost.SecondaryCost);
			ResourceGameMode->ModifyResource(EResourceType::Tertiary, Worker->TeamId, -Worker->BuildArea->ConstructionCost.TertiaryCost);
			ResourceGameMode->ModifyResource(EResourceType::Rare, Worker->TeamId, -Worker->BuildArea->ConstructionCost.RareCost);
			ResourceGameMode->ModifyResource(EResourceType::Epic, Worker->TeamId, -Worker->BuildArea->ConstructionCost.EpicCost);
			ResourceGameMode->ModifyResource(EResourceType::Legendary, Worker->TeamId, -Worker->BuildArea->ConstructionCost.LegendaryCost);
		}

		// --- NEW: immediate update of the Mass fragments ---
		FMassEntityManager* EntityManager;
		FMassEntityHandle EntityHandle;
		if (Worker->GetMassEntityData(EntityManager, EntityHandle))
		{
			FMassWorkerStatsFragment* WorkerStats = EntityManager->GetFragmentDataPtr<FMassWorkerStatsFragment>(EntityHandle);
			const FMassAgentCharacteristicsFragment* CharFragment = EntityManager->GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(EntityHandle);
			FMassAIStateFragment* StateFrag = EntityManager->GetFragmentDataPtr<FMassAIStateFragment>(EntityHandle);

			if (WorkerStats && Worker->BuildArea)
			{
				WorkerStats->BuildingAreaAvailable = true;

				FVector WorkerLoc = Worker->GetMassActorLocation();
				FVector AreaLoc = Worker->BuildArea->GetActorLocation();
				FVector DirToWorker = (WorkerLoc - AreaLoc);
				DirToWorker.Z = 0.f;
				DirToWorker = DirToWorker.GetSafeNormal();

				float AreaRadius = Worker->BuildArea->GetCollisionRadiusInDirection(DirToWorker);
				float AgentRadius = CharFragment ? CharFragment->GetRadiusInDirection(-DirToWorker, Worker->GetMassActorRotation()) : 0.f;

				FVector TargetXY = AreaLoc + DirToWorker * (AreaRadius + AgentRadius);
				TargetXY = ProjectLocationToNavMeshOnEdge(Worker->GetWorld(), AreaLoc, TargetXY, AreaRadius + AgentRadius);

				WorkerStats->BuildAreaRadius = AreaRadius;
				WorkerStats->BuildAreaArrivalDistance = 5.f * Worker->MovementAcceptanceRadius; 
				WorkerStats->BuildingAvailable = Worker->BuildArea->Building ? true : false;
				WorkerStats->BuildAreaPosition = FindGroundLocationAtPosition(this, TargetXY, {Worker, Worker->BuildArea});
				WorkerStats->BuildTime = Worker->BuildArea->BuildTime;
			}

			if (StateFrag)
			{
				StateFrag->StateTimer = 0.f;
				StateFrag->SwitchingState = false; // Set to false so the new state takes effect immediately in the processor
			}
		}
	
		// Check if the worker is overlapping with the build area
		if (Worker->IsOverlappingActor(Worker->BuildArea))
		{
			// If they are overlapping, set the state to 'Build'
			if (AUnitBase* UnitBase = Cast<AUnitBase>(Worker))
			{
				UnitBase->CastTime = Worker->BuildArea->BuildTime;
			}
			Worker->SetUnitState(UnitData::Build);
			Worker->SwitchEntityTagByState(UnitData::Build, Worker->UnitStatePlaceholder);
			Worker->SetUEPathfinding = true;
		}
		else
		{
			// If they are not overlapping, set the state to 'GoToBuild'
			Worker->SetUnitState(UnitData::GoToBuild);
			Worker->SwitchEntityTagByState(UnitData::GoToBuild, Worker->UnitStatePlaceholder);
			Worker->SetUEPathfinding = true;
		}
	

	

	
	 Worker->CurrentDraggedWorkArea = nullptr;
}


void AExtendedControllerBase::SendWorkerToBase_Implementation(AUnitBase* Worker)
{
	if (!Worker)
	{
		UE_LOG(LogRTSController, Error, TEXT("Worker is null! Cannot proceed."));
		return;
	}
	
	Worker->SetUnitState(UnitData::GoToBase);
	Worker->SwitchEntityTagByState(UnitData::GoToBase, Worker->UnitStatePlaceholder);
}

void AExtendedControllerBase::MoveDraggedUnit_Implementation(float DeltaSeconds)
{
	// Optionally, attach the actor to the cursor
	if(CurrentDraggedUnitBase)
	{
		FVector MousePosition, MouseDirection;
		DeprojectMousePositionToWorld(MousePosition, MouseDirection);

		// Raycast from the mouse position into the scene to find the ground
		FVector Start = MousePosition;
		FVector End = Start + MouseDirection * 1000000.f; // Extend to a maximum reasonable distance

		FHitResult HitResult;
		FCollisionQueryParams CollisionParams;
		CollisionParams.bTraceComplex = true; // Use complex collision for precise tracing
		CollisionParams.AddIgnoredActor(CurrentDraggedUnitBase); // Ignore the dragged actor in the raycast

		// Perform the raycast
		bool bHit = GetWorld()->LineTraceSingleByChannel(HitResult, Start, End, ECC_Visibility, CollisionParams);

		// Check if something was hit
		if (bHit && HitResult.GetActor() != nullptr)
		{
			CurrentDraggedGround = HitResult.GetActor();
			// Update the actor's position to the hit location
			FVector NewActorPosition = HitResult.Location;
			NewActorPosition.Z += 50.f;
			CurrentDraggedUnitBase->SetActorLocation(NewActorPosition);
		}

	}
}

void AExtendedControllerBase::DragUnitBase(AUnitBase* UnitToDrag)
{
	if(UnitToDrag->IsOnPlatform && SpawnPlatform)
	{
		if(SpawnPlatform->GetEnergy() >= UnitToDrag->EnergyCost)
		{
			CurrentDraggedUnitBase = UnitToDrag;
			CurrentDraggedUnitBase->IsDragged = true;
			SpawnPlatform->SetEnergy(SpawnPlatform->Energy-UnitToDrag->EnergyCost);
		}
	}
}

void AExtendedControllerBase::DropUnitBase()
{
	AUnitSpawnPlatform* CurrentSpawnPlatform = Cast<AUnitSpawnPlatform>(CurrentDraggedGround);
	if (CurrentDraggedUnitBase && CurrentDraggedUnitBase->IsOnPlatform && !CurrentSpawnPlatform && SpawnPlatform)
	{
		CurrentDraggedUnitBase->IsOnPlatform = false;
		CurrentDraggedUnitBase->IsDragged = false;
		CurrentDraggedUnitBase->SetUnitState(UnitData::PatrolRandom);
		CurrentDraggedUnitBase = nullptr;
	}
	else if (CurrentDraggedUnitBase && CurrentDraggedUnitBase->IsOnPlatform && SpawnPlatform)
	{
		SpawnPlatform->SetEnergy(SpawnPlatform->Energy + CurrentDraggedUnitBase->EnergyCost);
		CurrentDraggedUnitBase->IsDragged = false;
		CurrentDraggedUnitBase->SetUnitState(UnitData::Idle);
		CurrentDraggedUnitBase = nullptr;
	}
}

void AExtendedControllerBase::StopWork_Implementation(AWorkingUnitBase* Worker)
{
	if(Worker && (Worker->GetUnitState() == UnitData::Build || Worker->GetUnitState() == UnitData::GoToBuild) && Worker->BuildArea)
	{
		Worker->BuildArea->SetStartedBuilding(false);
		Worker->BuildArea->PlannedBuilding = false;
		Worker->BuildArea->RemoveWorkerFromArray(Worker);
		
		AResourceGameMode* ResourceGameMode = Cast<AResourceGameMode>(GetWorld()->GetAuthGameMode());
		if(ResourceGameMode && Worker->BuildArea->IsPaid)
		{
			ResourceGameMode->ModifyResource(EResourceType::Primary, Worker->TeamId, Worker->BuildArea->ConstructionCost.PrimaryCost);
			ResourceGameMode->ModifyResource(EResourceType::Secondary, Worker->TeamId, Worker->BuildArea->ConstructionCost.SecondaryCost);
			ResourceGameMode->ModifyResource(EResourceType::Tertiary, Worker->TeamId, Worker->BuildArea->ConstructionCost.TertiaryCost);
			ResourceGameMode->ModifyResource(EResourceType::Rare, Worker->TeamId, Worker->BuildArea->ConstructionCost.RareCost);
			ResourceGameMode->ModifyResource(EResourceType::Epic, Worker->TeamId, Worker->BuildArea->ConstructionCost.EpicCost);
			ResourceGameMode->ModifyResource(EResourceType::Legendary, Worker->TeamId, Worker->BuildArea->ConstructionCost.LegendaryCost);
		}
		
		Worker->BuildArea = nullptr;

		// NOTE: Do NOT switch state/tags to Idle here. StopWork is always followed by the action that
		// owns the next state: CheckClickOnWorkArea either reassigns work (SwitchEntityTagByState(GoToX))
		// or the right-click falls through to RunUnitsAndSetWaypointsMass -> Batch_CorrectSetUnitMoveTargets
		// (+Run). If StopWork ALSO queued SwitchEntityTagByState(Idle) in the same frame, the two deferred
		// tag sets collided in one Mass flush (AddTag<Idle>+RemoveTag<Idle> and AddTag<Run>+RemoveTag<Run>
		// -> Remove wins -> the entity ended up with NO state tag at all, so no processor moved it and it
		// snapped back to Build). Cleanup + refund stay here; the follow-up action sets the state cleanly.
		// (A standalone StopWork with no follow-up leaves the now-BuildArea-less worker tagged Build for one
		// tick; BuildStateProcessor then routes it out via !BuildingAreaAvailable -> GoToBase -> Idle.)
	}
}

void AExtendedControllerBase::StopWorkOnSelectedUnit()
{
	for (AUnitBase* Unit : SelectedUnits)
	{
		if (AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(Unit))
		{
			// CheckClickOnWorkArea calls this before it even looks at what was clicked, so for the AI -
			// which always has its whole worker tag group selected - every single work-area click wiped
			// the build assignment of every builder that was still walking to its site (and refunded it).
			// Measured in a developed match: 67 build targets handed out, 59 dropped before a single
			// Build tick, 4 sites left standing untouched for the whole run. A human clicks a deliberate
			// selection and means "stop what you are doing", so the player keeps the old behaviour.
			if (bIsAi && IsWorkerCommittedToBuild(Worker))
			{
				continue;
			}

			StopWork(Worker);
		}
	}
}

bool AExtendedControllerBase::IsWorkerCommittedToBuild(const AWorkingUnitBase* Worker) const
{
	if (!IsValid(Worker)) return false;

	return Worker->BuildArea != nullptr
		|| Worker->GetUnitState() == UnitData::GoToBuild
		|| Worker->GetUnitState() == UnitData::Build;
}

void AExtendedControllerBase::SendWorkerToResource_Implementation(AWorkingUnitBase* Worker, AWorkArea* WorkArea)
{
	if (!Worker || !Worker->IsWorker) return;

	// Honour the worker's resource permissions (AWorkingUnitBase::MineableResourceTypes) even for a
	// direct player order - otherwise a right-click would hand the worker a deposit its AI is not
	// allowed to work, and the next automatic re-assignment would silently undo the command.
	// A null WorkArea is still allowed through: that is the "clear the assignment" call.
	if (IsValid(WorkArea) && !Worker->CanMineWorkArea(WorkArea)) return;

	// Server-side capacity check, mirroring SendWorkerToWorkArea. Without it a right-click could stack
	// any number of workers onto a full deposit; they walked there and were then bounced by
	// ReserveMiningSlotOrReassign into Idle, which reads as "they just stand there".
	if (IsValid(WorkArea) && !AWorkArea::HasFreeMiningSlotFor(WorkArea, Worker)) return;

	// SetResourcePlace (not a raw assignment) so the deposit the worker is leaving gets its slot back -
	// otherwise the old node keeps counting this worker and shows a phantom "N/Max" forever.
	Worker->SetResourcePlace(WorkArea, /*bRegisterOnNewPlace=*/true);
	// Re-enable auto-mining: a deliberate right-click on a resource node restarts the continuous
	// gather cycle. A prior move command sets AutoMining=false (CustomControllerBase) and nothing
	// else turns it back on, so without this the worker mines exactly once and then idles forever
	// (the idle->GoToResourceExtraction trigger in UUnitStateProcessor keys off Worker->AutoMining).
	Worker->AutoMining = true;
	Worker->SetUnitState(UnitData::GoToResourceExtraction);
	Worker->SwitchEntityTagByState(UnitData::GoToResourceExtraction, Worker->UnitStatePlaceholder);

}

void AExtendedControllerBase::SendWorkerToWorkArea_Implementation(AWorkingUnitBase* Worker, AWorkArea* WorkArea)
{
	if (!Worker || !Worker->IsWorker || !WorkArea) return;
	
	// Server-side capacity check to prevent overcrowding due to network latency or multiple clicks
	if (WorkArea->Workers.Num() >= WorkArea->MaxWorkerCount && !WorkArea->Workers.Contains(Worker))
	{
		return; 
	}

	// Going to build means it stops mining: hand the deposit's slot back. The BuildArea side of this
	// hand-over was always cleaned up (StopWork, move orders, death), the resource side never was, so a
	// miner sent to a construction site kept occupying its deposit indefinitely.
	Worker->ReleaseResourcePlace();

	Worker->BuildArea = WorkArea;
	// Ensure the worker is registered in the area's worker list on the server
	WorkArea->AddWorkerToArray(Worker);

	// Check if the worker is overlapping with the build area
	if (Worker->IsOverlappingActor(Worker->BuildArea))
	{
		// If they are overlapping, set the state to 'Build'
		if (AUnitBase* UnitBase = Cast<AUnitBase>(Worker))
		{
			UnitBase->CastTime = Worker->BuildArea->BuildTime;
		}
		Worker->SetUnitState(UnitData::Build);
		Worker->SwitchEntityTagByState(UnitData::Build, Worker->UnitStatePlaceholder);
	}
	else
	{
		// If they are not overlapping, set the state to 'GoToBuild'
		Worker->SetUnitState(UnitData::GoToBuild);
		Worker->SwitchEntityTagByState(UnitData::GoToBuild, Worker->UnitStatePlaceholder);
	}
}

void AExtendedControllerBase::LoadUnits_Implementation(const TArray<AUnitBase*>& UnitsToLoad, AUnitBase* Transporter)
{
	if (IsSpectatorController()) return; // Spectators may select, not command (IsSpectatorController).
		if (Transporter && Transporter->IsATransporter) // Transporter->IsATransporter
		{

			// Set up start and end points for the line trace (downward direction)
			FVector Start = Transporter->GetActorLocation();
			FVector End = Start - FVector(0.f, 0.f, 10000.f); // Trace far enough downwards

			FHitResult HitResult;
			FCollisionQueryParams QueryParams;
			// Ignore the transporter itself
			QueryParams.AddIgnoredActor(Transporter);

			// Perform the line trace on a suitable collision channel, e.g., ECC_Visibility or a custom one
			bool DidHit = GetWorld()->LineTraceSingleByChannel(HitResult, Start, End, ECC_Visibility, QueryParams);
			
			
			for (int32 i = 0; i < UnitsToLoad.Num(); i++)
			{
				if (UnitsToLoad[i] && UnitsToLoad[i]->UnitState != UnitData::Dead && UnitsToLoad[i]->CanBeTransported)
				{
					UnitsToLoad[i]->RemoveFocusEntityTarget();
					
					// Calculate the distance between the selected unit and the transport unit in X/Y space only.
					float Distance = FVector::Dist2D(UnitsToLoad[i]->GetActorLocation(), Transporter->GetActorLocation());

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
						FVector NewRunLocation = Transporter->GetActorLocation();
						NewRunLocation.Z = HitResult.Location.Z+50.f;
						UnitsToLoad[i]->RunLocation = NewRunLocation;
					}
					else
					{
						// Fallback: if no hit, subtract a default fly height
						UnitsToLoad[i]->RunLocation = Transporter->GetActorLocation();
					}

				
					RightClickRunUEPF(UnitsToLoad[i], UnitsToLoad[i]->RunLocation, true);
				}
			}
			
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

bool AExtendedControllerBase::CheckClickOnTransportUnit(FHitResult Hit_Pawn)
{
	if (!Hit_Pawn.bBlockingHit) return false;


		AActor* HitActor = Hit_Pawn.GetActor();
		
		AUnitBase* UnitBase = Cast<AUnitBase>(HitActor);
	
		LoadUnits(SelectedUnits, UnitBase);
	
		if (UnitBase && UnitBase->IsATransporter){
		
			TArray<AUnitBase*> NewSelection;

			NewSelection.Emplace(UnitBase);
			
			FTimerHandle TimerHandle;
			GetWorld()->GetTimerManager().SetTimer(
				TimerHandle,
				[this, NewSelection]()
				{
					Client_UpdateHUDSelection(NewSelection, SelectableTeamId);
				},
				1.0f,  // Delay time in seconds (change as needed)
				false  // Do not loop
			);
			return true;
		}
	return false;
}


bool AExtendedControllerBase::CheckClickOnWorkArea(FHitResult Hit_Pawn)
{
	// The blanket stop used to be here - it hit EVERY selected unit, including those that
	// afterwards got no job at all (for example because the build site was already full). They then
	// stood around idle. Each branch now stops itself, and the build branch only those it
	// actually sends off.
	bool bStopped = false;
	auto StopOnce = [this, &bStopped]() { if (!bStopped) { bStopped = true; StopWorkOnSelectedUnit(); } };

	if (Hit_Pawn.bBlockingHit && HUDBase)
	{
		AActor* HitActor = Hit_Pawn.GetActor();

		ABuildingBase* Base = Cast<ABuildingBase>(HitActor);
		if (Base && Base->IsBase)
		{
			StopOnce();
			for (int32 i = 0; i < SelectedUnits.Num(); i++) {
				// Skip workers this base refuses (ABuildingBase::AcceptsResourceType): sending them
				// there would only have them bounce off on arrival.
				if (SelectedUnits[i] && SelectedUnits[i]->IsWorker && SelectedUnits[i]->CanDeliverToBase(Base))
				{
					SelectedUnits[i]->RemoveFocusEntityTarget();
					SelectedUnits[i]->Base = Base;
					SelectedUnits[i]->SetUnitState(UnitData::GoToBase);
					//SelectedUnits[i]->SwitchEntityTag(FMassStateGoToBaseTag::StaticStruct());
					SelectedUnits[i]->SwitchEntityTagByState(UnitData::GoToBase, SelectedUnits[i]->UnitStatePlaceholder);
				}
			}
			return true;
		}
		
		AWorkArea* WorkArea = Cast<AWorkArea>(HitActor);

		if (!WorkArea)
		{
			AConstructionUnit* ConstructionUnit = Cast<AConstructionUnit>(HitActor);

			// Mass units are drawn via pooled ISM instances of the UnitVisualManager.
			// The click then hits the manager's component, not the build placeholder itself,
			// and the raw cast above came up empty: the resolution failed, but StopWorkOnSelectedUnit()
			// above had already stopped the workers, and the caller only sent them off as a
			// move command - exactly the "walk over and stay standing". GetUnitFromHitResult already
			// resolves the same case this way elsewhere.
			if (!ConstructionUnit)
			{
				if (UInstancedStaticMeshComponent* HitISM = Cast<UInstancedStaticMeshComponent>(Hit_Pawn.Component.Get()))
				{
					if (UUnitVisualManager* VisualManager = GetWorld() ? GetWorld()->GetSubsystem<UUnitVisualManager>() : nullptr)
					{
						ConstructionUnit = Cast<AConstructionUnit>(VisualManager->GetUnitFromInstance(HitISM, Hit_Pawn.Item));
					}
				}
			}

			if (ConstructionUnit && ConstructionUnit->WorkArea && !ConstructionUnit->WorkArea->IsExtensionArea)
			{
				WorkArea = ConstructionUnit->WorkArea;
			}
		}

		// Fallback over the footprint: once a site has started, its mesh is hidden (bHideMeshOnBuildStart) and a
		// trace goes straight through to the ground - measured 10.12.2026: 49 of 49 traces over a running
		// Singularian site hit only the Landscape. The workers then got a plain move order and stood next to the
		// site. A click inside the footprint of an own, unfinished build site counts as a click on that site.
		if (!WorkArea && !Base)
		{
			const FVector ClickPoint = Hit_Pawn.ImpactPoint;
			float BestDistSq = TNumericLimits<float>::Max();
			for (TActorIterator<AWorkArea> It(GetWorld()); It; ++It)
			{
				AWorkArea* Candidate = *It;
				if (!IsValid(Candidate) || Candidate->Type != WorkAreaData::BuildArea || Candidate->IsExtensionArea
					|| Candidate->Building || Candidate->bFinalBuildingSpawned
					|| (Candidate->TeamId != 0 && Candidate->TeamId != SelectableTeamId))
				{
					continue;
				}
				float Half = 150.f;
				if (const UStaticMeshComponent* AreaMesh = Candidate->Mesh)
				{
					const FVector Extent = AreaMesh->Bounds.BoxExtent;
					Half = FMath::Max(Half, FMath::Max(Extent.X, Extent.Y));
				}
				const float DistSq = FVector::DistSquared2D(ClickPoint, Candidate->GetActorLocation());
				if (DistSq <= FMath::Square(Half) && DistSq < BestDistSq)
				{
					BestDistSq = DistSq;
					WorkArea = Candidate;
				}
			}
		}

		if(WorkArea && !WorkArea->IsNoBuildZone)
		{
			TEnumAsByte<WorkAreaData::WorkAreaType> Type = WorkArea->Type;
		
			bool isResourceExtractionArea = Type == WorkAreaData::Primary || Type == WorkAreaData::Secondary || 
									 Type == WorkAreaData::Tertiary || Type == WorkAreaData::Rare ||
									 Type == WorkAreaData::Epic || Type == WorkAreaData::Legendary;


			if(WorkArea && isResourceExtractionArea)
			{
				StopOnce();
				for (int32 i = 0; i < SelectedUnits.Num(); i++)
				{
					if (SelectedUnits[i] && SelectedUnits[i]->UnitState != UnitData::Dead)
					{
						// A selected building cannot walk to a deposit, so for it the click means
						// "workers you produce start mining here". This also stops the cast below from
						// dereferencing null, which is what a building in the selection used to do.
						if (ABuildingBase* Building = Cast<ABuildingBase>(SelectedUnits[i]))
						{
							Building->SetRallyPoint(WorkArea->GetActorLocation(), WorkArea);
							continue;
						}

						AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(SelectedUnits[i]);
						if (!Worker) continue;

						// The AI always selects the whole worker tag group, so every resource order used to
						// yank the builders that were still walking to a site off their job. Measured over
						// 60s: 112 build assignments, 100 of them dropped again before a single Build tick,
						// only 12 finished - the sites then stand around unbuilt forever. A human clicks a
						// deliberate selection, so the override stays intact for the player.
						if (bIsAi && IsWorkerCommittedToBuild(Worker))
						{
							continue;
						}

						Worker->RemoveFocusEntityTarget();
						SendWorkerToResource(Worker, WorkArea);
					}
				}
			} else if(WorkArea && WorkArea->Type == WorkAreaData::BuildArea && !WorkArea->IsExtensionArea)
			{
				int NumberSended = 0;
				int CurrentWorkers = WorkArea->Workers.Num();
				int MaxAllowed = WorkArea->MaxWorkerCount;

				for (int32 i = 0; i < SelectedUnits.Num() && (CurrentWorkers + NumberSended) < MaxAllowed; i++) {
					if (!SelectedUnits[i] || !SelectedUnits[i]->IsWorker)
					{
						continue;
					}

					AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(SelectedUnits[i]);
					if (Worker && (Worker->TeamId == WorkArea->TeamId || WorkArea->TeamId == 0))
					{
						// Only stop the workers that actually get a job - all
						// others from the selection keep working unchanged.
						StopWork(Worker);
						Worker->RemoveFocusEntityTarget();
						// Reserve the spot immediately on the server
						WorkArea->AddWorkerToArray(Worker);
						SendWorkerToWorkArea(Worker, WorkArea);
						NumberSended++;
					}
				}
			}

			if(WorkArea) return true;
		}
		
	}

	StopOnce();
	return false;
}
