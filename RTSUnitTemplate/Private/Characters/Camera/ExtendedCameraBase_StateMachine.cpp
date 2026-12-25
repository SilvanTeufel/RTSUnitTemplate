// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AExtendedCameraBase: controller state machine (HandleState_* handlers) (split from ExtendedCameraBase.cpp, 22.12.2026 - no logic change).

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


void AExtendedCameraBase::SwitchControllerStateMachine(const FInputActionValue& InputActionValue, int32 NewCameraState)
{
    ACameraControllerBase* CameraControllerBase = Cast<ACameraControllerBase>(GetController());
    if (!CameraControllerBase) return;

    // Ability key releases must run even while controls are blocked: if a menu opens while the key
    // is down, this release is the only thing that clears HeldAbilityInputs, and a stale entry
    // permanently blocks deselection in Client_ContinueSelectionAfterAbility.
    if (AExtendedControllerBase* ExtPC = Cast<AExtendedControllerBase>(CameraControllerBase))
    {
        switch (NewCameraState)
        {
        case 2121: ExtPC->SetAbilityInputHeld(EGASAbilityInputID::AbilityOne, false); return;
        case 2222: ExtPC->SetAbilityInputHeld(EGASAbilityInputID::AbilityTwo, false); return;
        case 2323: ExtPC->SetAbilityInputHeld(EGASAbilityInputID::AbilityThree, false); return;
        case 2424: ExtPC->SetAbilityInputHeld(EGASAbilityInputID::AbilityFour, false); return;
        case 2525: ExtPC->SetAbilityInputHeld(EGASAbilityInputID::AbilityFive, false); return;
        case 2626: ExtPC->SetAbilityInputHeld(EGASAbilityInputID::AbilitySix, false); return;
        }
    }

    // Everything below is a real control action and stays blocked while a menu is open.
    if (BlockControls) return;

    // Stuck selection (01.10.2026): a stale Alt/Ctrl would otherwise steer the key press into the
    // wrong branch or block ActivateKeyboardAbilitiesOnMultipleUnits. Only here on
    // a real key press, no tick. The RL agent is excluded (IsHumanLocalPlayer).
    CameraControllerBase->HealStaleModifierFlags(TEXT("SwitchControllerStateMachine"));

    if (CameraControllerBase->AltIsPressed)
    	{  switch (NewCameraState)
    		{
    			case 0:
    				{

    				}break;
    			case 13:
    				{
    					HandleState_ScrollZoom(InputActionValue, CameraControllerBase);
    				}break;
    			case 21: CameraControllerBase->SelectUnitsWithTag(CameraControllerBase->KeyTagAlt1, CameraControllerBase->SelectableTeamId); break; // ExecuteOnAbilityInputDetected(EGASAbilityInputID::AbilitySeven, CameraControllerBase);break;
    			case 22: CameraControllerBase->SelectUnitsWithTag(CameraControllerBase->KeyTagAlt2, CameraControllerBase->SelectableTeamId); break;// ExecuteOnAbilityInputDetected(EGASAbilityInputID::AbilityEight, CameraControllerBase); break;
    			case 23: CameraControllerBase->SelectUnitsWithTag(CameraControllerBase->KeyTagAlt3, CameraControllerBase->SelectableTeamId); break; // ExecuteOnAbilityInputDetected(EGASAbilityInputID::AbilityNine, CameraControllerBase); break;
    			case 24: CameraControllerBase->SelectUnitsWithTag(CameraControllerBase->KeyTagAlt4, CameraControllerBase->SelectableTeamId); break;// ExecuteOnAbilityInputDetected(EGASAbilityInputID::AbilityTen, CameraControllerBase); break;
    			case 25: CameraControllerBase->SelectUnitsWithTag(CameraControllerBase->KeyTagAlt5, CameraControllerBase->SelectableTeamId); break;
    			case 26: CameraControllerBase->SelectUnitsWithTag(CameraControllerBase->KeyTagAlt6, CameraControllerBase->SelectableTeamId); break;
    			default: break;
    		}
    	}
    	
        if (CameraControllerBase->IsCtrlPressed)
        {
            switch (NewCameraState)
            {
            	
            case 0:
            	{

            	}break;
            case 1: CameraControllerBase->SelectUnitsWithTag(CameraControllerBase->KeyTagCtrlW, CameraControllerBase->SelectableTeamId); break;
            case 111: HandleState_StopMoveW(CameraControllerBase); break;
            case 2: HandleState_MoveS(CameraControllerBase); break;
            case 222: HandleState_StopMoveS(CameraControllerBase); break;
            case 3: HandleState_MoveA(CameraControllerBase); break;
            case 333: HandleState_StopMoveA(CameraControllerBase); break;
            case 4: HandleState_MoveD(CameraControllerBase); break;
            case 444: HandleState_StopMoveD(CameraControllerBase); break;
            case 5: HandleState_ZoomIn(CameraControllerBase); break;
            case 555: HandleState_StopZoomIn(CameraControllerBase); break;
            case 6: HandleState_ZoomOut(CameraControllerBase); break;
            case 666: HandleState_StopZoomOut(CameraControllerBase); break;
            case 11: HandleState_LockOnCharacter(); break;
            case 14: HandleState_OrbitAndMove(); break;
            case 15: HandleState_SpawnEffects(CameraControllerBase); break;
            case 7:
            	{
            		CameraControllerBase->SpacePressed();
            		
            		if(GetCameraState() != CameraData::LockOnCharacterWithTag)
            			SetCameraState(CameraData::ZoomOutPosition);
            	} break;
            case 8:
            	{
            		CameraControllerBase->SpaceReleased();
            		
            		if(GetCameraState() != CameraData::LockOnCharacterWithTag)
            			SetCameraState(CameraData::ZoomInPosition);
            	} break;
            case 9: CameraControllerBase->SelectUnitsWithTag(CameraControllerBase->KeyTagCtrlQ, CameraControllerBase->SelectableTeamId); break;
            case 999: HandleState_StopRotateLeft(CameraControllerBase); break;
            case 10: CameraControllerBase->SelectUnitsWithTag(CameraControllerBase->KeyTagCtrlE, CameraControllerBase->SelectableTeamId); break;
            case 101010: HandleState_StopRotateRight(CameraControllerBase); break;
            case 13: 
                if (SwapScroll) HandleState_AbilityArrayIndex(InputActionValue, CameraControllerBase);
                else HandleState_ScrollZoom(InputActionValue, CameraControllerBase);
                break;
            case 18: CameraControllerBase->SelectUnitsWithTag(CameraControllerBase->KeyTagCtrlR, CameraControllerBase->SelectableTeamId); break;
            case 21: CameraControllerBase->SelectUnitsWithTag(CameraControllerBase->KeyTagCtrl1, CameraControllerBase->SelectableTeamId); break; // ExecuteOnAbilityInputDetected(EGASAbilityInputID::AbilitySeven, CameraControllerBase);break;
            case 22: CameraControllerBase->SelectUnitsWithTag(CameraControllerBase->KeyTagCtrl2, CameraControllerBase->SelectableTeamId); break;// ExecuteOnAbilityInputDetected(EGASAbilityInputID::AbilityEight, CameraControllerBase); break;
            case 23: CameraControllerBase->SelectUnitsWithTag(CameraControllerBase->KeyTagCtrl3, CameraControllerBase->SelectableTeamId); break; // ExecuteOnAbilityInputDetected(EGASAbilityInputID::AbilityNine, CameraControllerBase); break;
            case 24: CameraControllerBase->SelectUnitsWithTag(CameraControllerBase->KeyTagCtrl4, CameraControllerBase->SelectableTeamId); break;// ExecuteOnAbilityInputDetected(EGASAbilityInputID::AbilityTen, CameraControllerBase); break;
            case 25: CameraControllerBase->SelectUnitsWithTag(CameraControllerBase->KeyTagCtrl5, CameraControllerBase->SelectableTeamId); break;
            case 26: CameraControllerBase->SelectUnitsWithTag(CameraControllerBase->KeyTagCtrl6, CameraControllerBase->SelectableTeamId); break;
            case 27: CameraControllerBase->SelectUnitsWithTag(CameraControllerBase->KeyTagF1, CameraControllerBase->SelectableTeamId); break;
            case 28: CameraControllerBase->SelectUnitsWithTag(CameraControllerBase->KeyTagF2, CameraControllerBase->SelectableTeamId); break;
            case 29: CameraControllerBase->SelectUnitsWithTag(CameraControllerBase->KeyTagF3, CameraControllerBase->SelectableTeamId); break;
            case 30: CameraControllerBase->SelectUnitsWithTag(CameraControllerBase->KeyTagF4, CameraControllerBase->SelectableTeamId); break;
            default: break;
            }
        }
        else
        {
            switch (NewCameraState)
            {
            case 1: HandleState_MoveW_NoCtrl(CameraControllerBase); break;
            case 111: HandleState_StopMoveW_NoCtrl(CameraControllerBase); break;
            case 2: HandleState_MoveS_NoCtrl(CameraControllerBase); break;
            case 222: HandleState_StopMoveS_NoCtrl(CameraControllerBase); break;
            case 3: HandleState_MoveA_NoCtrl(CameraControllerBase); break;
            case 333: HandleState_StopMoveA_NoCtrl(CameraControllerBase); break;
            case 4: HandleState_MoveD_NoCtrl(CameraControllerBase); break;
            case 444: HandleState_StopMoveD_NoCtrl(CameraControllerBase); break;
            case 5: HandleState_ZoomIn_NoCtrl(CameraControllerBase); break;
            case 555: HandleState_StopZoomIn_NoCtrl(CameraControllerBase); break;
            case 6: HandleState_ZoomOut_NoCtrl(CameraControllerBase); break;
            case 666: HandleState_StopZoomOut_NoCtrl(CameraControllerBase); break;
            case 7:
            	{
            		CameraControllerBase->SpacePressed();
            	} break;
            case 8:
            	{
            		CameraControllerBase->SpaceReleased();
            		
            		if(GetCameraState() != CameraData::LockOnCharacterWithTag)
            			SetCameraState(CameraData::ZoomInPosition);
            	} break;
            case 9: HandleState_RotateLeft_NoCtrl(CameraControllerBase); break;
            case 999: HandleState_StopRotateLeft_NoCtrl(CameraControllerBase); break;
            case 10: HandleState_RotateRight_NoCtrl(CameraControllerBase); break;
            case 101010: HandleState_StopRotateRight_NoCtrl(CameraControllerBase); break;
            case 12: HandleState_TPressed(CameraControllerBase); break;
            case 13: 
                if (SwapScroll) HandleState_ScrollZoom(InputActionValue, CameraControllerBase);
                else HandleState_AbilityArrayIndex(InputActionValue, CameraControllerBase);
                break;
            case 16: HandleState_MiddleMousePressed(CameraControllerBase); break;
            case 17: HandleState_MiddleMouseReleased(CameraControllerBase); break;
            case 18: CameraControllerBase->SetHoldPositionOnSelectedUnits(); break;
            case 21: ExecuteOnAbilityInputDetected(EGASAbilityInputID::AbilityOne, CameraControllerBase);break;
            case 22: ExecuteOnAbilityInputDetected(EGASAbilityInputID::AbilityTwo, CameraControllerBase); break;
            case 23: ExecuteOnAbilityInputDetected(EGASAbilityInputID::AbilityThree, CameraControllerBase); break;
            case 24: ExecuteOnAbilityInputDetected(EGASAbilityInputID::AbilityFour, CameraControllerBase); break;
            case 25: ExecuteOnAbilityInputDetected(EGASAbilityInputID::AbilityFive, CameraControllerBase); break;
            case 26: ExecuteOnAbilityInputDetected(EGASAbilityInputID::AbilitySix, CameraControllerBase); break;
            case 27:
                bFKeyPressed[0] = true;
                FKeyHoldTimes[0] = 0.f;
                bFKeyTagAssigned[0] = false;
                break;
            case 28:
                bFKeyPressed[1] = true;
                FKeyHoldTimes[1] = 0.f;
                bFKeyTagAssigned[1] = false;
                break;
            case 29:
                bFKeyPressed[2] = true;
                FKeyHoldTimes[2] = 0.f;
                bFKeyTagAssigned[2] = false;
                break;
            case 30:
                bFKeyPressed[3] = true;
                FKeyHoldTimes[3] = 0.f;
                bFKeyTagAssigned[3] = false;
                break;
            case 31:
                bFKeyPressed[4] = true;
                FKeyHoldTimes[4] = 0.f;
                bFKeyTagAssigned[4] = false;
                break;
            case 32:
                bFKeyPressed[5] = true;
                FKeyHoldTimes[5] = 0.f;
                bFKeyTagAssigned[5] = false;
                break;
            case 2727:
                if (bFKeyPressed[0]) {
                    CameraControllerBase->SelectUnitsWithTag(CameraControllerBase->KeyTagF1, CameraControllerBase->SelectableTeamId);
                    bFKeyPressed[0] = false;
                }
                break;
            case 2828:
                if (bFKeyPressed[1]) {
                    CameraControllerBase->SelectUnitsWithTag(CameraControllerBase->KeyTagF2, CameraControllerBase->SelectableTeamId);
                    bFKeyPressed[1] = false;
                }
                break;
            case 2929:
                if (bFKeyPressed[2]) {
                    CameraControllerBase->SelectUnitsWithTag(CameraControllerBase->KeyTagF3, CameraControllerBase->SelectableTeamId);
                    bFKeyPressed[2] = false;
                }
                break;
            case 3030:
                if (bFKeyPressed[3]) {
                    CameraControllerBase->SelectUnitsWithTag(CameraControllerBase->KeyTagF4, CameraControllerBase->SelectableTeamId);
                    bFKeyPressed[3] = false;
                }
                break;
            case 3131:
                if (bFKeyPressed[4]) {
                    CameraControllerBase->SelectUnitsWithTag(CameraControllerBase->KeyTagF5, CameraControllerBase->SelectableTeamId);
                    bFKeyPressed[4] = false;
                }
                break;
            case 3232:
                if (bFKeyPressed[5]) {
                    CameraControllerBase->SelectUnitsWithTag(CameraControllerBase->KeyTagF6, CameraControllerBase->SelectableTeamId);
                    bFKeyPressed[5] = false;
                }
                break;
            default: break;
            }
        }
}

// ------------------------------------------------------------------------------------------------
// Shared bodies of the HandleState_* key handlers (22.12.2026). Each one is the former copy of the
// W/S/A/D, zoom or rotate variant with the controller field passed in - same order of statements.
// ------------------------------------------------------------------------------------------------
void AExtendedCameraBase::BeginMoveKey(ACameraControllerBase* CameraControllerBase, int& PressedState)
{
	if (CameraControllerBase->CameraUnitWithTag) return;

	if (GetCameraState() == CameraData::OrbitAndMove)
	{
		CameraControllerBase->CamIsRotatingLeft = false;
		CameraControllerBase->CamIsRotatingRight = false;
	}

	PressedState = 1;
	CameraControllerBase->LockCameraToUnit = false;
	SetCameraState(CameraData::MoveWASD);
}

void AExtendedCameraBase::BeginMoveKey_NoCtrl(ACameraControllerBase* CameraControllerBase, int& PressedState)
{
	PressedState = 1;
	CameraControllerBase->LockCameraToUnit = false;

	if (GetCameraState() != CameraData::LockOnCharacterWithTag)
		SetCameraState(CameraData::MoveWASD);
}

void AExtendedCameraBase::BeginZoomKey(ACameraControllerBase* CameraControllerBase, int& ZoomState, CameraData::CameraState ZoomCameraState)
{
	ZoomState = 1;

	if (GetCameraState() != CameraData::LockOnCharacterWithTag)
		SetCameraState(ZoomCameraState);
}

void AExtendedCameraBase::BeginHoldRotate(ACameraControllerBase* CameraControllerBase, bool& RotatingFlag, CameraData::CameraState HoldCameraState)
{
	RotatingFlag = true;
	if (!CameraControllerBase->LockCameraToCharacter &&
		!CameraControllerBase->WIsPressedState &&
		!CameraControllerBase->AIsPressedState &&
		!CameraControllerBase->SIsPressedState &&
		!CameraControllerBase->DIsPressedState)
	{
		if (GetCameraState() != CameraData::LockOnCharacterWithTag)
			SetCameraState(HoldCameraState);
	}
}

void AExtendedCameraBase::SetRotate_NoCtrl(ACameraControllerBase* CameraControllerBase, bool& RotatingFlag, bool& MirroredFlag, bool bOn, CameraData::CameraState HoldCameraState)
{
	if (GetCameraState() != CameraData::LockOnCharacterWithTag)
	{
		RotatingFlag = bOn;
		if (bOn)
		{
			SetCameraState(HoldCameraState);
		}
	}
	else
	{
		MirroredFlag = bOn;
	}
}

void AExtendedCameraBase::HandleState_MoveW(ACameraControllerBase* CameraControllerBase)
{
	BeginMoveKey(CameraControllerBase, CameraControllerBase->WIsPressedState);
}

void AExtendedCameraBase::HandleState_StopMoveW(ACameraControllerBase* CameraControllerBase)
{
	// NO early return: see comment at the top of this file -
	// a swallowed release lets the camera keep moving forever.
	CameraControllerBase->WIsPressedState = 2;
}

void AExtendedCameraBase::HandleState_MoveS(ACameraControllerBase* CameraControllerBase)
{
	BeginMoveKey(CameraControllerBase, CameraControllerBase->SIsPressedState);
}

void AExtendedCameraBase::HandleState_StopMoveS(ACameraControllerBase* CameraControllerBase)
{
	// NO early return: see comment at the top of this file -
	// a swallowed release lets the camera keep moving forever.
	CameraControllerBase->SIsPressedState = 2;
}

void AExtendedCameraBase::HandleState_MoveA(ACameraControllerBase* CameraControllerBase)
{
	BeginMoveKey(CameraControllerBase, CameraControllerBase->AIsPressedState);
}

void AExtendedCameraBase::HandleState_StopMoveA(ACameraControllerBase* CameraControllerBase)
{
	// NO early return: see comment at the top of this file -
	// a swallowed release lets the camera keep moving forever.
	CameraControllerBase->AIsPressedState = 2;
}

void AExtendedCameraBase::HandleState_MoveD(ACameraControllerBase* CameraControllerBase)
{
	BeginMoveKey(CameraControllerBase, CameraControllerBase->DIsPressedState);
}

void AExtendedCameraBase::HandleState_StopMoveD(ACameraControllerBase* CameraControllerBase)
{
	// NO early return: see comment at the top of this file -
	// a swallowed release lets the camera keep moving forever.
	CameraControllerBase->DIsPressedState = 2;
}

void AExtendedCameraBase::HandleState_ZoomIn(ACameraControllerBase* CameraControllerBase)
{
	BeginZoomKey(CameraControllerBase, CameraControllerBase->CamIsZoomingInState, CameraData::ZoomIn);
}

void AExtendedCameraBase::HandleState_StopZoomIn(ACameraControllerBase* CameraControllerBase)
{
	CameraControllerBase->CamIsZoomingInState = 2;
}

void AExtendedCameraBase::HandleState_ZoomOut(ACameraControllerBase* CameraControllerBase)
{
	BeginZoomKey(CameraControllerBase, CameraControllerBase->CamIsZoomingOutState, CameraData::ZoomOut);
}

void AExtendedCameraBase::HandleState_StopZoomOut(ACameraControllerBase* CameraControllerBase)
{
	CameraControllerBase->CamIsZoomingOutState = 2;
}

void AExtendedCameraBase::HandleState_LockOnCharacter()
{
    if (GetCameraState() != CameraData::LockOnCharacterWithTag)
        SetCameraState(CameraData::LockOnCharacter);
}

void AExtendedCameraBase::HandleState_OrbitAndMove()
{
    if (GetCameraState() != CameraData::LockOnCharacterWithTag)
        SetCameraState(CameraData::OrbitAndMove);
}

void AExtendedCameraBase::HandleState_SpawnEffects(ACameraControllerBase* CameraControllerBase)
{
    CameraControllerBase->SpawnMissileRain(4, FVector(1000.f, -1000.f, 1000.f));
    CameraControllerBase->SpawnEffectArea(3, FVector(1000.f, -1000.f, 10.f), FVector(5), CameraControllerBase->EffectAreaClass);
}

void AExtendedCameraBase::HandleState_RotateLeft(ACameraControllerBase* CameraControllerBase)
{
	BeginHoldRotate(CameraControllerBase, CameraControllerBase->CamIsRotatingLeft, CameraData::HoldRotateLeft);
}

void AExtendedCameraBase::HandleState_StopRotateLeft(ACameraControllerBase* CameraControllerBase)
{
	CameraControllerBase->CamIsRotatingLeft = false;
}

void AExtendedCameraBase::HandleState_RotateRight(ACameraControllerBase* CameraControllerBase)
{
	BeginHoldRotate(CameraControllerBase, CameraControllerBase->CamIsRotatingRight, CameraData::HoldRotateRight);
}

void AExtendedCameraBase::HandleState_StopRotateRight(ACameraControllerBase* CameraControllerBase)
{
	CameraControllerBase->CamIsRotatingRight = false;
}


void AExtendedCameraBase::HandleState_MoveW_NoCtrl(ACameraControllerBase* CameraControllerBase)
{
	BeginMoveKey_NoCtrl(CameraControllerBase, CameraControllerBase->WIsPressedState);
}

void AExtendedCameraBase::HandleState_StopMoveW_NoCtrl(ACameraControllerBase* CameraControllerBase)
{
	CameraControllerBase->WIsPressedState = 2;
}

void AExtendedCameraBase::HandleState_MoveS_NoCtrl(ACameraControllerBase* CameraControllerBase)
{
	BeginMoveKey_NoCtrl(CameraControllerBase, CameraControllerBase->SIsPressedState);
}

void AExtendedCameraBase::HandleState_StopMoveS_NoCtrl(ACameraControllerBase* CameraControllerBase)
{
	CameraControllerBase->SIsPressedState = 2;
}

void AExtendedCameraBase::HandleState_MoveA_NoCtrl(ACameraControllerBase* CameraControllerBase)
{
	BeginMoveKey_NoCtrl(CameraControllerBase, CameraControllerBase->AIsPressedState);
}

void AExtendedCameraBase::HandleState_StopMoveA_NoCtrl(ACameraControllerBase* CameraControllerBase)
{
	CameraControllerBase->AIsPressedState = 2;
}

void AExtendedCameraBase::HandleState_MoveD_NoCtrl(ACameraControllerBase* CameraControllerBase)
{
	BeginMoveKey_NoCtrl(CameraControllerBase, CameraControllerBase->DIsPressedState);
}

void AExtendedCameraBase::HandleState_StopMoveD_NoCtrl(ACameraControllerBase* CameraControllerBase)
{
	CameraControllerBase->DIsPressedState = 2;
}

void AExtendedCameraBase::HandleState_ZoomIn_NoCtrl(ACameraControllerBase* CameraControllerBase)
{
	BeginZoomKey(CameraControllerBase, CameraControllerBase->CamIsZoomingInState, CameraData::ZoomIn);
}

void AExtendedCameraBase::HandleState_StopZoomIn_NoCtrl(ACameraControllerBase* CameraControllerBase)
{
	CameraControllerBase->CamIsZoomingInState = 2;
}

void AExtendedCameraBase::HandleState_ZoomOut_NoCtrl(ACameraControllerBase* CameraControllerBase)
{
	BeginZoomKey(CameraControllerBase, CameraControllerBase->CamIsZoomingOutState, CameraData::ZoomOut);
}

void AExtendedCameraBase::HandleState_StopZoomOut_NoCtrl(ACameraControllerBase* CameraControllerBase)
{
	CameraControllerBase->CamIsZoomingOutState = 2;
}

void AExtendedCameraBase::HandleState_RotateLeft_NoCtrl(ACameraControllerBase* CameraControllerBase)
{
	SetRotate_NoCtrl(CameraControllerBase, CameraControllerBase->CamIsRotatingLeft, CameraControllerBase->CamIsRotatingRight, true, CameraData::HoldRotateLeft);
}

void AExtendedCameraBase::HandleState_StopRotateLeft_NoCtrl(ACameraControllerBase* CameraControllerBase)
{
	SetRotate_NoCtrl(CameraControllerBase, CameraControllerBase->CamIsRotatingLeft, CameraControllerBase->CamIsRotatingRight, false, CameraData::HoldRotateLeft);
}

void AExtendedCameraBase::HandleState_RotateRight_NoCtrl(ACameraControllerBase* CameraControllerBase)
{
	SetRotate_NoCtrl(CameraControllerBase, CameraControllerBase->CamIsRotatingRight, CameraControllerBase->CamIsRotatingLeft, true, CameraData::HoldRotateRight);
}

void AExtendedCameraBase::HandleState_StopRotateRight_NoCtrl(ACameraControllerBase* CameraControllerBase)
{
	SetRotate_NoCtrl(CameraControllerBase, CameraControllerBase->CamIsRotatingRight, CameraControllerBase->CamIsRotatingLeft, false, CameraData::HoldRotateRight);
}


void AExtendedCameraBase::HandleState_TPressed(ACameraControllerBase* CameraControllerBase)
{
	CameraControllerBase->TPressed();

}

void AExtendedCameraBase::HandleState_PPressed(ACameraControllerBase* CameraControllerBase)
{
    HandleState_OrbitAndMove();
}

void AExtendedCameraBase::HandleState_OPressed(ACameraControllerBase* CameraControllerBase)
{
    HandleState_SpawnEffects(CameraControllerBase);
}

void AExtendedCameraBase::HandleState_AbilityArrayIndex(const FInputActionValue& InputActionValue, ACameraControllerBase* CameraControllerBase)
{
				
	if(InputActionValue.Get<float>() > 0)
	{
		CameraControllerBase->AddAbilityIndex(1);
	}
	else
	{
		CameraControllerBase->AddAbilityIndex(-1);
	}
	// Scrolled under the mouse: show the tooltip of what the button holds now, not of what it held.
	UUnitWidgetSelector::RefreshOpenTooltip();
}

void AExtendedCameraBase::HandleState_AbilityUnitIndex(const FInputActionValue& InputActionValue, ACameraControllerBase* CameraControllerBase)
{
			
	if (InputActionValue.Get<float>() > 0)
	{
		CameraControllerBase->AbilityArrayIndex = 0;
		CameraControllerBase->AddToCurrentUnitWidgetIndex(1);
	}
	else
	{
		CameraControllerBase->AbilityArrayIndex = 0;
		CameraControllerBase->AddToCurrentUnitWidgetIndex(-1);
	}
	UUnitWidgetSelector::RefreshOpenTooltip();
}

void AExtendedCameraBase::HandleState_ScrollZoom(const FInputActionValue& InputActionValue, ACameraControllerBase* CameraControllerBase)
{
	float FloatValue = InputActionValue.Get<float>();

	if(CameraControllerBase->ScrollZoomCount <= 10.f)
		CameraControllerBase->ScrollZoomCount += FloatValue*2;
				
	if(CameraControllerBase->LockCameraToCharacter)
		return;
				
	if(FloatValue > 0)
	{
		if(GetCameraState() != CameraData::LockOnCharacterWithTag)
			SetCameraState(CameraData::ScrollZoomIn);
	}
	else
	{
		if(GetCameraState() != CameraData::LockOnCharacterWithTag)
			SetCameraState(CameraData::ScrollZoomOut);
	}
}

void AExtendedCameraBase::HandleState_MiddleMousePressed(ACameraControllerBase* CameraControllerBase)
{
	float MouseX, MouseY;
	CameraControllerBase->GetMousePosition(MouseX, MouseY);
	PreviousMouseLocation.X = MouseX;
	PreviousMouseLocation.Y = MouseY;
				
	CameraControllerBase->MiddleMouseIsPressed = true;

	// Remember the angle as long as the key is held. The free rotation itself is still done by
	// RotateFree - here only the starting angle is recorded so the camera finds it again on
	// release.
	if (bReturnCameraAngleOnRelease)
	{
		BeginCameraAngleAdjust();
	}
}

void AExtendedCameraBase::HandleState_MiddleMouseReleased(ACameraControllerBase* CameraControllerBase)
{
    CameraControllerBase->MiddleMouseIsPressed = false;

	// And back to the remembered angle. Without a switch that would be a forced change
	// for everyone who has used free rotation as a permanent adjustment so far.
	if (bReturnCameraAngleOnRelease)
	{
		EndCameraAngleAdjust();
	}
}

void AExtendedCameraBase::HandleState_AbilityOne(ACameraControllerBase* CameraControllerBase)
{

    ExecuteOnAbilityInputDetected(EGASAbilityInputID::AbilityOne, CameraControllerBase);
}

void AExtendedCameraBase::HandleState_AbilityTwo(ACameraControllerBase* CameraControllerBase)
{


    ExecuteOnAbilityInputDetected(EGASAbilityInputID::AbilityTwo, CameraControllerBase);
}

void AExtendedCameraBase::HandleState_AbilityThree(ACameraControllerBase* CameraControllerBase)
{
    ExecuteOnAbilityInputDetected(EGASAbilityInputID::AbilityThree, CameraControllerBase);
}

void AExtendedCameraBase::HandleState_AbilityFour(ACameraControllerBase* CameraControllerBase)
{
   

    ExecuteOnAbilityInputDetected(EGASAbilityInputID::AbilityFour, CameraControllerBase);
}

void AExtendedCameraBase::HandleState_AbilityFive(ACameraControllerBase* CameraControllerBase)
{

    ExecuteOnAbilityInputDetected(EGASAbilityInputID::AbilityFive, CameraControllerBase);
}

void AExtendedCameraBase::HandleState_AbilitySix(ACameraControllerBase* CameraControllerBase)
{

    ExecuteOnAbilityInputDetected(EGASAbilityInputID::AbilitySix, CameraControllerBase);
}
