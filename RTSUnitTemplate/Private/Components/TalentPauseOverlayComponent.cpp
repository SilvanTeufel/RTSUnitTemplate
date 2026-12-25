// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// Client-side overlays of ACameraControllerBase (toasts, talent pause countdown, pause music). Moved unchanged out of
// CameraControllerBase_Talents.cpp on 22.12.2026 - the tuning values are still read from the controller.

#include "Components/TalentPauseOverlayComponent.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "Characters/Camera/ExtendedCameraBase.h"
#include "Components/AudioComponent.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "HAL/PlatformTime.h"
#include "Styling/CoreStyle.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Text/STextBlock.h"
#include "Blueprint/UserWidget.h"

namespace
{
	// Removes a viewport overlay after real seconds. The world timer manager stands still while the
	// game is paused (talent pause, defeat) and dies with the controller - the toast then stayed forever.
	void RemoveViewportOverlayAfterRealSeconds(const TSharedPtr<SWidget>& Widget, float Seconds)
	{
		TWeakPtr<SWidget> WeakWidget = Widget;
		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([WeakWidget](float)
		{
			if (TSharedPtr<SWidget> Strong = WeakWidget.Pin())
			{
				if (GEngine && GEngine->GameViewport)
				{
					GEngine->GameViewport->RemoveViewportWidgetContent(Strong.ToSharedRef());
				}
			}
			return false;
		}), Seconds);
	}
}

UTalentPauseOverlayComponent::UTalentPauseOverlayComponent()
{
	PrimaryComponentTick.bCanEverTick = false;
	SetIsReplicatedByDefault(false);
}

ACameraControllerBase* UTalentPauseOverlayComponent::GetController() const
{
	return GetOuterACameraControllerBase();
}

void UTalentPauseOverlayComponent::ShowTalentPointToast(int32 Points, int32 UnitCount)
{
	const ACameraControllerBase* Controller = GetController();
	if (!Controller || !GEngine || !GEngine->GameViewport)
	{
		return;
	}

	// Remove a still standing notice first, otherwise the overlays stack.
	HideTalentPointToast();

	const FText Text = FText::Format(
		NSLOCTEXT("RTSUnitTemplate", "TalentPointToast", "+{0} Talent Points  ({1} units)"),
		FText::AsNumber(Points), FText::AsNumber(UnitCount));

	// Straight into the viewport instead of the HUD: this needs no UMG asset and the notice
	// works in every MainHUD, including those that do not know it yet.
	TalentPointToast =
		SNew(SBox)
		.HAlign(HAlign_Center)
		.VAlign(VAlign_Top)
		.Padding(FMargin(0.f, Controller->TalentPointToastTopPadding, 0.f, 0.f))
		[
			SNew(SBorder)
			.BorderBackgroundColor(FLinearColor(0.010f, 0.015f, 0.027f, 0.85f))
			.Padding(FMargin(16.f, 6.f))
			[
				SNew(STextBlock)
				.Text(Text)
				.Font(FCoreStyle::GetDefaultFontStyle("Bold", 16))
				.ColorAndOpacity(FSlateColor(FLinearColor(0.209f, 0.644f, 0.694f, 1.f)))
			]
		];

	GEngine->GameViewport->AddViewportWidgetContent(TalentPointToast.ToSharedRef(), 20);

	RemoveViewportOverlayAfterRealSeconds(TalentPointToast, FMath::Max(0.5f, Controller->TalentPointToastSeconds));
}

void UTalentPauseOverlayComponent::SetTalentPauseMusicKeepsPlaying(bool bKeepPlaying)
{
	if (!bKeepPlaying)
	{
		for (const TWeakObjectPtr<UAudioComponent>& Audio : TalentPauseMusicComponents)
		{
			if (Audio.IsValid())
			{
				Audio->SetUISound(false);
			}
		}
		TalentPauseMusicComponents.Reset();
		return;
	}
	const ACameraControllerBase* Controller = GetController();
	if (!Controller || TalentPauseMusicComponents.Num() > 0 || Controller->TalentPauseMusicActorClasses.Num() == 0 || !GetWorld())
	{
		return;
	}

	// A UI sound keeps running during game pause - exactly that, and only for the music.
	for (TActorIterator<AActor> It(GetWorld()); It; ++It)
	{
		bool bMusic = false;
		for (const UClass* Class = It->GetClass(); Class && !bMusic; Class = Class->GetSuperClass())
		{
			bMusic = Controller->TalentPauseMusicActorClasses.Contains(Class->GetFName());
		}
		if (!bMusic)
		{
			continue;
		}
		TArray<UAudioComponent*> AudioComponents;
		It->GetComponents(AudioComponents);
		for (UAudioComponent* Audio : AudioComponents)
		{
			if (Audio && !Audio->bIsUISound)
			{
				Audio->SetUISound(true);
				TalentPauseMusicComponents.Add(Audio);
			}
		}
	}
}

void UTalentPauseOverlayComponent::SetPauseMusicKeepsPlaying(bool bKeepPlaying)
{
	// Same rule as the talent pause: only switch while the game still runs (see BeginTalentPause).
	if (!bKeepPlaying || (GetWorld() && !GetWorld()->IsPaused()))
	{
		SetTalentPauseMusicKeepsPlaying(bKeepPlaying);
	}
}

void UTalentPauseOverlayComponent::BeginTalentPause(float Seconds, bool bOpenTree)
{
	ACameraControllerBase* Controller = GetController();
	if (!Controller)
	{
		return;
	}

	// Only while the game is still running: if it is already paused, the engine has firmly paused the music,
	// and as a UI sound only its play time would keep running - at the end of the song the next one would start.
	if (GetWorld() && !GetWorld()->IsPaused())
	{
		SetTalentPauseMusicKeepsPlaying(true);
	}

	// Seconds < 0: no time limit (single player) - the pause lasts until the choice, no number is shown.
	const bool bNoTimeLimit = Seconds < 0.f;
	TalentPauseClientEndTime = bNoTimeLimit ? TNumericLimits<double>::Max() : FPlatformTime::Seconds() + Seconds;
	bTalentPauseChoosing = bOpenTree;

	if (bOpenTree && !bTalentPauseOpenedTree)
	{
		AExtendedCameraBase* Camera = Cast<AExtendedCameraBase>(Controller->GetPawn());
		if (Camera && Camera->AttributeTreeWidget)
		{
			const ESlateVisibility Vis = Camera->AttributeTreeWidget->GetVisibility();
			// If the player already has the tree open, it stays open afterwards too.
			if (Vis == ESlateVisibility::Collapsed || Vis == ESlateVisibility::Hidden)
			{
				Camera->TabMode = 4;
				Camera->UpdateTabModeUI();
				bTalentPauseOpenedTree = true;
			}
		}
	}

	if (TalentPauseTimerWidget.IsValid() || !GEngine || !GEngine->GameViewport)
	{
		return;
	}

	const TWeakObjectPtr<UTalentPauseOverlayComponent> WeakThis(this);
	FSlateFontInfo TimerFont;
	if (UObject* FontObject = Controller->WarningToastFontPath.TryLoad())
	{
		TimerFont = FSlateFontInfo(FontObject, 22);
		TimerFont.LetterSpacing = 60;
	}
	else
	{
		TimerFont = FCoreStyle::GetDefaultFontStyle("Bold", 22);
	}
	TalentPauseTimerWidget =
		SNew(SBox)
		.HAlign(HAlign_Center)
		.VAlign(VAlign_Top)
		.Padding(FMargin(0.f, Controller->TalentPauseTimerTopPadding, 0.f, 0.f))
		.Visibility(EVisibility::HitTestInvisible)
		[
			SNew(SBorder)
			.BorderBackgroundColor(FLinearColor(0.010f, 0.015f, 0.027f, 0.85f))
			.Padding(FMargin(20.f, 8.f))
			[
				SNew(STextBlock)
				.Text_Lambda([WeakThis]()
				{
					const double End = WeakThis.IsValid() ? WeakThis->TalentPauseClientEndTime : 0.0;
					if (End >= TNumericLimits<double>::Max())
					{
						return NSLOCTEXT("RTSUnitTemplate", "TalentPauseNoTimer", "Choose an attribute");
					}
					const int32 Left = FMath::Max(0, FMath::CeilToInt(float(End - FPlatformTime::Seconds())));
					return FText::Format(NSLOCTEXT("RTSUnitTemplate", "TalentPauseTimer", "Choose an attribute  {0}"),
						FText::AsNumber(Left));
				})
				.Font(TimerFont)
				.ColorAndOpacity(FSlateColor(FLinearColor(0.209f, 0.644f, 0.694f, 1.f)))
			]
		];
	GEngine->GameViewport->AddViewportWidgetContent(TalentPauseTimerWidget.ToSharedRef(), 21);

	// Safeguard: if the end gets lost (map change, connection gone), the
	// countdown removes itself shortly after expiry. Core ticker, because the world timer is stopped during pause.
	TalentPauseClientTicker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
		[WeakThis, Widget = TalentPauseTimerWidget](float)
		{
			if (WeakThis.IsValid() && FPlatformTime::Seconds() < WeakThis->TalentPauseClientEndTime + 3.0)
			{
				return true;
			}
			if (WeakThis.IsValid())
			{
				WeakThis->TalentPauseClientTicker.Reset();
				WeakThis->HideTalentPauseTimer();
			}
			else if (GEngine && GEngine->GameViewport && Widget.IsValid())
			{
				GEngine->GameViewport->RemoveViewportWidgetContent(Widget.ToSharedRef());
			}
			return false;
		}), 0.25f);
}

bool UTalentPauseOverlayComponent::IsTalentPauseHoldingTree() const
{
	// The end time guards against a lost EndTalentPause: the tree never stays locked.
	return bTalentPauseChoosing && FPlatformTime::Seconds() < TalentPauseClientEndTime + 1.0;
}

void UTalentPauseOverlayComponent::EndTalentPause()
{
	bTalentPauseChoosing = false;
	HideTalentPauseTimer();
	SetTalentPauseMusicKeepsPlaying(false);

	if (bTalentPauseOpenedTree)
	{
		bTalentPauseOpenedTree = false;
		const ACameraControllerBase* Controller = GetController();
		AExtendedCameraBase* Camera = Controller ? Cast<AExtendedCameraBase>(Controller->GetPawn()) : nullptr;
		if (Camera && Camera->AttributeTreeWidget && Camera->TabMode == 4
			&& Camera->AttributeTreeWidget->GetVisibility() != ESlateVisibility::Collapsed
			&& Camera->AttributeTreeWidget->GetVisibility() != ESlateVisibility::Hidden)
		{
			Camera->ShowStartScreen();
		}
	}
}

void UTalentPauseOverlayComponent::HideTalentPauseTimer()
{
	if (TalentPauseClientTicker.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(TalentPauseClientTicker);
		TalentPauseClientTicker.Reset();
	}
	if (TalentPauseTimerWidget.IsValid() && GEngine && GEngine->GameViewport)
	{
		GEngine->GameViewport->RemoveViewportWidgetContent(TalentPauseTimerWidget.ToSharedRef());
	}
	TalentPauseTimerWidget.Reset();
}

void UTalentPauseOverlayComponent::ShowWarningToast(const FText& Text)
{
	const ACameraControllerBase* Controller = GetController();
	if (!Controller || !GEngine || !GEngine->GameViewport)
	{
		return;
	}
	HideWarningToast();

	FSlateFontInfo Font;
	if (UObject* FontObject = Controller->WarningToastFontPath.TryLoad())
	{
		Font = FSlateFontInfo(FontObject, Controller->WarningToastFontSize);
	}
	else
	{
		Font = FCoreStyle::GetDefaultFontStyle("Bold", Controller->WarningToastFontSize);
	}
	Font.LetterSpacing = 60;
	Font.OutlineSettings.OutlineSize = 2;
	Font.OutlineSettings.OutlineColor = FLinearColor(0.f, 0.f, 0.f, 0.85f);

	WarningToast =
		SNew(SBox)
		.HAlign(HAlign_Center)
		.VAlign(VAlign_Top)
		.Padding(FMargin(0.f, Controller->WarningToastTopPadding, 0.f, 0.f))
		.Visibility(EVisibility::HitTestInvisible)
		[
			SNew(STextBlock)
			.Text(Text)
			.Font(Font)
			.ColorAndOpacity(FSlateColor(Controller->WarningToastColor))
		];
	GEngine->GameViewport->AddViewportWidgetContent(WarningToast.ToSharedRef(), 21);
	// Real time: also visible while the game stands still.
	RemoveViewportOverlayAfterRealSeconds(WarningToast, FMath::Max(0.5f, Controller->WarningToastSeconds));
}

void UTalentPauseOverlayComponent::HideWarningToast()
{
	if (WarningToast.IsValid() && GEngine && GEngine->GameViewport)
	{
		GEngine->GameViewport->RemoveViewportWidgetContent(WarningToast.ToSharedRef());
	}
	WarningToast.Reset();
}

void UTalentPauseOverlayComponent::HideTalentPointToast()
{
	if (TalentPointToast.IsValid() && GEngine && GEngine->GameViewport)
	{
		GEngine->GameViewport->RemoveViewportWidgetContent(TalentPointToast.ToSharedRef());
	}
	TalentPointToast.Reset();
}
