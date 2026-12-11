// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "RTSLanguageSubsystem.generated.h"

/** A language the player can choose (ESC menu "Language"). */
USTRUCT(BlueprintType)
struct RTSUNITTEMPLATE_API FRTSLanguage
{
	GENERATED_BODY()

	/** Culture code of the compiled localization (Content/Localization/Game/<Culture>/Game.locres), e.g. "de", "zh-Hans". */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "RTSUnitTemplate|Language")
	FString Culture;

	/** The name of the language in that language ("Deutsch", "Русский") - never translated. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "RTSUnitTemplate|Language")
	FText NativeName;
};

/**
 * The game's text language. Default English; the choice is remembered per player (GameUserSettings,
 * [RTSUnitTemplate] Language) and applied again when the game starts - before the first menu is built.
 *
 * Only texts are localized (menus, buttons, hints) - audio and names stay as they are. Translations come from the
 * localization target "Game" (Config/Localization/Game_*.ini -> Content/Localization/Game).
 *
 * In the editor the language is shown through the game localization preview, so the editor's own UI keeps its
 * language; it is switched off again when PIE ends.
 */
UCLASS()
class RTSUNITTEMPLATE_API URTSLanguageSubsystem : public UGameInstanceSubsystem
{
	GENERATED_BODY()

public:
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;

	/** Switches the text language and remembers it. Texts on screen update right away. */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Language")
	void SetLanguage(const FString& Culture);

	/** Culture of the current text language ("en", "de", ...). */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|Language")
	FString GetLanguage() const { return CurrentCulture; }

	/** The languages offered in the ESC menu (English first). */
	static const TArray<FRTSLanguage>& GetLanguages();

	/** The saved language, or English when none was chosen yet. */
	static FString GetSavedLanguage();

	/** Language used when the player never chose one. */
	static const TCHAR* DefaultCulture;

private:
	static void ApplyCulture(const FString& Culture);

	FString CurrentCulture;
};
