// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Widgets/TutorialReplayButton.h"

#include "Actors/TutorialActor.h"
#include "HAL/PlatformProcess.h"

void UTutorialReplayButton::SynchronizeProperties()
{
	Super::SynchronizeProperties();

	if (IsDesignTime())
	{
		return;
	}
	OnClicked.AddUniqueDynamic(this, &UTutorialReplayButton::HandleReplayClicked);
	if (bHideWithoutTutorial && !ATutorialActor::HasTutorial(this))
	{
		SetVisibility(ESlateVisibility::Collapsed);
	}
}

void UTutorialReplayButton::HandleReplayClicked()
{
	ATutorialActor::ReplayTutorial(this);
}

void UWishlistButton::SynchronizeProperties()
{
	Super::SynchronizeProperties();

	if (!IsDesignTime())
	{
		OnClicked.AddUniqueDynamic(this, &UWishlistButton::HandleWishlistClicked);
		// Real-time ticker: also pulses while the game is paused (ESC menu, end screen).
		if (bPulse && !PulseTickerHandle.IsValid())
		{
			PulseTickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateWeakLambda(this, [this](float DeltaTime)
			{
				return TickPulse(DeltaTime);
			}));
		}
	}
}

void UWishlistButton::ReleaseSlateResources(bool bReleaseChildren)
{
	if (PulseTickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(PulseTickerHandle);
		PulseTickerHandle.Reset();
	}
	Super::ReleaseSlateResources(bReleaseChildren);
}

bool UWishlistButton::TickPulse(float DeltaTime)
{
	// Only the label pulses, the button frame stays still (user 29.11.2026).
	UWidget* Label = GetContent();
	if (!bPulse || !Label)
	{
		if (Label) Label->SetRenderScale(FVector2D(1.f, 1.f));
		PulseTickerHandle.Reset();
		return false;
	}
	PulseTime = FMath::Fmod(PulseTime + DeltaTime, FMath::Max(0.2f, PulsePeriod));
	// Smooth 0..1..0 wave.
	const float Wave = 0.5f - 0.5f * FMath::Cos(2.f * PI * PulseTime / FMath::Max(0.2f, PulsePeriod));
	const float Scale = 1.f + PulseScale * Wave;
	Label->SetRenderScale(FVector2D(Scale, Scale));
	Label->SetRenderOpacity(0.8f + 0.2f * Wave);
	return true;
}

void UWishlistButton::HandleWishlistClicked()
{
	if (!StoreURL.IsEmpty())
	{
		FPlatformProcess::LaunchURL(*StoreURL, nullptr, nullptr);
	}
}
