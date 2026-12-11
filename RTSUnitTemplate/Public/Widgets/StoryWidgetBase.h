// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
// Copyright 2025
#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "Components/Image.h"
#include "Components/TextBlock.h"
#include "Components/Border.h"
#include "StoryWidgetBase.generated.h"

class UMaterialInterface;

UENUM(BlueprintType)
enum class EStoryCursorType : uint8
{
	None UMETA(DisplayName = "None"),
	Normal UMETA(DisplayName = "Normal (|)"),
	Thick UMETA(DisplayName = "Thick (█)"),
	LowerDash UMETA(DisplayName = "Lower Dash (_)"),
};

/**
 * Simple storytelling widget base that can reveal text letter-by-letter and show an image.
 *
 * Create a BP subclass to design the layout and bind the following optional widgets:
 *  - TextBlock (Name: StoryText)
 *  - Image (Name: StoryImage)
 */
UCLASS(BlueprintType, Blueprintable)
class RTSUNITTEMPLATE_API UStoryWidgetBase : public UUserWidget
{
	GENERATED_BODY()
public:
	virtual void NativeConstruct() override;
	virtual void NativeDestruct() override;
	virtual void NativeTick(const FGeometry& MyGeometry, float InDeltaTime) override;

	// Start revealing the provided text and optional image or material.
	UFUNCTION(BlueprintCallable, Category = "Story")
	void StartStory(const FText& InFullText, UTexture2D* InImage = nullptr, UMaterialInterface* InMaterial = nullptr);

	// Reset the widget to initial state and stop timers
	UFUNCTION(BlueprintCallable, Category = "Story")
	void ResetStory();

	// Reveal all remaining text immediately
	UFUNCTION(BlueprintCallable, Category = "Story")
	void RevealAll();

	/**
	 * Lip-sync for a talking portrait: the image material's SpeakingParameterName is 1 for this many seconds (the
	 * length of the voice line), then 0 - the mouth flipbook only moves while the line plays. StartStory sets it
	 * for the text reveal time first; the story queue then overrides it with the audio length.
	 */
	UFUNCTION(BlueprintCallable, Category = "Story")
	void SetSpeakingForSeconds(float Seconds);

	/** Scalar parameter of the portrait material that clocks the talking flipbook (M_TalkingAvatar: "SpeakTime" -
	 *  seconds of speech, it only advances while the voice is heard). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story")
	FName SpeakingParameterName = TEXT("SpeakTime");

	/**
	 * Loudness of the playing voice line (the audio component's envelope, fed by the story queue). Once it arrives,
	 * the mouth follows it: loud = talking, quiet = closed, and it closes when the line really ends. Without it the
	 * mouth just talks for the time given to SetSpeakingForSeconds.
	 */
	void SetVoiceEnvelope(float Value);

	/** A voice line starts now: the mouth stays closed until its loudness arrives (no text-time fallback). */
	void BeginVoice();

	/** The voice line has really finished (audio component reports it): from now on the mouth may close. */
	void EndVoice();

	/** While the voice line plays the mouth never closes fully - it keeps talking at least this much (0..1). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story")
	float VoiceMinWhilePlaying = 0.4f;

	/** Envelope at which the mouth is fully on the talking frames (between VoiceThreshold and this it fades in). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story")
	float VoiceFullLevel = 0.06f;

	/** Envelope above this counts as speech. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story")
	float VoiceThreshold = 0.01f;

	/** Speech stays "on" this long after the last loud value, so the mouth does not snap shut between syllables. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story")
	float VoiceHoldSeconds = 0.2f;

	/** How fast the portrait fades between the closed rest frame and the talking animation (per second). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story")
	float SpeakingFadeSpeed = 25.f;

	// Characters shown per second
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story", meta=(ClampMin="1.0", ClampMax="200.0"))
	float CharactersPerSecond = 15.f;

	// Optional: auto start with DefaultText and DefaultImage/DefaultMaterial in NativeConstruct
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story")
	bool bAutoStart = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story")
	FText DefaultText;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story")
	TObjectPtr<UTexture2D> DefaultImage = nullptr;

	// Optional default material for the image widget (takes precedence over DefaultImage if set)
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story")
	TObjectPtr<UMaterialInterface> DefaultMaterial = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Story")
	EStoryCursorType CursorType = EStoryCursorType::None;

protected:
	// Optional bindings from BP
	UPROPERTY(meta=(BindWidget))
	TObjectPtr<UBorder> StoryBorder;

	UPROPERTY(meta=(BindWidgetOptional))
	TObjectPtr<UTextBlock> StoryText;

	UPROPERTY(meta=(BindWidgetOptional))
	TObjectPtr<UImage> StoryImage;

private:
	FTimerHandle RevealTimerHandle;
	FString FullString;
	int32 RevealedCount = 0;

	/** Dynamic instance of the portrait material (null when the image shows a texture). */
	UPROPERTY(Transient)
	TObjectPtr<class UMaterialInstanceDynamic> SpeakingMaterial = nullptr;
	double SpeakingEndTime = 0.0;
	float LastSpeakingValue = -1.f;
	float SpeakingAlpha = 0.f;
	float SpeakClock = 0.f;
	double LastLoudVoiceTime = -1000.0;
	float LastVoiceLevel = 0.f;
	bool bVoicePlaying = false;
	bool bHasVoiceEnvelope = false;

	void UpdateTextOnce();
};
