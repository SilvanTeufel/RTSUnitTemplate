// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Components/Widget.h"
#include "CheatWidget.generated.h"

/**
 * Kleines Entwickler-Panel fuer Testlaeufe.
 *
 * Ein schmaler Knopf klappt drei Schalter auf: Ressourcen auffuellen, die aktuelle
 * Siegbedingung erfuellen und den Fog of War an/aus schalten. Damit laesst sich eine Kampagne durchklicken, ohne jedes Level
 * wirklich zu spielen - gedacht vor allem, um die Levelwechsel zu pruefen.
 *
 * Bewusst als UWidget mit eigener Slate-Oberflaeche gebaut und NICHT als UUserWidget mit
 * BindWidget: ein per Werkzeug eingefuegtes Widget ist standardmaessig keine Blueprint-Variable,
 * und dann bleibt jedes BindWidget-Feld still auf nullptr. Hier gibt es nichts zu verdrahten -
 * das Widget in den HUD legen genuegt.
 */
UCLASS(Config = Game)
class RTSUNITTEMPLATE_API UCheatWidget : public UWidget
{
	GENERATED_BODY()

public:
	UCheatWidget();

	/** false = no cheat buttons in any CheatWidget (the player colour rows stay; a widget with only cheats is not
	 *  built at all). Per project in DefaultGame.ini: [/Script/RTSUnitTemplate.CheatWidget] bShowCheatWidget=False */
	UPROPERTY(Config, EditAnywhere, BlueprintReadOnly, Category = "Cheat")
	bool bShowCheatWidget = true;

	/** Wieviel je Ressourcenart aufgefuellt wird. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cheat")
	float ResourceFillAmount = 50000.f;

	/** Panel-Hintergrund. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cheat|Style")
	FLinearColor PanelColor = FLinearColor(0.010f, 0.015f, 0.027f, 0.92f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cheat|Style")
	FLinearColor AccentColor = FLinearColor(0.209f, 0.644f, 0.694f, 1.f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cheat|Style", meta = (ClampMin = "6"))
	int32 FontSize = 11;

	/** Panel beim Start ausgeklappt zeigen. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cheat")
	bool bStartOpen = false;

	/** The real cheats (resources, win level, fog of war). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cheat")
	bool bShowCheats = true;

	/**
	 * Player colour / pattern / crest / emissive choice. Since 07.12.2026 in its own widget (UPlayerColorWidget) with its
	 * own fold button - the cheat panel shows only the cheats unless this is switched on.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cheat")
	bool bShowPlayerColors = false;

	/** Text on the fold button in front of the arrow (empty = arrow only). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cheat")
	FText ToggleTitle;

	/** Fuer den Aufruf aus Blueprints, falls jemand die Schalter woanders haben will. */
	UFUNCTION(BlueprintCallable, Category = "Cheat")
	void FillResources();

	UFUNCTION(BlueprintCallable, Category = "Cheat")
	void WinCurrentLevel();

	/** Fog of War samt PostProcess lokal an/aus - siehe ACustomControllerBase::bFogOfWarCheatDisabled. */
	UFUNCTION(BlueprintCallable, Category = "Cheat")
	void ToggleFogOfWar();

	/**
	 * Player colour of the local team at runtime: palette index (AResourceGameState::GetPlayerColorPalette, 0 = none)
	 * or AResourceGameState::PlayerColorPatternBase + pattern (crests included). Same path as the start screen.
	 */
	UFUNCTION(BlueprintCallable, Category = "Cheat")
	void SetPlayerColor(int32 PaletteIndex);

	/** Crest atlas (4 x 2 cells, crest n = cell n) for the crest buttons; without it they show numbers. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cheat|Style")
	TSoftObjectPtr<class UTexture2D> CrestAtlas = TSoftObjectPtr<UTexture2D>(FSoftObjectPath(TEXT("/Game/RTSUnits/Textures/PlayerCrests/T_PlayerCrests_Atlas.T_PlayerCrests_Atlas")));

	virtual void ReleaseSlateResources(bool bReleaseChildren) override;
#if WITH_EDITOR
	virtual const FText GetPaletteCategory() override;
#endif

protected:
	virtual TSharedRef<SWidget> RebuildWidget() override;

private:
	FReply HandleToggleClicked();
	FReply HandleFillClicked();
	FReply HandleWinClicked();
	FReply HandleFogClicked();
	FText GetFogLabel() const;
	EVisibility GetPanelVisibility() const;
	FText GetToggleLabel() const;

	/** Der lokale Controller, ueber den beide Schalter laufen. */
	class AWidgetController* GetLocalWidgetController() const;

	/** The colour/pattern rows of the panel. */
	TSharedRef<SWidget> BuildPlayerColorSection(const FSlateFontInfo& Font);
	/** Frame of a colour/pattern button: bright when it is the local team's current choice. */
	FSlateColor GetChoiceFrameColor(int32 PaletteIndex) const;
	/** Vividness slider: the local team's current value (0 pastel .. 1 strong), or the value being dragged. */
	float GetVividnessValue() const;

	bool bPanelOpen = false;
	/** While the vividness slider is dragged: its value (sent to the server on release). */
	float DraggedVividness = -1.f;
	TSharedPtr<class SWidget> MyRoot;

	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> LoadedCrestAtlas;
	TArray<TSharedPtr<struct FSlateBrush>> CrestBrushes;
};

/**
 * Player colour settings (colour, vividness, pattern, crest, emissive colour) as their own foldable panel - the same
 * rows the cheat panel had, without the cheats. Put it into the HUD next to the cheat widget.
 */
UCLASS()
class RTSUNITTEMPLATE_API UPlayerColorWidget : public UCheatWidget
{
	GENERATED_BODY()

public:
	UPlayerColorWidget();
};
