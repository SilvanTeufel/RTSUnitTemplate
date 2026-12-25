// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Widgets/MapMenuWidget.h"
#include "Components/Button.h"
#include "Components/TextBlock.h"
#include "Kismet/GameplayStatics.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "Characters/Camera/ExtendedCameraBase.h"
#include "Blueprint/WidgetTree.h"
#include "Components/ButtonSlot.h"
#include "Components/PanelWidget.h"
#include "Components/VerticalBoxSlot.h"
#include "Components/HorizontalBoxSlot.h"
#include "Widgets/MenuButtonLayout.h"
#include "Components/Border.h"
#include "Components/VerticalBox.h"
#include "System/RTSLanguageSubsystem.h"
#include "Engine/GameInstance.h"
#include "GameFramework/GameStateBase.h"
#include "GameFramework/PlayerState.h"
#include "HAL/IConsoleManager.h"

// Set by the ReplayModule while a recording plays (it does not know this module's headers).
static TAutoConsoleVariable<int32> CVarReplayPlaying(
	TEXT("RTS.Replay.Playing"),
	0,
	TEXT("1 while the ReplayModule plays a recording (set by the module). The ESC menu then neither pauses nor shows Pause."),
	ECVF_Default);

bool UMapMenuWidget::IsReplayPlaying()
{
	return CVarReplayPlaying.GetValueOnGameThread() != 0;
}

bool UMapMenuWidget::IsSingleHumanMatch(const UWorld* World)
{
	if (!World)
	{
		return false;
	}
	if (World->GetNetMode() == NM_Standalone)
	{
		return true;
	}
	if (World->GetNetMode() != NM_ListenServer)
	{
		return false;	// a client never pauses the host's match
	}
	const AGameStateBase* GameState = World->GetGameState();
	if (!GameState)
	{
		return false;
	}
	int32 Humans = 0;
	for (const APlayerState* PS : GameState->PlayerArray)
	{
		if (PS && !PS->IsABot() && !PS->IsInactive() && !PS->IsOnlyASpectator())
		{
			++Humans;
		}
	}
	return Humans <= 1;
}

void UMapMenuWidget::UpdatePauseButtonVisibility()
{
	if (!PauseButton)
	{
		return;
	}
	const bool bHide = IsReplayPlaying() || IsSingleHumanMatch(GetWorld());
	PauseButton->SetVisibility(bHide ? ESlateVisibility::Collapsed : ESlateVisibility::Visible);
}

void UMapMenuWidget::SetVisibility(ESlateVisibility InVisibility)
{
	const bool bWasShown = IsVisible();
	Super::SetVisibility(InVisibility);
	const bool bShown = IsVisible();
	if (bShown == bWasShown)
	{
		return;
	}
	UWorld* World = GetWorld();
	if (bShown)
	{
		UpdatePauseButtonVisibility();
		// Single player: the menu is a pause. A pause that is already on (start selection, talent point) stays theirs.
		if (World && !IsReplayPlaying() && IsSingleHumanMatch(World) && !UGameplayStatics::IsGamePaused(World))
		{
			bPausedByMenu = UGameplayStatics::SetGamePaused(World, true);
		}
	}
	else if (bPausedByMenu)
	{
		bPausedByMenu = false;
		if (World && UGameplayStatics::IsGamePaused(World))
		{
			UGameplayStatics::SetGamePaused(World, false);
		}
	}
	UpdatePauseLabel();
}

void URTSLanguageChoice::HandleClicked()
{
	if (UMapMenuWidget* Owner = Menu.Get())
	{
		Owner->ChooseLanguage(Culture);
	}
}

void UMapMenuWidget::NativeOnInitialized()
{
	Super::NativeOnInitialized();

	// Insert before the Slate build so the order in the list is right.
	UButton* KeyLayoutButton = Cast<UButton>(GetWidgetFromName(KeyLayoutButtonName));
	if (!KeyLayoutButton && WidgetTree)
	{
		UButton* Template = Cast<UButton>(GetWidgetFromName(KeyLayoutTemplateButtonName));
		if (!Template)
		{
			Template = ExitButton;
		}
		UPanelWidget* Parent = Template ? Template->GetParent() : nullptr;
		if (Parent)
		{
			KeyLayoutButton = WidgetTree->ConstructWidget<UButton>(UButton::StaticClass(), KeyLayoutButtonName);
			KeyLayoutButton->SetStyle(Template->GetStyle());
			KeyLayoutButton->SetColorAndOpacity(Template->GetColorAndOpacity());
			KeyLayoutButton->SetBackgroundColor(Template->GetBackgroundColor());

			// The caption as a copy of the template: font, colour, alignment and above all the
			// minimum width - it makes all buttons in the menu equally wide.
			UTextBlock* TemplateLabel = Template->GetChildrenCount() > 0 ? Cast<UTextBlock>(Template->GetChildAt(0)) : nullptr;
			UTextBlock* Label = TemplateLabel ? DuplicateObject<UTextBlock>(TemplateLabel, WidgetTree) : WidgetTree->ConstructWidget<UTextBlock>();
			Label->Slot = nullptr;
			Label->SetText(KeyLayoutButtonLabel);
			UButtonSlot* LabelSlot = Cast<UButtonSlot>(KeyLayoutButton->AddChild(Label));
			if (const UButtonSlot* TemplateLabelSlot = TemplateLabel ? Cast<UButtonSlot>(TemplateLabel->Slot) : nullptr)
			{
				if (LabelSlot)
				{
					LabelSlot->SetPadding(TemplateLabelSlot->GetPadding());
					LabelSlot->SetHorizontalAlignment(TemplateLabelSlot->GetHorizontalAlignment());
					LabelSlot->SetVerticalAlignment(TemplateLabelSlot->GetVerticalAlignment());
				}
			}

			UPanelSlot* NewSlot = Parent->InsertChildAt(Parent->GetChildIndex(Template) + 1, KeyLayoutButton);
			if (const UVerticalBoxSlot* From = Cast<UVerticalBoxSlot>(Template->Slot))
			{
				if (UVerticalBoxSlot* To = Cast<UVerticalBoxSlot>(NewSlot))
				{
					To->SetPadding(From->GetPadding());
					To->SetSize(From->GetSize());
					To->SetHorizontalAlignment(From->GetHorizontalAlignment());
					To->SetVerticalAlignment(From->GetVerticalAlignment());
				}
			}
			else if (const UHorizontalBoxSlot* FromH = Cast<UHorizontalBoxSlot>(Template->Slot))
			{
				if (UHorizontalBoxSlot* ToH = Cast<UHorizontalBoxSlot>(NewSlot))
				{
					ToH->SetPadding(FromH->GetPadding());
					ToH->SetSize(FromH->GetSize());
					ToH->SetHorizontalAlignment(FromH->GetHorizontalAlignment());
					ToH->SetVerticalAlignment(FromH->GetVerticalAlignment());
				}
			}
		}
	}
	if (KeyLayoutButton)
	{
		KeyLayoutButton->OnClicked.AddUniqueDynamic(this, &UMapMenuWidget::OnKeyLayoutClicked);
	}

	if (bApplyStandardLayout && WidgetTree)
	{
		UButton* Template = Cast<UButton>(GetWidgetFromName(TEXT("GraphicsButton")));
		if (!Template) Template = ExitButton;
		UPanelWidget* List = Cast<UPanelWidget>(GetWidgetFromName(MainPageWidgetName));
		if (!List && Template) List = Template->GetParent();

		UButton* Wishlist = Cast<UButton>(GetWidgetFromName(TEXT("WishlistButton")));
		UButton* SolarSystem = Cast<UButton>(GetWidgetFromName(TEXT("SolarSystemButton")));
		if (!SolarSystem)
		{
			SolarSystem = RTSMenuButtonLayout::CloneButton(WidgetTree, Template, TEXT("SolarSystemButton"),
				NSLOCTEXT("MapMenu", "SolarSystem", "Launch to the Solarsystem"));
		}
		UButton* ExitToMenu = Cast<UButton>(GetWidgetFromName(TEXT("ExitToMenuButton")));
		if (!ExitToMenu)
		{
			ExitToMenu = RTSMenuButtonLayout::CloneButton(WidgetTree, Template, TEXT("ExitToMenuButton"),
				NSLOCTEXT("MapMenu", "ExitToMenu", "Exit to Menu"));
		}
		LanguageButton = Cast<UButton>(GetWidgetFromName(TEXT("LanguageButton")));
		if (!LanguageButton)
		{
			LanguageButton = RTSMenuButtonLayout::CloneButton(WidgetTree, Template, TEXT("LanguageButton"),
				NSLOCTEXT("MapMenu", "Language", "Language"));
		}
		if (LanguageButton) LanguageButton->OnClicked.AddUniqueDynamic(this, &UMapMenuWidget::OnLanguageClicked);
		// "Resume" (user 21.12.2026): closes the menu and lifts the pause - in single player the menu pauses by itself,
		// in multiplayer it ends a pause set with the Pause button. Same text key as the Pause button's Resume label.
		if (!ResumeButton)
		{
			ResumeButton = RTSMenuButtonLayout::CloneButton(WidgetTree, Template, TEXT("ResumeButton"),
				NSLOCTEXT("RTSUnitTemplate", "MenueWeiter", "Resume"));
		}
		if (ResumeButton) ResumeButton->OnClicked.AddUniqueDynamic(this, &UMapMenuWidget::OnResumeClicked);
		if (SolarSystem)
		{
			SolarSystem->OnClicked.AddUniqueDynamic(this, &UMapMenuWidget::OnSolarSystemClicked);
			// Greyed out like the switched-off map buttons below.
			SolarSystem->SetIsEnabled(bSolarSystemEnabled);
			SolarSystem->SetRenderOpacity(bSolarSystemEnabled ? 1.f : 0.45f);
		}
		if (ExitToMenu) ExitToMenu->OnClicked.AddUniqueDynamic(this, &UMapMenuWidget::OnExitToMenuClicked);

		RTSMenuButtonLayout::SetLabel(Wishlist, NSLOCTEXT("MapMenu", "Wishlist", "Wishlist on Steam"));
		RTSMenuButtonLayout::SetLabel(SurrenderButton, NSLOCTEXT("MapMenu", "Surrender", "Surrender"));
		RTSMenuButtonLayout::SetLabel(ExitButton, NSLOCTEXT("MapMenu", "ExitDesktop", "Exit to Desktop"));

		const TArray<UButton*> Order = { ResumeButton, Wishlist, SolarSystem, SurrenderButton, PauseButton,
			Cast<UButton>(GetWidgetFromName(TEXT("GraphicsButton"))), KeyLayoutButton, LanguageButton.Get(), ExitToMenu, ExitButton };

		// The buttons get their own framed box, centred: as wide as the widest label (the title above made the whole
		// list as wide as itself) and with the same panel frame as the end screen.
		UPanelWidget* ButtonBox = List;
		if (List && Template)
		{
			int32 InsertAt = List->GetChildrenCount();
			for (UButton* B : Order)
			{
				if (B && B->GetParent() == List) InsertAt = FMath::Min(InsertAt, List->GetChildIndex(B));
			}
			if (InsertAt == List->GetChildrenCount()) InsertAt = 0;

			UVerticalBox* Box = WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), TEXT("MenuButtonBox"));
			UWidget* Frame = Box;
			if (UObject* BrushObject = ButtonFrameBrush.LoadSynchronous())
			{
				UBorder* Border = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), TEXT("MenuButtonFrame"));
				FSlateBrush Brush;
				Brush.SetResourceObject(BrushObject);
				Brush.DrawAs = ESlateBrushDrawType::Image;
				Border->SetBrush(Brush);
				Border->SetPadding(ButtonFramePadding);
				Border->SetContent(Box);
				Frame = Border;
			}
			if (UVerticalBoxSlot* FrameSlot = Cast<UVerticalBoxSlot>(List->InsertChildAt(InsertAt, Frame)))
			{
				FrameSlot->SetHorizontalAlignment(HAlign_Center);
			}
			// Buttons that are not in the list stay behind in the old list - hidden.
			for (int32 i = 0; i < List->GetChildrenCount(); ++i)
			{
				UButton* Old = Cast<UButton>(List->GetChildAt(i));
				if (Old && !Order.Contains(Old)) Old->SetVisibility(ESlateVisibility::Collapsed);
			}
			ButtonBox = Box;
		}
		RTSMenuButtonLayout::Arrange(ButtonBox, Order);

		// Language page: the same box, one button per language + "Back", hidden until "Language" is clicked.
		if (ButtonBox && Template)
		{
			const UVerticalBoxSlot* SlotTemplate = nullptr;
			for (UButton* B : Order)
			{
				if (B && B->GetParent() == ButtonBox)
				{
					MainPageButtons.Add(B);
					if (!SlotTemplate) SlotTemplate = Cast<UVerticalBoxSlot>(B->Slot);
				}
			}
			TArray<FString> Cultures;
			for (const FRTSLanguage& Language : URTSLanguageSubsystem::GetLanguages())
			{
				Cultures.Add(Language.Culture);
			}
			Cultures.Add(FString());	// Back
			for (const FString& Culture : Cultures)
			{
				UButton* Button = RTSMenuButtonLayout::CloneButton(WidgetTree, Template,
					*FString::Printf(TEXT("LanguageButton_%s"), Culture.IsEmpty() ? TEXT("Back") : *Culture), FText::GetEmpty());
				if (!Button) continue;
				UVerticalBoxSlot* NewSlot = Cast<UVerticalBoxSlot>(ButtonBox->AddChild(Button));
				if (NewSlot && SlotTemplate)
				{
					NewSlot->SetPadding(SlotTemplate->GetPadding());
				}
				if (NewSlot)
				{
					NewSlot->SetHorizontalAlignment(HAlign_Fill);
				}
				Button->SetVisibility(ESlateVisibility::Collapsed);
				URTSLanguageChoice* Choice = NewObject<URTSLanguageChoice>(this);
				Choice->Culture = Culture;
				Choice->Menu = this;
				Button->OnClicked.AddUniqueDynamic(Choice, &URTSLanguageChoice::HandleClicked);
				LanguageChoices.Add(Choice);
				LanguageButtons.Add(Button);
			}
		}
		RefreshLanguageLabels();
	}
}

void UMapMenuWidget::OnLanguageClicked()
{
	ShowLanguagePage(true);
}

void UMapMenuWidget::ShowLanguagePage(bool bShow)
{
	if (LanguageButtons.Num() == 0 || bShow == bLanguagePageOpen)
	{
		return;
	}
	bLanguagePageOpen = bShow;
	if (bShow)
	{
		MainPageVisibility.Reset();
		for (UButton* B : MainPageButtons)
		{
			MainPageVisibility.Add(B ? B->GetVisibility() : ESlateVisibility::Collapsed);
			if (B) B->SetVisibility(ESlateVisibility::Collapsed);
		}
		RefreshLanguageLabels();
	}
	else
	{
		for (int32 i = 0; i < MainPageButtons.Num(); ++i)
		{
			if (MainPageButtons[i] && MainPageVisibility.IsValidIndex(i)) MainPageButtons[i]->SetVisibility(MainPageVisibility[i]);
		}
	}
	for (UButton* B : LanguageButtons)
	{
		if (B) B->SetVisibility(bShow ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
	}
}

void UMapMenuWidget::ChooseLanguage(const FString& Culture)
{
	if (!Culture.IsEmpty())
	{
		if (UGameInstance* GI = GetGameInstance())
		{
			if (URTSLanguageSubsystem* Languages = GI->GetSubsystem<URTSLanguageSubsystem>())
			{
				Languages->SetLanguage(Culture);
			}
		}
	}
	ShowLanguagePage(false);
	RefreshLanguageLabels();
	UpdatePauseLabel();
}

void UMapMenuWidget::RefreshLanguageLabels()
{
	const URTSLanguageSubsystem* Languages = GetGameInstance() ? GetGameInstance()->GetSubsystem<URTSLanguageSubsystem>() : nullptr;
	const FString Current = Languages ? Languages->GetLanguage() : FString(URTSLanguageSubsystem::DefaultCulture);
	// Outside English the button also says "Language", so nobody gets lost in a script he cannot read.
	const FText Label = NSLOCTEXT("MapMenu", "Language", "Language");
	RTSMenuButtonLayout::SetLabel(LanguageButton, Current == URTSLanguageSubsystem::DefaultCulture ? Label
		: FText::Format(NSLOCTEXT("MapMenu", "LanguageWithEnglish", "{0} (Language)"), Label));
	const TArray<FRTSLanguage>& All = URTSLanguageSubsystem::GetLanguages();
	for (int32 i = 0; i < LanguageButtons.Num(); ++i)
	{
		if (All.IsValidIndex(i))
		{
			RTSMenuButtonLayout::SetLabel(LanguageButtons[i], All[i].Culture == Current
				? FText::Format(FText::AsCultureInvariant(TEXT("> {0} <")), All[i].NativeName) : All[i].NativeName);
		}
		else
		{
			RTSMenuButtonLayout::SetLabel(LanguageButtons[i], NSLOCTEXT("MapMenu", "LanguageBack", "Back"));
		}
	}
}

void UMapMenuWidget::LeaveMatchToMap(APlayerController* PC, const FString& MapPackage)
{
	if (!PC || MapPackage.IsEmpty())
	{
		return;
	}
	if (PC->HasAuthority())
	{
		if (ACameraControllerBase* CamPC = Cast<ACameraControllerBase>(PC))
		{
			CamPC->Server_TravelToMap(MapPackage, NAME_None);
			return;
		}
	}
	// A client leaves the session on its own - Server_TravelToMap would take the host along.
	UGameplayStatics::OpenLevel(PC, FName(*MapPackage));
}

void UMapMenuWidget::OnSolarSystemClicked()
{
	if (bAlreadyClicked || !bSolarSystemEnabled) return;
	FString Target = SolarSystemMap.IsNull() ? FString() : SolarSystemMap.ToSoftObjectPath().GetLongPackageName();
	// A map whose own map buttons lead to a solar system map (Chapter 2) goes there.
	for (const TSoftObjectPtr<UWorld>* Candidate : { &Map1Name, &Map2Name })
	{
		const FString Package = Candidate->IsNull() ? FString() : Candidate->ToSoftObjectPath().GetLongPackageName();
		if (Package.Contains(TEXT("SolarSystem")))
		{
			Target = Package;
			break;
		}
	}
	if (Target.IsEmpty()) return;
	bAlreadyClicked = true;
	if (UGameplayStatics::IsGamePaused(GetWorld())) UGameplayStatics::SetGamePaused(GetWorld(), false);
	LeaveMatchToMap(GetOwningPlayer(), Target);
}

void UMapMenuWidget::OnExitToMenuClicked()
{
	if (bAlreadyClicked || MainMenuMap.IsNull()) return;
	bAlreadyClicked = true;
	if (UGameplayStatics::IsGamePaused(GetWorld())) UGameplayStatics::SetGamePaused(GetWorld(), false);
	LeaveMatchToMap(GetOwningPlayer(), MainMenuMap.ToSoftObjectPath().GetLongPackageName());
}

void UMapMenuWidget::OnKeyLayoutClicked()
{
	if (AExtendedCameraBase* Camera = Cast<AExtendedCameraBase>(GetOwningPlayerPawn()))
	{
		Camera->OpenKeyLayoutChoice();
	}
}

void UMapMenuWidget::NativeConstruct()
{
	Super::NativeConstruct();

	// A switched-off map button stays visible but greyed out: disabled (no clicks, disabled draw
	// effect on the label) and dimmed, so it reads as "not available" with any button style.
	auto ApplyMapButtonEnabled = [](UButton* Button, bool bEnabled)
	{
		Button->SetIsEnabled(bEnabled);
		Button->SetRenderOpacity(bEnabled ? 1.f : 0.45f);
	};

	if (Map1Button)
	{
		Map1Button->OnClicked.AddUniqueDynamic(this, &UMapMenuWidget::OnMap1Clicked);
		ApplyMapButtonEnabled(Map1Button, bMap1Enabled);
	}

	if (Map2Button)
	{
		Map2Button->OnClicked.AddUniqueDynamic(this, &UMapMenuWidget::OnMap2Clicked);
		ApplyMapButtonEnabled(Map2Button, bMap2Enabled);
	}

	if (ExitButton)
	{
		ExitButton->OnClicked.AddUniqueDynamic(this, &UMapMenuWidget::OnExitClicked);
	}

	if (RestartButton)
	{
		RestartButton->OnClicked.AddUniqueDynamic(this, &UMapMenuWidget::OnRestartClicked);
	}

	if (PauseButton)
	{
		PauseButton->OnClicked.AddUniqueDynamic(this, &UMapMenuWidget::OnPauseClicked);
		UpdatePauseLabel();
	}
	UpdatePauseButtonVisibility();

	if (SurrenderButton)
	{
		SurrenderButton->OnClicked.AddUniqueDynamic(this, &UMapMenuWidget::OnSurrenderClicked);
	}

	if (ResumeButton)
	{
		ResumeButton->OnClicked.AddUniqueDynamic(this, &UMapMenuWidget::OnResumeClicked);
	}

	UpdateAfterTask();
}

bool UMapMenuWidget::CloseSubPage()
{
	if (bLanguagePageOpen)
	{
		ShowLanguagePage(false);
		return true;
	}
	UWidget* SubPage = SubPageWidgetName.IsNone() ? nullptr : GetWidgetFromName(SubPageWidgetName);
	UWidget* MainPage = MainPageWidgetName.IsNone() ? nullptr : GetWidgetFromName(MainPageWidgetName);
	if (!SubPage)
	{
		return false;
	}
	const bool bWasOpen = SubPage->GetVisibility() != ESlateVisibility::Collapsed && SubPage->GetVisibility() != ESlateVisibility::Hidden;
	SubPage->SetVisibility(ESlateVisibility::Collapsed);
	if (MainPage)
	{
		MainPage->SetVisibility(ESlateVisibility::Visible);
	}
	return bWasOpen;
}

void UMapMenuWidget::UpdateAfterTask()
{
	// Replay and spectating only make sense once you are no longer playing.
	if (ReplayButton)    ReplayButton->SetIsEnabled(bHasGivenUp);
	if (SpectatorButton) SpectatorButton->SetIsEnabled(bHasGivenUp);
	if (SurrenderButton) SurrenderButton->SetIsEnabled(!bHasGivenUp);
}

void UMapMenuWidget::OnSurrenderClicked()
{
	if (bHasGivenUp) return;

	if (ACameraControllerBase* PC = Cast<ACameraControllerBase>(GetOwningPlayer()))
	{
		PC->Server_Surrender();
		bHasGivenUp = true;
		UpdateAfterTask();

		// Close the menu completely. Only setting visibility was NOT enough:
		// the blur remained and BlockControls stayed true, so the player saw a
		// blurry picture and could not get back to the game. CloseMapMenu does all three steps,
		// just like the Esc path.
		if (AExtendedCameraBase* CameraPawn = Cast<AExtendedCameraBase>(GetOwningPlayerPawn()))
		{
			CameraPawn->CloseMapMenu();
		}
		else
		{
			SetVisibility(ESlateVisibility::Collapsed);
		}
	}
}

void UMapMenuWidget::OnResumeClicked()
{
	// Back to the game also means: a pause from the menu ends here.
	if (UWorld* World = GetWorld())
	{
		if (UGameplayStatics::IsGamePaused(World))
		{
			UGameplayStatics::SetGamePaused(World, false);
			UpdatePauseLabel();
		}
	}

	// Same path as Esc: visibility, BlockControls and blur - see OnSurrenderClicked.
	if (AExtendedCameraBase* CameraPawn = Cast<AExtendedCameraBase>(GetOwningPlayerPawn()))
	{
		CameraPawn->CloseMapMenu();
	}
	else
	{
		SetVisibility(ESlateVisibility::Collapsed);
	}
}

void UMapMenuWidget::UpdatePauseLabel()
{
	if (!PauseLabel) return;
	const bool bPaused = UGameplayStatics::IsGamePaused(GetWorld());
	PauseLabel->SetText(bPaused ? NSLOCTEXT("RTSUnitTemplate", "MenueWeiter", "Resume")
	                              : NSLOCTEXT("RTSUnitTemplate", "MenuePause", "Pause"));
}

void UMapMenuWidget::OnPauseClicked()
{
	// Deliberately WITHOUT the bAlreadyClicked guard: that applies to actions that leave the
	// menu (map change, restart, quit). Pause should be toggleable any number of times.
	//
	// SetGamePaused only halts the game world; the menu stays operable because UMG keeps running
	// while paused. In a network game it only takes effect on the server - a client gets
	// false back and the caption then correctly stays at "Pause".
	UWorld* World = GetWorld();
	if (!World) return;

	const bool bPaused = UGameplayStatics::IsGamePaused(World);
	if (bPaused)
	{
		// The button reads "Resume" while paused (tester 10.12.2026): back into the game, i.e. unpause AND close the
		// menu - same as the Resume button.
		OnResumeClicked();
		return;
	}
	UGameplayStatics::SetGamePaused(World, true);
	UpdatePauseLabel();
}

void UMapMenuWidget::OnRestartClicked()
{
	if (bAlreadyClicked) return;

	bAlreadyClicked = true;
	if (Map1Button)   Map1Button->SetIsEnabled(false);
	if (Map2Button)   Map2Button->SetIsEnabled(false);
	if (ExitButton)   ExitButton->SetIsEnabled(false);
	if (RestartButton) RestartButton->SetIsEnabled(false);

	// The controller knows the current map and travels via Server_TravelToMap -
	// that way it also works when a client presses the button.
	if (ACameraControllerBase* PC = Cast<ACameraControllerBase>(GetOwningPlayer()))
	{
		PC->RequestRestartCurrentMap();
	}
}

void UMapMenuWidget::OnMap1Clicked()
{
	if (bAlreadyClicked || !bMap1Enabled) return;

	FString MapToTravel = Map1Name.IsNull() ? "" : Map1Name.ToSoftObjectPath().GetLongPackageName();
	if (MapToTravel.IsEmpty()) return;

	bAlreadyClicked = true;

	if (Map1Button) Map1Button->SetIsEnabled(false);
	if (Map2Button) Map2Button->SetIsEnabled(false);
	if (ExitButton) ExitButton->SetIsEnabled(false);

	ACameraControllerBase* PC = Cast<ACameraControllerBase>(GetOwningPlayer());
	if (PC)
	{
		PC->Server_TravelToMap(MapToTravel, NAME_None);
	}
}

void UMapMenuWidget::OnMap2Clicked()
{
	if (bAlreadyClicked || !bMap2Enabled) return;

	FString MapToTravel = Map2Name.IsNull() ? "" : Map2Name.ToSoftObjectPath().GetLongPackageName();
	if (MapToTravel.IsEmpty()) return;

	bAlreadyClicked = true;

	if (Map1Button) Map1Button->SetIsEnabled(false);
	if (Map2Button) Map2Button->SetIsEnabled(false);
	if (ExitButton) ExitButton->SetIsEnabled(false);

	ACameraControllerBase* PC = Cast<ACameraControllerBase>(GetOwningPlayer());
	if (PC)
	{
		PC->Server_TravelToMap(MapToTravel, NAME_None);
	}
}

void UMapMenuWidget::OnExitClicked()
{
	if (bAlreadyClicked) return;
	bAlreadyClicked = true;

	if (Map1Button) Map1Button->SetIsEnabled(false);
	if (Map2Button) Map2Button->SetIsEnabled(false);
	if (ExitButton) ExitButton->SetIsEnabled(false);

	APlayerController* PC = GetOwningPlayer();
	if (PC)
	{
		UKismetSystemLibrary::QuitGame(GetWorld(), PC, EQuitPreference::Quit, false);
	}
}
