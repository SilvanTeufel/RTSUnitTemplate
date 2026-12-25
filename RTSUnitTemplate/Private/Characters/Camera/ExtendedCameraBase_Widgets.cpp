// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AExtendedCameraBase: HUD widgets, tab mode, map menu, attribute tree RPCs (split from ExtendedCameraBase.cpp, 22.12.2026 - no logic change).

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


void AExtendedCameraBase::ShowStartScreen()
{
	// The talent pause waits for this player's choice: the tree stays (see IsTalentPauseHoldingTree).
	const ACameraControllerBase* HoldingPC = Cast<ACameraControllerBase>(GetController());
	if (HoldingPC && TabMode == 4 && HoldingPC->IsTalentPauseHoldingTree())
	{
		return;
	}
	TabMode = 1;
	UpdateTabModeUI();
}

void AExtendedCameraBase::UpdateTabHint()
{
	if (!GEngine || !GEngine->GameViewport)
	{
		return;
	}

	// Only the views with their own window get the hint.
	//
	// CAUTION, this was the bug of 19.09.2026: TabMode starts at 1 (see header and
	// ACustomControllerBase, which also resets to 1), NOT at 0. The check
	// "!= 0" therefore showed the hint of all places on the start view.
	//
	// Mode 0 is NOT empty: the default branch in UpdateTabModeUI shows the Ability and
	// TalentChooser there. Only mode 1 is the start view with the bare resource bar.
	const bool bShowHint = (TabMode != 1);

	if (!bShowHint)
	{
		if (TabHintSlateWidget.IsValid())
		{
			GEngine->GameViewport->RemoveViewportWidgetContent(TabHintSlateWidget.ToSharedRef());
			TabHintSlateWidget.Reset();
		}
		return;
	}

	if (TabHintSlateWidget.IsValid())
	{
		return; // already there
	}

	FSlateFontInfo HintFont;
	if (UObject* FontObject = TabHintFontPath.TryLoad())
	{
		HintFont = FSlateFontInfo(FontObject, TabHintFontSize);
	}
	else
	{
		HintFont = FCoreStyle::GetDefaultFontStyle("Regular", TabHintFontSize);
	}
	HintFont.LetterSpacing = 80;

	// The button needs its own reference to the actor that does not keep it alive.
	TWeakObjectPtr<AExtendedCameraBase> WeakSelf(this);

	TSharedRef<STextBlock> HintText =
		SNew(STextBlock)
		// "PRESS TAB" follows the binding: if the overview is on another key, that is shown.
		.Text(URTSKeyBindingSubsystem::Get(this) ? URTSKeyBindingSubsystem::Get(this)->LocalizeKeyHints(TabHintText) : TabHintText)
		.Font(HintFont)
		.ColorAndOpacity(FSlateColor(TabHintColor));

	// The text swallows no clicks, the button below does. While the talent pause holds
	// the tree, Tab leads nowhere - then no hint.
	HintText->SetVisibility(TAttribute<EVisibility>::CreateLambda([WeakSelf]()
	{
		const AExtendedCameraBase* Camera = WeakSelf.Get();
		const ACameraControllerBase* PC = Camera ? Cast<ACameraControllerBase>(Camera->GetController()) : nullptr;
		return PC && Camera->TabMode == 4 && PC->IsTalentPauseHoldingTree() ? EVisibility::Collapsed : EVisibility::HitTestInvisible;
	}));

	TSharedRef<SWidget> HintBlock =
		SNew(SBox)
		.HAlign(HAlign_Right)
		.VAlign(VAlign_Bottom)
		.Padding(TabHintPadding)
		[
			SNew(SVerticalBox)

			// Back to the start view - reachable on EVERY tab screen without
			// needing its own button in every HUD widget.
			+ SVerticalBox::Slot()
			.AutoHeight()
			.HAlign(HAlign_Right)
			[
				SNew(SButton)
				.ContentPadding(FMargin(14.f, 5.f))
				.ButtonColorAndOpacity(FLinearColor(0.010f, 0.015f, 0.027f, 0.85f))
				.Visibility_Lambda([WeakSelf]()
				{
					const AExtendedCameraBase* Camera = WeakSelf.Get();
					const ACameraControllerBase* PC = Camera ? Cast<ACameraControllerBase>(Camera->GetController()) : nullptr;
					return PC && Camera->TabMode == 4 && PC->IsTalentPauseHoldingTree() ? EVisibility::Collapsed : EVisibility::Visible;
				})
				.OnClicked_Lambda([WeakSelf]() -> FReply
				{
					if (AExtendedCameraBase* Camera = WeakSelf.Get())
					{
						Camera->ShowStartScreen();
					}
					return FReply::Handled();
				})
				[
					SNew(STextBlock)
					.Text(TabBackText)
					.Font(HintFont)
					.ColorAndOpacity(FSlateColor(TabHintColor))
				]
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			.HAlign(HAlign_Right)
			.Padding(FMargin(0.f, 6.f, 0.f, 0.f))
			[
				HintText
			]
		];

	TabHintSlateWidget = HintBlock;

	// ZOrder high enough to lie above the HUD panels. The MainHUD comes in with AddToViewport()
	// without a value (= 0), individual windows with 1000. With the original 100 the hint
	// disappeared behind the AbilityChooser of the Control view - reported exactly like that.
	// The loading images are at 9999 and thus still stay on top.
	GEngine->GameViewport->AddViewportWidgetContent(HintBlock, 5000);
}

void AExtendedCameraBase::ShowChoosersForTabMode(AUnitBase* TargetUnit)
{
	SetUserWidget(TargetUnit);

	// SetUserWidget has NOT shown the AbilityChooser since 19.09.2026: via
	// AControllerBase::SetWidgets it hangs on the selection button, and so the chooser popped up on
	// every click on a unit. Via Tab, however, opening it is exactly wanted -
	// so here, and only here, explicitly. Without these lines the ability view
	// (tab mode 0) stayed empty although it was blurred.
	if (TargetUnit && AbilityChooserWidget)
	{
		AbilityChooserWidget->SetVisibility(ESlateVisibility::Visible);
	}
}

void AExtendedCameraBase::UpdateTabModeUI()
{
	// The resource bar stays visible in EVERY tab mode (02.09.2026). Before, it was hidden
	// here and only switched back on in mode 1 - so the game's most important
	// display disappeared as soon as one had switched further.
	if (ResourceWidget)
	{
		ResourceWidget->SetVisibility(ESlateVisibility::Visible);
		ResourceWidget->StartUpdateTimer();
	}
	if (WinConditionWidget)
	{
		WinConditionWidget->SetVisibility(ESlateVisibility::Collapsed);
		WinConditionWidget->SetAutoClosePaused(false);
	}
	if (MapMenuWidget)
	{
		MapMenuWidget->SetVisibility(ESlateVisibility::Collapsed);
	}
	if (AttributeTreeWidget)
	{
		AttributeTreeWidget->SetVisibility(ESlateVisibility::Collapsed);
	}
	HideControlWidget();
	SetUserWidget(nullptr);

	
	switch (TabMode)
	{
	case 1: // ResourceWidget
		if (ResourceWidget)
		{
			ResourceWidget->StartUpdateTimer();
			ResourceWidget->SetVisibility(ESlateVisibility::Visible);
			TabToggled = false;
		}
		break;
	case 2: // ControlWidget
		{
			ShowControlWidget();
			TabToggled = true;

			ACameraControllerBase* CameraControllerBase = Cast<ACameraControllerBase>(GetController());
			if (CameraControllerBase && CameraControllerBase->HUDBase && CameraControllerBase->HUDBase->SelectedUnits.Num())
			{
				AUnitBase* SelectedUnit = CameraControllerBase->HUDBase->SelectedUnits[0];
				ShowChoosersForTabMode(SelectedUnit);
			}
		}
		break;
	case 3:
		{
			// WinConditionWidget
			if (WinConditionWidget)
			{
				WinConditionWidget->SetVisibility(ESlateVisibility::Visible);
				// Explicit tab view: stays until the player switches the tab (or clicks X).
				WinConditionWidget->SetAutoClosePaused(true);
			}

			ACameraControllerBase* CameraControllerBase = Cast<ACameraControllerBase>(GetController());
			if (CameraControllerBase && CameraControllerBase->HUDBase && CameraControllerBase->HUDBase->SelectedUnits.Num())
			{
				AUnitBase* SelectedUnit = CameraControllerBase->HUDBase->SelectedUnits[0];
				ShowChoosersForTabMode(SelectedUnit);
			}
			TabToggled = true;
		}
		break;
	case 4:
		{
			// AttributeTreeWidget (radial attribute tree). Wired from the MainHUD BP (SetAttributeTreeWidget).
			if (AttributeTreeWidget)
			{
				ACameraControllerBase* CameraControllerBase = Cast<ACameraControllerBase>(GetController());
				AUnitBase* TargetUnit = nullptr;
				if (CameraControllerBase && CameraControllerBase->HUDBase && CameraControllerBase->HUDBase->SelectedUnits.Num())
				{
					TargetUnit = CameraControllerBase->HUDBase->SelectedUnits[0];
				}

				// No unit selected -> auto-target the first owned unit that has an attribute tree, so tab 4
				// always shows a populated tree instead of an empty panel.
				if (!TargetUnit)
				{
					const int32 MyTeam = CameraControllerBase ? CameraControllerBase->SelectableTeamId : -1;
					for (TActorIterator<AUnitBase> It(GetWorld()); It; ++It)
					{
						AUnitBase* U = *It;
						if (U && U->AttributeTreeDataTable && (MyTeam < 0 || U->TeamId == MyTeam))
						{
							TargetUnit = U;
							break;
						}
					}
				}

				AttributeTreeWidget->SetTargetUnit(TargetUnit);
				AttributeTreeWidget->SetVisibility(ESlateVisibility::Visible);
			}
			TabToggled = true;
		}
		break;
	default:
		{
			// Mode 0 was empty so far - a tab level that showed nothing. Here are now
			// AbilityChooser and TalentChooser. Target unit as in mode 4: the selection, otherwise
			// the first own unit with a talent tree, so the panels are never empty.
			ACameraControllerBase* CameraControllerBase = Cast<ACameraControllerBase>(GetController());
			AUnitBase* TargetUnit = nullptr;
			if (CameraControllerBase && CameraControllerBase->HUDBase && CameraControllerBase->HUDBase->SelectedUnits.Num())
			{
				TargetUnit = CameraControllerBase->HUDBase->SelectedUnits[0];
			}
			if (!TargetUnit)
			{
				const int32 MyTeam = CameraControllerBase ? CameraControllerBase->SelectableTeamId : -1;
				for (TActorIterator<AUnitBase> It(GetWorld()); It; ++It)
				{
					AUnitBase* U = *It;
					if (U && U->AttributeTreeDataTable && (MyTeam < 0 || U->TeamId == MyTeam))
					{
						TargetUnit = U;
						break;
					}
				}
			}

			ShowChoosersForTabMode(TargetUnit);
			TabToggled = TargetUnit != nullptr;
		}
		break;
	}

	UpdateViewportBlur(TabToggled);
	UpdateTabHint();
}

void AExtendedCameraBase::CloseMapMenu()
{
	if (!MapMenuWidget) return;

	MapMenuWidget->SetVisibility(ESlateVisibility::Collapsed);
	BlockControls = false;
	UpdateViewportBlur(TabToggled);
}

void AExtendedCameraBase::UpdateViewportBlur(bool bEnable)
{
	if (!CameraComp)
	{
		return;
	}

	FPostProcessSettings& PP = CameraComp->PostProcessSettings;

	// Master designer switch: if blur is globally disabled, force the "off" path
	// regardless of what the caller requested (Tab / menus then never blur).
	const bool bApply = bEnable && BlurSettings.bBlurEnabled;

	// Keep every bOverride_* flag in lock-step with bApply so that turning the effect
	// off fully restores the camera's baseline post-process (nothing left half-overridden).
	PP.bOverride_DepthOfFieldFocalDistance   = bApply;
	PP.bOverride_DepthOfFieldFstop           = bApply;
	PP.bOverride_DepthOfFieldMinFstop        = bApply;
	PP.bOverride_DepthOfFieldSensorWidth     = bApply;
	PP.bOverride_DepthOfFieldDepthBlurAmount = bApply;
	PP.bOverride_DepthOfFieldDepthBlurRadius = bApply;

	// Mobile DoF transition-region overrides. Inert under the desktop cinematic DoF
	// method, but toggled consistently so their override state never desyncs.
	PP.bOverride_DepthOfFieldFocalRegion          = bApply;
	PP.bOverride_DepthOfFieldNearTransitionRegion = bApply;
	PP.bOverride_DepthOfFieldFarTransitionRegion  = bApply;

	if (bApply)
	{
		// --- Cinematic (Circle-of-Confusion) DoF ---
		PP.DepthOfFieldFocalDistance = BlurSettings.DepthOfFieldFocalDistance;
		PP.DepthOfFieldFstop         = BlurSettings.DepthOfFieldFstop;
		PP.DepthOfFieldMinFstop      = BlurSettings.DepthOfFieldMinFstop;
		PP.DepthOfFieldSensorWidth   = BlurSettings.DepthOfFieldSensorWidth;

		// --- Focal-plane-independent distance ("depth") blur ---
		PP.DepthOfFieldDepthBlurAmount = BlurSettings.DepthOfFieldDepthBlurAmount;
		PP.DepthOfFieldDepthBlurRadius = BlurSettings.DepthOfFieldDepthBlurRadius;

		// --- Mobile DoF transition regions (kept for completeness / old-look repro) ---
		PP.DepthOfFieldFocalRegion          = BlurSettings.DepthOfFieldFocalRegion;
		PP.DepthOfFieldNearTransitionRegion = BlurSettings.DepthOfFieldNearTransitionRegion;
		PP.DepthOfFieldFarTransitionRegion  = BlurSettings.DepthOfFieldFarTransitionRegion;
	}
	// When !bApply, all bOverride_* are false above, so the camera reverts to its baseline
	// post-process and the field values below are irrelevant — no need to zero them.
}

void AExtendedCameraBase::Client_UpdateWidgets_Implementation(UUnitWidgetSelector* NewWidgetSelector, UTaggedUnitSelector* NewTaggedSelector, UResourceWidget* NewResourceWidget)
{

	if (NewWidgetSelector)
	{
		UnitSelectorWidget = NewWidgetSelector;
	}
	

	if (NewTaggedSelector)
	{
		TaggedSelectorWidget = NewTaggedSelector;

	}

	if (NewResourceWidget)
	{
		ResourceWidget = NewResourceWidget;
	}

	UpdateTabModeUI();
}

bool AExtendedCameraBase::SetupResourceWidget(AExtendedControllerBase* CameraControllerBase)
{
		if(ResourceWidget)
		{
			if(CameraControllerBase)
			{
				ResourceWidget->SetTeamId(CameraControllerBase->SelectableTeamId);
				ResourceWidget->StartUpdateTimer();
				return true;
			}
		}
		return false;
}

void AExtendedCameraBase::SetUserWidget(AUnitBase* SelectedActor)
{
	
	if(!TalentChooserWidget) return;

	// If the attribute tree (tab 4) is in front, a selection must NOT bring up the choosers.
	//
	// SetUserWidget ran on every selection change and set both choosers hard to Visible -
	// the visibility that the HUD Blueprint controls via the tabs was thereby overwritten.
	// When clicking quickly in the attribute tree the display unit changes constantly, and the
	// AbilityChooser jumped to the foreground every time. Reported exactly like that on 19.09.2026.
	//
	// Owner and update tick are still set - only the visibility then stays in
	// the hands of the tab switching. Nothing changes on tabs 1 to 3.
	const bool bAttributeTreeInFront = AttributeTreeWidget
		&& AttributeTreeWidget->GetVisibility() != ESlateVisibility::Collapsed
		&& AttributeTreeWidget->GetVisibility() != ESlateVisibility::Hidden;

	if(SelectedActor)
	{
		if (TalentChooserWidget) {
			if (!bAttributeTreeInFront)
			{
				TalentChooserWidget->SetVisibility(ESlateVisibility::Visible);
			}
			TalentChooserWidget->SetOwnerActor(SelectedActor);
			TalentChooserWidget->CreateClassUIElements();
			TalentChooserWidget->StartUpdateTimer();
		}

		if (AbilityChooserWidget) {
			// The AbilityChooser is DELIBERATELY no longer shown here (19.09.2026).
			//
			// SetUserWidget hangs via AControllerBase::SetWidgets on the selection button
			// (USelectorButton::SetUnitSelectorId). Every click on a unit thus toggled the
			// chooser too - reported as "the SelectButton should not toggle the
			// AbilityChooser". Its visibility is now controlled exclusively by its own button
			// in the TaggedUnitSelector (UTaggedUnitSelector::ToggleAbilityChooser) and the
			// tab switching in the HUD Blueprint.
			//
			// Owner and update tick are still set so the chooser immediately shows the right
			// unit when opened.
			AbilityChooserWidget->SetOwnerActor(SelectedActor);
			AbilityChooserWidget->StartUpdateTimer();
		}

	}else
	{
		if (TalentChooserWidget) TalentChooserWidget->StopTimer();
		if (AbilityChooserWidget) AbilityChooserWidget->StopTimer();
		if (TalentChooserWidget) TalentChooserWidget->SetVisibility(ESlateVisibility::Collapsed);
		if (AbilityChooserWidget) AbilityChooserWidget->SetVisibility(ESlateVisibility::Collapsed);

	}

}

void AExtendedCameraBase::Server_InvestTeamAttributeTreeNode_Implementation(FName NodeId)
{
	UWorld* WorldPtr = GetWorld();
	const ACameraControllerBase* MyPC = Cast<ACameraControllerBase>(GetController());
	const int32 TeamId = MyPC ? MyPC->SelectableTeamId : -1;
	if (!WorldPtr || TeamId < 1)
	{
		return;
	}

	AUpgradeGameState* GameStateRef = WorldPtr->GetGameState<AUpgradeGameState>();
	const UDataTable* Table = GameStateRef ? GameStateRef->FindTeamAttributeTreeTable(TeamId) : nullptr;
	if (!GameStateRef || !Table)
	{
		return;
	}

	const FAttributeTreeNodeRow* Row = Table->FindRow<FAttributeTreeNodeRow>(
		NodeId, TEXT("Server_InvestTeamAttributeTreeNode"), /*bWarnIfMissing=*/false);
	if (!Row || !GameStateRef->IsTeamAttributeTreeNodeUnlocked(TeamId, NodeId))
	{
		return;
	}
	if (Row->bAutoAbilitySlot)
	{
		// Auto ability node: without a drawn ability there is nothing to buy.
		GameStateRef->EnsureTreeAutoAbilityPicks(TeamId);
		if (!GameStateRef->FindTreeAutoAbilityPick(TeamId, NodeId))
		{
			return;
		}
	}

	// Book first, then apply. If booking fails (no point in the pot or node full),
	// not a single unit may get the upgrade.
	if (!GameStateRef->InvestTeamAttributeTreeNode(TeamId, NodeId, Row->MaxPoints))
	{
		return;
	}

	if (Row->bAutoAbilitySlot)
	{
		// No attribute on the units: the team gets the node's automatic ability for its unit type.
		GameStateRef->ApplyTreeAutoAbilityNode(TeamId, NodeId);
		GameStateRef->NotifyTalentPauseChoice(TeamId);
		return;
	}

	int32 Applied = 0;
	int32 Considered = 0;
	for (TActorIterator<ALevelUnit> It(WorldPtr); It; ++It)
	{
		ALevelUnit* Unit = *It;
		if (!IsValid(Unit) || Unit->TeamId != TeamId)
		{
			continue;
		}
		++Considered;
		if (Unit->ApplyAttributeTreeNodeFromTeam(NodeId))
		{
			++Applied;
		}
	}


	// If a talent pause is running, this team has now chosen.
	GameStateRef->NotifyTalentPauseChoice(TeamId);
}

void AExtendedCameraBase::Server_ResetTeamAttributeTree_Implementation()
{
	UWorld* WorldPtr = GetWorld();
	const ACameraControllerBase* MyPC = Cast<ACameraControllerBase>(GetController());
	const int32 TeamId = MyPC ? MyPC->SelectableTeamId : -1;
	if (!WorldPtr || TeamId < 1)
	{
		return;
	}

	AUpgradeGameState* GameStateRef = WorldPtr->GetGameState<AUpgradeGameState>();
	if (!GameStateRef)
	{
		return;
	}

	GameStateRef->ResetTeamAttributeTree(TeamId);

	int32 Cleared = 0;
	for (TActorIterator<ALevelUnit> It(WorldPtr); It; ++It)
	{
		ALevelUnit* Unit = *It;
		if (!IsValid(Unit) || Unit->TeamId != TeamId)
		{
			continue;
		}
		Unit->ResetAttributeTree();
		++Cleared;
	}

}


void AExtendedCameraBase::SetSelectorWidget(int Id, AUnitBase* SelectedActor)
{

	if(UnitSelectorWidget)
	{
		UnitSelectorWidget->SetButtonColours(Id);
		FString CharacterName = SelectedActor->Name + " / " + FString::FromInt(Id);
		if (UnitSelectorWidget->Name)
		{
			UnitSelectorWidget->Name->SetText(FText::FromString(CharacterName));
		}
	}
}

void AExtendedCameraBase::UpdateSelectorWidget()
{
	if(UnitSelectorWidget)
	{
		UnitSelectorWidget->UpdateSelectedUnits();
	}
}

bool AExtendedCameraBase::InitUnitSelectorWidgetController(ACustomControllerBase* WithPC)
{
	if (!WithPC)
		return false;
	
	if (UnitSelectorWidget)
	{
		if (!UnitSelectorWidget->ControllerBase)
		{
			UnitSelectorWidget->InitWidget(WithPC);
		}
		return true;
	}
	
	return false;
}


bool AExtendedCameraBase::InitTaggedSelectorWidgetController(ACustomControllerBase* WithPC)
{
	if (!WithPC)
		return false;
	
	if (TaggedSelectorWidget)
	{
		if (!TaggedSelectorWidget->ControllerBase)
		{
			TaggedSelectorWidget->InitWidget(WithPC);
		}
		return true;
	}
	
	return false;
}


bool AExtendedCameraBase::InitAbiltiyChooserWidgetController(ACustomControllerBase* WithPC)
{
	if (!WithPC)
		return false;
	
	if (AbilityChooserWidget)
	{
		if (!AbilityChooserWidget->ControllerBase)
		{
			AbilityChooserWidget->InitWidget(WithPC);
		}
		return true;
	}
	
	return false;
}
