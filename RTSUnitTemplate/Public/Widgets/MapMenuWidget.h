// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "MapMenuWidget.generated.h"

class UButton;
class UTextBlock;
class UMapMenuWidget;

/** One entry of the language page of the ESC menu (UButton::OnClicked has no parameters). */
UCLASS()
class RTSUNITTEMPLATE_API URTSLanguageChoice : public UObject
{
	GENERATED_BODY()

public:
	/** Culture to switch to; empty = the "Back" button. */
	FString Culture;
	TWeakObjectPtr<UMapMenuWidget> Menu;

	UFUNCTION()
	void HandleClicked();
};

/**
 * MapMenuWidget for toggling map switches and exit game.
 */
UCLASS()
class RTSUNITTEMPLATE_API UMapMenuWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	TSoftObjectPtr<UWorld> Map1Name;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	TSoftObjectPtr<UWorld> Map2Name;

	/** Off = Map1Button is shown greyed out and cannot be clicked (e.g. not part of the beta). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	bool bMap1Enabled = true;

	/** Off = Map2Button is shown greyed out and cannot be clicked. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	bool bMap2Enabled = true;

protected:
	UPROPERTY(meta = (BindWidget))
	UButton* Map1Button;

	UPROPERTY(meta = (BindWidget))
	UButton* Map2Button;

	UPROPERTY(meta = (BindWidget))
	UButton* ExitButton;

	/**
	 * Startet die aktuelle Karte neu. Optional gebunden, damit vorhandene Menue-Widgets
	 * ohne diesen Knopf weiter kompilieren - wer ihn will, legt im Widget einen Button
	 * namens "RestartButton" an, mehr ist nicht noetig.
	 */
	UPROPERTY(meta = (BindWidgetOptional))
	UButton* RestartButton;

	/**
	 * Haelt das Spiel an und laesst es wieder laufen. Wie RestartButton optional gebunden,
	 * damit Menue-Widgets ohne diesen Knopf weiter kompilieren.
	 *
	 * Das Widget selbst muss waehrend der Pause bedienbar bleiben - deshalb setzt der
	 * Konstruktor bIsFocusable und der Pausezustand wird ueber SetGamePaused geschaltet,
	 * das UMG nicht mit anhaelt.
	 */
	UPROPERTY(meta = (BindWidgetOptional))
	UButton* PauseButton;

	/** Beschriftung des Pauseknopfs, falls vorhanden - wechselt zwischen Pause und Weiter. */
	UPROPERTY(meta = (BindWidgetOptional))
	UTextBlock* PauseLabel;

	/** Aufgeben. Loest die Niederlage fuer das eigene Team aus. */
	UPROPERTY(meta = (BindWidgetOptional))
	UButton* SurrenderButton;

	/**
	 * Wiederholung ansehen und Zuschauen. Beide sind gesperrt, solange man noch mitspielt -
	 * sie ergeben erst Sinn, wenn man aufgegeben hat oder die Partie fuer einen vorbei ist.
	 * Die Klickbehandlung liegt weiterhin im Widget-Blueprint; hier wird nur freigeschaltet.
	 */
	UPROPERTY(meta = (BindWidgetOptional))
	UButton* ReplayButton;

	UPROPERTY(meta = (BindWidgetOptional))
	UButton* SpectatorButton;

	/** "Back to Game": closes the menu (same path as Esc) and lifts a pause set from the menu. */
	UPROPERTY(meta = (BindWidgetOptional))
	UButton* ResumeButton;

	UFUNCTION()
	void OnResumeClicked();

public:
	/**
	 * Sub page (e.g. the graphics settings) that the Blueprint shows instead of the main list. Looked up by name (the
	 * existing menus have their own variables of that name). Esc closes it again and the menu always reopens on the
	 * main list.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	FName SubPageWidgetName = TEXT("GraphicsPanel");

	/** The main list of buttons, hidden while the sub page is open. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate")
	FName MainPageWidgetName = TEXT("MenuList");

	/** Closes an open sub page and shows MenuList again. True if a sub page was open. */
	bool CloseSubPage();

	/**
	 * Button that opens the keyboard layout choice (Modern / Classic / User defined). If the
	 * Blueprint has no widget of this name, a copy of KeyLayoutTemplateButtonName (style, font,
	 * slot) is put right below that button - so every existing menu gets it without editing.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Keys")
	FName KeyLayoutButtonName = TEXT("KeyLayoutButton");

	/** Button the key layout button is copied from (and placed below). Missing = ExitButton. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Keys")
	FName KeyLayoutTemplateButtonName = TEXT("GraphicsButton");

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Keys")
	FText KeyLayoutButtonLabel = NSLOCTEXT("MapMenu", "KeyLayout", "Controls");

	UFUNCTION()
	void OnKeyLayoutClicked();

	/**
	 * ESC menu layout (29.11.2026, user list): Wishlist on Steam, Launch to the Solarsystem, Surrender, Pause,
	 * Graphics, Controls, Exit to Menu, Exit to Desktop - one list, all buttons the same width. Buttons missing in the
	 * Blueprint are copies of the Graphics button; the others in the list are hidden.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Layout")
	bool bApplyStandardLayout = true;

	/** "Launch to the Solarsystem". Unset = Map1Name/Map2Name if one of them is a solar system map. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Layout")
	TSoftObjectPtr<UWorld> SolarSystemMap = TSoftObjectPtr<UWorld>(FSoftObjectPath(TEXT("/Game/RTSUnits/Level/Campaign/Navigation/SolarSystem.SolarSystem")));

	/**
	 * Off = "Launch to the Solarsystem" is shown greyed out and cannot be clicked (beta: the campaign is not part of it).
	 * 08.12.2026: the button ignored bMap1Enabled, testers reached the solar system from every map's ESC menu.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Layout")
	bool bSolarSystemEnabled = true;

	/** Panel behind the button list (same frame as the end screen). None = no frame. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Layout")
	TSoftObjectPtr<UObject> ButtonFrameBrush = TSoftObjectPtr<UObject>(FSoftObjectPath(TEXT("/Game/RTSUnits/Material/Singularians/MI_SciFi_Panel.MI_SciFi_Panel")));

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Layout")
	FMargin ButtonFramePadding = FMargin(18.f, 14.f);

	/** "Exit to Menu". */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Layout")
	TSoftObjectPtr<UWorld> MainMenuMap = TSoftObjectPtr<UWorld>(FSoftObjectPath(TEXT("/Game/RTSUnits/Level/Main_Menu_B.Main_Menu_B")));

	UFUNCTION()
	void OnSolarSystemClicked();

	/** "Language": shows the language list in place of the buttons (URTSLanguageSubsystem). */
	UFUNCTION()
	void OnLanguageClicked();

	/** Language page: switches to Culture (empty = back to the buttons). */
	void ChooseLanguage(const FString& Culture);

	UFUNCTION()
	void OnExitToMenuClicked();

	/**
	 * 15.12.2026 (user): with only one human player the ESC menu always pauses the game while it is open (and lifts that
	 * pause again when it closes) - the Pause/Resume button is hidden then. In the replay the button is hidden too (the
	 * replay has its own play/pause).
	 */
	virtual void SetVisibility(ESlateVisibility InVisibility) override;

	/** True if the match has exactly one human player (standalone, or a listen server without human clients). */
	static bool IsSingleHumanMatch(const UWorld* World);

	/** True while the ReplayModule plays a recording (console variable RTS.Replay.Playing, set by the ReplayModule). */
	static bool IsReplayPlaying();

	/** Shared by the ESC menu and the end screen: leave the match to Map (host takes everyone, a client leaves alone). */
	static void LeaveMatchToMap(APlayerController* PC, const FString& MapPackage);

protected:

	virtual void NativeOnInitialized() override;
	virtual void NativeConstruct() override;

	UFUNCTION()
	void OnMap1Clicked();

	UFUNCTION()
	void OnMap2Clicked();

	UFUNCTION()
	void OnExitClicked();

	UFUNCTION()
	void OnRestartClicked();

	UFUNCTION()
	void OnPauseClicked();

	UFUNCTION()
	void OnSurrenderClicked();

	/** Sperrt oder gibt Wiederholung und Zuschauen frei, je nachdem ob schon aufgegeben wurde. */
	void AktualisiereNachAufgabe();

	bool bHatAufgegeben = false;

	/** Schreibt die Beschriftung passend zum aktuellen Pausezustand. */
	void AktualisierePauseBeschriftung();

	bool bAlreadyClicked = false;

	/** The pause was set by opening the menu (single player) - closing it lifts it again. */
	bool bPausedByMenu = false;

	/** Hides the Pause/Resume button in single player and in the replay. */
	void UpdatePauseButtonVisibility();

	/** Shows the language list (true) or the normal buttons again (false). */
	void ShowLanguagePage(bool bShow);
	/** Label of the language button and the marks of the language list for the current language. */
	void RefreshLanguageLabels();

	UPROPERTY(Transient)
	TObjectPtr<UButton> LanguageButton;

	/** Language list: one button per language, the last one is "Back". */
	UPROPERTY(Transient)
	TArray<TObjectPtr<UButton>> LanguageButtons;

	UPROPERTY(Transient)
	TArray<TObjectPtr<URTSLanguageChoice>> LanguageChoices;

	/** The normal buttons and their visibility before the language list replaced them. */
	UPROPERTY(Transient)
	TArray<TObjectPtr<UButton>> MainPageButtons;
	TArray<ESlateVisibility> MainPageVisibility;

	bool bLanguagePageOpen = false;
};
