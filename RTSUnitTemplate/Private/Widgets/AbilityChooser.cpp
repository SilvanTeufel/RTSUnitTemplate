// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Widgets/AbilityChooser.h"
#include "Core/RTSLog.h"
#include "System/AbilityTemplateSubsystem.h"
#include "Components/Image.h"
#include "Components/Button.h"
#include "GAS/GameplayAbilityBase.h"
#include "Controller/PlayerController/ControllerBase.h"
#include "Controller/PlayerController/ExtendedControllerBase.h"
#include "Widgets/AbilityButton.h"
#include "Components/TextBlock.h"
#include "Components/Widget.h"

void UAbilityChooser::NativeConstruct()
{
    Super::NativeConstruct();
    UsedAbilityPointsTextArray.Empty();
    InitializeButtonArray(ButtonPreFixes[0], OffensiveAbilityButtons);
    InitializeButtonArray(ButtonPreFixes[1], DefensiveAbilityButtons);
    InitializeButtonArray(ButtonPreFixes[2], AttackAbilityButtons);
    InitializeButtonArray(ButtonPreFixes[3], ThrowAbilityButtons);
    InitializeAbilityIconArray("Ability", SelectAbilityIcons, SelectAbilityButtons);
    SetVisibility(ESlateVisibility::Hidden);
    if (!bChooserEnabled)
    {
        // Switched off: out of the HUD for good (the camera's pointer to it stays harmless).
        // Removed a tick later - not while the HUD is still building its children.
        SetVisibility(ESlateVisibility::Collapsed);
        if (UWorld* World = GetWorld())
        {
            World->GetTimerManager().SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(this, [this]() { RemoveFromParent(); }));
        }
    }
}

void UAbilityChooser::InitWidget(ACustomControllerBase* InController)
{
    if (InController)
    {
        ControllerBase = InController;
        StartUpdateTimer();
    }
    else
    {
        UE_LOG(LogRTSUI, Error, TEXT("UTaggedUnitSelector was given an invalid controller!"));
    }
}


void UAbilityChooser::SetOwnerActor(AAbilityUnit* NewOwner)
{
    OwnerAbilityUnit = NewOwner;
}

void UAbilityChooser::StartUpdateTimer()
{
    if (!bChooserEnabled)
    {
        return;
    }
    // Set a repeating timer to call NativeTick at a regular interval based on UpdateInterval
    GetWorld()->GetTimerManager().SetTimer(UpdateTimerHandle, this, &UAbilityChooser::UpdateAbilityDisplay, UpdateInterval, true);
}

void UAbilityChooser::StopTimer()
{
    // Check if the timer is currently active before attempting to clear it
    if (GetWorld()->GetTimerManager().IsTimerActive(UpdateTimerHandle))
    {
        GetWorld()->GetTimerManager().ClearTimer(UpdateTimerHandle);
    }
}


void UAbilityChooser::UpdateAbilityDisplay()
{
    // Update the tier buttons every tick: whether a class still has points changes
    // constantly during the match.
    RefreshTierButtons();
    RefreshSlotButtons();

    if (OwnerAbilityUnit)
    {
        SetAbilityIcons();
        SetVisibleAbilityButtonCount();
        
        if (OffensiveAbilityText)
        {
            OffensiveAbilityText->SetText(FText::FromString(GetEnumValueAsString("EGASAbilityInputID", static_cast<int32>(OwnerAbilityUnit->OffensiveAbilityID))));
        }
        if (DefensiveAbilityText)
        {
            DefensiveAbilityText->SetText(FText::FromString(GetEnumValueAsString("EGASAbilityInputID", static_cast<int32>(OwnerAbilityUnit->DefensiveAbilityID))));
        }
        if (AttackAbilityText)
        {
            AttackAbilityText->SetText(FText::FromString(GetEnumValueAsString("EGASAbilityInputID", static_cast<int32>(OwnerAbilityUnit->AttackAbilityID))));
        }
        if (ThrowAbilityText)
        {
            ThrowAbilityText->SetText(FText::FromString(GetEnumValueAsString("EGASAbilityInputID", static_cast<int32>(OwnerAbilityUnit->ThrowAbilityID))));
        }
        
        if (AvailableAbilityPointsText)
        {
            AvailableAbilityPointsText->SetText(FText::AsNumber(OwnerAbilityUnit->LevelData.AbilityPoints));
        }

        if (UsedAbilityPointsText)
        {
            UsedAbilityPointsText->SetText(FText::AsNumber(OwnerAbilityUnit->LevelData.UsedAbilityPoints));
        }

        // Update UsedAbilityPointsTextArray
        for (int32 Index = 0; Index < UsedAbilityPointsTextArray.Num(); Index++)
        {
            if (UsedAbilityPointsTextArray[Index])
            {
                int32 UsedPoints = OwnerAbilityUnit->LevelData.UsedAbilityPointsArray.IsValidIndex(Index) ? OwnerAbilityUnit->LevelData.UsedAbilityPointsArray[Index] : 0;
                UsedAbilityPointsTextArray[Index]->SetText(FText::AsNumber(UsedPoints));
            }
        }
    }
}

FString UAbilityChooser::GetEnumValueAsString(const FString& EnumName, int32 EnumValue)
{
    UEnum* Enum = FindObject<UEnum>(nullptr, *EnumName, EFindObjectFlags::ExactClass);
    if (!Enum)
    {
        return FString("Invalid");
    }
    return Enum->GetNameByValue(EnumValue).ToString();
}

void UAbilityChooser::InitializeButtonArray(const FString& ButtonPrefix, TArray<UButton*>& ButtonArray)
{
    ButtonArray.Empty();
    for (int32 Index = 0; Index < ButtonInitCount; ++Index) // Assuming you have 4 buttons per category
    {
        FString ButtonName = FString::Printf(TEXT("%s_%d"), *ButtonPrefix, Index);
        UButton* Button = Cast<UButton>(GetWidgetFromName(FName(*ButtonName)));

        if (Button)
        {
            ButtonArray.Add(Button);
        }
    }
    
    FString TextBlockName = FString::Printf(TEXT("UsedAbilityPointArray_%s"), *ButtonPrefix); // Modify this based on your actual naming convention
    UTextBlock* TextBlock = Cast<UTextBlock>(GetWidgetFromName(FName(*TextBlockName)));
    if (TextBlock)
    {
        UsedAbilityPointsTextArray.Add(TextBlock);
    }
}


void UAbilityChooser::ClearAbilityArray()
{
    if (!OwnerAbilityUnit || !ControllerBase)
    {
        return;
    }

    // Pick which array to clear in-place using a reference
    TArray<TSubclassOf<UGameplayAbilityBase>>& Abilities =
        (ControllerBase->AbilityArrayIndex == 1) ? OwnerAbilityUnit->SecondAbilities :
        (ControllerBase->AbilityArrayIndex == 2) ? OwnerAbilityUnit->ThirdAbilities  :
        (ControllerBase->AbilityArrayIndex == 3) ? OwnerAbilityUnit->FourthAbilities :
                            OwnerAbilityUnit->DefaultAbilities;

    // Clear the selected array
    Abilities.Empty();
    
    // If you need to do anything else after clearing, do it here...
   // UE_LOG(LogRTSUI, Log, TEXT("Cleared Ability array #%d"), ControllerBase->AbilityArrayIndex);
}




void UAbilityChooser::SetAbilityIcons()
{
    // If there are no units at all, bail early
    if (!OwnerAbilityUnit) return;

    
    // Figure out how many icons we can actually set
    const int32 Count = OwnerAbilityUnit->SelectableAbilities.Num();
    
    // Iterate and set each icon
    for (int32 i = 0; i < Count; i++)
    {
        UTexture2D* AbilityIcon = OwnerAbilityUnit->SelectableAbilities[i]->GetDefaultObject<UGameplayAbilityBase>()->AbilityIcon;
        // Safety checks: ensure the array slot in UnitIcons is valid,
        // and that the Unit has a valid Texture2D in UnitIcon
        if (SelectAbilityIcons[i])
        {
            // Set the brush of the UImage to the texture from your AUnitBase
            SelectAbilityIcons[i]->SetBrushFromTexture(AbilityIcon, true);
        }
        else
        {
           // UE_LOG(LogRTSUI, Warning, TEXT("Could not set icon for unit index %d"), i);
        }
    }
}

void UAbilityChooser::SetVisibleAbilityButtonCount()
{

    if (!OwnerAbilityUnit) return;

    // Figure out how many icons we can actually set
    const int32 Count = OwnerAbilityUnit->SelectableAbilities.Num();

    const int32 MaxIndex = FMath::Min(SelectAbilityButtons.Num(), 
                                     SelectAbilityIcons.Num());

    //UE_LOG(LogRTSUI, Warning, TEXT("SelectAbilityButtons.Num() %d"), SelectAbilityButtons.Num());
    //UE_LOG(LogRTSUI, Warning, TEXT("SelectAbilityIcons.Num() %d"), SelectAbilityIcons.Num());
    //UE_LOG(LogRTSUI, Warning, TEXT("SelectableAbilityCount %d"), SelectableAbilityCount);
    for (int32 i = 0; i < MaxIndex; i++)
    {
        if (SelectAbilityButtons.IsValidIndex(i) && 
            SelectAbilityIcons.IsValidIndex(i))
        {
            if (i >= Count)
            {
                //UE_LOG(LogRTSUI, Warning, TEXT("Hide %d"), i);
                SelectAbilityButtons[i]->SetVisibility(ESlateVisibility::Hidden);
                SelectAbilityIcons[i]->SetVisibility(ESlateVisibility::Hidden);
            }
            else
            {
                //UE_LOG(LogRTSUI, Warning, TEXT("Visible %d"), i);
                SelectAbilityButtons[i]->SetVisibility(ESlateVisibility::Visible);
                SelectAbilityIcons[i]->SetVisibility(ESlateVisibility::Visible);
            }
        }
    }
}

void UAbilityChooser::InitializeAbilityIconArray(const FString& Prefix, TArray<UImage*>& IconArray, TArray<UAbilityButton*>& ButtonArray)
{

    ButtonArray.Empty();
    for (int32 Index = 0; Index < SelectableAbilityCount; ++Index) // Assuming you have 4 buttons per category
    {
        FString ButtonName = FString::Printf(TEXT("%s_%d"), *Prefix, Index);
        UAbilityButton* Button = Cast<UAbilityButton>(GetWidgetFromName(FName(*ButtonName)));
   
        if (Button)
        {
            Button->OnClicked.AddUniqueDynamic(Button, &UAbilityButton::OnClick);
            Button->Id = Index;
            ButtonArray.Add(Button);
        }
    }
    
    // Clear the array to start fresh
    IconArray.Empty();

    
    // Loop through however many icons you plan to fetch per category
    for (int32 Index = 0; Index < SelectableAbilityCount; ++Index)
    {
        // Construct the widget name based on a prefix + index
        FString IconName = FString::Printf(TEXT("%sIcon_%d"), *Prefix, Index);
        
        // Get the widget by name and cast it to UImage
        UImage* FoundIcon = Cast<UImage>(GetWidgetFromName(FName(*IconName)));
        if (FoundIcon)
        {
            IconArray.Add(FoundIcon);
        }
    }
}

void UAbilityChooser::SetSelectedTier(int32 Tier)
{
	SelectedTier = FMath::Clamp(Tier, 1, 4);
	// Tell the controller which class is meant - the slot buttons run via
	// AWidgetController::SpendAbilityPointsByTag and would not know otherwise.
	if (ControllerBase)
	{
		ControllerBase->ChooserTierTag = GetSelectedTierTag();
	}
	UpdateAbilityDisplay();
	RefreshTierButtons();
	RefreshSlotButtons();
}

void UAbilityChooser::TurnSelectionBoxOn(UButton* ButtonWidget, bool bChosen)
{
	if (!ButtonWidget)
	{
		return;
	}

	FButtonStyle Style = ButtonWidget->GetStyle();

	// RoundedBox, because ONLY this draw type knows an outline. An image or box brush
	// silently ignores OutlineSettings - one of the traps that produce "looks the same as before"
	// without any error anywhere.
	auto Set = [this, bChosen](FSlateBrush& Brush, float Brightness)
	{
		Brush.DrawAs = ESlateBrushDrawType::RoundedBox;
		Brush.TintColor = FSlateColor(SlotFillColor * Brightness);

		Brush.OutlineSettings.RoundingType = ESlateBrushRoundingType::FixedRadius;
		Brush.OutlineSettings.CornerRadii = FVector4(SlotCornerRadius, SlotCornerRadius,
			SlotCornerRadius, SlotCornerRadius);
		Brush.OutlineSettings.Width = bChosen ? SelectionOutlineWidth : 1.f;

		FLinearColor Frame = bChosen ? AccentColor : FLinearColor(0.18f, 0.20f, 0.24f, 1.f);
		Frame.A = 1.f;
		Brush.OutlineSettings.Color = FSlateColor(Frame);
	};

	// The fill stays dark in both states; the difference is made by the outline. On
	// hover and press the fill gets a bit lighter so the button still has a feel.
	Set(Style.Normal,  1.0f);
	Set(Style.Hovered, 1.6f);
	Set(Style.Pressed, 2.2f);

	// Without its own disabled brush, a disabled button in this project becomes INVISIBLE instead of
	// grey - the same trap as with the ability buttons in the HUD.
	Style.Disabled = Style.Normal;
	Style.Disabled.TintColor = FSlateColor(FLinearColor(0.10f, 0.11f, 0.13f, 0.60f));

	ButtonWidget->SetStyle(Style);
}

void UAbilityChooser::RefreshTierButtons()
{
	// Via GetWidgetFromName instead of BindWidget: the bar only exists in the two
	// faction widgets. So the code simply does nothing in all other choosers
	// instead of reporting a missing required field at compile time.
	for (int32 Tier = 1; Tier <= 4; ++Tier)
	{
		if (UWidget* ButtonWidget = GetWidgetFromName(*FString::Printf(TEXT("TierButton_%d"), Tier)))
		{
			// Always usable (02.09.2026): the chooser is a template, not a spending of
			// points. Previously IsTierSpendable(Tier) was here - then the class could not be selected for
			// exactly as long as none of its units had points.
			ButtonWidget->SetIsEnabled(true);

			// Here too the chosen class could not be recognized so far - the same outline as
			// for the slots, so both selections speak the same language.
			if (UButton* AsButton = Cast<UButton>(ButtonWidget))
			{
				TurnSelectionBoxOn(AsButton, Tier == SelectedTier);
			}

			if (UTextBlock* Label = Cast<UTextBlock>(
					GetWidgetFromName(*FString::Printf(TEXT("TierLabel_%d"), Tier))))
			{
				Label->SetColorAndOpacity(FSlateColor(Tier == SelectedTier
					? FLinearColor::White
					: FLinearColor(0.55f, 0.60f, 0.66f, 1.f)));
			}
		}
	}

	if (UTextBlock* Hint = Cast<UTextBlock>(GetWidgetFromName(TEXT("TierHintLabel"))))
	{
		Hint->SetText(TierHintText);
	}
}

FGameplayTag UAbilityChooser::GetSelectedTierTag() const
{
	// RequestGameplayTag without ErrorIfNotFound: the four tags are in DefaultGameplayTags.ini,
	// but a missing one would be no reason for an assertion.
	return FGameplayTag::RequestGameplayTag(
		FName(*FString::Printf(TEXT("Units.Tier.%d"), FMath::Clamp(SelectedTier, 1, 4))), false);
}

bool UAbilityChooser::IsTierSpendable(int32 Tier) const
{
	if (!ControllerBase)
	{
		return false;
	}
	const FGameplayTag Tag = FGameplayTag::RequestGameplayTag(
		FName(*FString::Printf(TEXT("Units.Tier.%d"), FMath::Clamp(Tier, 1, 4))), false);
	return ControllerBase->TierHasUnitsWithAbilityPoints(Tag);
}

void UAbilityChooser::SpendAbilityForSelectedTier(EGASAbilityInputID AbilityID, int32 AbilityIndex)
{
	if (!ControllerBase)
	{
		return;
	}
	const FGameplayTag Tag = GetSelectedTierTag();
	if (!Tag.IsValid())
	{
		return;
	}
	ControllerBase->Server_SpendAbilityPointsForTier(Tag, AbilityID, AbilityIndex);
}


void UAbilityChooser::RefreshSlotButtons()
{
	static const TCHAR* Groups[] = { TEXT("Offensive"), TEXT("Defensive"),
	                                  TEXT("Attack"), TEXT("Throw") };
	if (!OwnerAbilityUnit)
	{
		return;
	}

	for (int32 G = 0; G < 4; ++G)
	{
		// Order as in SpendAbilityPoints: 0 Offensive, 1 Defensive, 2 Attack, 3 Throw.
		const TArray<TSubclassOf<UGameplayAbilityBase>>* SupplySource = nullptr;
		EGASAbilityInputID Chosen = EGASAbilityInputID::None;
		switch (G)
		{
		case 0: SupplySource = &OwnerAbilityUnit->OffensiveAbilities; Chosen = OwnerAbilityUnit->OffensiveAbilityID; break;
		case 1: SupplySource = &OwnerAbilityUnit->DefensiveAbilities; Chosen = OwnerAbilityUnit->DefensiveAbilityID; break;
		case 2: SupplySource = &OwnerAbilityUnit->AttackAbilities;    Chosen = OwnerAbilityUnit->AttackAbilityID;    break;
		default: SupplySource = &OwnerAbilityUnit->ThrowAbilities;    Chosen = OwnerAbilityUnit->ThrowAbilityID;     break;
		}

		// The highlight belongs to the chosen TIER CLASS, not to the clicked unit:
		// otherwise all four tabs show the same, because the unit stays the same when
		// switching. If there is no template for the class yet, nothing is highlighted.
		if (ControllerBase && GetWorld())
		{
			if (const UAbilityTemplateSubsystem* Templates =
					GetWorld()->GetSubsystem<UAbilityTemplateSubsystem>())
			{
				const FTierAbilityTemplate* Template =
					Templates->Hole(ControllerBase->SelectableTeamId, GetSelectedTierTag());
				Chosen = Template ? Template->Hole(G) : EGASAbilityInputID::None;
			}
		}

		for (int32 i = 0; i < 4; ++i)
		{
			UImage* Icon = Cast<UImage>(GetWidgetFromName(
				*FString::Printf(TEXT("SlotIcon_%s_%d"), Groups[G], i)));
			UWidget* ButtonWidget = GetWidgetFromName(
				*FString::Printf(TEXT("%s_%d"), Groups[G], i));
			if (!Icon && !ButtonWidget)
			{
				continue; // Widget without the new slots - nothing to do.
			}

			const UGameplayAbilityBase* CDO = nullptr;
			if (SupplySource->IsValidIndex(i) && (*SupplySource)[i])
			{
				CDO = (*SupplySource)[i]->GetDefaultObject<UGameplayAbilityBase>();
			}

			// Only show buttons that have an ability behind them. Empty slots
			// were so far visible as placeholders and could be clicked pointlessly.
			if (ButtonWidget)
			{
				ButtonWidget->SetVisibility(CDO ? ESlateVisibility::Visible
				                         : ESlateVisibility::Collapsed);
			}
			if (Icon)
			{
				Icon->SetVisibility(CDO ? ESlateVisibility::Visible
				                        : ESlateVisibility::Collapsed);
			}
			if (!CDO)
			{
				continue; // nothing else to set
			}

			if (Icon)
			{
				if (CDO && CDO->AbilityIcon)
				{
					Icon->SetBrushFromTexture(CDO->AbilityIcon, false);
					Icon->SetColorAndOpacity(FLinearColor::White);
				}
				else
				{
					// Keep the placeholder, only tint it - so the grid stays calm
					// even when a slot is empty.
					Icon->SetColorAndOpacity(EmptySlotColor);
				}
			}

			// The digit disappears as soon as an icon is there; without an ability it stays
			// as orientation. In the template the text blocks are named One/Two/Three/Four
			// with the index appended from the second slot.
			{
				static const TCHAR* Basis[] = { TEXT("One"), TEXT("Two"),
				                                TEXT("Three"), TEXT("Four") };
				const FString DigitName = (i == 0)
					? FString(Basis[G])
					: FString::Printf(TEXT("%s_%d"), Basis[G], i);
				if (UWidget* Digit = GetWidgetFromName(*DigitName))
				{
					const bool bHasIcon = CDO && CDO->AbilityIcon;
					Digit->SetVisibility(bHasIcon ? ESlateVisibility::Collapsed
					                               : ESlateVisibility::HitTestInvisible);
				}
			}

			if (ButtonWidget)
			{
				if (CDO)
				{
					FText Tip = CDO->ToolTipText;
					if (Tip.IsEmpty())
					{
						const FString Together = CDO->AbilityName + CDO->Description.ToString();
						Tip = FText::FromString(Together);
					}
					ButtonWidget->SetToolTipText(Tip);
				}
				else
				{
					ButtonWidget->SetToolTipText(NSLOCTEXT("RTSUnitTemplate", "EmptySlot",
						"Empty slot - no ability assigned."));
				}

				// Visible selection.
				//
				// Previously there was only opacity 0.55 against 1.0 and a tint here - on the
				// full grid of sixteen buttons the difference was barely noticeable.
				// Now four means work at once, so the choice stays recognizable even in
				// peripheral vision: filled background in the faction colour, full
				// opacity, white instead of grey icon and a visibly larger button.
				const EGASAbilityInputID ThisSlot = static_cast<EGASAbilityInputID>(
					static_cast<int32>(EGASAbilityInputID::AbilityOne) + i);
				const bool bIsChosen = (Chosen != EGASAbilityInputID::None)
					&& (Chosen == ThisSlot);

				ButtonWidget->SetRenderOpacity(bIsChosen ? 1.0f : 0.40f);

				// Size: the chosen slot steps out of the grid. The pivot is in
				// the center, otherwise the button drifts out of its cell when scaling.
				FWidgetTransform Deformation;
				Deformation.Scale = bIsChosen ? FVector2D(1.15f, 1.15f) : FVector2D(1.f, 1.f);
				ButtonWidget->SetRenderTransform(Deformation);
				ButtonWidget->SetRenderTransformPivot(FVector2D(0.5f, 0.5f));

				if (UButton* AsButton = Cast<UButton>(ButtonWidget))
				{
					TurnSelectionBoxOn(AsButton, bIsChosen);

					// The content is NOT tinted via the button anymore.
					//
					// SetColorAndOpacity on the button multiplies through to ALL children, i.e.
					// also to the icon. That is exactly why the icons looked dull. Dimming
					// now happens solely via the opacity of the icon.
					AsButton->SetColorAndOpacity(FLinearColor::White);
				}

				// The icon is the main thing: fully opaque when selected, otherwise clearly dimmed.
				if (Icon)
				{
					Icon->SetRenderOpacity(bIsChosen ? 1.0f : 0.45f);
					Icon->SetColorAndOpacity(FLinearColor::White);
				}
			}
		}
	}
}
