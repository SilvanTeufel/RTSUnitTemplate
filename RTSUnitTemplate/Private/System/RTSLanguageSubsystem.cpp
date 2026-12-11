// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "System/RTSLanguageSubsystem.h"
#include "Internationalization/Internationalization.h"
#include "Internationalization/TextLocalizationManager.h"
#include "Misc/ConfigCacheIni.h"
#include "HAL/IConsoleManager.h"
#include "Engine/Font.h"
#include "Engine/FontFace.h"
#include "Framework/Application/SlateApplication.h"
#include "Rendering/SlateRenderer.h"

const TCHAR* URTSLanguageSubsystem::DefaultCulture = TEXT("en");

#if WITH_EDITOR
// Editor tool for the translated menus: a font without Cyrillic / CJK / Hangul glyphs (ChakraPetch) gets a fallback
// typeface for every character it lacks. The face is referenced by the font asset, so it is cooked with it.
// Save the font asset afterwards.
static FAutoConsoleCommand GRTSFontFallbackCmd(
	TEXT("rts.Language.SetFontFallback"),
	TEXT("rts.Language.SetFontFallback <FontAsset> <FontFaceAsset> - editor: sets the fallback typeface of a composite font (e.g. /Engine/EngineFonts/Faces/DroidSansFallback)."),
	FConsoleCommandWithArgsDelegate::CreateLambda([](const TArray<FString>& Args)
	{
		UFont* Font = Args.Num() >= 2 ? LoadObject<UFont>(nullptr, *Args[0]) : nullptr;
		UFontFace* Face = Args.Num() >= 2 ? LoadObject<UFontFace>(nullptr, *Args[1]) : nullptr;
		if (!Font || !Face)
		{
			UE_LOG(LogTemp, Warning, TEXT("[Language] SetFontFallback: font or face not found"));
			return;
		}
		Font->Modify();
		FTypeface& Fallback = Font->CompositeFont.FallbackTypeface.Typeface;
		Fallback.Fonts.Reset();
		FTypefaceEntry& Entry = Fallback.Fonts.Add_GetRef(FTypefaceEntry(TEXT("Regular")));
		Entry.Font = FFontData(Face);
		Font->PostEditChange();
		if (FSlateApplication::IsInitialized() && FSlateApplication::Get().GetRenderer())
		{
			FSlateApplication::Get().GetRenderer()->FlushFontCache(TEXT("rts.Language.SetFontFallback"));
		}
		UE_LOG(LogTemp, Log, TEXT("[Language] %s: fallback typeface = %s"), *Font->GetPathName(), *Face->GetPathName());
	}));
#endif

const TArray<FRTSLanguage>& URTSLanguageSubsystem::GetLanguages()
{
	// Native names as unicode escapes (source files stay ASCII).
	static const TArray<FRTSLanguage> Languages = []()
	{
		auto Make = [](const TCHAR* Culture, const TCHAR* Name)
		{
			FRTSLanguage Language;
			Language.Culture = Culture;
			Language.NativeName = FText::AsCultureInvariant(FString(Name));
			return Language;
		};
		return TArray<FRTSLanguage>{
			Make(TEXT("en"), TEXT("English")),
			Make(TEXT("zh-Hans"), TEXT("简体中文")),
			Make(TEXT("de"), TEXT("Deutsch")),
			Make(TEXT("ru"), TEXT("Русский")),
			Make(TEXT("es"), TEXT("Español")),
			Make(TEXT("fr"), TEXT("Français")),
			Make(TEXT("pt-BR"), TEXT("Português (Brasil)")),
			Make(TEXT("ko"), TEXT("한국어")),
		};
	}();
	return Languages;
}

FString URTSLanguageSubsystem::GetSavedLanguage()
{
	FString Culture;
	if (GConfig)
	{
		GConfig->GetString(TEXT("RTSUnitTemplate"), TEXT("Language"), Culture, GGameUserSettingsIni);
	}
	for (const FRTSLanguage& Language : GetLanguages())
	{
		if (Language.Culture == Culture)
		{
			return Culture;
		}
	}
	return DefaultCulture;
}

void URTSLanguageSubsystem::ApplyCulture(const FString& Culture)
{
#if WITH_EDITOR
	if (GIsEditor)
	{
		// PIE: only the game texts switch, the editor keeps its own language.
		FTextLocalizationManager::Get().EnableGameLocalizationPreview(Culture);
		return;
	}
#endif
	FInternationalization::Get().SetCurrentCulture(Culture);
}

void URTSLanguageSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	CurrentCulture = GetSavedLanguage();
	ApplyCulture(CurrentCulture);
	UE_LOG(LogTemp, Log, TEXT("[Language] %s"), *CurrentCulture);
}

void URTSLanguageSubsystem::Deinitialize()
{
#if WITH_EDITOR
	if (GIsEditor)
	{
		FTextLocalizationManager::Get().DisableGameLocalizationPreview();
	}
#endif
	Super::Deinitialize();
}

void URTSLanguageSubsystem::SetLanguage(const FString& Culture)
{
	bool bKnown = false;
	for (const FRTSLanguage& Language : GetLanguages())
	{
		bKnown |= Language.Culture == Culture;
	}
	if (!bKnown)
	{
		UE_LOG(LogTemp, Warning, TEXT("[Language] unknown language '%s'"), *Culture);
		return;
	}
	CurrentCulture = Culture;
	if (GConfig)
	{
		GConfig->SetString(TEXT("RTSUnitTemplate"), TEXT("Language"), *Culture, GGameUserSettingsIni);
		GConfig->Flush(false, GGameUserSettingsIni);
	}
	ApplyCulture(Culture);
	UE_LOG(LogTemp, Log, TEXT("[Language] switched to %s"), *Culture);
}
