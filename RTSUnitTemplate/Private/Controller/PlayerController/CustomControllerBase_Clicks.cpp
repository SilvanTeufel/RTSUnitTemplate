// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// ACustomControllerBase: mouse click handling (left/right click, minimap clicks, ability under cursor) (split from CustomControllerBase.cpp, 22.12.2026 - no logic change).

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


AUnitBase* ACustomControllerBase::GetUnitFromHitResult(const FHitResult& Hit) const
{
	AActor* HitActor = Hit.GetActor();
	if (!HitActor) return nullptr;

	// 1. Direct check (for units / actors)
	if (AUnitBase* Unit = Cast<AUnitBase>(HitActor)) return Unit;

	// 2. ISM mapping via VisualManager (for mass units)
	if (UInstancedStaticMeshComponent* HitISM = Cast<UInstancedStaticMeshComponent>(Hit.Component.Get()))
	{
		if (UUnitVisualManager* VisualManager = GetWorld()->GetSubsystem<UUnitVisualManager>())
		{
			AMassUnitBase* MUB = VisualManager->GetUnitFromInstance(HitISM, Hit.Item);
			return Cast<AUnitBase>(MUB);
		}
	}

	// Build sites: hitting a WorkArea resolves to its construction unit, so attack/focus/follow act on it.
	if (AWorkArea* WorkArea = Cast<AWorkArea>(HitActor))
	{
		return WorkArea->ConstructionUnit;
	}

	return nullptr;
}

bool ACustomControllerBase::GetSelectableHitUnderCursor(FHitResult& OutHit) const
{
	// The usual Pawn trace first, so OutHit also stays the previous hit on failure
	// (usually the ground point) and ground-targeted abilities
	// do not behave differently than before.
	GetHitResultUnderCursor(ECollisionChannel::ECC_Pawn, false, OutHit);

	// FIRST the unit that UMassUnitHoverProcessor has marked anyway.
	//
	// It checks the mouse ray at 10 Hz geometrically against the capsule or box of every Mass unit -
	// without any collision, and therefore even when the visible ISM of a building has none
	// at all. That was exactly the case Extension_D got stuck on: the capsule covers of the 407x475 uu
	// mesh only 250 uu diameter, and the ISM was invisible to every trace.
	//
	// The detour via additional collision would have been expensive in an RTS with hundreds of units -
	// this query costs a pointer comparison.
	if (AUnitBase* Marked = HoveredUnit.Get())
	{
		if (IsValid(Marked))
		{
			FHitResult HoverHit;
			HoverHit.HitObjectHandle = FActorInstanceHandle(Marked);
			HoverHit.Location = Marked->GetActorLocation();
			HoverHit.ImpactPoint = HoverHit.Location;
			HoverHit.bBlockingHit = true;
			// Keep the ground point of the Pawn trace if it was set: abilities that aim at a
			// spot read TraceStart/TraceEnd and should get the same spot.
			HoverHit.TraceStart = OutHit.TraceStart;
			HoverHit.TraceEnd = OutHit.TraceEnd;

			OutHit = HoverHit;
			return true;
		}
	}

	// Units with bPreciseHover (buildings) belong to the hover alone: it tests their real triangles. Their simple
	// collision (often a convex hull far larger than the model) must not catch the click through an empty corner.
	auto IsHoverOnly = [](const AUnitBase* Unit) { return Unit && Unit->bPreciseHover; };

	if (const AUnitBase* PawnUnit = GetUnitFromHitResult(OutHit))
	{
		if (!IsHoverOnly(PawnUnit))
		{
			return true;
		}
	}

	FVector Start, DirectionVec;
	if (!DeprojectMousePositionToWorld(Start, DirectionVec) || !GetWorld())
	{
		return false;
	}
	const FVector SegmentEnd = Start + DirectionVec * 100000.f;

	// Three channels, because in the project something clickable lies on three of them:
	//   ECC_Pawn         - units (AUnitBase capsule on ECR_Block)
	//   ECC_WorldDynamic - building capsules (ECC_Pawn is deliberately Ignore there so
	//                      units walk through) and the pooled building ISMs
	//   ECC_Visibility   - construction sites (AWorkArea blocks only this channel)
	static const ECollisionChannel Channels[] =
		{ ECC_Pawn, ECC_WorldDynamic, ECC_Visibility };

	for (const ECollisionChannel Channel : Channels)
	{
		FCollisionQueryParams Params(TEXT("SelectableHitUnderCursor"), /*bTraceComplex*/ false);

		// Whatever yields no unit is ignored and the trace continues instead of consuming the
		// click. Without this the first arbitrary blocker swallows the selection - reported for
		// BP_StoryTriggerActor_Survive_AH, whose box stands above a building: the box resolves to
		// no unit but lay in front of the building, and so the building was unreachable.
		// The limit of eight attempts caps the cost; a single click thus penetrates
		// up to seven non-selectable actors.
		for (int32 AttemptIndex = 0; AttemptIndex < 8; ++AttemptIndex)
		{
			FHitResult TraceHit;
			if (!GetWorld()->LineTraceSingleByChannel(TraceHit, Start, SegmentEnd, Channel, Params))
			{
				break; // nothing more on this channel
			}
			if (const AUnitBase* HitUnitBase = GetUnitFromHitResult(TraceHit))
			{
				if (!IsHoverOnly(HitUnitBase))
				{
					OutHit = TraceHit;
					return true;
				}
			}
			AActor* Blocker = TraceHit.GetActor();
			if (!Blocker)
			{
				break;
			}
			Params.AddIgnoredActor(Blocker);
		}
	}

	// Nothing clickable - OutHit stays the Pawn trace.
	return false;
}

bool ACustomControllerBase::TryCancelActiveAbilities()
{
	bool bAnyAbilityCanceled = false;
	for (AUnitBase* Unit : SelectedUnits)
	{
		if (Unit && Unit->IsAnyAbilityActive() && Unit->CurrentSnapshot.AbilityClass)
		{
			UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
			if (AbilityCDO && AbilityCDO->AbilityCanBeCanceled)
			{
				ABuildingBase* BuildingBase = Cast<ABuildingBase>(Unit);
				// Cancel if CanMove is true, or if CanMove is false, or if it's a building without a waypoint.
				if (!BuildingBase || (BuildingBase && !BuildingBase->HasWaypoint))
				{
					// Local correction on client
					if (!HasAuthority() && Unit->MassActorBindingComponent)
					{
						FMassEntityHandle Entity = Unit->MassActorBindingComponent->GetMassEntityHandle();
						if (UMassEntitySubsystem* MassSubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>())
						{
							ClearMassStateTagsLocally(Entity, MassSubsystem->GetMutableEntityManager());
						}
					}

					CancelCurrentAbility(Unit);
					bAnyAbilityCanceled = true;
				}
			}
		}
	}
	return bAnyAbilityCanceled;
}

void ACustomControllerBase::RightClickPressedMass()
{
	if (IsSpectatorController()) return; // Spectators may select, not command (IsSpectatorController).
	Batch_RemoveRotateToMouseTag();

	if (TryCancelActiveAbilities())
	{
		return;
	}
	
	if (SwapAttackMove && AttackToggled)
	{
		// Swapped layout: attack-move lives on the RIGHT button. Arm the line drag here, before
		// HandleAttackMovePressed clears AttackToggled, so the release knows this was attack-move.
		if (CanStartFormationLineDrag())
		{
			FHitResult DragHit;
			GetHitResultUnderCursor(ECollisionChannel::ECC_Visibility, false, DragHit);
			if (DragHit.bBlockingHit)
			{
				BeginFormationLineDrag(DragHit.Location, /*bAttackMove=*/true, /*bFromRightMouse=*/true);
			}
		}

		HandleAttackMovePressed();
		AttackToggled = false;
		return;
	}
	AttackToggled = false;

	FHitResult HitPawn;
	GetHitResultUnderCursor(ECollisionChannel::ECC_Pawn, false, HitPawn);

	// If the click aims at a construction site, the follow branch has no business here.
	//
	// The two traces run on different channels: follow on ECC_Pawn, the construction site on
	// ECC_Visibility. The ConstructionUnit deliberately blocks ONLY Visibility (units should be able
	// to walk through it), so the Pawn trace goes through it and hits the worker
	// already building behind it. It is allied -> follow order -> return, and CheckClickOnWorkArea
	// was never reached. The exception for the ConstructionUnit further down does not apply because it
	// checks the Pawn hit, and that is just no longer the ConstructionUnit.
	bool bAimsOnBuildSite = false;
	{
		FHitResult SightHit;
		GetHitResultUnderCursor(ECollisionChannel::ECC_Visibility, false, SightHit);
		AActor* SightActor = SightHit.GetActor();

		const AWorkArea* HitResultData = Cast<AWorkArea>(SightActor);
		if (!HitResultData)
		{
			if (const AConstructionUnit* CU = Cast<AConstructionUnit>(SightActor))
			{
				HitResultData = CU->WorkArea;
			}
		}
		bAimsOnBuildSite = (HitResultData != nullptr) && !HitResultData->IsNoBuildZone;

		// The construction site of an ENEMY is not a construction site for us but a target: the click goes to
		// TryHandleFollowOnRightClick and becomes an attack order. Otherwise CheckClickOnWorkArea swallowed
		// it (Xeno construction sites are IsExtensionArea) or turned it into a plain move order.
		if (bAimsOnBuildSite)
		{
			const AUnitBase* Site = HitResultData->ConstructionUnit;
			const int32 SiteTeam = IsValid(Site) ? Site->TeamId : HitResultData->TeamId;
			if (SiteTeam != 0 && SiteTeam != SelectableTeamId)
			{
				bAimsOnBuildSite = false;
			}
		}

		// If a FINISHED building stands on the construction site, the click means the building - not the
		// site beneath it. The AWorkArea remains after construction and keeps blocking
		// ECC_Visibility (it is only made invisible), so it permanently lies IN FRONT of the
		// building. Without this exception the site branch swallowed every repair click
		// before TryHandleFollowOnRightClick could even evaluate the hover fallback.
		//
		// Deliberately ONLY for buildings: if every unit marked by UMassUnitHoverProcessor were an
		// exception, a randomly hovered worker could make the site click unreachable
		// again - exactly the case this guard was built for.
		if (bAimsOnBuildSite)
		{
			if (const AUnitBase* HoveredActor = HoveredUnit.Get())
			{
				if (HoveredActor->IsA(ABuildingBase::StaticClass()))
				{
					bAimsOnBuildSite = false;
				}
			}
		}
	}

	if (!bAimsOnBuildSite && TryHandleFollowOnRightClick(HitPawn))
	{
		return;
	}
	
	FHitResult Hit;
	if (!SelectedUnits.Num() || !SelectedUnits[0] || !SelectedUnits[0]->CurrentDraggedWorkArea)
	{
		GetHitResultUnderCursor(ECollisionChannel::ECC_Visibility, false, Hit);
		if (!CheckClickOnWorkArea(Hit))
		{
			// Arm the move line drag. The press-time order below still runs, so a plain click is
			// unchanged; a real drag simply re-targets the same units on release.
			if (Hit.bBlockingHit && CanStartFormationLineDrag())
			{
				BeginFormationLineDrag(Hit.Location, /*bAttackMove=*/false, /*bFromRightMouse=*/true);
			}

			RunUnitsAndSetWaypointsMass(Hit);
		}
	}

	if (SelectedUnits.Num() && SelectedUnits[0] && SelectedUnits[0]->CurrentDraggedWorkArea)
	{
		DestroyDraggedArea(SelectedUnits[0]);
	}
}

void ACustomControllerBase::RightClickPressedMassMinimap(const FVector& GroundLocation)
{
	if (IsSpectatorController()) return; // Spectators may select, not command (IsSpectatorController).
	// Ignore pawn hits and follow logic for minimap
	AttackToggled = false;

	if (!SelectedUnits.Num())
	{
		return;
	}

	if (TryCancelActiveAbilities())
	{
		return;
	}

	// If we are dragging a work area, destroy it as in normal right-click behavior
	if (SelectedUnits[0] && SelectedUnits[0]->CurrentDraggedWorkArea)
	{
		DestroyDraggedArea(SelectedUnits[0]);
		return;
	}

	// Synthesize a hit result using minimap ground location and reuse existing logic
	FHitResult SynthHit;
	SynthHit.Location = GroundLocation;
	RunUnitsAndSetWaypointsMass(SynthHit);
}

void ACustomControllerBase::LeftClickPressedMassMinimapAttack(const FVector& GroundLocation)
{
	if (IsSpectatorController()) return; // Spectators may select, not command (IsSpectatorController).
	UNavigationSystemV1* NavSys = UNavigationSystemV1::GetCurrent(GetWorld());

	// Mimic LeftClickPressedMass attack branch using GroundLocation from minimap
	if (!AttackToggled)
	{
		// Enforce attack mode for this call as per requirement
		AttackToggled = true;
	}

	int32 NumUnits = SelectedUnits.Num();
	if (NumUnits == 0)
	{
		AttackToggled = false;
		return;
	}

	// Consistency: Sort units by radius so that formation validation and assignment match Move logic
	TArray<AUnitBase*> UnitsToProcess = SelectedUnits;
	UnitsToProcess.Sort([](const AUnitBase& A, const AUnitBase& B) {
		float RA = 50.0f;
		if (A.GetCapsuleComponent()) RA = A.GetCapsuleComponent()->GetScaledCapsuleRadius();
		float RB = 50.0f;
		if (B.GetCapsuleComponent()) RB = B.GetCapsuleComponent()->GetScaledCapsuleRadius();
		return RA > RB;
	});

	FVector AdjustedLocation = GroundLocation;
	TArray<FVector> Offsets;
	float UsedSpacing;
	ValidateAndAdjustGridLocation(UnitsToProcess, AdjustedLocation, Offsets, UsedSpacing);

	AWaypoint* BWaypoint = nullptr;
	bool PlayWaypointSound = false;
	bool PlayAttackSound   = false;

	TArray<AUnitBase*> MassUnits;
	TArray<FVector>    MassLocations;
	TArray<AUnitBase*> BuildingUnits;
	TArray<FVector>    BuildingLocs;
	for (int32 i = 0; i < NumUnits; ++i)
	{
		AUnitBase* U = UnitsToProcess[i];
		if (U == nullptr || U == CameraUnitWithTag) continue;

		// OPTIMIZATION: Cast once per iteration using the flag
		ABuildingBase* B = U->bIsBuilding ? static_cast<ABuildingBase*>(U) : nullptr;
		// Buildings and construction sites (rally-waypoint owners) use the exact click location.
		FVector RunLocation = (U->bIsBuilding || U->bIsConstructionUnit) ? GroundLocation : AdjustedLocation + Offsets[i];

		bool bNavMod;
		RunLocation = TraceRunLocation(RunLocation, bNavMod);
		if (bNavMod) continue; //  || IsLocationInDirtyArea(RunLocation)

		bool bSuccess = false;
		SetBuildingWaypoint(RunLocation, U, BWaypoint, PlayWaypointSound, bSuccess);
		if (bSuccess)
		{
			// waypoint placed
			BuildingUnits.Add(U);
			BuildingLocs.Add(RunLocation);
		}
		else
		{
			DrawCircleAtLocation(GetWorld(), RunLocation, FColor::Red);
			if (U->bIsMassUnit)
			{
				if (IsShiftPressed)
				{
					// Queue into path fragment; start movement only if not already running
					if (UMassEntitySubsystem* MassSubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>())
					{
						FMassEntityManager& EntityManager = MassSubsystem->GetMutableEntityManager();
						const FMassEntityHandle EHandle = U->MassActorBindingComponent ? U->MassActorBindingComponent->GetMassEntityHandle() : FMassEntityHandle();
						if (EntityManager.IsEntityValid(EHandle))
						{
							if (FMassUnitPathFragment* PathFrag = EntityManager.GetFragmentDataPtr<FMassUnitPathFragment>(EHandle))
							{
								if (PathFrag->Waypoints.Num() < 10)
								{
									PathFrag->Waypoints.Add(RunLocation);
								}
							}
						}
					}
					if (U->GetUnitState() != UnitData::Run)
					{
						MassUnits.Add(U);
						MassLocations.Add(RunLocation);
					}
				}
				else
				{
					MassUnits.Add(U);
					MassLocations.Add(RunLocation);
				}
			}
			else
			{
				LeftClickAttack(U, RunLocation);
			}

			PlayAttackSound = true;
		}
	}

	if (BuildingUnits.Num() > 0)
	{
		Server_Batch_SetBuildingWaypoints(BuildingLocs, BuildingUnits);
	}

	if (MassUnits.Num() > 0)
	{
		LeftClickAttackMass(MassUnits, MassLocations, true, nullptr);
	}

	// Reset toggle after issuing attack move, as in normal LeftClickPressedMass
	AttackToggled = false;

	if (WaypointSound && PlayWaypointSound)
	{
		UGameplayStatics::PlaySound2D(this, WaypointSound, GetSoundMultiplier());
	}
	if (AttackSound && PlayAttackSound)
	{
		UGameplayStatics::PlaySound2D(this, AttackSound, GetSoundMultiplier());
	}
}

bool ACustomControllerBase::IsHumanLocalPlayer() const
{
	if (!IsLocalPlayerController())
	{
		return false;
	}
	const APawn* ControlledPawn = GetPawn();
	return !(ControlledPawn && ControlledPawn->IsA<ARLAgent>());
}
// ===================== END STUCK SELECTION ===================================================

void ACustomControllerBase::LeftClickPressedMass()
{
    // Before anything else: a stuck Alt would otherwise steer the click into the Alt branch.
    HealStaleModifierFlags(TEXT("LeftClickPressedMass"));

    // A replay plays over the match: the click is the replay's (proxy selection and card).
    if (bReplayViewing)
    {
        return;
    }

    // Every left click closes the enemy stats popup; a click on an enemy opens it again below.
    HideUnitStatsPopup();

    LeftClickIsPressed = true;
    int32 SavedAbilityIndex = AbilityArrayIndex;
    AbilityArrayIndex = 0;

    if (!CameraBase || CameraBase->TabToggled)
    {
        WriteSelectionDiag(TEXT("LeftClickPressedMass"), CameraBase ? TEXT("Blocked_TabToggled") : TEXT("Blocked_NoCameraBase"));
        return;
    }

    if (SwapAttackMove) AttackToggled = false;

    // Spectators: the left click only selects (tooltips, stats) - no attack-move, no ability aim, no Alt-cancel.
    const bool bSpectatorClick = IsSpectatorController();
    if (bSpectatorClick)
    {
        AttackToggled = false;
        bUsedKeyboardAbilityBeforeClick = false;
    }
	
    // --- ALT: cancel / destroy area ---
	if (AltIsPressed && !bSpectatorClick)
    {
        WriteSelectionDiag(TEXT("LeftClickPressedMass"), TEXT("AltBranch_CancelInsteadOfSelect"));
        DestroyWorkArea();
        for (AUnitBase* U : SelectedUnits)
        {
            CancelAbilitiesIfNoBuilding(U);
        }
    }
    else if (AttackToggled && !SwapAttackMove)
    {
        // Default layout: attack-move lives on the LEFT button. Arm the line drag before
        // HandleAttackMovePressed clears AttackToggled. This branch never reaches the box-select
        // code, so bSelectFriendly stays false and the selection is stable for the whole drag.
        if (CanStartFormationLineDrag())
        {
            FHitResult DragHit;
            GetHitResultUnderCursor(ECollisionChannel::ECC_Visibility, false, DragHit);
            if (DragHit.bBlockingHit)
            {
                BeginFormationLineDrag(DragHit.Location, /*bAttackMove=*/true, /*bFromRightMouse=*/false);
            }
        }

        WriteSelectionDiag(TEXT("LeftClickPressedMass"), TEXT("AttackMove"));
        HandleAttackMovePressed();
    }
    else
    {
        FHitResult HitPawn;
        // Cascade over Pawn -> WorldDynamic -> Visibility, see GetSelectableHitUnderCursor.
        // The fallback formerly here checked `!HitPawn.bBlockingHit` and therefore never ran:
        // the Pawn trace goes through buildings and construction sites and hits the landscape, and
        // that IS a blocking hit. Buildings and WorkAreas could therefore not be selected by single
        // click - via rectangle selection in the HUD they could, because it uses no
        // trace. Exactly this pattern was the symptom.
        GetSelectableHitUnderCursor(HitPawn);

        // Check if any unit is currently aiming an ability, dragging a workarea, or if we have an indicator active
        bool bAnyUnitIsAimingOrDragging = bUsedKeyboardAbilityBeforeClick;
        if (!bAnyUnitIsAimingOrDragging)
        {
            if (CurrentDraggedAbilityIndicator)
            {
                bAnyUnitIsAimingOrDragging = true;
            }
            else
            {
                for (AUnitBase* U : SelectedUnits)
                {
                    // A unit that is already CASTING (a building printing a unit, a cast in progress) keeps its
                    // snapshot for the whole cast but waits for no click. Counting it as aiming sent every left
                    // click of the selection to the server - and with a "keep selection" ability anywhere in the
                    // selection no box select and no deselect worked any more until ESC (12.11.2026).
                    if (U && (U->CurrentDraggedWorkArea
                        || (U->CurrentSnapshot.AbilityClass && U->GetUnitState() != UnitData::Casting)))
                    {
                        bAnyUnitIsAimingOrDragging = true;
                        break;
                    }
                }
            }
        }

        if (bSpectatorClick)
        {
            bAnyUnitIsAimingOrDragging = false;
        }

        if (bAnyUnitIsAimingOrDragging)
        {
            WriteSelectionDiag(TEXT("LeftClickPressedMass"), TEXT("AbilityUnderCursor"));
            // Indicator Cleanup (Client-side)
            for (AUnitBase* U : SelectedUnits)
            {
                if (U && U->CurrentSnapshot.AbilityClass)
                {
                    UGameplayAbilityBase* AbilityCDO = U->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
                    if (AbilityCDO && AbilityCDO->AbilityIndicatorClass)
                    {
                        HandleAbilityIndicatorEnd(U);
                    }
                }
            }

            bUsedKeyboardAbilityBeforeClick = false; // consume the flag
            bClickWasForAbility = true; // the answer (Client_ContinueSelectionAfterAbility) shows no enemy stats
            // Send client work area transform (if any) to ensure server has the same placement
            bool bHasClientWorkAreaTransform = false;
            FTransform ClientWorkAreaTransform;
            if (SelectedUnits.Num() > 0 && SelectedUnits[0] && SelectedUnits[0]->CurrentDraggedWorkArea)
            {
                bHasClientWorkAreaTransform = true;
                ClientWorkAreaTransform = SelectedUnits[0]->CurrentDraggedWorkArea->GetActorTransform();
            }
            Server_HandleAbilityUnderCursor(SelectedUnits, HitPawn, WorkAreaIsSnapped, DropWorkAreaFailedSound, bHasClientWorkAreaTransform, ClientWorkAreaTransform, SavedAbilityIndex);
        }
        else
        {
            // Skip server and just continue with selection locally
            WriteSelectionDiag(TEXT("LeftClickPressedMass"), HitPawn.bBlockingHit ? TEXT("ContinueSelection_Hit") : TEXT("ContinueSelection_NoHit"));
            Client_ContinueSelectionAfterAbility(HitPawn);
        }
        return;
    }
	
}

void ACustomControllerBase::Server_HandleAbilityUnderCursor_Implementation(const TArray<AUnitBase*>& Units, const FHitResult& HitPawn, bool bWorkAreaIsSnapped, USoundBase* InDropWorkAreaFailedSound, bool bHasClientWorkAreaTransform, FTransform ClientWorkAreaTransform, int32 InAbilityIndex)
{
	if (IsSpectatorController()) return; // Spectators may select, not command (IsSpectatorController).
    if (Units.Num() == 0)
    {
        // Always answer - without a reply the click neither selected nor started a box.
        Client_ContinueSelectionAfterAbility(HitPawn);
        return;
    }

    // Ensure server has the same transform for the dragged work area as the client
    if (bHasClientWorkAreaTransform && Units[0] && Units[0]->CurrentDraggedWorkArea)
    {
        Units[0]->CurrentDraggedWorkArea->SetActorTransform(ClientWorkAreaTransform);
    }
    // A unit dragging a work area has no CurrentSnapshot, and InAbilityIndex is the ability PAGE, not the slot -
    // so the else branch below read an unrelated ability. Take the ability that spawned the area instead.
    // Read it BEFORE the drop: DropWorkAreaForUnit clears CurrentDraggedWorkArea.
    auto WantsKeepSelectionForDraggedArea = [](const AUnitBase* U) -> bool
    {
        if (!U || !U->CurrentDraggedWorkArea || !U->DraggedWorkAreaAbilityClass)
        {
            return false;
        }
        const UGameplayAbilityBase* AbilityCDO = U->DraggedWorkAreaAbilityClass->GetDefaultObject<UGameplayAbilityBase>();
        return AbilityCDO && AbilityCDO->bKeepSelectionAfterAbility;
    };
    TSet<const AUnitBase*> DraggingUnitsKeepSelection;
    for (const AUnitBase* U : Units)
    {
        if (WantsKeepSelectionForDraggedArea(U))
        {
            DraggingUnitsKeepSelection.Add(U);
        }
    }

    // Try to drop any active work area for the first unit using the new parameterized variant
    if (Units[0] && Units[0]->CurrentDraggedWorkArea)
    {
        if (!Units[0]->CurrentDraggedWorkArea->InstantDrop) DropWorkAreaForUnit(Units[0], bWorkAreaIsSnapped, InDropWorkAreaFailedSound);
    }

    bool AbilityFired = false;
    bool AbilityUnSynced = false;
    bool bFromCooldown = false;
    bool bAnyAbilityWantsToKeepSelection = false;
    // From units WITHOUT a running ability: only meaningful when the click fired nothing (the keyboard-pressed
    // ability is not synced yet / on cooldown). Next to a unit whose ability did fire it must not swallow the
    // click - InAbilityIndex is the ability PAGE, so it reads an unrelated slot of an idle unit.
    bool bIdleUnitWantsToKeepSelection = false;

    if (this->IsShiftPressed)
    {
        bAnyAbilityWantsToKeepSelection = true;
    }

    for (AUnitBase* U : Units)
    {
        // Casting = already executing, the click is not aimed at it (same rule as LeftClickPressedMass).
        if (U && U->CurrentSnapshot.AbilityClass && U->GetUnitState() == UnitData::Casting)
        {
            continue;
        }
        if (U && U->CurrentSnapshot.AbilityClass)
        {

            // Indicator Cleanup (Server-side)
            UGameplayAbilityBase* AbilityCDO = U->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
            if (AbilityCDO)
            {
                if (AbilityCDO->AbilityIndicatorClass)
                {
                    HandleAbilityIndicatorEnd(U);
                }

                if (AbilityCDO->bKeepSelectionAfterAbility)
                {
                    bAnyAbilityWantsToKeepSelection = true;
                }
            }

            FireAbilityMouseHit(U, HitPawn);
            AbilityFired = true;
        }
        else if (U && DraggingUnitsKeepSelection.Contains(U))
        {
            // Work-area drop of a keep-selection ability: the drop itself is the ability's action.
            AbilityUnSynced = true;
            bAnyAbilityWantsToKeepSelection = true;
        }
        else if (U)
        {
            AbilityUnSynced = true;
            TArray<TSubclassOf<UGameplayAbilityBase>> AbilityArray = GetAbilityArrayForUnit(U);
            if (AbilityArray.IsValidIndex(InAbilityIndex))
            {
                if (UGameplayAbilityBase* AbilityCDO = AbilityArray[InAbilityIndex]->GetDefaultObject<UGameplayAbilityBase>())
                {
                    if (AbilityCDO->bKeepSelectionAfterAbility)
                    {
                        bIdleUnitWantsToKeepSelection = true;
                        if (AGASUnit* GASUnit = Cast<AGASUnit>(U))
                        {
                            if (GASUnit->IsAbilityOnCooldownByClass(AbilityArray[InAbilityIndex]))
                            {
                                bFromCooldown = true;
                            }
                        }
                    }
                }
            }
        }
    }

    if (bIdleUnitWantsToKeepSelection && !AbilityFired)
    {
        bAnyAbilityWantsToKeepSelection = true;
    }

    if ((AbilityFired || AbilityUnSynced) && bAnyAbilityWantsToKeepSelection)
    {
        // Reset the flag for the client, but don't perform selection follow-up
        Client_ContinueSelectionAfterAbility(FHitResult(), false, true);
        return;
    }

    // Ask owning client to continue with selection handling
    Client_ContinueSelectionAfterAbility(HitPawn, bFromCooldown, false);
}

void ACustomControllerBase::Client_ContinueSelectionAfterAbility_Implementation(const FHitResult& HitPawn, bool bFromCooldown, bool bResetFlagOnly)
{
    // Clicked to place / aim an ability: an enemy under the cursor was the target, not a request for its stats.
    const bool bWasAbilityClick = bClickWasForAbility;
    bClickWasForAbility = false;

    if (bFromCooldown) {
        // Ability attempt failed due to cooldown; skip deselection now and set flag for next click
        bDeselectOnNextClick = true;
        WriteSelectionDiag(TEXT("ContinueSelection"), TEXT("Skipped_FromCooldown"));
        return; 
    }

    bool bWasDeselectFlagActive = bDeselectOnNextClick;
    bDeselectOnNextClick = false;

    if (bResetFlagOnly)
    {
        WriteSelectionDiag(TEXT("ContinueSelection"), TEXT("Skipped_ResetFlagOnly"));
        return;
    }

    // Prevent any selection changes or deselection if an ability button is currently held down
    if (!HeldAbilityInputs.IsEmpty())
    {
        WriteSelectionDiag(TEXT("ContinueSelection"), TEXT("Blocked_HeldAbilityInputs"));
        return;
    }

    if (bWasDeselectFlagActive) {
        HUDBase->DeselectAllUnits();
    } 

    // if we hit a pawn, try to select it (client-side UI and input state)
    if (HitPawn.bBlockingHit && HUDBase)
    {
        AActor* HitActor = HitPawn.GetActor();
        if (HitActor && !RTSGround::IsGround(HitActor))
            ClickedActor = HitActor;
        else
            ClickedActor = nullptr;

        AUnitBase* HitUnit = GetUnitFromHitResult(HitPawn);
        
        // --- NEW: Select ConstructionUnit if we clicked on a WorkArea ---
        if (!HitUnit && HitActor)
        {
            if (AWorkArea* WorkArea = Cast<AWorkArea>(HitActor))
            {
                if (WorkArea->ConstructionUnit)
                {
                    HitUnit = WorkArea->ConstructionUnit;
                }
            }
        }
        // ----------------------------------------------------------------

        ASpeakingUnit* SUnit = Cast<ASpeakingUnit>(HitActor);

        if (HitUnit && HitUnit->CanBeSelected && (HitUnit->TeamId == SelectableTeamId || SelectableTeamId == 0) && !SUnit)
        {
            const double Now = GetWorld() ? GetWorld()->GetRealTimeSeconds() : 0.0;
            // Two ways, either is enough: the OS double click event (Windows' own time/distance tolerance - the
            // trace of the second click may hit a neighbour of the same kind), or two own clicks on this unit.
            const bool bOsDoubleClick = bLeftDoubleClickPending;
            bLeftDoubleClickPending = false;
            const bool bDoubleClick = bOsDoubleClick || (LastClickedUnit.Get() == HitUnit && LastClickTime >= 0.0
                && Now - LastClickTime <= DoubleClickSeconds);
            // A third click starts a new pair instead of counting as another double click.
            LastClickedUnit = bDoubleClick ? nullptr : HitUnit;
            LastClickTime = bDoubleClick ? -1.0 : Now;

            if (IsCtrlPressed || bDoubleClick)
            {
                // Ctrl+click / double click selects only the units of the SAME Blueprint currently on
                // screen (no tag: two units with the same tag can be different types).
                // Ctrl+digit (control group) stays with SelectUnitsWithTag and still gets all on the map.
                // Purely local: the selection lives in the HUD, the server gets the units with every order.
                SelectVisibleUnitsWithTag(FGameplayTag(), HitUnit);
            }
            else
            {
                HUDBase->DeselectAllUnits();
                HUDBase->SetUnitSelected(HitUnit, bIsAi);
                DragUnitBase(HitUnit);

                if (CameraBase)
                {
                    if (CameraBase->AutoLockOnSelect)
                    {
                        LockCameraToUnit = true;
                    }
                }
            }
        }
        else
        {
            // A unit we cannot select (an enemy): show its stats. The box-select below still starts as before.
            if (!bWasAbilityClick && HitUnit && !SUnit && HitUnit->TeamId != SelectableTeamId && HitUnit->GetUnitState() != UnitData::Dead)
            {
                ShowUnitStatsPopup(HitUnit);
            }
            HUDBase->InitialPoint = HUDBase->GetMousePos2D();
            HUDBase->bSelectFriendly = true;
        }
    }
}

void ACustomControllerBase::SelectVisibleUnitsWithTag(FGameplayTag Tag, AUnitBase* ClickedUnit)
{
    if (!HUDBase || !GetWorld())
    {
        return;
    }
    int32 SizeX = 0, SizeY = 0;
    GetViewportSize(SizeX, SizeY);

    TArray<AUnitBase*> NewSelection;
    for (TActorIterator<AUnitBase> It(GetWorld()); It; ++It)
    {
        AUnitBase* Unit = *It;
        if (!IsValid(Unit) || !Unit->CanBeSelected || Unit->GetUnitState() == UnitData::Dead || IsForeignCameraUnit(Unit)
            || (Unit->TeamId != SelectableTeamId && SelectableTeamId != 0))
        {
            continue;
        }
        // Without a tag the class of the clicked unit counts as the kind.
        const bool bSameKind = Tag.IsValid()
            ? Unit->UnitTags.HasAnyExact(FGameplayTagContainer(Tag))
            : (ClickedUnit && Unit->GetClass() == ClickedUnit->GetClass());
        if (!bSameKind && Unit != ClickedUnit)
        {
            continue;
        }
        FVector2D Screen;
        const bool bOnScreen = ProjectWorldLocationToScreen(Unit->GetMassActorLocation(), Screen)
            && Screen.X >= 0.f && Screen.Y >= 0.f && Screen.X <= SizeX && Screen.Y <= SizeY;
        if (bOnScreen || Unit == ClickedUnit)
        {
            NewSelection.Add(Unit);
        }
    }
    NewSelection.Sort([](const AUnitBase& A, const AUnitBase& B) { return A.GetName() < B.GetName(); });

    AbilityArrayIndex = 0;
    Client_UpdateHUDSelection_Implementation(NewSelection, SelectableTeamId);
}

void ACustomControllerBase::LeftClickReleasedMass()
{
	if (bReplayViewing)
	{
		LeftClickIsPressed = false;
		return;
	}

	// Run before the bookkeeping below: FinishFormationLineDrag reads SelectedUnits, and the
	// line below overwrites it from the HUD.
	FinishFormationLineDrag(/*bFromRightMouse=*/false);

	LeftClickIsPressed = false;
	// A double click on the ground must not turn the next single click on a unit into one.
	bLeftDoubleClickPending = false;
	HUDBase->bSelectFriendly = false;
	SelectedUnits = HUDBase->SelectedUnits;

	DropUnitBase();
	int BestIndex = GetHighestPriorityWidgetIndex();
	CurrentUnitWidgetIndex = BestIndex;
	AExtendedCameraBase* ExtendedCameraBase = Cast<AExtendedCameraBase>(CameraBase);
	if (ExtendedCameraBase)
	{
		if(ExtendedCameraBase->TabToggled)
		{
			SetWidgets(BestIndex);
		}
	}
	
}
