// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Widgets/SaveGameWidget.h"
#include "Components/TextBlock.h"
#include "Components/Button.h"
#include "Components/EditableTextBox.h"
#include "Components/ScrollBox.h"
#include "Kismet/GameplayStatics.h"
#include "Engine/World.h"
#include "Engine/GameInstance.h"
#include "Actors/SaveGameActor.h"
#include "System/GameSaveSubsystem.h"
#include "Misc/DateTime.h"
#include "Widgets/SaveSlotClickHandler.h"
#include "Blueprint/WidgetTree.h"

void USaveGameWidget::InitializeWidget(const FString& InSlotName, ASaveGameActor* InOwningActor)
{
    SlotName = InSlotName;
    OwningActor = InOwningActor;

    if (DialogText)
    {
        DialogText->SetText(NSLOCTEXT("SaveGame", "DialogIntro", "Save or Load game: choose a slot name, then Save or Load."));
    }

    if (SlotNameTextBox)
    {
        SlotNameTextBox->SetText(FText::FromString(SlotName));
    }

    if (YesButton) YesButton->SetVisibility(ESlateVisibility::Visible);
    if (NoButton) NoButton->SetVisibility(ESlateVisibility::Visible);
    if (LoadButton) LoadButton->SetVisibility(ESlateVisibility::Visible);
}

void USaveGameWidget::CloseSelf()
{
    // At the save point the actor closes (it also releases the camera again). Opened from a menu
    // without an actor (UMainMenuWidget) the window removes itself.
    if (OwningActor)
    {
        OwningActor->CloseWidget();
    }
    else
    {
        RemoveFromParent();
    }
}

void USaveGameWidget::NativeConstruct()
{
    Super::NativeConstruct();

    if (YesButton)
    {
        YesButton->OnClicked.AddDynamic(this, &USaveGameWidget::OnYesClicked);
    }

    if (NoButton)
    {
        NoButton->OnClicked.AddDynamic(this, &USaveGameWidget::OnNoClicked);
    }

    if (LoadButton)
    {
        LoadButton->OnClicked.AddDynamic(this, &USaveGameWidget::OnLoadClicked);
    }

    if (NewGameButton)
    {
        NewGameButton->OnClicked.AddDynamic(this, &USaveGameWidget::OnNewGameClicked);
    }
    if (ResetButton)
    {
        ResetButton->OnClicked.AddDynamic(this, &USaveGameWidget::OnResetClicked);
    }
    if (ResetConfirmYesButton)
    {
        ResetConfirmYesButton->OnClicked.AddDynamic(this, &USaveGameWidget::OnResetConfirmYesClicked);
    }
    if (ResetConfirmNoButton)
    {
        ResetConfirmNoButton->OnClicked.AddDynamic(this, &USaveGameWidget::OnResetConfirmNoClicked);
    }
    // The confirmation box starts closed - otherwise the query would be there already,
    // before anyone asked for it.
    ShowResetConfirm(false);

    // Fill the list now, since BindWidget references are valid
    PopulateSavesList();
}

void USaveGameWidget::ShowResetConfirm(bool bShow)
{
    if (ResetConfirmPanel)
    {
        ResetConfirmPanel->SetVisibility(bShow ? ESlateVisibility::Visible : ESlateVisibility::Collapsed);
    }
    if (!bShow)
    {
        ResetArmedAt = -1.0;
    }
}

void USaveGameWidget::OnNewGameClicked()
{
    // No confirmation: nothing gets deleted. The new save comes next to the
    // existing ones, it is just the most recent. A safety prompt before an action that
    // destroys nothing only trains people to click prompts away.
    FString Created;
    if (const UWorld* World = GetWorld())
    {
        if (UGameInstance* GI = World->GetGameInstance())
        {
            if (UGameSaveSubsystem* Sub = GI->GetSubsystem<UGameSaveSubsystem>())
            {
                Created = Sub->StartNewGame(FString());
            }
        }
    }

    PopulateSavesList();
    if (!Created.IsEmpty())
    {
        SlotName = Created;
        if (SlotNameTextBox)
        {
            SlotNameTextBox->SetText(FText::FromString(Created));
        }
    }

    if (DialogText)
    {
        DialogText->SetText(Created.IsEmpty()
            ? NSLOCTEXT("SaveGame", "NewGameFailed", "New game could not be created.")
            : FText::Format(NSLOCTEXT("SaveGame", "NewGameStarted", "New game started ('{0}'). Your existing saves are untouched."), FText::FromString(Created)));
    }
}

void USaveGameWidget::OnResetClicked()
{
    if (ResetConfirmPanel)
    {
        // The built way: show the query, nothing else. Deletion happens only in the Yes button.
        if (ResetConfirmText)
        {
            ResetConfirmText->SetText(NSLOCTEXT("SaveGame", "ResetConfirm", "Delete ALL saved games? This cannot be undone."));
        }
        ShowResetConfirm(true);
        return;
    }

    // EMERGENCY FALLBACK if no confirmation box was built into the widget blueprint.
    //
    // Then a second press replaces the query. The button must on no account delete on the FIRST
    // click - a forgotten popup would otherwise turn a safety prompt into a
    // trap, and the loss is only noticed when the saves are already gone.
    const double NowSeconds = FPlatformTime::Seconds();
    if (ResetArmedAt > 0.0 && (NowSeconds - ResetArmedAt) <= ResetArmSeconds)
    {
        OnResetConfirmYesClicked();
        return;
    }

    ResetArmedAt = NowSeconds;
    if (DialogText)
    {
        DialogText->SetText(NSLOCTEXT("SaveGame", "ResetPressAgain", "Delete ALL saved games? Press again to confirm."));
    }
}

void USaveGameWidget::OnResetConfirmNoClicked()
{
    ShowResetConfirm(false);
    if (DialogText)
    {
        DialogText->SetText(NSLOCTEXT("SaveGame", "ResetCancelled", "Cancelled. Nothing was deleted."));
    }
}

void USaveGameWidget::OnResetConfirmYesClicked()
{
    ShowResetConfirm(false);
    ResetArmedAt = -1.0;

    int32 Deleted = 0;
    if (const UWorld* World = GetWorld())
    {
        if (UGameInstance* GI = World->GetGameInstance())
        {
            if (UGameSaveSubsystem* Sub = GI->GetSubsystem<UGameSaveSubsystem>())
            {
                Deleted = Sub->ResetAllProgress();
            }
        }
    }

    // Otherwise the list keeps showing slots that no longer exist.
    PopulateSavesList();
    if (SlotNameTextBox)
    {
        SlotNameTextBox->SetText(FText::GetEmpty());
    }
    SlotName.Reset();

    if (DialogText)
    {
        DialogText->SetText(FText::Format(NSLOCTEXT("SaveGame", "ResetDone", "{0} saved games deleted. Unlocks reset."), FText::AsNumber(Deleted)));
    }
}

void USaveGameWidget::PopulateSavesList()
{
    if (!SavedSlotsList)
    {
        return;
    }

    SavedSlotsList->ClearChildren();
    // Discard old handlers so no dead delegates remain
    SlotClickHandlers.Reset();

    if (UWorld* World = GetWorld())
    {
        if (UGameInstance* GI = World->GetGameInstance())
        {
            if (UGameSaveSubsystem* SaveSubsystem = GI->GetSubsystem<UGameSaveSubsystem>())
            {
                const TArray<FString> Slots = SaveSubsystem->GetAllSaveSlots();
                for (const FString& ASlot : Slots)
                {
                    FString MapAssetName;
                    FString MapLong;
                    int64 Unix = 0;
                    const bool bHasSummary = SaveSubsystem->LoadSaveSummary(ASlot, MapAssetName, MapLong, Unix);

                    if (!bHasSummary)
                    {
                        continue;
                    }

                    FString When = NSLOCTEXT("SaveGame", "UnknownTime", "Unknown time").ToString();
                    if (bHasSummary && Unix > 0)
                    {
                        const FDateTime Dt = FDateTime::FromUnixTimestamp(Unix);
                        When = Dt.ToString(TEXT("%Y-%m-%d %H:%M:%S"));
                    }

                    const FString Display = FString::Printf(TEXT("%s  |  Map: %s  |  %s"),
                        *ASlot,
                        bHasSummary ? *MapAssetName : TEXT("<unknown>"),
                        *When);

                    // Create button with text content (optionally custom classes)
                    UClass* ButtonClassToUse = SaveSlotButtonClass ? SaveSlotButtonClass.Get() : UButton::StaticClass();
                    UClass* LabelClassToUse = SaveSlotLabelClass ? SaveSlotLabelClass.Get() : UTextBlock::StaticClass();

                    UButton* Button = nullptr;
                    UTextBlock* Label = nullptr;

                    if (WidgetTree)
                    {
                        Button = WidgetTree->ConstructWidget<UButton>(ButtonClassToUse);
                        Label = WidgetTree->ConstructWidget<UTextBlock>(LabelClassToUse);
                    }
                    else
                    {
                        Button = NewObject<UButton>(this, ButtonClassToUse);
                        Label = NewObject<UTextBlock>(this, LabelClassToUse);
                    }

                    if (!Button)
                    {
                        Button = NewObject<UButton>(this);
                    }
                    if (!Label)
                    {
                        Label = NewObject<UTextBlock>(this);
                    }

                    Label->SetText(FText::FromString(Display));
                    Button->SetContent(Label);

                    // Create click handler and keep it alive
                    USaveSlotClickHandler* Handler = NewObject<USaveSlotClickHandler>(this);
                    Handler->Init(this, ASlot);
                    SlotClickHandlers.Add(Handler);

                    // Delegate click
                    Button->OnClicked.AddDynamic(Handler, &USaveSlotClickHandler::HandleClick);

                    // Add to the list
                    SavedSlotsList->AddChild(Button);
                }
            }
        }
    }
}

void USaveGameWidget::OnYesClicked()
{
    FString FinalSlot = SlotName;
    if (SlotNameTextBox)
    {
        const FString Entered = SlotNameTextBox->GetText().ToString().TrimStartAndEnd();
        if (!Entered.IsEmpty())
        {
            FinalSlot = Entered;
        }
    }

    if (UWorld* World = GetWorld())
    {
        if (UGameInstance* GI = World->GetGameInstance())
        {
            if (UGameSaveSubsystem* SaveSubsystem = GI->GetSubsystem<UGameSaveSubsystem>())
            {
                SaveSubsystem->SaveCurrentGame(FinalSlot);
            }
        }
    }

    CloseSelf();
}

void USaveGameWidget::OnNoClicked()
{
    CloseSelf();
}

void USaveGameWidget::OnLoadClicked()
{
    FString FinalSlot = SlotName;
    if (SlotNameTextBox)
    {
        const FString Entered = SlotNameTextBox->GetText().ToString().TrimStartAndEnd();
        if (!Entered.IsEmpty())
        {
            FinalSlot = Entered;
        }
    }

    if (UWorld* World = GetWorld())
    {
        if (UGameInstance* GI = World->GetGameInstance())
        {
            if (UGameSaveSubsystem* SaveSubsystem = GI->GetSubsystem<UGameSaveSubsystem>())
            {
                SaveSubsystem->LoadGameFromSlot(FinalSlot);
            }
        }
    }

    CloseSelf();
}
