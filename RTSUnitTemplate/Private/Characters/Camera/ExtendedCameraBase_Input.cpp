// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AExtendedCameraBase: input bindings and input handlers (split from ExtendedCameraBase.cpp, 22.12.2026 - no logic change).

#include "Characters/Camera/ExtendedCameraBase.h"
#include "Core/RTSLog.h"
#include "GameFramework/PlayerController.h"
#include "Framework/Application/SlateApplication.h"
#include "EngineUtils.h"
#include "Actors/WinLoseConfigActor.h"
#include "Characters/Unit/BuildingBase.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "Components/SkeletalMeshComponent.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "Hud/PathProviderHUD.h"
#include "GameModes/ResourceGameMode.h"
#include "GameStates/ResourceGameState.h"
#include "GameStates/UpgradeGameState.h"
#include "GAS/GAS.h"
#include "Widgets/AbilityChooser.h"
#include "Widgets/ResourceWidget.h"
#include "Widgets/TaggedUnitSelector.h"
#include "Widgets/TalentChooser.h"
#include "Widgets/UnitWidgetSelector.h"
#include "Widgets/AttributeTreeWidget.h"
#include "Characters/Unit/LevelUnit.h"
#include "Widgets/SoundControlWidget.h"
#include "Widgets/WinConditionWidget.h"
#include "Widgets/WinLoseWidget.h"
#include "Core/RTSUnitTemplateSettings.h"
#include "Core/WinConditionNarration.h"
#include "System/StoryTriggerQueueSubsystem.h"
#include "Actors/StoryTriggerActor.h"
#include "Engine/DataTable.h"
#include "Sound/SoundBase.h"
#include "Widgets/StoryWidgetBase.h"
#include "Blueprint/WidgetBlueprintLibrary.h"
#include "Blueprint/UserWidget.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Text/STextBlock.h"
#include "Styling/CoreStyle.h"
#include "Engine/GameViewportClient.h"
#include "Engine/Engine.h"
#include "Controller/Input/RTSKeyBindings.h"
#include "Widgets/ControlWidget.h"
#include "Widgets/KeyLayoutWidgets.h"
#include "EnhancedInputSubsystems.h"
#include "InputMappingContext.h"


void AExtendedCameraBase::BindCameraInputActions(UEnhancedInputComponentBase* EnhancedInputComponentBase)
{
	if (!EnhancedInputComponentBase)
	{
		return;
	}

	const FGameplayTags& GameplayTags = FGameplayTags::Get();

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_Space_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 7);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_Space_Released, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 8);

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_W_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 1);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_W_Released, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 111);

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_S_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 2);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_S_Released, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 222);

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_A_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 3);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_A_Released, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 333);

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_D_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 4);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_D_Released, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 444);

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_X_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 5);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_X_Released, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 555);

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_Y_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 6);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_Y_Released, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 666);

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_Q_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 9);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_E_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 10);

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_Q_Released, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 999);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_E_Released, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 101010);

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_P_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 14);

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_Scroll_D1, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 13);
	//EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_Scroll_D2, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 13);

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_Middle_Mouse_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 16);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_Middle_Mouse_Released, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 17);
}

void AExtendedCameraBase::BindGameplayInputActions(UEnhancedInputComponentBase* EnhancedInputComponentBase)
{
	if (!EnhancedInputComponentBase)
	{
		return;
	}

	const FGameplayTags& GameplayTags = FGameplayTags::Get();

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_Tab_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::Input_Tab_Pressed, 0);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_Tab_Released, ETriggerEvent::Triggered, this, &AExtendedCameraBase::Input_Tab_Released, 0);

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_V_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::Input_V_Pressed, 0);

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_LeftClick_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::Input_LeftClick_Pressed, 0);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_LeftClick_Released, ETriggerEvent::Triggered, this, &AExtendedCameraBase::Input_LeftClick_Released, 0);

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_RightClick_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::Input_RightClick_Pressed, 0);

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_G_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::Input_G_Pressed, 0);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_A_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::Input_A_Pressed, 0);
	// Needs the CPressed InputAction in ControlAsset + a C key row in IMC_Controls. BindActionByTag
	// returns silently when the tag has no entry in the InputConfig, so a missing asset row shows
	// up as "the key does nothing" with no log at all.
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_C_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::Input_C_Pressed, 0);

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_Shift_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::Input_Shift_Pressed, 0);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_Shift_Released, ETriggerEvent::Triggered, this, &AExtendedCameraBase::Input_Shift_Released, 0);

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_Ctrl_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::Input_Ctrl_Pressed, 0);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_Ctrl_Released, ETriggerEvent::Triggered, this, &AExtendedCameraBase::Input_Ctrl_Released, 0);

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_R_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 18);

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_T_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 12);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_O_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 15);

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_1_Pressed, ETriggerEvent::Started, this, &AExtendedCameraBase::SwitchControllerStateMachine, 21);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_2_Pressed, ETriggerEvent::Started, this, &AExtendedCameraBase::SwitchControllerStateMachine, 22);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_3_Pressed, ETriggerEvent::Started, this, &AExtendedCameraBase::SwitchControllerStateMachine, 23);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_4_Pressed, ETriggerEvent::Started, this, &AExtendedCameraBase::SwitchControllerStateMachine, 24);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_5_Pressed, ETriggerEvent::Started, this, &AExtendedCameraBase::SwitchControllerStateMachine, 25);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_6_Pressed, ETriggerEvent::Started, this, &AExtendedCameraBase::SwitchControllerStateMachine, 26);

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_1_Released, ETriggerEvent::Completed, this, &AExtendedCameraBase::SwitchControllerStateMachine, 2121);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_2_Released, ETriggerEvent::Completed, this, &AExtendedCameraBase::SwitchControllerStateMachine, 2222);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_3_Released, ETriggerEvent::Completed, this, &AExtendedCameraBase::SwitchControllerStateMachine, 2323);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_4_Released, ETriggerEvent::Completed, this, &AExtendedCameraBase::SwitchControllerStateMachine, 2424);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_5_Released, ETriggerEvent::Completed, this, &AExtendedCameraBase::SwitchControllerStateMachine, 2525);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_6_Released, ETriggerEvent::Completed, this, &AExtendedCameraBase::SwitchControllerStateMachine, 2626);

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_F1_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 27);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_F2_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 28);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_F3_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 29);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_F4_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 30);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_F5_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 31);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_F6_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 32);

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_F1_Released, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 2727);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_F2_Released, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 2828);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_F3_Released, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 2929);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_F4_Released, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 3030);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_F5_Released, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 3131);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_F6_Released, ETriggerEvent::Triggered, this, &AExtendedCameraBase::SwitchControllerStateMachine, 3232);

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_Alt_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::Input_Alt_Pressed, 0);
	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_Alt_Released, ETriggerEvent::Triggered, this, &AExtendedCameraBase::Input_Alt_Released, 0);

	EnhancedInputComponentBase->BindActionByTag(InputConfig, GameplayTags.InputTag_Esc_Pressed, ETriggerEvent::Triggered, this, &AExtendedCameraBase::Input_Esc_Pressed, 0);
}

void AExtendedCameraBase::OnAbilityInputDetected(EGASAbilityInputID InputID, AGASUnit* SelectedUnit, const TArray<TSubclassOf<UGameplayAbilityBase>>& AbilitiesArray)
{

	if(SelectedUnit && InputID != EGASAbilityInputID::None)
	{
		//UE_LOG(LogRTSCamera, Warning, TEXT("OnAbilityInputDetected: Activating ability ID %d for unit: %s"), static_cast<int32>(InputID), *SelectedUnit->GetName());
		SelectedUnit->ActivateAbilityByInputID(InputID, AbilitiesArray, FHitResult(), Cast<APlayerController>(GetController()));
	}
}

void AExtendedCameraBase::ExecuteOnAbilityInputDetected(EGASAbilityInputID InputID, ACameraControllerBase* CamController)
{
	if(!CamController) return;
	
	if (AExtendedControllerBase* ExtController = Cast<AExtendedControllerBase>(CamController))
	{
		ExtController->SetAbilityInputHeld(InputID, true);
	}
	
	CamController->ActivateKeyboardAbilitiesOnMultipleUnits(InputID);
	
}

// ================================================================================================
// LUX-ANPASSUNG (16.08.2026) — left click fires, ONLY in direct control.
// If a CameraUnit is set AND it does not follow the mouse (CameraUnitMouseFollow == false),
// left click triggers the same ability as key 1 (AbilityOne = first entry
// in the active AbilityArray). The original click routine (LeftClickPressedMass, JumpCamera,
// MoveToClick) then hangs on SHIFT + left click.
// Without a CameraUnit or with CameraUnitMouseFollow == true everything stays unchanged.
// Common condition for press and release, so the two never diverge.
// ================================================================================================
bool AExtendedCameraBase::LuxUseLeftClickAsAbility(ACameraControllerBase* CameraControllerBase) const
{
	return CameraControllerBase
		&& CameraControllerBase->CameraUnitWithTag
		&& CameraControllerBase->bUnitDirectControl
		&& !CameraControllerBase->CameraUnitMouseFollow
		&& !CameraControllerBase->IsShiftPressed;
}
// ===================== ENDE LUX-ANPASSUNG =======================================================

void AExtendedCameraBase::Input_LeftClick_Pressed(const FInputActionValue& InputActionValue, int32 Camstate)
{
	ACameraControllerBase* CameraControllerBase = Cast<ACameraControllerBase>(GetController());

	if(BlockControls)
	{
		// Diagnostics for stuck selection (01.10.2026): the click that already ends here also belongs in the CSV.
		if (CameraControllerBase)
		{
			CameraControllerBase->WriteSelectionDiag(TEXT("Input_LeftClick_Pressed"), TEXT("Blocked_BlockControls"));
		}
		return;
	}

	// ============================================================================================
	// LUX-ANPASSUNG (16.08.2026) — see LuxUseLeftClickAsAbility() above.
	// Original: the LeftClickPressedMass/JumpCamera block stood directly here.
	// ============================================================================================
	if (LuxUseLeftClickAsAbility(CameraControllerBase))
	{
		// ----------------------------------------------------------------------------------------
		// LUX-ANPASSUNG (28.08.2026) - a click while aiming belongs to the aiming ability.
		// If the target indicator of an ability with bIndicatorClicksAdvanceAbility (grenade) is up,
		// this click counts for IT instead of starting AbilityOne (the shot). See
		// ACameraControllerBase::LuxTryAdvanceIndicatorAbilityWithClick.
		// bLuxLeftClickWasAbility stays false: no hold was started, so the
		// release must not end one either.
		// ----------------------------------------------------------------------------------------
		if (CameraControllerBase->LuxTryAdvanceIndicatorAbilityWithClick())
		{
			bLuxLeftClickWasAbility = false;
			return;
		}
		// ===================== ENDE LUX-ANPASSUNG ===============================================

		// Identical to pressing key 1 (HandleState_AbilityOne). Internally also sets
		// SetAbilityInputHeld(AbilityOne, true), so continuous fire runs while held.
		ExecuteOnAbilityInputDetected(EGASAbilityInputID::AbilityOne, CameraControllerBase);
		bLuxLeftClickWasAbility = true;
		CameraControllerBase->WriteSelectionDiag(TEXT("Input_LeftClick_Pressed"), TEXT("LuxDirectControl_Ability"));
		return;
	}
	bLuxLeftClickWasAbility = false;
	// ===================== ENDE LUX-ANPASSUNG ===================================================

	if(CameraControllerBase)
	{
		CameraControllerBase->LeftClickPressedMass();
		CameraControllerBase->JumpCamera();
	}

	if(CameraControllerBase && CameraControllerBase->IsShiftPressed)
	{
		SetCameraState(CameraData::MoveToClick);
	}

}

void AExtendedCameraBase::Input_LeftClick_Released(const FInputActionValue& InputActionValue, int32 Camstate)
{
	if(BlockControls) return;

	ACameraControllerBase* CameraControllerBase = Cast<ACameraControllerBase>(GetController());

	// ============================================================================================
	// LUX-ANPASSUNG (16.08.2026) — counterpart to the press branch.
	// If the click was treated as an ability, the hold must be ended on release -
	// just like releasing key 1 (SwitchControllerStateMachine, case 2121). Otherwise
	// a continuous-fire weapon fires on forever. bLuxLeftClickWasAbility instead of another
	// state check, because Shift or the CameraUnit can change between press and release
	// - otherwise the held state would get stuck.
	// Original: the LeftClickReleasedMass call stood directly here.
	// ============================================================================================
	if (bLuxLeftClickWasAbility)
	{
		bLuxLeftClickWasAbility = false;
		if (AExtendedControllerBase* LuxExtPC = Cast<AExtendedControllerBase>(CameraControllerBase))
		{
			LuxExtPC->SetAbilityInputHeld(EGASAbilityInputID::AbilityOne, false);
		}
		return;
	}
	// ===================== ENDE LUX-ANPASSUNG ===================================================

	if(CameraControllerBase)
	{
		CameraControllerBase->LeftClickReleasedMass();
	}
}

void AExtendedCameraBase::Input_RightClick_Pressed(const FInputActionValue& InputActionValue, int32 Camstate)
{
	if(BlockControls) return;
	
	ACameraControllerBase* CameraControllerBase = Cast<ACameraControllerBase>(GetController());
	// Right mouse steering of the CameraUnit (Prologue): the press belongs to the steering, no move order.
	if (CameraControllerBase && CameraControllerBase->IsCameraUnitSteerMode())
	{
		return;
	}
	if(CameraControllerBase)
	{
		CameraControllerBase->RightClickPressedMass();
	}
}

void AExtendedCameraBase::Input_C_Pressed(const FInputActionValue& InputActionValue, int32 Camstate)
{
	if(BlockControls) return;

	ACameraControllerBase* CameraControllerBase = Cast<ACameraControllerBase>(GetController());
	if(CameraControllerBase)
	{
		CameraControllerBase->CycleGridFormationShape();
	}
}

void AExtendedCameraBase::Input_G_Pressed(const FInputActionValue& InputActionValue, int32 Camstate)
{
	if(BlockControls) return;
	
	ACameraControllerBase* CameraControllerBase = Cast<ACameraControllerBase>(GetController());
	if(CameraControllerBase)
	{
		CameraControllerBase->ToggleLockCamToCharacter();
	}
}

void AExtendedCameraBase::Input_A_Pressed(const FInputActionValue& InputActionValue, int32 CamState)
{
	if(BlockControls) return;

	/*
	ACameraControllerBase* CameraControllerBase = Cast<ACameraControllerBase>(GetController());
	if(CameraControllerBase)
	{
		CameraControllerBase->TPressed();
	} */
}

void AExtendedCameraBase::Input_Alt_Pressed(const FInputActionValue& InputActionValue, int32 Camstate)
{
	if(BlockControls) return;
	
	ACameraControllerBase* CameraControllerBase = Cast<ACameraControllerBase>(GetController());
	if(CameraControllerBase)
	{
		CameraControllerBase->AltIsPressed = true;
	}
}

void AExtendedCameraBase::Input_Alt_Released(const FInputActionValue& InputActionValue, int32 Camstate)
{
	// NO BlockControls exit (01.10.2026): a release must always arrive, otherwise
	// AltIsPressed gets stuck as soon as a menu opens while holding - the same rule as for the
	// ability keys in SwitchControllerStateMachine.
	ACameraControllerBase* CameraControllerBase = Cast<ACameraControllerBase>(GetController());
	if(CameraControllerBase)
	{
		CameraControllerBase->AltIsPressed = false;
	}
}

void AExtendedCameraBase::Input_Ctrl_Pressed(const FInputActionValue& InputActionValue, int32 Camstate)
{
	if(BlockControls) return;
	
	ACameraControllerBase* CameraControllerBase = Cast<ACameraControllerBase>(GetController());
	if(CameraControllerBase)
	{
		CameraControllerBase->IsCtrlPressed = true;
	}
}

void AExtendedCameraBase::Input_Ctrl_Released(const FInputActionValue& InputActionValue, int32 Camstate)
{
	// NO BlockControls exit (01.10.2026), see Input_Alt_Released.
	ACameraControllerBase* CameraControllerBase = Cast<ACameraControllerBase>(GetController());
	if(CameraControllerBase)
	{
		CameraControllerBase->IsCtrlPressed = false;
	}
}



void AExtendedCameraBase::ApplyGameAndUiInputMode()
{
	APlayerController* PC = Cast<APlayerController>(GetController());
	if (!PC)
	{
		return;
	}

	FInputModeGameAndUI InputMode;
	InputMode.SetHideCursorDuringCapture(false);
	// LockAlways instead of DoNotLock: otherwise every Tab or Esc press lifts the confinement
	// that the project setting prescribes, and the pointer wanders out of the
	// window on the next edge scroll.
	InputMode.SetLockMouseToViewportBehavior(
		bKeepMouseLockedInUiMode ? EMouseLockMode::LockAlways : EMouseLockMode::DoNotLock);
	PC->SetInputMode(InputMode);
}

void AExtendedCameraBase::Input_Tab_Pressed(const FInputActionValue& InputActionValue, int32 CamState)
{
	// DIAGNOSTICS hotkey sticking (28.11.2026, stays until revoked): Tab "repairs" hanging number keys.
	// Record what Tab finds BEFORE it sets the input mode anew - above all who has keyboard focus.
	if (const AExtendedControllerBase* DiagPC = Cast<AExtendedControllerBase>(GetController()))
	{
		if (DiagPC->IsLocalController() && FSlateApplication::IsInitialized())
		{
			const TSharedPtr<SWidget> Focus = FSlateApplication::Get().GetKeyboardFocusedWidget();
		}
	}

	ApplyGameAndUiInputMode();

	if(BlockControls) return;

	const ACameraControllerBase* HoldingPC = Cast<ACameraControllerBase>(GetController());
	if (HoldingPC && TabMode == 4 && HoldingPC->IsTalentPauseHoldingTree())
	{
		return;
	}

	TabMode = (TabMode + 1) % 5; // 0 = off, 1 = Resource, 2 = Control, 3 = WinCondition, 4 = AttributeTree

	UpdateTabModeUI();
}

void AExtendedCameraBase::Input_Tab_Released(const FInputActionValue& InputActionValue, int32 CamState)
{
	Input_Tab_Released_BP(CamState);
}

void AExtendedCameraBase::Input_V_Pressed(const FInputActionValue& InputActionValue, int32 CamState)
{
	ACustomControllerBase* CustomController = Cast<ACustomControllerBase>(GetController());
	if (CustomController)
	{
		CustomController->ShowFriendlyHealthbars();
	}
}

void AExtendedCameraBase::Input_Tab_Released_BP(int32 CamState)
{
}

void AExtendedCameraBase::Input_Shift_Pressed(const FInputActionValue& InputActionValue, int32 CamState)
{
	if(BlockControls) return;
	
	ACameraControllerBase* CameraControllerBase = Cast<ACameraControllerBase>(GetController());
	
	if(CameraControllerBase)
	{
		CameraControllerBase->ShiftPressed();
	}
}

void AExtendedCameraBase::Input_Shift_Released(const FInputActionValue& InputActionValue, int32 CamState)
{
	if(BlockControls) return;
	
	ACameraControllerBase* CameraControllerBase = Cast<ACameraControllerBase>(GetController());
	
	if(CameraControllerBase)
	{
		CameraControllerBase->ShiftReleased();
	}
}

void AExtendedCameraBase::Input_Esc_Pressed(const FInputActionValue& InputActionValue, int32 CamState)
{
	ApplyGameAndUiInputMode();

	// Keyboard windows (layout choice, keyboard) lie above the menu - Esc closes them first.
	if (CloseKeyLayoutWindows())
	{
		return;
	}

	// Spectating after a defeat / surrender: Esc brings back the defeat window (its Spectate button only hid it),
	// not the Esc menu. An Esc menu that is already open still closes first (branch below).
	if (!IsMapMenuOpen())
	{
		if (ACameraControllerBase* SpectatePC = Cast<ACameraControllerBase>(GetController()))
		{
			UWinLoseWidget* DefeatWindow = SpectatePC->SpectateReturnWidget.Get();
			if (DefeatWindow && DefeatWindow->IsInViewport() && DefeatWindow->IsHiddenForSpectate())
			{
				DefeatWindow->ShowAgainAfterSpectate();
				return;
			}
		}
	}

	if (MapMenuWidget)
	{
		// IsVisible, not == Visible: a menu shown as (Self)HitTestInvisible (HUD button) counts as open too.
		// Reported 27.11.2026: Esc with the menu open cancelled the ability queue instead of closing the menu.
		if (IsMapMenuOpen())
		{
			// An open sub page (graphics settings) goes back to the menu first; reported 09.11.2026: closed
			// together with the menu, it was still open the next time Esc opened the menu.
			if (MapMenuWidget->CloseSubPage())
			{
				return;
			}
			MapMenuWidget->SetVisibility(ESlateVisibility::Collapsed);
			BlockControls = false;
			UpdateViewportBlur(TabToggled);
		}
		else
		{
			ACameraControllerBase* CameraControllerBase = Cast<ACameraControllerBase>(GetController());
			if (CameraControllerBase && CameraControllerBase->HUDBase)
			{
				// If we have selected units, cancel their actions before deselecting
				if (CameraControllerBase->HUDBase->SelectedUnits.Num() > 0)
				{
					// Stage 1: if something is still running on a selected unit, Esc only aborts that and
					// keeps the selection - the running ability (or a building placement), and if
					// none is running, the front queue entry. Pressing repeatedly thus empties the queue,
					// like the current-ability button in the UnitWidgetSelector. Only when nothing runs anymore
					// does Esc deselect, and without a selection it opens the menu.
					bool bSomethingAborted = false;
					for (AUnitBase* Unit : CameraControllerBase->HUDBase->SelectedUnits)
					{
						if (!Unit)
						{
							continue;
						}

						AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(Unit);
						if (Worker && Worker->CurrentDraggedWorkArea)
						{
							CameraControllerBase->DestroyDraggedArea(Worker);
							CameraControllerBase->CancelCurrentAbility(Unit);
							bSomethingAborted = true;
							continue;
						}

						if (Unit->CurrentSnapshot.AbilityClass)
						{
							const UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
							if (!AbilityCDO || AbilityCDO->AbilityCanBeCanceled)
							{
								CameraControllerBase->CancelCurrentAbility(Unit);
								bSomethingAborted = true;
								continue;
							}
						}

						// Nothing (abortable) is running, but the queue is still waiting - e.g. in the short
						// pause after an abort, before the next entry starts.
						if (Unit->GetQueuedAbilities().Num() > 0)
						{
							CameraControllerBase->DeQueAbility(Unit, 0);
							bSomethingAborted = true;
						}
					}

					if (bSomethingAborted)
					{
						return;
					}

					for (AUnitBase* Unit : CameraControllerBase->HUDBase->SelectedUnits)
					{
						if (Unit)
						{
							if (Unit->IsAnyAbilityActive() && Unit->CurrentSnapshot.AbilityClass)
							{
								UGameplayAbilityBase* AbilityCDO = Unit->CurrentSnapshot.AbilityClass->GetDefaultObject<UGameplayAbilityBase>();
								if (AbilityCDO && !AbilityCDO->AbilityCanBeCanceled)
								{
									continue;
								}
							}

							// 1. Destroy any dragged work area (like a building placement)
							AWorkingUnitBase* Worker = Cast<AWorkingUnitBase>(Unit);
							if (Worker && Worker->CurrentDraggedWorkArea)
							{
								CameraControllerBase->DestroyDraggedArea(Worker);
							}

							// 2. Cancel the current ability and remove the AbilityIndicator
							CameraControllerBase->CancelCurrentAbility(Unit);
						}
					}

					// Clear selection
					CameraControllerBase->HUDBase->DeselectAllUnits();
					CameraControllerBase->SelectedUnits = CameraControllerBase->HUDBase->SelectedUnits;

					// Clear the camera's user widget (Ability/Talent choosers)
					SetUserWidget(nullptr);

					return;
				}
			}

			OpenMapMenu();
		}
	}
}

bool AExtendedCameraBase::IsMapMenuOpen() const
{
	return MapMenuWidget && MapMenuWidget->IsVisible();
}

void AExtendedCameraBase::OpenMapMenu()
{
	if (!MapMenuWidget)
	{
		return;
	}
	MapMenuWidget->CloseSubPage();
	MapMenuWidget->SetVisibility(ESlateVisibility::Visible);
	if (AExtendedControllerBase* ExtPC = Cast<AExtendedControllerBase>(GetController()))
	{
		ExtPC->ClearHeldAbilityInputs();
	}
	BlockControls = true;
	UpdateViewportBlur(true);
}
