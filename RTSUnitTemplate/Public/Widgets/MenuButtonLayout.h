// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"

class UButton;
class UPanelWidget;
class UWidgetTree;

/**
 * Puts the buttons of a menu into a fixed order in ONE list, all the same width, at runtime - so a menu's button
 * set can change without editing every widget Blueprint (ESC menu, end screen).
 */
namespace RTSMenuButtonLayout
{
	/** A copy of Template (style, colours, label font/slot) named Name with the label Label. */
	RTSUNITTEMPLATE_API UButton* CloneButton(UWidgetTree* WidgetTree, UButton* Template, FName Name, const FText& Label);

	/** Sets the text of the button's label (its first TextBlock child, also inside a wrapper). */
	RTSUNITTEMPLATE_API void SetLabel(UButton* Button, const FText& Label);

	/**
	 * Moves the buttons of Order (nulls skipped) into List in that order, copies the slot padding of the first
	 * button that already sat in a vertical box, and makes every slot fill horizontally (same width). Every other
	 * button directly inside List is collapsed.
	 */
	RTSUNITTEMPLATE_API void Arrange(UPanelWidget* List, const TArray<UButton*>& Order);
}
