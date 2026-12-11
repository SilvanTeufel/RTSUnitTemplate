// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Widgets/StoryWidgetBase.h"
#include "TimerManager.h"
#include "Engine/Texture2D.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "HAL/PlatformTime.h"
#include "Blueprint/WidgetTree.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "Components/Border.h"

void UStoryWidgetBase::NativeConstruct()
{
	Super::NativeConstruct();

	// Initialize UI state
	RevealedCount = 0;

	// Dynamic fallback UI: if bindings are missing, create a basic layout
	if (!StoryBorder || !StoryText || !StoryImage)
	{
		if (WidgetTree && !WidgetTree->RootWidget)
		{
			StoryBorder = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), TEXT("StoryBorder"));
			WidgetTree->RootWidget = StoryBorder;
		}

		if (WidgetTree)
		{
			if (StoryBorder)
			{
				// Chat window look: transparent background
				StoryBorder->SetBrushColor(FLinearColor(0.f, 0.f, 0.f, 0.5f));

				if (StoryBorder->GetContent() == nullptr)
				{
					UVerticalBox* ContentBox = WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass());
					StoryBorder->SetContent(ContentBox);
				}
			}

			UVerticalBox* RootBox = StoryBorder ? Cast<UVerticalBox>(StoryBorder->GetContent()) : Cast<UVerticalBox>(WidgetTree->RootWidget);
			if (!RootBox && WidgetTree->RootWidget && !StoryBorder)
			{
				RootBox = WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass());
				WidgetTree->RootWidget = RootBox;
			}

			if (RootBox)
			{
				if (!StoryImage)
				{
					StoryImage = WidgetTree->ConstructWidget<UImage>(UImage::StaticClass(), TEXT("StoryImage"));
					if (UVerticalBoxSlot* ImgSlot = RootBox->AddChildToVerticalBox(StoryImage))
					{
						ImgSlot->SetHorizontalAlignment(HAlign_Center);
					}
				}
				if (!StoryText)
				{
					StoryText = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("StoryText"));
					if (UVerticalBoxSlot* TxtSlot = RootBox->AddChildToVerticalBox(StoryText))
					{
						TxtSlot->SetHorizontalAlignment(HAlign_Fill);
					}
				}
			}
		}
	}

	if (StoryBorder)
	{
		// Ensure chat window look even if bound in BP
		if (StoryBorder->GetBrushColor().A > 0.9f) // If it's fully opaque or default, make it transparent
		{
			StoryBorder->SetBrushColor(FLinearColor(0.f, 0.f, 0.f, 0.5f));
		}
	}

	if (StoryText)
	{
		StoryText->SetAutoWrapText(true);
		StoryText->SetText(FText::GetEmpty());
	}
	if (StoryImage)
	{
		if (DefaultMaterial)
		{
			StoryImage->SetBrushFromMaterial(DefaultMaterial.Get());
		}
		else
		{
			StoryImage->SetBrushFromTexture(DefaultImage.Get());
		}
	}

	if (bAutoStart && (!DefaultText.IsEmpty()))
	{
		StartStory(DefaultText, DefaultImage, DefaultMaterial);
	}
}

void UStoryWidgetBase::NativeDestruct()
{
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(RevealTimerHandle);
	}
	Super::NativeDestruct();
}

void UStoryWidgetBase::SetSpeakingForSeconds(float Seconds)
{
	// Real time: the voice keeps playing while the game is paused, the world clock does not.
	SpeakingEndTime = FPlatformTime::Seconds() + FMath::Max(0.f, Seconds);
}

void UStoryWidgetBase::SetVoiceEnvelope(float Value)
{
	bHasVoiceEnvelope = true;
	if (Value > VoiceThreshold)
	{
		LastLoudVoiceTime = FPlatformTime::Seconds();
		// How far open: from the threshold up to VoiceFullLevel the portrait fades onto the talking frames.
		LastVoiceLevel = FMath::Clamp((Value - VoiceThreshold) / FMath::Max(VoiceFullLevel - VoiceThreshold, 0.001f), 0.f, 1.f);
	}
}

void UStoryWidgetBase::BeginVoice()
{
	// Measured 10.12.2026: the first loudness value comes well after Play (sound start); the text-time fallback let the
	// mouth talk before anything was audible. From here on only the voice opens it.
	bHasVoiceEnvelope = true;
	bVoicePlaying = true;
	LastLoudVoiceTime = -1000.0;
	LastVoiceLevel = 0.f;
}

void UStoryWidgetBase::EndVoice()
{
	bVoicePlaying = false;
}

void UStoryWidgetBase::NativeTick(const FGeometry& MyGeometry, float InDeltaTime)
{
	Super::NativeTick(MyGeometry, InDeltaTime);

	if (SpeakingMaterial && !SpeakingParameterName.IsNone())
	{
		// With the voice's loudness the mouth follows the speech (pauses close it, the real end of the line closes
		// it); without it, a fixed talking time. Faded, so the portrait blends between rest and talking frames.
		const double Now = FPlatformTime::Seconds();
		// With the voice: loud passages open the mouth by their level, and as long as the line is still playing it
		// keeps talking at least VoiceMinWhilePlaying (reported 10.12.2026: it stopped before the audio did) - only
		// after the line has finished does it close.
		float Target = 0.f;
		if (bHasVoiceEnvelope)
		{
			const bool bRecentlyLoud = (Now - LastLoudVoiceTime) <= VoiceHoldSeconds;
			const float Heard = bRecentlyLoud ? FMath::Max(LastVoiceLevel, 0.35f) : 0.f;
			const bool bStarted = LastLoudVoiceTime > 0.0;
			Target = (bVoicePlaying && bStarted) ? FMath::Max(Heard, VoiceMinWhilePlaying) : Heard;
		}
		else
		{
			Target = Now < SpeakingEndTime ? 1.f : 0.f;
		}
		SpeakingAlpha = FMath::FInterpConstantTo(SpeakingAlpha, Target, InDeltaTime, FMath::Max(SpeakingFadeSpeed, 0.1f));

		// The talking flipbook only RUNS while she speaks - faster when loud, slower when quiet - and stands still
		// otherwise. No crossfade between two frames (reported 10.12.2026: that looked like two pictures on top of
		// each other, because the head moves in the video too). When the line is over it goes back to the rest frame.
		SpeakClock += InDeltaTime * SpeakingAlpha;
		const bool bLineOver = bHasVoiceEnvelope ? !bVoicePlaying : Now >= SpeakingEndTime;
		if (bLineOver && SpeakingAlpha <= 0.f)
		{
			SpeakClock = 0.f;
		}
		if (!FMath::IsNearlyEqual(SpeakClock, LastSpeakingValue))
		{
			SpeakingMaterial->SetScalarParameterValue(SpeakingParameterName, SpeakClock);
			LastSpeakingValue = SpeakClock;
		}
	}

	if (CursorType != EStoryCursorType::None && StoryText && !FullString.IsEmpty())
	{
		bool bIsRevealing = RevealTimerHandle.IsValid();
		if (bIsRevealing)
		{
			// Blink at 4Hz
			bool bCursorVisible = FMath::FloorToInt(GetWorld()->GetTimeSeconds() * 4.0f) % 2 == 0;

			FString DisplayString = FullString.Left(RevealedCount);
			if (bCursorVisible)
			{
				switch (CursorType)
				{
				case EStoryCursorType::Normal:
					DisplayString += TEXT("|");
					break;
				case EStoryCursorType::Thick:
					DisplayString += TEXT("█");
					break;
				case EStoryCursorType::LowerDash:
					DisplayString += TEXT("_");
					break;
				default:
					DisplayString += TEXT("|");
					break;
				}
			}
			StoryText->SetText(FText::FromString(DisplayString));
		}
	}
}

void UStoryWidgetBase::StartStory(const FText& InFullText, UTexture2D* InImage, UMaterialInterface* InMaterial)
{
	if (StoryImage)
	{
		UMaterialInterface* UseMat = InMaterial ? InMaterial : DefaultMaterial.Get();
		SpeakingMaterial = nullptr;
		LastSpeakingValue = -1.f;
		SpeakingAlpha = 0.f;
		SpeakClock = 0.f;
		bHasVoiceEnvelope = false;
		bVoicePlaying = false;
		LastLoudVoiceTime = -1000.0;
		LastVoiceLevel = 0.f;
		if (UseMat)
		{
			StoryImage->SetBrushFromMaterial(UseMat);
			// Only a material that has the parameter gets a dynamic instance (lip-sync, see SetSpeakingForSeconds).
			float Unused = 0.f;
			if (!SpeakingParameterName.IsNone() && UseMat->GetScalarParameterValue(FHashedMaterialParameterInfo(SpeakingParameterName), Unused))
			{
				SpeakingMaterial = StoryImage->GetDynamicMaterial();
			}
		}
		else
		{
			UTexture2D* UseTex = InImage ? InImage : DefaultImage.Get();
			StoryImage->SetBrushFromTexture(UseTex);
		}
	}
	// Without a voice line the mouth moves while the text is written; the queue overrides this with the audio length.
	SetSpeakingForSeconds(InFullText.ToString().Len() / FMath::Max(CharactersPerSecond, 1.0f));

	FullString = InFullText.ToString();
	RevealedCount = 0;
	if (StoryText)
	{
		StoryText->SetText(FText::FromString(TEXT("")));
	}

	if (UWorld* World = GetWorld())
	{
		const float Interval = 1.0f / FMath::Max(CharactersPerSecond, 1.0f);
		World->GetTimerManager().SetTimer(RevealTimerHandle, this, &UStoryWidgetBase::UpdateTextOnce, Interval, true);
	}
}

void UStoryWidgetBase::ResetStory()
{
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(RevealTimerHandle);
	}
	FullString.Empty();
	RevealedCount = 0;
	if (StoryText)
	{
		StoryText->SetText(FText::GetEmpty());
	}
	if (StoryImage)
	{
		// Clear both material and texture bindings
		StoryImage->SetBrushFromMaterial(nullptr);
		StoryImage->SetBrushFromTexture(nullptr);
	}
}

void UStoryWidgetBase::RevealAll()
{
	if (!FullString.IsEmpty())
	{
		RevealedCount = FullString.Len();
		if (StoryText)
		{
			StoryText->SetText(FText::FromString(FullString));
		}
	}
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(RevealTimerHandle);
	}
}

void UStoryWidgetBase::UpdateTextOnce()
{
	if (FullString.IsEmpty())
	{
		if (UWorld* World = GetWorld())
		{
			World->GetTimerManager().ClearTimer(RevealTimerHandle);
		}
		return;
	}

	RevealedCount = FMath::Clamp(RevealedCount + 1, 0, FullString.Len());
	if (StoryText && CursorType == EStoryCursorType::None)
	{
		StoryText->SetText(FText::FromString(FullString.Left(RevealedCount)));
	}

	if (RevealedCount >= FullString.Len())
	{
		if (UWorld* World = GetWorld())
		{
			World->GetTimerManager().ClearTimer(RevealTimerHandle);
		}

		if (CursorType != EStoryCursorType::None && StoryText)
		{
			StoryText->SetText(FText::FromString(FullString));
		}
	}
}
