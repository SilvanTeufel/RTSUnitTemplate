// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "Components/EditableTextBox.h"
#include "Templates/SubclassOf.h"
#include "SaveGameWidget.generated.h"

class UTextBlock;
class UButton;
class UEditableTextBox;
class UScrollBox;
class ASaveGameActor;
class USaveSlotClickHandler;

UCLASS()
class RTSUNITTEMPLATE_API USaveGameWidget : public UUserWidget
{
    GENERATED_BODY()

public:
    void InitializeWidget(const FString& InSlotName, ASaveGameActor* InOwningActor);

protected:
    virtual void NativeConstruct() override;

    UPROPERTY(meta = (BindWidget))
    UTextBlock* DialogText;

    // Input field for slot name
    UPROPERTY(meta = (BindWidget))
    UEditableTextBox* SlotNameTextBox;

    // List of all existing save games
    UPROPERTY(meta = (BindWidget))
    UScrollBox* SavedSlotsList;

    // Save (Yes)
    UPROPERTY(meta = (BindWidget))
    UButton* YesButton;

    // Cancel (No)
    UPROPERTY(meta = (BindWidget))
    UButton* NoButton;

    // Load
    UPROPERTY(meta = (BindWidget))
    UButton* LoadButton;

    /**
     * "New Game" - creates an empty save game. Deletes NOTHING.
     *
     * Separate from the delete button below, and that is the point: starting a new game is
     * something different from throwing the previous ones away. Whoever puts both on the same button
     * eventually loses save games they wanted to keep.
     */
    UPROPERTY(meta = (BindWidgetOptional))
    UButton* NewGameButton;

    // ---- Delete all save games --------------------------------------------------
    //
    // All five are BindWidgetOptional and not BindWidget: a widget Blueprint that does
    // not build this part should keep working. With BindWidget it would fail to
    // compile, and that also hits other projects using the plugin.
    UPROPERTY(meta = (BindWidgetOptional))
    UButton* ResetButton;

    /** The confirmation panel. Hidden on construction and only shown on button press. */
    UPROPERTY(meta = (BindWidgetOptional))
    UWidget* ResetConfirmPanel;

    UPROPERTY(meta = (BindWidgetOptional))
    UButton* ResetConfirmYesButton;

    UPROPERTY(meta = (BindWidgetOptional))
    UButton* ResetConfirmNoButton;

    /** Text in the confirmation panel; after deleting, the result appears here. */
    UPROPERTY(meta = (BindWidgetOptional))
    UTextBlock* ResetConfirmText;

    /**
     * How long the button stays armed without a confirmation panel (seconds).
     *
     * Only for the emergency fallback below: if no ResetConfirmPanel is built, two presses are
     * still required. A button that deletes all save games on the first click must not arise
     * because someone forgot to create the popup.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "SaveGame|Reset")
    float ResetArmSeconds = 4.0f;

    // Optional: Custom classes for the generated list entry button/label
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "SaveGame|List")
    TSubclassOf<UButton> SaveSlotButtonClass;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "SaveGame|List")
    TSubclassOf<UTextBlock> SaveSlotLabelClass;

    UFUNCTION()
    void OnYesClicked();

    UFUNCTION()
    void OnNoClicked();

    UFUNCTION()
    void OnLoadClicked();

    /** Immediately creates an empty save game. Without confirmation - nothing gets lost. */
    UFUNCTION()
    void OnNewGameClicked();

    /** Asks - never deletes by itself. */
    UFUNCTION()
    void OnResetClicked();

    /** Really deletes. ResetAllProgress is only called from here. */
    UFUNCTION()
    void OnResetConfirmYesClicked();

    UFUNCTION()
    void OnResetConfirmNoClicked();

    /** Shows or hides the confirmation panel and disarms the emergency fallback while doing so. */
    void ShowResetConfirm(bool bShow);

    void PopulateSavesList();

    /** Closes the window - via the actor if there is one, otherwise by itself. */
    void CloseSelf();

public:
    // Called by the list entry widget
    void HandleSlotItemClicked(const FString& InSlotName)
    {
        SlotName = InSlotName;
        if (SlotNameTextBox)
        {
            SlotNameTextBox->SetText(FText::FromString(SlotName));
        }
    }

private:
    FString SlotName;

    /** Time of the first press - only for the fallback without a confirmation panel. */
    double ResetArmedAt = -1.0;

    UPROPERTY()
    ASaveGameActor* OwningActor;

    // Keeps the per-button handlers alive
    UPROPERTY()
    TArray<USaveSlotClickHandler*> SlotClickHandlers;
};
