// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Widgets/TaggedUnitSelector.h"
#include "GameStates/UpgradeGameState.h"

#include "Controller/PlayerController/CustomControllerBase.h"
#include "Widgets/TaggedUnitButton.h"
#include "Components/Button.h"
#include "Components/ContentWidget.h"
#include "Characters/Camera/ExtendedCameraBase.h"
#include "Widgets/AttributeTreeWidget.h"
#include "Widgets/AbilityChooser.h"
#include "Characters/Unit/LevelUnit.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "EngineUtils.h"
#include "Controller/Input/RTSKeyBindings.h"

void UTaggedUnitSelector::NativeConstruct()
{
    Super::NativeConstruct();

    // Welche Taste den Knopf ausloest, kommt aus der Tastaturbelegung - der Tooltip zeigt sie
    // (UTaggedUnitButton::GetKeyBindingTextOr), statt eines festen "Ctrl + 1".
    const TPair<UTaggedUnitButton*, ERTSKeyAction> KeyButtons[] = {
        { TagButtonCtrl1, ERTSKeyAction::SelectGroup1 }, { TagButtonCtrl2, ERTSKeyAction::SelectGroup2 },
        { TagButtonCtrl3, ERTSKeyAction::SelectGroup3 }, { TagButtonCtrl4, ERTSKeyAction::SelectGroup4 },
        { TagButtonCtrl5, ERTSKeyAction::SelectGroup5 }, { TagButtonCtrl6, ERTSKeyAction::SelectGroup6 },
        { TagButtonAlt1, ERTSKeyAction::SelectAltGroup1 }, { TagButtonAlt2, ERTSKeyAction::SelectAltGroup2 },
        { TagButtonAlt3, ERTSKeyAction::SelectAltGroup3 }, { TagButtonAlt4, ERTSKeyAction::SelectAltGroup4 },
        { TagButtonAlt5, ERTSKeyAction::SelectAltGroup5 }, { TagButtonAlt6, ERTSKeyAction::SelectAltGroup6 },
        { TagButtonCtrlQ, ERTSKeyAction::SelectGroupQ }, { TagButtonCtrlW, ERTSKeyAction::SelectGroupW },
        { TagButtonCtrlE, ERTSKeyAction::SelectGroupE }, { TagButtonCtrlR, ERTSKeyAction::SelectGroupR },
    };
    for (const TPair<UTaggedUnitButton*, ERTSKeyAction>& Entry : KeyButtons)
    {
        if (Entry.Key && Entry.Key->KeyAction == ERTSKeyAction::None)
        {
            Entry.Key->KeyAction = Entry.Value;
        }
    }

    // Die beiden Knoepfe sind optional - ein Blueprint ohne sie ist kein Fehler.
    if (AttributeTreeToggleButton)
    {
        AttributeTreeToggleButton->OnClicked.AddUniqueDynamic(this, &UTaggedUnitSelector::HandleAttributeTreeToggleClicked);
    }
    if (AbilityChooserToggleButton)
    {
        AbilityChooserToggleButton->OnClicked.AddUniqueDynamic(this, &UTaggedUnitSelector::HandleAbilityChooserToggleClicked);
    }
    if (WinConditionButton)
    {
        WinConditionButton->OnClicked.AddUniqueDynamic(this, &UTaggedUnitSelector::HandleWinConditionClicked);
    }

    if (SelectAllCombatButton)
    {
        SelectAllCombatButton->OnClicked.AddUniqueDynamic(this, &UTaggedUnitSelector::HandleSelectAllCombatClicked);
        // The key comes from the layout like for the group buttons, so the tooltip names it.
        FText Body = SelectAllCombatTooltipText;
        if (const URTSKeyBindingSubsystem* Keys = URTSKeyBindingSubsystem::Get(this))
        {
            const FText KeyText = Keys->GetChordText(ERTSKeyAction::SelectAllCombat);
            if (!KeyText.IsEmpty())
            {
                Body = FText::Format(NSLOCTEXT("TaggedUnitSelector", "SelectAllCombatWithKey", "{0}\nKey: {1}"), SelectAllCombatTooltipText, KeyText);
            }
        }
        ApplyToggleTooltip(SelectAllCombatButton, SelectAllCombatTooltipTitle, Body);
    }

    ApplyToggleTooltip(AttributeTreeToggleButton, AttributeTreeTooltipTitle, AttributeTreeTooltipText);
    ApplyToggleTooltip(AbilityChooserToggleButton, AbilityChooserTooltipTitle, AbilityChooserTooltipText);
}

void UTaggedUnitSelector::ApplyToggleTooltip(UButton* Button, const FText& Title, const FText& Body)
{
    // Vorhandenes nie ueberschreiben - SetToolTipText ersetzt ein Tooltip-Widget (siehe UnitWidgetSelector).
    if (!Button || Button->GetToolTip() || Button->ToolTipWidgetDelegate.IsBound() || !Button->GetToolTipText().IsEmpty())
    {
        return;
    }
    UUserWidget* Tip = ToggleButtonTooltipClass ? CreateWidget<UUserWidget>(this, ToggleButtonTooltipClass) : nullptr;
    if (!Tip)
    {
        Button->SetToolTipText(FText::Format(NSLOCTEXT("TaggedUnitSelector", "PlainTip", "{0}\n{1}"), Title, Body));
        return;
    }
    // Felder per Namen fuellen, wie UControlWidget::ApplyTooltip.
    auto SetText = [Tip](const TCHAR* Name, const FText& Value)
    {
        if (FTextProperty* Property = FindFProperty<FTextProperty>(Tip->GetClass(), Name))
        {
            Property->SetPropertyValue_InContainer(Tip, Value);
        }
    };
    SetText(TEXT("Name"), Title);
    SetText(TEXT("TypeName"), ToggleTooltipTypeName);
    SetText(TEXT("Description"), Body);
    Button->SetToolTip(Tip);
}

void UTaggedUnitSelector::ShowWinCondition()
{
    if (AExtendedCameraBase* Camera = GetOwningCamera())
    {
        Camera->ShowWinConditionWidget(WinConditionDisplaySeconds);
    }
}

void UTaggedUnitSelector::HandleWinConditionClicked()
{
    ShowWinCondition();
}

bool UTaggedUnitSelector::HasSpendableAttributePoints() const
{
    const UWorld* World = GetWorld();
    if (!World)
    {
        return false;
    }

    // Nur das eigene Team. SelectableTeamId ist dieselbe Quelle, aus der auch der
    // Attributbaum seine Anzeigeeinheit waehlt - sonst pulst der Knopf wegen fremder Punkte.
    int32 MyTeam = -1;
    if (const ACameraControllerBase* Camera = Cast<ACameraControllerBase>(GetOwningPlayer()))
    {
        MyTeam = Camera->SelectableTeamId;
    }

    // Hat das Team ueberhaupt etwas zu vergeben? Ohne das pulst der Knopf, obwohl nichts
    // bezahlt werden kann.
    const AUpgradeGameState* GameStateRef = World->GetGameState<AUpgradeGameState>();
    if (!GameStateRef || GameStateRef->GetTeamAttributeTreePoints(MyTeam) <= 0)
    {
        return false;
    }

    for (TActorIterator<ALevelUnit> It(World); It; ++It)
    {
        const ALevelUnit* Unit = *It;
        if (!IsValid(Unit) || !Unit->AttributeTreeDataTable)
        {
            continue;
        }
        if (MyTeam >= 0 && Unit->TeamId != MyTeam)
        {
            continue;
        }
        // Zwei Bedingungen, seit der Vorrat dem Team gehoert: das TEAM muss einen Punkt haben
        // (oben geprueft), und es muss eine Einheit geben, zu der ein noch nicht voller Knoten
        // passt. Ohne die zweite pulste der Knopf dauerhaft, sobald irgendwo Punkte lagen.
        if (Unit->HasInvestableAttributeTreeNode())
        {
            return true;
        }
    }
    return false;
}

void UTaggedUnitSelector::NativeTick(const FGeometry& MyGeometry, float InDeltaTime)
{
    Super::NativeTick(MyGeometry, InDeltaTime);

    // A switched-off AbilityChooser (UAbilityChooser::bChooserEnabled) has no button.
    if (AbilityChooserToggleButton && AbilityChooserToggleButton->GetVisibility() != ESlateVisibility::Collapsed)
    {
        const AExtendedCameraBase* Camera = GetOwningCamera();
        if (Camera && Camera->AbilityChooserWidget && !Camera->AbilityChooserWidget->bChooserEnabled)
        {
            CollapseWithWrappers(AbilityChooserToggleButton);
        }
    }

    if (!AttributeTreeToggleButton)
    {
        return;
    }

    // Die Aktorsuche gedrosselt, der Puls selbst weich.
    CheckTime += InDeltaTime;
    if (CheckTime >= AttributePulseCheckInterval)
    {
        CheckTime = 0.f;
        bPointsSpendable = HasSpendableAttributePoints();
    }

    if (!bPointsSpendable)
    {
        // Nur zuruecksetzen, wenn noetig - sonst schreibt das jeden Frame ins Widget.
        if (!FMath::IsNearlyEqual(PulseTime, 0.f))
        {
            PulseTime = 0.f;
            AttributeTreeToggleButton->SetRenderScale(FVector2D(1.f, 1.f));
            AttributeTreeToggleButton->SetRenderOpacity(1.f);
        }
        return;
    }

    PulseTime += InDeltaTime;
    const float Period = FMath::Max(0.05f, AttributePulseInterval);
    const float Wave = 0.5f * (1.f + FMath::Sin(2.f * PI * PulseTime / Period));

    const float Scale = 1.f + Wave * AttributePulseScale;
    AttributeTreeToggleButton->SetRenderScale(FVector2D(Scale, Scale));
    AttributeTreeToggleButton->SetRenderOpacity(0.70f + 0.30f * Wave);
}

void UTaggedUnitSelector::CollapseWithWrappers(UWidget* Widget)
{
    // A button usually sits in a SizeBox (fixed 60x60) - collapsing only the button leaves that box as an
    // empty gap, which shifts every button below it. Single-child wrappers (SizeBox, Border, ScaleBox ...)
    // go away with it; the first real panel (VerticalBox etc.) stops the walk.
    UWidget* Current = Widget;
    while (Current)
    {
        Current->SetVisibility(ESlateVisibility::Collapsed);
        UPanelWidget* Parent = Current->GetParent();
        if (!Cast<UContentWidget>(Parent) || Parent->GetChildrenCount() != 1)
        {
            break;
        }
        Current = Parent;
    }
}

AExtendedCameraBase* UTaggedUnitSelector::GetOwningCamera() const
{
    const APlayerController* PC = GetOwningPlayer();
    return PC ? Cast<AExtendedCameraBase>(PC->GetPawn()) : nullptr;
}

void UTaggedUnitSelector::ToggleAttributeTree()
{
    AExtendedCameraBase* Camera = GetOwningCamera();
    if (!Camera || !Camera->AttributeTreeWidget)
    {
        return;
    }

    const bool bVisible = Camera->AttributeTreeWidget->GetVisibility() != ESlateVisibility::Collapsed
        && Camera->AttributeTreeWidget->GetVisibility() != ESlateVisibility::Hidden;

    Camera->AttributeTreeWidget->SetVisibility(bVisible ? ESlateVisibility::Collapsed : ESlateVisibility::Visible);
}

void UTaggedUnitSelector::ToggleAbilityChooser()
{
    AExtendedCameraBase* Camera = GetOwningCamera();
    if (!Camera || !Camera->AbilityChooserWidget || !Camera->AbilityChooserWidget->bChooserEnabled)
    {
        return;
    }

    const bool bVisible = Camera->AbilityChooserWidget->GetVisibility() != ESlateVisibility::Collapsed
        && Camera->AbilityChooserWidget->GetVisibility() != ESlateVisibility::Hidden;

    Camera->AbilityChooserWidget->SetVisibility(bVisible ? ESlateVisibility::Collapsed : ESlateVisibility::Visible);
}

void UTaggedUnitSelector::HandleAttributeTreeToggleClicked()
{
    ToggleAttributeTree();
}

void UTaggedUnitSelector::HandleAbilityChooserToggleClicked()
{
    ToggleAbilityChooser();
}

void UTaggedUnitSelector::InitWidget(ACustomControllerBase* InController)
{
    if (InController)
    {
        ControllerBase = InController;

        TMap<UTaggedUnitButton*, FGameplayTag> ButtonToTagMap = 
        {
            { TagButtonCtrl1, ControllerBase->KeyTagCtrl1 },
            { TagButtonCtrl2, ControllerBase->KeyTagCtrl2 },
            { TagButtonCtrl3, ControllerBase->KeyTagCtrl3 },
            { TagButtonCtrl4, ControllerBase->KeyTagCtrl4 },
            { TagButtonCtrl5, ControllerBase->KeyTagCtrl5 },
            { TagButtonCtrl6, ControllerBase->KeyTagCtrl6 },

            { TagButtonAlt1,  ControllerBase->KeyTagAlt1 },
            { TagButtonAlt2,  ControllerBase->KeyTagAlt2 },
            { TagButtonAlt3,  ControllerBase->KeyTagAlt3 },
            { TagButtonAlt4,  ControllerBase->KeyTagAlt4 },
            { TagButtonAlt5,  ControllerBase->KeyTagAlt5 },
            { TagButtonAlt6,  ControllerBase->KeyTagAlt6 },

            { TagButtonCtrlQ, ControllerBase->KeyTagCtrlQ },
            { TagButtonCtrlW, ControllerBase->KeyTagCtrlW },
            { TagButtonCtrlE, ControllerBase->KeyTagCtrlE },
            { TagButtonCtrlR, ControllerBase->KeyTagCtrlR }
        };

        // 2. Iterate over the map.
        for (const TPair<UTaggedUnitButton*, FGameplayTag>& Pair : ButtonToTagMap)
        {
            UTaggedUnitButton* Button = Pair.Key;
            const FGameplayTag& Tag = Pair.Value;

            if (Button)
            {
                // 3. Assign the tag to the button.
                Button->UnitTagToSelect = Tag;
            
                // 4. Bind the delegate as before.
                Button->OnClicked.AddDynamic(this, &UTaggedUnitSelector::HandleTaggedUnitButtonClicked);
            }
        }
        UE_LOG(LogTemp, Log, TEXT("UTaggedUnitSelector Initialized Successfully!"));
    }
    else
    {
        UE_LOG(LogTemp, Error, TEXT("UTaggedUnitSelector was given an invalid controller!"));
    }
}

void UTaggedUnitSelector::HandleSelectAllCombatClicked()
{
    if (AExtendedControllerBase* Controller = Cast<AExtendedControllerBase>(GetOwningPlayer()))
    {
        Controller->SelectAllCombatUnits(Controller->SelectableTeamId);
    }
}

// This ONE function now handles clicks from all 16 buttons!
void UTaggedUnitSelector::HandleTaggedUnitButtonClicked(FGameplayTag UnitTag)
{
    UE_LOG(LogTemp, Log, TEXT("Tagged button clicked for tag: %s"), *UnitTag.ToString());

    if (ControllerBase && UnitTag.IsValid())
    {
        ControllerBase->SelectUnitsWithTag(UnitTag, ControllerBase->SelectableTeamId);
    }
}