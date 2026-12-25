// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "GameplayTagContainer.h" // Include for FGameplayTag
#include "TaggedUnitSelector.generated.h"

/**
 * */
UCLASS()
class RTSUNITTEMPLATE_API UTaggedUnitSelector : public UUserWidget
{
    GENERATED_BODY()

public:
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
    ACustomControllerBase* ControllerBase;

    UFUNCTION()
    void InitWidget(ACustomControllerBase* InController);

    // --- Attribute tree and AbilityChooser directly from the left bar (19.09.2026) ------------
    //
    // Both windows so far only depended on the tab toggle and on the unit selection. Via
    // these two functions each can be opened AND closed by its own button,
    // without touching the tab order - there they stay unchanged.

    /** Toggles the attribute tree on and off. */
    UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
    void ToggleAttributeTree();

    /** Toggles the AbilityChooser on and off. */
    UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
    void ToggleAbilityChooser();

    /**
     * Shows the WinConditionWidget for WinConditionDisplaySeconds.
     *
     * The victory goal otherwise only scrolls through at game start and on a condition change - whoever
     * wants to read it again later had no way to. Hiding is handled by
     * AExtendedCameraBase::ShowWinConditionWidget itself via timer.
     */
    UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
    void ShowWinCondition();

    /** How long the button keeps the victory goal up. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
    float WinConditionDisplaySeconds = 12.f;

    // --- Pulsing while attribute points are open (19.09.2026) ---------------------------
    //
    // The attribute tree lies behind a button and a tab - that there is anything to
    // assign at all is otherwise never seen. So the button breathes as long as any own
    // unit has free points, and stands still as soon as everything is assigned.

    /** Duration of a full pulse in seconds. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Puls")
    float AttributePulseInterval = 1.2f;

    /** How much bigger the button gets at the peak (0.12 = 12 percent). */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Puls")
    float AttributePulseScale = 0.12f;

    /**
     * Interval between two checks whether points are still open.
     *
     * The check runs over all ALevelUnit of the map - that does NOT belong into every frame.
     * The pulse itself still runs smoothly, it just keeps computing with the last result.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Puls")
    float AttributePulseCheckInterval = 0.25f;

protected:

    virtual void NativeConstruct() override;
    virtual void NativeTick(const FGeometry& MyGeometry, float InDeltaTime) override;

    /** Does any own unit still have open attribute points? */
    bool HasSpendableAttributePoints() const;

private:
    float PulseTime = 0.f;
    float CheckTime = 0.f;
    bool bPointsSpendable = false;

protected:

    /**
     * BindWidgetOptional, not BindWidget: a TaggedUnitSelector Blueprint without these two
     * buttons must keep compiling. With BindWidget every existing Blueprint would immediately be
     * broken, and there are several of them in the project.
     */
    UPROPERTY(meta = (BindWidgetOptional))
    class UButton* AttributeTreeToggleButton;

    UPROPERTY(meta = (BindWidgetOptional))
    class UButton* AbilityChooserToggleButton;

    UPROPERTY(meta = (BindWidgetOptional))
    class UButton* WinConditionButton;

    /** Selects all own combat units (AExtendedControllerBase::SelectAllCombatUnits). Optional like the others. */
    UPROPERTY(meta = (BindWidgetOptional))
    class UButton* SelectAllCombatButton;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Tooltip")
    FText SelectAllCombatTooltipTitle = NSLOCTEXT("TaggedUnitSelector", "SelectAllCombatTitle", "Select Army");

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Tooltip", meta = (MultiLine = true))
    FText SelectAllCombatTooltipText = NSLOCTEXT("TaggedUnitSelector", "SelectAllCombatText",
        "Selects all of your combat units.\nWorkers and buildings are left out.");

    UFUNCTION()
    void HandleSelectAllCombatClicked();

    /**
     * Hover tooltip of the window buttons (10.11.2026) - they had none. Class with the text fields
     * Name / TypeName / Description as in the ControlWidget (Astra Helix: BP_ToolTip_ControlKey_AH).
     * Empty: simple text tooltip. A tooltip set in the Blueprint stays untouched.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Tooltip")
    TSubclassOf<UUserWidget> ToggleButtonTooltipClass;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Tooltip")
    FText AttributeTreeTooltipTitle = NSLOCTEXT("TaggedUnitSelector", "AttributeTreeTitle", "Attribute Tree");

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Tooltip", meta = (MultiLine = true))
    FText AttributeTreeTooltipText = NSLOCTEXT("TaggedUnitSelector", "AttributeTreeText",
        "Opens the attribute tree of the selected unit.\nSpend earned attribute points on permanent upgrades such as health, damage or speed.\nThe button pulses while points are left to spend.");

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Tooltip")
    FText AbilityChooserTooltipTitle = NSLOCTEXT("TaggedUnitSelector", "AbilityChooserTitle", "Ability Chooser");

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Tooltip", meta = (MultiLine = true))
    FText AbilityChooserTooltipText = NSLOCTEXT("TaggedUnitSelector", "AbilityChooserText",
        "Opens the ability chooser.\nPick the Offensive, Defensive, Attack and Throw abilities for a whole unit tier (T1-T4) at once.");

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Tooltip")
    FText ToggleTooltipTypeName = NSLOCTEXT("TaggedUnitSelector", "ToggleType", "Left click - open / close");

    void ApplyToggleTooltip(class UButton* Button, const FText& Title, const FText& Body);

    UFUNCTION()
    void HandleAttributeTreeToggleClicked();

    UFUNCTION()
    void HandleAbilityChooserToggleClicked();

    UFUNCTION()
    void HandleWinConditionClicked();

    /** Returns the camera pawn of the own player, which both windows hang on. */
    class AExtendedCameraBase* GetOwningCamera() const;

    /** Collapses Widget and every single-child wrapper (SizeBox ...) around it, so no empty slot stays behind. */
    static void CollapseWithWrappers(class UWidget* Widget);

    // A single function to handle clicks from ANY of our TaggedUnitButton widgets.
    UFUNCTION()
    void HandleTaggedUnitButtonClicked(FGameplayTag UnitTag);

protected:
    // We now only need pointers to our custom UTaggedUnitButton widgets.
    UPROPERTY(meta = (BindWidget))
    class UTaggedUnitButton* TagButtonCtrl1;

    UPROPERTY(meta = (BindWidget))
    class UTaggedUnitButton* TagButtonCtrl2;

    UPROPERTY(meta = (BindWidget))
    class UTaggedUnitButton* TagButtonCtrl3;

    UPROPERTY(meta = (BindWidget))
    class UTaggedUnitButton* TagButtonCtrl4;

    UPROPERTY(meta = (BindWidget))
    class UTaggedUnitButton* TagButtonCtrl5;

    UPROPERTY(meta = (BindWidget))
    class UTaggedUnitButton* TagButtonCtrl6;
    
    UPROPERTY(meta = (BindWidget))
    class UTaggedUnitButton* TagButtonAlt1;

    UPROPERTY(meta = (BindWidget))
    class UTaggedUnitButton* TagButtonAlt2;

    UPROPERTY(meta = (BindWidget))
    class UTaggedUnitButton* TagButtonAlt3;

    UPROPERTY(meta = (BindWidget))
    class UTaggedUnitButton* TagButtonAlt4;

    UPROPERTY(meta = (BindWidget))
    class UTaggedUnitButton* TagButtonAlt5;

    UPROPERTY(meta = (BindWidget))
    class UTaggedUnitButton* TagButtonAlt6;

    UPROPERTY(meta = (BindWidget))
    class UTaggedUnitButton* TagButtonCtrlQ;

    UPROPERTY(meta = (BindWidget))
    class UTaggedUnitButton* TagButtonCtrlW;

    UPROPERTY(meta = (BindWidget))
    class UTaggedUnitButton* TagButtonCtrlE;

    UPROPERTY(meta = (BindWidget))
    class UTaggedUnitButton* TagButtonCtrlR;
};