// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.


#include "Widgets/SelectorButton.h"
#include "Controller/PlayerController/ControllerBase.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "Framework/Application/SlateApplication.h"
#include "Widgets/UnitWidgetSelector.h"
#include "GameFramework/PlayerController.h"

USelectorButton::USelectorButton()
{

}

void USelectorButton::OnClick()
{
	SetUnitSelectorId(Id);
}


void USelectorButton::SetUnitSelectorId(int newID)
{

	AControllerBase* ControllerBase = Cast<AControllerBase>(GetWorld()->GetFirstPlayerController());

	if(!ControllerBase) return;


	if(!SelectUnit)
	{
		if (!ToggleWidget)
		{
			ControllerBase->SetWidgets(newID);
			ToggleWidget = true;
		}
		else
		{
			ControllerBase->SetWidgets(-1);
			ToggleWidget = false;
		}
	}

	UUnitWidgetSelector* SelectorR = Cast<UUnitWidgetSelector>(Selector);
	
	if(SelectorR && ControllerBase->SelectedUnits.Num() && ControllerBase->SelectedUnits[newID])
	{
		SelectorR->SetButtonColours(newID);
		FString CharacterName = ControllerBase->SelectedUnits[newID]->Name + " / " + FString::FromInt(newID);

		if (SelectorR->Name)
		{
			SelectorR->Name->SetText(FText::FromString(CharacterName));
		}
	}
	
	if(SelectUnit)
	{
		// Ctrl + click on a unit button: all units of that type, like Ctrl + click / double click in the viewport
		// (same blueprint, on screen). Slate modifier state - the controller's own Ctrl flag is input-mode dependent.
		ACustomControllerBase* CustomController = Cast<ACustomControllerBase>(ControllerBase);
		const bool bCtrl = FSlateApplication::IsInitialized() && FSlateApplication::Get().GetModifierKeys().IsControlDown();
		if (bCtrl && CustomController && ControllerBase->SelectedUnits.IsValidIndex(newID) && ControllerBase->SelectedUnits[newID])
		{
			CustomController->SelectVisibleUnitsWithTag(FGameplayTag(), ControllerBase->SelectedUnits[newID]);
			return;
		}
		ControllerBase->SelectUnit(newID);
	}
	
}

