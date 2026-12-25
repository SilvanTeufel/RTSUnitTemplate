// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// ACameraControllerBase: direct unit control (camera unit steering, client prediction) (split from CameraControllerBase.cpp, 22.12.2026 - no logic change).

#include "Controller/PlayerController/CameraControllerBase.h"
#include "Core/RTSLog.h"
#include "GameStates/UpgradeGameState.h"
#include "System/RTSTravelHelpers.h"
#include "Characters/Camera/ExtendedCameraBase.h"
#include "DrawDebugHelpers.h"
#include "Framework/Application/SlateApplication.h"
#include "Engine/World.h"
#include "UnrealClient.h"
#include "Characters/Unit/UnitBase.h" // Include UnitBase for the RPC
#include "Widgets/WinLoseWidget.h"
#include "Widgets/LoadingWidget.h"
#include "GameModes/RTSGameModeBase.h"
#include "Procedural/FullProceduralMapComponent.h"
#include "GameStates/ResourceGameState.h"
#include "Blueprint/UserWidget.h"
#include "Net/UnrealNetwork.h"
#include "TimerManager.h"
#include "Containers/Ticker.h"
#include "Engine/GameViewportClient.h"
#include "MassEntityManager.h"
#include "MassCommonFragments.h"
#include "MassMovementFragments.h" // LUX-ANPASSUNG (16.08.2026): FMassVelocityFragment for the glide
#include "MassEntityTypes.h"
#include "Mass/UnitMassTag.h"
#include "GAS/GameplayAbilityBase.h"
#include "Mass/Signals/MySignals.h" // LUX-ANPASSUNG (16.08.2026): UnitSignals::Run for the local prediction
#include "Steering/MassSteeringFragments.h" // FMassSteeringFragment for the start diagnostic
#include "Mass/UnitNavigationFragments.h" // DIAGNOSTIC (17.08.2026): path status at key press
#include "Engine/GameInstance.h"
#include "System/MapSwitchSubsystem.h"
#include "Misc/PackageName.h"
#include "InputKeyEventArgs.h"
#include "AIController.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "Actors/AutoCamWaypoint.h"
#include "Actors/AbilityIndicator.h" // LUX-ANPASSUNG (28.08.2026): indicator position as throw target
#include "Engine/GameViewportClient.h" // Include the header for UGameViewportClient
#include "Characters/Unit/LevelUnit.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Mass/MassActorBindingComponent.h"
#include "MassEntitySubsystem.h"
#include "EngineUtils.h"
#include "AI/RLAgent.h"
#include "HAL/PlatformTime.h"
#include "GameFramework/PlayerState.h"
#include "Components/AudioComponent.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Text/STextBlock.h"
#include "Styling/CoreStyle.h"
#include "Engine/Engine.h"
#include "Kismet/GameplayStatics.h"
#include "Framework/Application/SlateApplication.h"



bool ACameraControllerBase::Server_UpdateCameraUnitMovement_Validate(const FVector& TargetLocation)
{
	return CameraUnitWithTag != nullptr;
}

// ================================================================================================
// LUX-ANPASSUNG 1/3 - hard stop for direct control (16.08.2026)
// Called when the WASD key is released. Server_UpdateCameraUnitMovement is no good for
// that: it calls UpdateMoveTarget with full BaseRunSpeed onto the current position and
// sets the stop tag only with a delay - so the unit visibly rolled on (Silvan:
// "on a short tap it walks at least 150"). StopMovement() instead immediately sets
// EMassMovementAction::Stand and DesiredSpeed 0.
// ================================================================================================
void ACameraControllerBase::Server_StopCameraUnitDirect_Implementation()
{
	if (!CameraUnitWithTag) return;

	FMassEntityManager* EntityManager = nullptr;
	FMassEntityHandle EntityHandle;
	if (!CameraUnitWithTag->GetMassEntityData(EntityManager, EntityHandle) || !EntityManager)
	{
		return;
	}

	const FVector StopLoc = CameraUnitWithTag->GetMassActorLocation();

	// Direct control ended -> tag off, from now on normal pathfinding applies again.
	//
	// MUST be up here, not at the end: the glide branch further down returns early
	// (return in the glide case), so the tag stayed set after EVERY normal movement.
	// Result: the movement processor keeps steering the unit to the glide point, overshoots
	// it and oscillates around it - exactly the reported wobble while standing on the server.
	// The glide itself does not need the tag: its target is FIXED, a one-time path search
	// does not disturb. The tag only exists against the constantly moving WASD target.
	if (!EntityManager->IsProcessing()
		&& DoesEntityHaveTag(*EntityManager, EntityHandle, FMassDirectControlTag::StaticStruct()))
	{
		EntityManager->Defer().RemoveTag<FMassDirectControlTag>(EntityHandle);
		EntityManager->FlushCommands();
	}

	// ============================================================================================
	// LUX-ANPASSUNG (16.08.2026) - short glide instead of full braking.
	// Silvan: "Now we should give the unit some momentum before it stops."
	// Instead of going to speed 0 immediately, it gets a target a short distance in the
	// current walking direction. Mass arrival logic brakes it there - that yields
	// the inertia without introducing a physics force of our own.
	// The direction comes from the velocity fragment (AActor::GetVelocity() is always
	// zero for Mass units). If the unit already stands, it falls back to the hard stop.
	// Set to 0 via UnitDirectStopGlide = old behaviour.
	// ============================================================================================
	if (HasAuthority() && UnitDirectStopGlide > 1.f)
	{
		FVector GlideDir = FVector::ZeroVector;
		if (const FMassVelocityFragment* VelFrag =
			EntityManager->GetFragmentDataPtr<FMassVelocityFragment>(EntityHandle))
		{
			GlideDir = VelFrag->Value;
			GlideDir.Z = 0.f;
			GlideDir = GlideDir.GetSafeNormal();
		}

		if (!GlideDir.IsNearlyZero() && CameraUnitWithTag->Attributes)
		{
			if (FMassMoveTargetFragment* MoveTargetFrag =
				EntityManager->GetFragmentDataPtr<FMassMoveTargetFragment>(EntityHandle))
			{
				const FVector GlideTarget = StopLoc + GlideDir * UnitDirectStopGlide;

				::UpdateMoveTarget(*MoveTargetFrag, GlideTarget,
					CameraUnitWithTag->Attributes->GetRunSpeed(), GetWorld());

				// StoredLocation MUST be the glide target, otherwise the idle rule
				// "walk back to StoredLocation" pulls the unit back again afterwards.
				if (FMassAIStateFragment* AiStateFrag =
					EntityManager->GetFragmentDataPtr<FMassAIStateFragment>(EntityHandle))
				{
					AiStateFrag->StoredLocation = GlideTarget;
				}

				// Deliberately NO AddStopMovementTagToEntity(): the tag would freeze the unit
				// immediately and undo the glide again.
				return;
			}
		}
	}
	// ===================== ENDE LUX-ANPASSUNG ===================================================

	if (HasAuthority())
	{
		if (FMassMoveTargetFragment* MoveTargetFrag =
			EntityManager->GetFragmentDataPtr<FMassMoveTargetFragment>(EntityHandle))
		{
			// ':: ' is needed: AController has its own StopMovement() method which otherwise
			// hides the free function from UnitMassTag.h (C2660).
			::StopMovement(*MoveTargetFrag, GetWorld());

			// StopMovement() only sets Stand + speed 0 and deliberately leaves Center as is.
			// But Center here is still the look-ahead point (UnitDirectMoveLookAhead ahead)
			// set by Server_UpdateCameraUnitMovement - so move it along.
			MoveTargetFrag->Center = StopLoc;
		}

		// Silvan: "When the character stops, it only stops briefly and then moves a bit
		// further again." Cause: the IdleStateProcessor has a generic rule
		// "walk back to StoredLocation" (IdleStateProcessor.cpp ~line 405). StoredLocation
		// is set to the look-ahead point by Server_UpdateCameraUnitMovement
		// (CustomControllerBase.cpp ~line 965). After the hard stop the unit goes to Idle,
		// finds the old point far enough away there - and walks the rest.
		// Therefore also pull the stored location to the current position.
		if (FMassAIStateFragment* AiStateFrag =
			EntityManager->GetFragmentDataPtr<FMassAIStateFragment>(EntityHandle))
		{
			AiStateFrag->StoredLocation = StopLoc;
		}
	}
	else if (FMassClientPredictionFragment* PredFrag =
		EntityManager->GetFragmentDataPtr<FMassClientPredictionFragment>(EntityHandle))
	{
		// Stop client prediction too, otherwise the unit twitches back.
		PredFrag->Location = StopLoc;
		PredFrag->PredDesiredSpeed = 0.f;
		PredFrag->bHasData = true;
		PredFrag->PredSource = 3; // [PredDiag]
	}

	CameraUnitWithTag->AddStopMovementTagToEntity();
}
// ===================== ENDE LUX-ANPASSUNG 1/3 ===================================================

// ================================================================================================
// LUX-ANPASSUNG (28.08.2026) - a click while aiming belongs to the aiming ability.
// Silvan: "When AbilityIndicator is active, the next click should not activate an ability
// again but increase the ClickCounter in the same ability."
//
// Why this only affects the CameraUnit: AControllerBase::LeftClickSelect asks IsAnyAbilityActive()
// before selecting and then sends the click as FireAbilityMouseHit to the running
// ability. Direct control bypasses that routine - its left click goes straight into
// ExecuteOnAbilityInputDetected(AbilityOne) - and therefore started the shot instead of confirming
// the throw target. This function brings the existing branch to the direct control path.
//
// Deliberately NOT for every running ability: the flag bIndicatorClicksAdvanceAbility on the
// ability with the indicator decides, otherwise any running ability would lose the
// shot click.
// ================================================================================================
bool ACameraControllerBase::LuxTryAdvanceIndicatorAbilityWithClick()
{
	if (!CurrentDraggedAbilityIndicator || !CameraUnitWithTag)
	{
		return false;
	}

	// The instance does not exist on the client - there the replicated snapshot carries the class.
	const UGameplayAbilityBase* Running = CameraUnitWithTag->ActivatedAbilityInstance
		? CameraUnitWithTag->ActivatedAbilityInstance
		: (CameraUnitWithTag->CurrentSnapshot.AbilityClass
			? CameraUnitWithTag->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>()
			: nullptr);

	if (!Running || !Running->bIndicatorClicksAdvanceAbility || !Running->AbilityIndicatorClass)
	{
		return false;
	}

	// Same throttle as in LeftClickSelect. The click still counts as consumed: during the
	// lockout it must even less trigger the shot instead.
	const float Now = GetWorld()->GetTimeSeconds();
	if (Now - CameraUnitWithTag->LastMouseHitRequestTime < CameraUnitWithTag->AbilityReactivationThrottle)
	{
		return true;
	}
	CameraUnitWithTag->LastMouseHitRequestTime = Now;

	// Target point: first the ground trace that the indicator also uses (MoveAbilityIndicator_Local),
	// otherwise the indicator itself. GetHitResultUnderCursor is no good here - in
	// direct control it returns no hit (measured: mouse hit=0, target (0,0,0)), the
	// ability would have thrown into nothing. The indicator stands exactly where
	// the player is aiming anyway; so the throw visibly lands where the ring is.
	FHitResult Hit;
	FVector GroundPoint;
	if (!TraceMouseToGround(GroundPoint, Hit) || !Hit.bBlockingHit)
	{
		Hit = FHitResult();
		Hit.bBlockingHit = true;
		Hit.Location = CurrentDraggedAbilityIndicator->GetActorLocation();
		Hit.ImpactPoint = Hit.Location;
		Hit.TraceStart = Hit.Location;
		Hit.TraceEnd = Hit.Location;
	}


	FireAbilityMouseHit(CameraUnitWithTag, Hit);
	return true;
}
// ===================== ENDE LUX-ANPASSUNG =======================================================

// ================================================================================================
// LUX-ANPASSUNG 5/5 - local prediction for WASD direct control (16.08.2026)
// Sets on the controlling client the same FMassClientPredictionFragment that the
// right-click order also sets (ApplyMovePredictionToUnit). The UnitMovementProcessor then moves the
// unit on the client immediately towards Pred.Location instead of waiting for the replicated
// server position. The server stays authoritative - reconciliation keeps pulling the
// unit to the server position, which here is only a small correction since
// both approach the same target at the same speed.
// bStopping: on release the glide target is predicted (the same distance the
// server takes in Server_StopCameraUnitDirect), so client and server roll out alike.
// ================================================================================================
// Switch for A/B measuring/disabling: rts.lux.directpredict 0 = old version (server RPC only).
// Toggleable at runtime in the console so the difference can be compared directly.
static TAutoConsoleVariable<int32> CVarLuxDirectPredict(
	TEXT("rts.lux.directpredict"),
	1,
	TEXT("1 = WASD-Direktsteuerung sagt auf dem Client lokal vorher (responsiv), 0 = nur Server-RPC."),
	ECVF_Default);

void ACameraControllerBase::ApplyDirectMovePredictionLocally(const FVector& Target, bool bStopping, bool bStartingMove)
{
	if (CVarLuxDirectPredict.GetValueOnGameThread() == 0) return;

	if (!CameraUnitWithTag || !CameraUnitWithTag->Attributes) return;

	FMassEntityManager* EntityManager = nullptr;
	FMassEntityHandle EntityHandle;
	if (!CameraUnitWithTag->GetMassEntityData(EntityManager, EntityHandle) || !EntityManager) return;
	if (!EntityManager->IsEntityValid(EntityHandle)) return;

	FMassClientPredictionFragment* Pred =
		EntityManager->GetFragmentDataPtr<FMassClientPredictionFragment>(EntityHandle);
	if (!Pred) return;

	UWorld* World = GetWorld();

	if (FMassAIStateFragment* AiState = EntityManager->GetFragmentDataPtr<FMassAIStateFragment>(EntityHandle))
	{
		// Without this several client processors skip the unit ("if (SwitchingState) continue;")
		// and the prediction would only take effect a tick later.
		AiState->SwitchingState = false;
		AiState->SwitchingStateClient = false;
		// Move StoredLocation along: the idle rule "walk back to StoredLocation" would otherwise
		// pull the unit back to the old point after stopping.
		AiState->StoredLocation = Target;
	}

	// The arrival logic in the UnitMovementProcessor needs a speed > 0, also while
	// rolling out - stopping happens by reaching the (near) glide target, not via speed 0.
	Pred->Location = Target;
	Pred->PredDesiredSpeed = CameraUnitWithTag->Attributes->GetRunSpeed();
	Pred->PredAcceptanceRadius = CameraUnitWithTag->MovementAcceptanceRadius > 0.f
		? CameraUnitWithTag->MovementAcceptanceRadius
		: 50.f;
	Pred->bHasData = true;
	Pred->PredSource = 4; // [PredDiag]
	Pred->CommandPredictTime = World ? World->GetTimeSeconds() : 0.f;

	// ============================================================================================
	// LUX-ANPASSUNG 6/6 (17.08.2026) - animation speed: do NOT write it here.
	//
	// The first attempt was to set FMassVelocityFragment in the prediction itself, because the AnimBP
	// reads its speed from it (UnitBaseAnimInstance -> MassSpeed) and it stayed 0 on the client.
	// That was wrong: the fragment is at the same time the INTEGRATION STATE of the movement.
	// UUnitApplyMassMovementProcessor accelerates from Velocity towards DesiredVelocity - whoever
	// overwrites Velocity every frame keeps resetting that build-up. Measured: steering
	// constant 800, actual speed oscillating 290-518, in 0.22 s only 74 instead of ~176
	// units of distance. Exactly the reported sluggishness on the client.
	//
	// The real cause of the 0 was a MISSING state tag: without FMassStateRunTag
	// the applier skips the entity and does not update its velocity at all. The tag is
	// set below - so the applier maintains the fragment itself, and the animation is right without
	// any intervention from here.
	// ============================================================================================

	// ============================================================================================
	// DIAGNOSTIC (17.08.2026) - where exactly does the sluggishness on key press come from?
	// Silvan: "Starting to walk is still very sluggish on the client".
	// Candidates are pathfinding (the processor sets DesiredVelocity to ZERO meanwhile),
	// a movement lock, or a state in which the client mover skips the unit.
	// Only the first second of each movement, only client - silent afterwards.
	// ============================================================================================
	if (bStartingMove)
	{
		DiagnosticStartTime = World ? World->GetTimeSeconds() : 0.f;
		DiagnosticStartLocation = CameraUnitWithTag->GetMassActorLocation();
	}
	if (!bStopping && DiagnosticStartTime > 0.f && World && World->GetTimeSeconds() - DiagnosticStartTime < 1.0f)
	{
		const FMassSteeringFragment* St = EntityManager->GetFragmentDataPtr<FMassSteeringFragment>(EntityHandle);
		const FMassVelocityFragment* Ve = EntityManager->GetFragmentDataPtr<FMassVelocityFragment>(EntityHandle);
		const FUnitNavigationPathFragment* Pf = EntityManager->GetFragmentDataPtr<FUnitNavigationPathFragment>(EntityHandle);
		const FMassAIStateFragment* Ai = EntityManager->GetFragmentDataPtr<FMassAIStateFragment>(EntityHandle);
	}

	// ============================================================================================
	// Carry the direct control tag on the CLIENT too - counterpart to the server.
	//
	// These lines had accidentally dropped out when removing the velocity block; the
	// log then showed "Pfadsuche=1 Steer=0" again and [ApplierDiag] stayed silent. Without the tag
	// the client searches a new path every tick (the WASD target moves along with the
	// unit) and the processor sets steering to zero during the search - that is the
	// sluggishness when starting to walk and also the reason for speed 0 in the animation.
	// Remove it again when stopping: otherwise a later right-click order would send the unit
	// straight ahead instead of around obstacles.
	// ============================================================================================
	if (!EntityManager->IsProcessing())
	{
		const bool bHasTag =
			DoesEntityHaveTag(*EntityManager, EntityHandle, FMassDirectControlTag::StaticStruct());
		if (bStopping && bHasTag)
		{
			EntityManager->Defer().RemoveTag<FMassDirectControlTag>(EntityHandle);
			EntityManager->FlushCommands();
		}
		else if (bStartingMove && !bHasTag)
		{
			EntityManager->Defer().AddTag<FMassDirectControlTag>(EntityHandle);
			EntityManager->FlushCommands();
		}
	}

	if (!bStartingMove)
	{
		return;
	}

	// Check the ENTITY tag, NOT CameraUnitWithTag->GetUnitState().
	//
	// The actor state on the client is the replicated value and already says "Run" - the
	// condition was therefore practically always false on the client, the tag was never set, and
	// without the tag UUnitApplyMassMovementProcessor skips the entity (see above). The tag is
	// what matters, so it is what gets queried.
	// Still only set on change: SetUnitState rewrites tags and would otherwise keep
	// switching states at 60 Hz.
	if (!DoesEntityHaveTag(*EntityManager, EntityHandle, FMassStateRunTag::StaticStruct()))
	{
		const FMassCombatStatsFragment* Stats =
			EntityManager->GetFragmentDataPtr<FMassCombatStatsFragment>(EntityHandle);
		const bool bAttackingOrPausing =
			DoesEntityHaveTag(*EntityManager, EntityHandle, FMassStateAttackTag::StaticStruct()) ||
			DoesEntityHaveTag(*EntityManager, EntityHandle, FMassStatePauseTag::StaticStruct());

		// Shooting while walking: then do NOT switch to Run, otherwise the attack cycle aborts.
		// The prediction above still moves the unit.
		if (!(Stats && Stats->bCanMoveWhileAttacking && bAttackingOrPausing))
		{
			if (FMassAIStateFragment* AiState = EntityManager->GetFragmentDataPtr<FMassAIStateFragment>(EntityHandle))
			{
				AiState->PlaceholderSignal = UnitSignals::Run;
			}
			CameraUnitWithTag->SetUnitState(UnitData::Run);
			if (!EntityManager->IsProcessing())
			{
				EntityManager->Defer().AddTag<FMassStateRunTag>(EntityHandle);
				EntityManager->FlushCommands();
			}
		}
	}
}


void ACameraControllerBase::Server_UpdateCameraUnitMovement_Implementation(const FVector& TargetLocation)
{
	if (!CameraUnitWithTag || !CameraUnitWithTag->Attributes || bIsCameraMovementHaltedByUI) return;

	if (CameraUnitWithTag)
	{
		if (TargetLocation.Equals(CameraUnitWithTag->GetMassActorLocation(), 10.0f))
		{
			FMassEntityManager* EntityManager = nullptr;
			FMassEntityHandle EntityHandle;
			if (CameraUnitWithTag->GetMassEntityData(EntityManager, EntityHandle) && EntityManager)
			{
				if (HasAuthority())
				{
					if (FMassMoveTargetFragment* MoveTargetFragmentPtr = EntityManager->GetFragmentDataPtr<FMassMoveTargetFragment>(EntityHandle))
					{
						UpdateMoveTarget(*MoveTargetFragmentPtr, CameraUnitWithTag->GetMassActorLocation(), CameraUnitWithTag->Attributes->GetRunSpeed(), GetWorld());
					}
				}
				else if (FMassClientPredictionFragment* PredFrag = EntityManager->GetFragmentDataPtr<FMassClientPredictionFragment>(EntityHandle))
				{
					PredFrag->Location = CameraUnitWithTag->GetMassActorLocation();
					PredFrag->PredDesiredSpeed = CameraUnitWithTag->Attributes->GetRunSpeed();
					PredFrag->PredAcceptanceRadius = 50.f;
					PredFrag->bHasData = true;
					PredFrag->PredSource = 5; // [PredDiag]
				}
			}
			CameraUnitWithTag->AddStopMovementTagToEntity();
			return;
		}

		// ============================================================================
		// LUX-ANPASSUNG 2/3 (server side) - exception ONLY for direct control.
		// Otherwise the original rule applies unchanged. In direct control only
		// a real cast stops; a merely running ability (shooting) does not, otherwise
		// every movement request during firing gets discarded.
		// Original: if (GetUnitState() == UnitData::Casting || ActivatedAbilityInstance != nullptr)
		// ============================================================================
		const bool bDirectCtrl = bUnitDirectControl && !CameraUnitMouseFollow;
		const bool bBlocked = bDirectCtrl
			? (CameraUnitWithTag->GetUnitState() == UnitData::Casting)
			: (CameraUnitWithTag->GetUnitState() == UnitData::Casting
			   || CameraUnitWithTag->ActivatedAbilityInstance != nullptr);
		if (bBlocked)
		{
			return;
		}
		// ===================== ENDE LUX-ANPASSUNG 2/3 ===============================

		// Carry the same tag server-side as on the client, otherwise the server runs with pathfinding
		// and the client without - reconciliation then keeps correcting back and forth.
		if (bDirectCtrl)
		{
			FMassEntityManager* EM = nullptr;
			FMassEntityHandle EH;
			if (CameraUnitWithTag->GetMassEntityData(EM, EH) && EM && !EM->IsProcessing()
				&& !DoesEntityHaveTag(*EM, EH, FMassDirectControlTag::StaticStruct()))
			{
				EM->Defer().AddTag<FMassDirectControlTag>(EH);
				EM->FlushCommands();
			}
		}

		bool bNavMod = false;
		FVector ValidatedLocation = TraceRunLocation(TargetLocation, bNavMod); // Projects the position onto the navmesh/ground.

		if (bNavMod)
		{
			// Position is invalid, do not move.
			return;
		}

		//DrawDebugCircle(GetWorld(), ValidatedLocation, 40.f, 16, FColor::Green, false, 0.5f);
		const float Speed = CameraUnitWithTag->Attributes->GetRunSpeed();

		CorrectSetUnitMoveTarget(GetWorld(), CameraUnitWithTag, ValidatedLocation, Speed, CameraUnitWithTag->MovementAcceptanceRadius);
	}
}

bool ACameraControllerBase::IsCameraUnitSteerMode() const
{
	return bSteerCameraUnitWithRightMouse && CameraUnitWithTag && CameraBase
		&& (LockCameraToCharacter || (bUnitDirectControl && !CameraUnitMouseFollow))
		&& CurrentDraggedAbilityIndicator == nullptr;
}

bool ACameraControllerBase::IsCursorOverUIButton() const
{
	if (!FSlateApplication::IsInitialized())
	{
		return false;
	}
	FSlateApplication& App = FSlateApplication::Get();
	const FWidgetPath Path = App.LocateWindowUnderMouse(App.GetCursorPos(), App.GetInteractiveTopLevelWindows(), true);
	static const FName ButtonType(TEXT("SButton"));
	for (int32 i = Path.Widgets.Num() - 1; i >= 0; --i)
	{
		if (Path.Widgets[i].Widget->GetType() == ButtonType)
		{
			return true;
		}
	}
	return false;
}

bool ACameraControllerBase::UpdateCameraUnitSteering(float DeltaTime)
{
	if (!IsLocalController() || !IsCameraUnitSteerMode())
	{
		bCameraUnitSteering = false;
		bCameraUnitSteerHeadingHeld = false;
		return false;
	}
	float MouseX = 0.f, MouseY = 0.f;
	const bool bHasMouse = GetMousePosition(MouseX, MouseY);
	if (bHasMouse && IsInputKeyDown(EKeys::RightMouseButton))
	{
		if (!bCameraUnitSteering)
		{
			// Start from the camera's yaw (WASD keeps its meaning), or from a heading still being caught up with.
			if (!bCameraUnitSteerHeadingHeld)
			{
				CameraUnitSteerYaw = static_cast<float>(CameraBase->SpringArmRotator.Yaw);
			}
			bCameraUnitSteering = true;
			CameraUnitSteerAnchor = FVector2D(MouseX, MouseY);
		}
		else
		{
			const float Dx = MouseX - static_cast<float>(CameraUnitSteerAnchor.X);
			if (!FMath::IsNearlyZero(Dx))
			{
				CameraUnitSteerYaw = FRotator::ClampAxis(CameraUnitSteerYaw + Dx * CameraUnitSteerDegreesPerPixel);
				// Cursor back to where the button went down: endless steering, no edge in the way.
				SetMouseLocation(FMath::RoundToInt(CameraUnitSteerAnchor.X), FMath::RoundToInt(CameraUnitSteerAnchor.Y));
			}
		}
		bCameraUnitSteerHeadingHeld = true;
		return true;
	}
	bCameraUnitSteering = false;
	if (bCameraUnitSteerHeadingHeld)
	{
		// Released: the camera swings onto the heading, then WASD follows the camera again.
		if (CameraBase->RotateCamYawTowards(CameraUnitSteerYaw, CameraUnitSteerReleaseSwingSpeed, DeltaTime, 3.f))
		{
			bCameraUnitSteerHeadingHeld = false;
			RotateCamBehindCooldown = RotateCamBehindDelayAfterManual;
		}
	}
	return bCameraUnitSteerHeadingHeld;
}
