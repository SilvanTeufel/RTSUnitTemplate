// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "Components/TextBlock.h"
#include "Components/Button.h"
#include "WinLoseWidget.generated.h"

/**
 * "!!!! NEW HIGHSCORE !!!!" across the top of the screen, pulsing - shown by UWinLoseWidget when the survival run
 * just set a new best time on the map (USurvivalScoreSubsystem::WasNewHighscore). Builds its own layout.
 */
UCLASS()
class RTSUNITTEMPLATE_API UHighscoreBannerWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	void Setup(float Seconds, float PreviousBest, int32 Waves);

protected:
	virtual void NativeTick(const FGeometry& MyGeometry, float InDeltaTime) override;

	UPROPERTY(Transient)
	TObjectPtr<UTextBlock> TitleText = nullptr;

	UPROPERTY(Transient)
	TObjectPtr<UWidget> PulseBox = nullptr;

	float Age = 0.f;
};

/**
 *
 */
DECLARE_MULTICAST_DELEGATE_OneParam(FOnWinLoseWidgetEvent, class UWinLoseWidget*);

UCLASS()
class RTSUNITTEMPLATE_API UWinLoseWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	/** The end screen opened / closed - the game adds its own buttons (e.g. the online leaderboard) to it. */
	static FOnWinLoseWidgetEvent OnShown;
	static FOnWinLoseWidgetEvent OnClosed;

	bool HasWon() const { return bWon; }

	UPROPERTY(meta = (BindWidget))
	class UTextBlock* ResultText;

	UPROPERTY(meta = (BindWidget))
	class UButton* OkButton;

	/** Optional: wechselt in den Zuschauermodus. Ausgegraut, wenn niemand mehr spielt. */
	UPROPERTY(meta = (BindWidgetOptional))
	class UButton* SpectateButton;

	/**
	 * Optional: laedt dieselbe Karte neu.
	 *
	 * BindWidgetOptional, damit ein WinLose-Blueprint ohne diesen Knopf weiter kompiliert.
	 * Sichtbar nur nach einer Niederlage - nach einem Sieg waere ein Neustart sinnlos.
	 */
	UPROPERTY(meta = (BindWidgetOptional))
	class UButton* RestartButton;

	void SetupWidget(bool bInWon, const FString& MapName, FName InDestinationSwitchTagToEnable);

	/** Hidden by the Spectate button (kept alive so Esc can bring it back). */
	bool IsHiddenForSpectate() const { return bHiddenForSpectate; }

	/** Esc while spectating: show the window again with UI input, like when it first appeared. */
	void ShowAgainAfterSpectate();

	/**
	 * Defeat (also after Surrender), 29.11.2026 user list: Watch Replay, Spectate, Retry nearby, Retry on another
	 * Planet, Exit to Menu, Exit to Desktop - one list in place of the old buttons, all the same width; the
	 * leaderboard stays where it is. A win keeps its own buttons.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Layout")
	bool bApplyDefeatLayout = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Layout")
	TSoftObjectPtr<UWorld> MainMenuMap = TSoftObjectPtr<UWorld>(FSoftObjectPath(TEXT("/Game/RTSUnits/Level/Main_Menu_B.Main_Menu_B")));

protected:
	virtual void NativeConstruct() override;
	virtual void NativeDestruct() override;

	UPROPERTY(Transient)
	TObjectPtr<UHighscoreBannerWidget> HighscoreBanner = nullptr;

	UFUNCTION()
	void OnOkClicked();

	UFUNCTION()
	void OnSpectateClicked();

	UFUNCTION()
	void OnRestartClicked();

	UFUNCTION()
	void OnRetryNearbyClicked();

	UFUNCTION()
	void OnExitToMenuClicked();

	UFUNCTION()
	void OnExitToDesktopClicked();

	void ApplyDefeatLayout();
	bool bDefeatLayoutApplied = false;

	bool bHiddenForSpectate = false;

	bool bWon;
	FString TargetMapName;
	FName DestinationSwitchTagToEnable;
	bool bAlreadyClicked = false;
};
