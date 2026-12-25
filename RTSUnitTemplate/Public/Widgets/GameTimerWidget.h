// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "Components/TextBlock.h"
#include "GameTimerWidget.generated.h"

UCLASS()
class RTSUNITTEMPLATE_API UGameTimerWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	UPROPERTY(meta = (BindWidget))
	UTextBlock* GameTime;

	/**
	 * Kill counter of endless survival.
	 *
	 * BindWidgetOptional, NOT BindWidget: every existing HUD Blueprint inherits from this
	 * class and does not have the text block. A required bind would break all of them at the next
	 * compile - for a display that only one map needs.
	 */
	UPROPERTY(meta = (BindWidgetOptional))
	UTextBlock* KillCount;

	/** Prefix of the display. Leave empty if the Blueprint sets a label itself. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	FText KillCountPrefix = FText::FromString(TEXT("Kills: "));

protected:
	virtual void NativeTick(const FGeometry& MyGeometry, float InDeltaTime) override;

private:
	/** Last displayed value - saves setting the text every frame. */
	int32 LastShown = -1;
};
