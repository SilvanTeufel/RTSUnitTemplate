// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Widgets/MenuButtonLayout.h"
#include "Blueprint/WidgetTree.h"
#include "Components/Button.h"
#include "Components/ButtonSlot.h"
#include "Components/PanelWidget.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBoxSlot.h"
#include "Components/ScaleBox.h"
#include "Components/ScaleBoxSlot.h"

namespace RTSMenuButtonLayout
{
	static UTextBlock* FindLabel(UWidget* Widget)
	{
		if (UTextBlock* Text = Cast<UTextBlock>(Widget))
		{
			return Text;
		}
		if (UPanelWidget* Panel = Cast<UPanelWidget>(Widget))
		{
			for (int32 i = 0; i < Panel->GetChildrenCount(); ++i)
			{
				if (UTextBlock* Found = FindLabel(Panel->GetChildAt(i)))
				{
					return Found;
				}
			}
		}
		return nullptr;
	}

	void SetLabel(UButton* Button, const FText& Label)
	{
		if (UTextBlock* Text = Button ? FindLabel(Button) : nullptr)
		{
			Text->SetText(Label);
		}
	}

	// The label of a button shrinks instead of running out of it (tester 09.12.2026: "Retry on another Planet" in
	// German was wider than the end screen's buttons). A scale box between button and label, down only.
	static void FitLabel(UButton* Button)
	{
		UTextBlock* Text = Button ? Cast<UTextBlock>(Button->GetContent()) : nullptr;
		UWidgetTree* Tree = Button ? Button->GetTypedOuter<UWidgetTree>() : nullptr;
		if (!Text || !Tree)
		{
			return;	// already fitted (scale box) or another layout
		}
		const UButtonSlot* OldSlot = Cast<UButtonSlot>(Text->Slot);
		const FMargin Padding = OldSlot ? OldSlot->GetPadding() : FMargin(4.f, 2.f);
		UScaleBox* Fit = Tree->ConstructWidget<UScaleBox>();
		Fit->SetStretch(EStretch::ScaleToFit);
		Fit->SetStretchDirection(EStretchDirection::DownOnly);
		Text->RemoveFromParent();
		Fit->AddChild(Text);
		if (UButtonSlot* NewSlot = Cast<UButtonSlot>(Button->AddChild(Fit)))
		{
			NewSlot->SetPadding(Padding);
			NewSlot->SetHorizontalAlignment(HAlign_Fill);
			NewSlot->SetVerticalAlignment(VAlign_Center);
		}
	}

	UButton* CloneButton(UWidgetTree* WidgetTree, UButton* Template, FName Name, const FText& Label)
	{
		if (!WidgetTree || !Template)
		{
			return nullptr;
		}
		UButton* Button = WidgetTree->ConstructWidget<UButton>(UButton::StaticClass(), Name);
		Button->SetStyle(Template->GetStyle());
		Button->SetColorAndOpacity(Template->GetColorAndOpacity());
		Button->SetBackgroundColor(Template->GetBackgroundColor());

		UTextBlock* TemplateLabel = FindLabel(Template);
		UTextBlock* NewLabel = TemplateLabel ? DuplicateObject<UTextBlock>(TemplateLabel, WidgetTree) : WidgetTree->ConstructWidget<UTextBlock>();
		NewLabel->Slot = nullptr;
		NewLabel->SetText(Label);
		UButtonSlot* LabelSlot = Cast<UButtonSlot>(Button->AddChild(NewLabel));
		const UButtonSlot* TemplateSlot = TemplateLabel ? Cast<UButtonSlot>(TemplateLabel->Slot) : nullptr;
		if (LabelSlot && TemplateSlot)
		{
			LabelSlot->SetPadding(TemplateSlot->GetPadding());
			LabelSlot->SetHorizontalAlignment(TemplateSlot->GetHorizontalAlignment());
			LabelSlot->SetVerticalAlignment(TemplateSlot->GetVerticalAlignment());
		}
		return Button;
	}

	void Arrange(UPanelWidget* List, const TArray<UButton*>& Order)
	{
		if (!List)
		{
			return;
		}

		FMargin Padding(0.f, 4.f);
		bool bHavePadding = false;
		for (UButton* Button : Order)
		{
			if (const UVerticalBoxSlot* VSlot = Button ? Cast<UVerticalBoxSlot>(Button->Slot) : nullptr)
			{
				Padding = VSlot->GetPadding();
				bHavePadding = true;
				break;
			}
		}

		// Everything else that is a button in the list goes away (kept alive, just collapsed).
		for (int32 i = 0; i < List->GetChildrenCount(); ++i)
		{
			UWidget* Child = List->GetChildAt(i);
			if (Cast<UButton>(Child) && !Order.Contains(Cast<UButton>(Child)))
			{
				Child->SetVisibility(ESlateVisibility::Collapsed);
			}
		}

		// The list starts where the first of its buttons already sits - content above (e.g. a leaderboard) stays above.
		int32 Index = List->GetChildrenCount();
		for (UButton* Button : Order)
		{
			if (Button && Button->GetParent() == List)
			{
				Index = FMath::Min(Index, List->GetChildIndex(Button));
			}
		}
		if (Index == List->GetChildrenCount())
		{
			Index = 0;
		}
		for (UButton* Button : Order)
		{
			if (!Button)
			{
				continue;
			}
			if (Button->GetParent() != List || List->GetChildIndex(Button) != Index)
			{
				Button->RemoveFromParent();
				List->InsertChildAt(Index, Button);
			}
			if (UVerticalBoxSlot* VSlot = Cast<UVerticalBoxSlot>(Button->Slot))
			{
				if (bHavePadding)
				{
					VSlot->SetPadding(Padding);
				}
				VSlot->SetHorizontalAlignment(HAlign_Fill);
				VSlot->SetSize(FSlateChildSize(ESlateSizeRule::Automatic));
			}
			FitLabel(Button);
			if (Button->GetVisibility() == ESlateVisibility::Collapsed || Button->GetVisibility() == ESlateVisibility::Hidden)
			{
				Button->SetVisibility(ESlateVisibility::Visible);
			}
			++Index;
		}
	}
}
