// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Widgets/MapSwitchWidget.h"
#include "Components/TextBlock.h"
#include "Components/Button.h"
#include "Kismet/GameplayStatics.h"
#include "Engine/World.h"
#include "Engine/GameInstance.h"
#include "Actors/MapSwitchActor.h"
#include "Misc/Paths.h"
#include "Controller/PlayerController/CameraControllerBase.h" // Include Player Controller
#include "System/MapSwitchSubsystem.h"
#include "Widgets/MapSwitchEntryWidget.h"
#include "Components/PanelWidget.h"

bool UMapSwitchWidget::SupportsDestinationList() const
{
    return DestinationList != nullptr && EntryWidgetClass != nullptr;
}

void UMapSwitchWidget::InitializeWidgetWithDestinations(const TArray<FMapSwitchDestinationState>& States, AMapSwitchActor* InOwningActor)
{
    OwningActor = InOwningActor;

    if (!SupportsDestinationList())
    {
        // Without a list nothing would be visible at all. Fall back to the first open entry.
        for (const FMapSwitchDestinationState& State : States)
        {
            if (State.bUnlocked)
            {
                InitializeWidget(State.MapLongPackageName, InOwningActor, true, State.DisplayName);
                return;
            }
        }
        InitializeWidget(FString(), InOwningActor, false, FText::GetEmpty());
        return;
    }

    if (DialogText)
    {
        DialogText->SetText(DestinationListTitle.IsEmpty()
            ? NSLOCTEXT("MapSwitch", "WhereToGo", "Where do you want to go?")
            : DestinationListTitle);
    }

    // Yes/No belongs to the single-target dialog; in list mode each row's own button decides.
    if (YesButton) YesButton->SetVisibility(ESlateVisibility::Collapsed);
    if (OkButton)  OkButton->SetVisibility(ESlateVisibility::Collapsed);
    if (NoButton)  NoButton->SetVisibility(ESlateVisibility::Visible);

    DestinationList->ClearChildren();
    for (const FMapSwitchDestinationState& State : States)
    {
        if (UMapSwitchEntryWidget* Row = CreateWidget<UMapSwitchEntryWidget>(GetOwningPlayer(), EntryWidgetClass))
        {
            Row->SetEntry(State, InOwningActor);
            DestinationList->AddChild(Row);
        }
    }
}

void UMapSwitchWidget::InitializeWidget(const FString& MapName, AMapSwitchActor* InOwningActor, bool Enabled, const FText& DisplayName)
{
    TargetMapName = MapName;
    OwningActor = InOwningActor;

    if (Enabled)
    {
        if (DialogText)
        {
            // Use the actor's configured LevelDisplayName when set; otherwise fall back to the map file name.
            const FString MapDisplayName = DisplayName.IsEmpty() ? FPaths::GetBaseFilename(MapName) : DisplayName.ToString();
            if (InOwningActor && !InOwningActor->GetDialogQuestion().IsEmpty())
            {
                DialogText->SetText(InOwningActor->GetDialogQuestion());
            }
            else
            {
                DialogText->SetText(FText::Format(NSLOCTEXT("MapSwitch", "SwitchQuestion", "Do you want to switch to map '{0}'?"),
                    FText::FromString(MapDisplayName)));
            }
        }
        if (YesButton) YesButton->SetVisibility(ESlateVisibility::Visible);
        if (NoButton) NoButton->SetVisibility(ESlateVisibility::Visible);
        if (OkButton) OkButton->SetVisibility(ESlateVisibility::Collapsed);
    }
    else
    {
        if (DialogText)
        {
            DialogText->SetText(NSLOCTEXT("MapSwitch", "NotAllowed", "You are not allowed to travel there yet."));
        }
        if (YesButton) YesButton->SetVisibility(ESlateVisibility::Collapsed);
        if (NoButton) NoButton->SetVisibility(ESlateVisibility::Collapsed);
        if (OkButton) OkButton->SetVisibility(ESlateVisibility::Visible);
    }
}

void UMapSwitchWidget::NativeConstruct()
{
    Super::NativeConstruct();

    if (YesButton)
    {
        YesButton->OnClicked.AddDynamic(this, &UMapSwitchWidget::OnYesClicked);
    }

    if (NoButton)
    {
        NoButton->OnClicked.AddDynamic(this, &UMapSwitchWidget::OnNoClicked);
    }

    if (OkButton)
    {
        OkButton->OnClicked.AddDynamic(this, &UMapSwitchWidget::OnOkClicked);
    }
}

void UMapSwitchWidget::OnYesClicked()
{
    // Freischaltungen ueber den Aktor setzen, nicht hier von Hand.
    //
    // Hier stand bis zum 25.09.2026 nur MarkSwitchEnabledForMap fuer die ZIELkarte. UnlockOnMap
    // - die Freischaltung auf einer ANDEREN Karte - fehlte, und gespeichert wurde gar nichts.
    // Dieser Weg laeuft immer dann, wenn ein Aktor nur EIN Ziel hat (der Hoehleneingang auf
    // Level_3a zum Beispiel), also genau dort, wo die zweite Freischaltung gebraucht wird.
    if (OwningActor)
    {
        OwningActor->ApplyTravelUnlocks(TargetMapName, OwningActor->GetDestinationSwitchTagToEnable());
    }

    // Get the owning player controller
    ACameraControllerBase* PC = Cast<ACameraControllerBase>(GetOwningPlayer());
    if (PC)
    {
        if (OwningActor)
        {
            OwningActor->StartMapSwitch();
        }
        
        // Call the RPC on the player controller, which is owned by the client
        FName Tag = OwningActor ? OwningActor->GetDestinationSwitchTagToEnable() : NAME_None;
        PC->Server_TravelToMap(TargetMapName, Tag);
    }

    if (OwningActor)
    {
        OwningActor->CloseWidget();
    }
}

void UMapSwitchWidget::OnNoClicked()
{
    if (OwningActor)
    {
        OwningActor->CloseWidget();
    }
}

void UMapSwitchWidget::OnOkClicked()
{
    if (OwningActor)
    {
        OwningActor->CloseWidget();
    }
}
