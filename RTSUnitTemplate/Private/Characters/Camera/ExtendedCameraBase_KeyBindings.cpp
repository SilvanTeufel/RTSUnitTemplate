// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AExtendedCameraBase: key binding handling and key layout windows (split from ExtendedCameraBase.cpp, 22.12.2026 - no logic change).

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


// ================================================================================================
// Keyboard binding (09.11.2026)
// ================================================================================================

namespace
{
	EGASAbilityInputID AbilityInputFor(ERTSKeyAction Action)
	{
		switch (Action)
		{
		case ERTSKeyAction::Ability2: return EGASAbilityInputID::AbilityTwo;
		case ERTSKeyAction::Ability3: return EGASAbilityInputID::AbilityThree;
		case ERTSKeyAction::Ability4: return EGASAbilityInputID::AbilityFour;
		case ERTSKeyAction::Ability5: return EGASAbilityInputID::AbilityFive;
		case ERTSKeyAction::Ability6: return EGASAbilityInputID::AbilitySix;
		default: return EGASAbilityInputID::AbilityOne;
		}
	}

	int32 IndexIn(ERTSKeyAction Action, ERTSKeyAction First)
	{
		return static_cast<int32>(Action) - static_cast<int32>(First);
	}
}

bool AExtendedCameraBase::HandleBoundKey(const FKey& Key, EInputEvent Event)
{
	if (!bUseKeyLayout || !IsOwnedByLocalPlayer())
	{
		return false;
	}

	// Release goes to the action that ran on press - even if Ctrl has been released meanwhile
	// or the binding was changed in between. Otherwise the camera moves on endlessly.
	if (Event == IE_Released)
	{
		ERTSKeyAction Held = ERTSKeyAction::None;
		if (HeldLayoutKeys.RemoveAndCopyValue(Key, Held))
		{
			ExecuteKeyAction(Held, false);
			return true;
		}
		return false;
	}
	if (Event != IE_Pressed || !URTSKeyBindingSubsystem::CanBindKey(Key))
	{
		return false;
	}

	const URTSKeyBindingSubsystem* Bindings = URTSKeyBindingSubsystem::Get(this);
	const APlayerController* PC = Cast<APlayerController>(GetController());
	if (!Bindings || !PC)
	{
		return false;
	}
	const bool bCtrl = PC->IsInputKeyDown(EKeys::LeftControl) || PC->IsInputKeyDown(EKeys::RightControl);
	const bool bAlt = PC->IsInputKeyDown(EKeys::LeftAlt) || PC->IsInputKeyDown(EKeys::RightAlt);

	ERTSKeyAction Action = Bindings->FindAction(FRTSKeyChord(Key, bCtrl, bAlt));
	if (Action == ERTSKeyAction::None && (bCtrl || bAlt))
	{
		// Panning the camera with Ctrl held has always worked - as long as Ctrl + key itself is nothing.
		const ERTSKeyAction Plain = Bindings->FindAction(FRTSKeyChord(Key));
		if (URTSKeyBindingSubsystem::IsModifierTolerant(Plain))
		{
			Action = Plain;
		}
	}
	if (Action == ERTSKeyAction::None)
	{
		return false;
	}

	HeldLayoutKeys.Add(Key, Action);
	ExecuteKeyAction(Action, true);
	return true;
}

void AExtendedCameraBase::ExecuteKeyAction(ERTSKeyAction Action, bool bPressed)
{
	ACameraControllerBase* CC = Cast<ACameraControllerBase>(GetController());
	if (!CC)
	{
		return;
	}

	if (!bPressed)
	{
		// Release also runs while controls are blocked: a menu that opens while a key is pressed
		// must neither let the camera keep moving nor leave HeldAbilityInputs stuck.
		switch (Action)
		{
		case ERTSKeyAction::Ability1:
		case ERTSKeyAction::Ability2:
		case ERTSKeyAction::Ability3:
		case ERTSKeyAction::Ability4:
		case ERTSKeyAction::Ability5:
		case ERTSKeyAction::Ability6:
			CC->SetAbilityInputHeld(AbilityInputFor(Action), false);
			break;
		case ERTSKeyAction::CameraForward: HandleState_StopMoveW_NoCtrl(CC); break;
		case ERTSKeyAction::CameraBack: HandleState_StopMoveS_NoCtrl(CC); break;
		case ERTSKeyAction::CameraLeft: HandleState_StopMoveA_NoCtrl(CC); break;
		case ERTSKeyAction::CameraRight: HandleState_StopMoveD_NoCtrl(CC); break;
		case ERTSKeyAction::CameraRotateLeft: HandleState_StopRotateLeft_NoCtrl(CC); break;
		case ERTSKeyAction::CameraRotateRight: HandleState_StopRotateRight_NoCtrl(CC); break;
		case ERTSKeyAction::CameraZoomIn: HandleState_StopZoomIn_NoCtrl(CC); break;
		case ERTSKeyAction::CameraZoomOut: HandleState_StopZoomOut_NoCtrl(CC); break;
		case ERTSKeyAction::CameraJump:
			CC->SpaceReleased();
			if (GetCameraState() != CameraData::LockOnCharacterWithTag)
			{
				SetCameraState(CameraData::ZoomInPosition);
			}
			break;
		case ERTSKeyAction::FKeyGroup1:
		case ERTSKeyAction::FKeyGroup2:
		case ERTSKeyAction::FKeyGroup3:
		case ERTSKeyAction::FKeyGroup4:
		case ERTSKeyAction::FKeyGroup5:
		case ERTSKeyAction::FKeyGroup6:
		{
			const int32 i = IndexIn(Action, ERTSKeyAction::FKeyGroup1);
			if (bFKeyPressed[i])
			{
				bFKeyPressed[i] = false;
				// Held long = group assigned (tick); short tap = select group.
				if (!bFKeyTagAssigned[i])
				{
					const FGameplayTag GroupTags[6] = { CC->KeyTagF1, CC->KeyTagF2, CC->KeyTagF3, CC->KeyTagF4, CC->KeyTagF5, CC->KeyTagF6 };
					CC->SelectUnitsWithTag(GroupTags[i], CC->SelectableTeamId);
				}
			}
			break;
		}
		case ERTSKeyAction::ToggleOverview:
			Input_Tab_Released(FInputActionValue(), 0);
			break;
		default:
			break;
		}
		return;
	}

	// These three check BlockControls themselves or must also work in the menu (close menu, Tab).
	switch (Action)
	{
	case ERTSKeyAction::ToggleOverview: Input_Tab_Pressed(FInputActionValue(), 0); return;
	case ERTSKeyAction::OpenMenu:
		// The menu key only opens/closes the menu - it never cancels abilities or deselects (that is Esc's job).
		if (IsMapMenuOpen() || !MapMenuWidget)
		{
			Input_Esc_Pressed(FInputActionValue(), 0);
		}
		else
		{
			ApplyGameAndUiInputMode();
			if (!CloseKeyLayoutWindows())
			{
				OpenMapMenu();
			}
		}
		return;
	case ERTSKeyAction::ShowHealthbars: Input_V_Pressed(FInputActionValue(), 0); return;
	default: break;
	}

	if (BlockControls)
	{
		return;
	}
	CC->HealStaleModifierFlags(TEXT("ExecuteKeyAction"), /*bRequireFocus*/ false);
	const bool bCtrl = CC->IsCtrlPressed;

	switch (Action)
	{
	case ERTSKeyAction::CameraForward: bCtrl ? HandleState_MoveW(CC) : HandleState_MoveW_NoCtrl(CC); break;
	case ERTSKeyAction::CameraBack: bCtrl ? HandleState_MoveS(CC) : HandleState_MoveS_NoCtrl(CC); break;
	case ERTSKeyAction::CameraLeft: bCtrl ? HandleState_MoveA(CC) : HandleState_MoveA_NoCtrl(CC); break;
	case ERTSKeyAction::CameraRight: bCtrl ? HandleState_MoveD(CC) : HandleState_MoveD_NoCtrl(CC); break;
	case ERTSKeyAction::CameraRotateLeft: bCtrl ? HandleState_RotateLeft(CC) : HandleState_RotateLeft_NoCtrl(CC); break;
	case ERTSKeyAction::CameraRotateRight: bCtrl ? HandleState_RotateRight(CC) : HandleState_RotateRight_NoCtrl(CC); break;
	case ERTSKeyAction::CameraZoomIn: bCtrl ? HandleState_ZoomIn(CC) : HandleState_ZoomIn_NoCtrl(CC); break;
	case ERTSKeyAction::CameraZoomOut: bCtrl ? HandleState_ZoomOut(CC) : HandleState_ZoomOut_NoCtrl(CC); break;
	case ERTSKeyAction::CameraJump:
		CC->SpacePressed();
		if (bCtrl && GetCameraState() != CameraData::LockOnCharacterWithTag)
		{
			SetCameraState(CameraData::ZoomOutPosition);
		}
		break;
	case ERTSKeyAction::CameraLockUnit: Input_G_Pressed(FInputActionValue(), 0); break;
	case ERTSKeyAction::CameraOrbit: HandleState_OrbitAndMove(); break;
	case ERTSKeyAction::SpawnEffects: HandleState_SpawnEffects(CC); break;
	case ERTSKeyAction::Ability1:
	case ERTSKeyAction::Ability2:
	case ERTSKeyAction::Ability3:
	case ERTSKeyAction::Ability4:
	case ERTSKeyAction::Ability5:
	case ERTSKeyAction::Ability6:
		ExecuteOnAbilityInputDetected(AbilityInputFor(Action), CC);
		break;
	case ERTSKeyAction::SelectGroup1:
	case ERTSKeyAction::SelectGroup2:
	case ERTSKeyAction::SelectGroup3:
	case ERTSKeyAction::SelectGroup4:
	case ERTSKeyAction::SelectGroup5:
	case ERTSKeyAction::SelectGroup6:
	{
		const FGameplayTag GroupTags[6] = { CC->KeyTagCtrl1, CC->KeyTagCtrl2, CC->KeyTagCtrl3, CC->KeyTagCtrl4, CC->KeyTagCtrl5, CC->KeyTagCtrl6 };
		CC->SelectUnitsWithTag(GroupTags[IndexIn(Action, ERTSKeyAction::SelectGroup1)], CC->SelectableTeamId);
		break;
	}
	case ERTSKeyAction::SelectAltGroup1:
	case ERTSKeyAction::SelectAltGroup2:
	case ERTSKeyAction::SelectAltGroup3:
	case ERTSKeyAction::SelectAltGroup4:
	case ERTSKeyAction::SelectAltGroup5:
	case ERTSKeyAction::SelectAltGroup6:
	{
		const FGameplayTag GroupTags[6] = { CC->KeyTagAlt1, CC->KeyTagAlt2, CC->KeyTagAlt3, CC->KeyTagAlt4, CC->KeyTagAlt5, CC->KeyTagAlt6 };
		CC->SelectUnitsWithTag(GroupTags[IndexIn(Action, ERTSKeyAction::SelectAltGroup1)], CC->SelectableTeamId);
		break;
	}
	case ERTSKeyAction::SelectGroupQ: CC->SelectUnitsWithTag(CC->KeyTagCtrlQ, CC->SelectableTeamId); break;
	case ERTSKeyAction::SelectAllCombat: CC->SelectAllCombatUnits(CC->SelectableTeamId); break;
	case ERTSKeyAction::SelectGroupW: CC->SelectUnitsWithTag(CC->KeyTagCtrlW, CC->SelectableTeamId); break;
	case ERTSKeyAction::SelectGroupE: CC->SelectUnitsWithTag(CC->KeyTagCtrlE, CC->SelectableTeamId); break;
	case ERTSKeyAction::SelectGroupR: CC->SelectUnitsWithTag(CC->KeyTagCtrlR, CC->SelectableTeamId); break;
	case ERTSKeyAction::FKeyGroup1:
	case ERTSKeyAction::FKeyGroup2:
	case ERTSKeyAction::FKeyGroup3:
	case ERTSKeyAction::FKeyGroup4:
	case ERTSKeyAction::FKeyGroup5:
	case ERTSKeyAction::FKeyGroup6:
	{
		const int32 i = IndexIn(Action, ERTSKeyAction::FKeyGroup1);
		bFKeyPressed[i] = true;
		FKeyHoldTimes[i] = 0.f;
		bFKeyTagAssigned[i] = false;
		break;
	}
	case ERTSKeyAction::HoldPosition: CC->SetHoldPositionOnSelectedUnits(); break;
	case ERTSKeyAction::DetectEnemies: HandleState_TPressed(CC); break;
	case ERTSKeyAction::CycleFormation: Input_C_Pressed(FInputActionValue(), 0); break;
	default: break;
	}
}

FText AExtendedCameraBase::GetKeyBindingText(ERTSKeyAction Action) const
{
	const URTSKeyBindingSubsystem* Bindings = URTSKeyBindingSubsystem::Get(this);
	return Bindings ? Bindings->GetChordText(Action) : FText::GetEmpty();
}

void AExtendedCameraBase::ApplyInputMappingContext()
{
	APlayerController* PlayerController = Cast<APlayerController>(GetController());
	UEnhancedInputLocalPlayerSubsystem* Subsystem = PlayerController && PlayerController->GetLocalPlayer()
		? ULocalPlayer::GetSubsystem<UEnhancedInputLocalPlayerSubsystem>(PlayerController->GetLocalPlayer()) : nullptr;
	const URTSKeyBindingSubsystem* Bindings = URTSKeyBindingSubsystem::Get(this);
	if (!bUseKeyLayout || !MappingContext || !Subsystem || !Bindings)
	{
		Super::ApplyInputMappingContext();
		return;
	}

	// A copy of the IMC without the keys of the binding: otherwise W would, besides "camera forward" (from the
	// binding), still trigger W_Pressed from the IMC - twice in the Modern, wrong in the Classic layout.
	// Modifiers, mouse and Escape stay in the IMC.
	TSet<FKey> LayoutKeys;
	for (uint8 i = static_cast<uint8>(ERTSKeyAction::None) + 1; i < static_cast<uint8>(ERTSKeyAction::Count); ++i)
	{
		const FRTSKeyChord Chord = Bindings->GetChord(static_cast<ERTSKeyAction>(i));
		if (Chord.IsValid())
		{
			LayoutKeys.Add(Chord.Key);
		}
	}

	if (FilteredMappingContext)
	{
		Subsystem->RemoveMappingContext(FilteredMappingContext);
	}
	Subsystem->RemoveMappingContext(MappingContext);

	FilteredMappingContext = DuplicateObject<UInputMappingContext>(MappingContext, this);
	TArray<TPair<const UInputAction*, FKey>> ToRemove;
	for (const FEnhancedActionKeyMapping& Mapping : FilteredMappingContext->GetMappings())
	{
		if (URTSKeyBindingSubsystem::CanBindKey(Mapping.Key)
			&& (URTSKeyBindingSubsystem::IsManagedKey(Mapping.Key) || LayoutKeys.Contains(Mapping.Key)))
		{
			ToRemove.Emplace(Mapping.Action.Get(), Mapping.Key);
		}
	}
	for (const TPair<const UInputAction*, FKey>& Pair : ToRemove)
	{
		FilteredMappingContext->UnmapKey(Pair.Key, Pair.Value);
	}
	Subsystem->AddMappingContext(FilteredMappingContext, MappingPriority);
}

void AExtendedCameraBase::OnKeyBindingsChanged()
{
	if (!IsOwnedByLocalPlayer())
	{
		return;
	}
	ApplyInputMappingContext();

	// Release held keys of the old binding so nothing keeps running.
	TMap<FKey, ERTSKeyAction> Held = MoveTemp(HeldLayoutKeys);
	HeldLayoutKeys.Reset();
	for (const TPair<FKey, ERTSKeyAction>& Pair : Held)
	{
		ExecuteKeyAction(Pair.Value, false);
	}

	// Rebuild the Tab hint with the new key name.
	if (TabHintSlateWidget.IsValid() && GEngine && GEngine->GameViewport)
	{
		GEngine->GameViewport->RemoveViewportWidgetContent(TabHintSlateWidget.ToSharedRef());
		TabHintSlateWidget.Reset();
	}
	UpdateTabHint();
	UUnitWidgetSelector::RefreshOpenTooltip();
}

TSubclassOf<UControlWidget> AExtendedCameraBase::GetKeyboardWidgetClass() const
{
	return UControlWidget::ResolveKeyboardClass(ControlWidget ? ControlWidget->GetClass() : nullptr);
}

void AExtendedCameraBase::OpenKeyLayoutChoice()
{
	if (APlayerController* PC = Cast<APlayerController>(GetController()))
	{
		URTSKeyLayoutChoiceWidget::Open(PC, GetKeyboardWidgetClass(), nullptr, false, nullptr);
	}
}

void AExtendedCameraBase::OpenKeyboardEditor(FKey FocusKey)
{
	APlayerController* PC = Cast<APlayerController>(GetController());
	// The HUD instance (what Esc -> Controls shows), the class default only without one.
	const UControlWidget* Keyboard = Cast<UControlWidget>(ControlWidget);
	if (!Keyboard)
	{
		Keyboard = GetKeyboardWidgetClass() ? GetKeyboardWidgetClass()->GetDefaultObject<UControlWidget>() : nullptr;
	}
	if (PC && Keyboard)
	{
		URTSKeyBindingListWidget::Open(PC, Keyboard->Style, FocusKey, nullptr);
	}
}

bool AExtendedCameraBase::CloseKeyLayoutWindows()
{
	return URTSKeyLayoutChoiceWidget::CloseTopmostWindow(GetWorld());
}
