// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Widgets/CheatWidget.h"

#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Text/STextBlock.h"
#include "Styling/CoreStyle.h"
#include "Engine/World.h"
#include "Core/WorkerData.h"
#include "Controller/PlayerController/WidgetController.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "Components/StartLoadoutPlayerComponent.h"
#include "GameStates/ResourceGameState.h"
#include "Engine/Texture2D.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SUniformGridPanel.h"
#include "Widgets/Input/SSlider.h"

#define LOCTEXT_NAMESPACE "CheatWidget"

UCheatWidget::UCheatWidget()
{
	bIsVariable = true;
	SetVisibility(ESlateVisibility::Visible);
}

UPlayerColorWidget::UPlayerColorWidget()
{
	bShowCheats = false;
	bShowPlayerColors = true;
	ToggleTitle = LOCTEXT("PlayerColorToggle", "Colours");
}

AWidgetController* UCheatWidget::GetLocalWidgetController() const
{
	// Der HUD gehoert immer dem lokalen Spieler; der erste Controller ist hier der richtige.
	if (const UWorld* World = GetWorld())
	{
		return Cast<AWidgetController>(World->GetFirstPlayerController());
	}
	return nullptr;
}

void UCheatWidget::FillResources()
{
	AWidgetController* PC = GetLocalWidgetController();
	if (!PC)
	{
		UE_LOG(LogTemp, Warning, TEXT("[Cheat] Ressourcen nicht gefuellt: kein WidgetController"));
		return;
	}

	// Ueber den Controller, nicht direkt ueber den GameMode: ModifyResource dort ist ein
	// Server-RPC. Auf einem Client gibt es den GameMode gar nicht, ein Direktaufruf waere
	// wirkungslos - und zwar lautlos.
	const int32 TeamId = PC->SelectableTeamId;
	for (uint8 i = 0; i < static_cast<uint8>(EResourceType::MAX); ++i)
	{
		PC->ModifyResource(static_cast<EResourceType>(i), TeamId, ResourceFillAmount);
	}

	UE_LOG(LogTemp, Warning, TEXT("[Cheat] Ressourcen +%.0f je Art fuer Team %d"),
		ResourceFillAmount, TeamId);
}

void UCheatWidget::WinCurrentLevel()
{
	AWidgetController* PC = GetLocalWidgetController();
	if (!PC)
	{
		UE_LOG(LogTemp, Warning, TEXT("[Cheat] Sieg nicht ausloesbar: kein WidgetController"));
		return;
	}
	PC->Server_CheatWinCurrentLevel();
}

void UCheatWidget::ToggleFogOfWar()
{
	ACustomControllerBase* PC = Cast<ACustomControllerBase>(GetLocalWidgetController());
	if (!PC)
	{
		UE_LOG(LogTemp, Warning, TEXT("[Cheat] FoW nicht umschaltbar: kein CustomController"));
		return;
	}
	PC->SetFogOfWarCheatDisabled(!PC->bFogOfWarCheatDisabled);
}

void UCheatWidget::SetPlayerColor(int32 PaletteIndex)
{
	AWidgetController* PC = GetLocalWidgetController();
	if (!PC)
	{
		UE_LOG(LogTemp, Warning, TEXT("[Cheat] Spielerfarbe nicht gesetzt: kein WidgetController"));
		return;
	}
	// Clicking the chosen crest again takes it off.
	if (PaletteIndex > AResourceGameState::PlayerCrestBase && PaletteIndex < AResourceGameState::PlayerEmissiveBase)
	{
		const AResourceGameState* State = GetWorld() ? GetWorld()->GetGameState<AResourceGameState>() : nullptr;
		int32 Colour = -1, Pattern = -1, Crest = 0;
		if (State)
		{
			State->GetPlayerColorChoice(PC->SelectableTeamId, Colour, Pattern, Crest);
		}
		if (Crest == PaletteIndex - AResourceGameState::PlayerCrestBase)
		{
			PaletteIndex = AResourceGameState::PlayerCrestBase;
		}
	}
	// Same path as the start screen (server RPC on the player's loadout component, remembered in the settings).
	if (UStartLoadoutPlayerComponent* Line = PC->FindComponentByClass<UStartLoadoutPlayerComponent>())
	{
		Line->ChoosePlayerColor(PaletteIndex);
	}
	else if (AResourceGameState* GS = GetWorld() ? GetWorld()->GetGameState<AResourceGameState>() : nullptr; GS && GS->HasAuthority())
	{
		GS->ApplyPlayerColorChoice(PC->SelectableTeamId, PaletteIndex);
	}
	else
	{
		UE_LOG(LogTemp, Warning, TEXT("[Cheat] Spielerfarbe nicht gesetzt: kein StartLoadoutPlayerComponent am Client"));
		return;
	}
	UE_LOG(LogTemp, Log, TEXT("[Cheat] Spielerfarbe %d fuer Team %d"), PaletteIndex, PC->SelectableTeamId);
}

FSlateColor UCheatWidget::GetChoiceFrameColor(int32 PaletteIndex) const
{
	const AWidgetController* PC = GetLocalWidgetController();
	const AResourceGameState* GS = GetWorld() ? GetWorld()->GetGameState<AResourceGameState>() : nullptr;
	if (!PC || !GS)
	{
		return FSlateColor(FLinearColor::Transparent);
	}
	if (PaletteIndex >= AResourceGameState::PlayerEmissiveBase)
	{
		const bool bGlow = GS->GetPlayerEmissiveChoice(PC->SelectableTeamId) == PaletteIndex - AResourceGameState::PlayerEmissiveBase;
		return FSlateColor(bGlow ? FLinearColor(0.92f, 0.95f, 1.f, 1.f) : FLinearColor::Transparent);
	}
	int32 Colour = -1;
	int32 Pattern = -1;
	int32 Crest = 0;
	GS->GetPlayerColorChoice(PC->SelectableTeamId, Colour, Pattern, Crest);
	const bool bSelected = PaletteIndex >= AResourceGameState::PlayerCrestBase
		? Pattern >= 0 && Crest == PaletteIndex - AResourceGameState::PlayerCrestBase
		: PaletteIndex >= AResourceGameState::PlayerColorPatternBase
		? Pattern == PaletteIndex - AResourceGameState::PlayerColorPatternBase
		: Colour == PaletteIndex;
	return FSlateColor(bSelected ? FLinearColor(0.92f, 0.95f, 1.f, 1.f) : FLinearColor::Transparent);
}

float UCheatWidget::GetVividnessValue() const
{
	if (DraggedVividness >= 0.f)
	{
		return DraggedVividness;
	}
	const AWidgetController* PC = GetLocalWidgetController();
	const AResourceGameState* GS = GetWorld() ? GetWorld()->GetGameState<AResourceGameState>() : nullptr;
	return PC && GS ? GS->GetTeamColorVividness(PC->SelectableTeamId) : 0.f;
}

TSharedRef<SWidget> UCheatWidget::BuildPlayerColorSection(const FSlateFontInfo& Font)
{
	const FSlateFontInfo SmallFont = FCoreStyle::GetDefaultFontStyle("Bold", FMath::Max(6, FontSize - 2));
	LoadedCrestAtlas = CrestAtlas.LoadSynchronous();
	CrestBrushes.Reset();

	// One choice button in its selection frame.
	auto MakeChoice = [this](int32 Index, const FLinearColor& Fill, const TSharedRef<SWidget>& Content)
	{
		return SNew(SBorder)
			.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
			.BorderBackgroundColor(TAttribute<FSlateColor>::Create(
				TAttribute<FSlateColor>::FGetter::CreateUObject(this, &UCheatWidget::GetChoiceFrameColor, Index)))
			.Padding(FMargin(2.f))
			[
				SNew(SButton)
				.ButtonColorAndOpacity(Fill)
				.ContentPadding(FMargin(2.f))
				.HAlign(HAlign_Center)
				.VAlign(VAlign_Center)
				.OnClicked_Lambda([this, Index]() { SetPlayerColor(Index); return FReply::Handled(); })
				[
					Content
				]
			];
	};
	auto MakeHeader = [this, &SmallFont](const FText& Text)
	{
		return SNew(STextBlock).Text(Text).Font(SmallFont).ColorAndOpacity(FSlateColor(AccentColor));
	};

	// Colours: the palette, 0 = none.
	TSharedRef<SUniformGridPanel> Colours = SNew(SUniformGridPanel).SlotPadding(FMargin(1.f));
	const TArray<FLinearColor>& Palette = AResourceGameState::GetPlayerColorPalette();
	for (int32 i = 0; i < Palette.Num(); ++i)
	{
		// The swatch is its own white brush in the colour - the button style would darken a tint.
		const FLinearColor Fill = i == 0 ? FLinearColor(0.08f, 0.09f, 0.1f, 1.f) : FLinearColor(Palette[i].R, Palette[i].G, Palette[i].B, 1.f);
		Colours->AddSlot(i % 5, i / 5)
		[
			MakeChoice(i, PanelColor, SNew(SBox).WidthOverride(22.f).HeightOverride(16.f)
				[
					SNew(SBorder)
					.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
					.BorderBackgroundColor(Fill)
					.HAlign(HAlign_Center)
					.VAlign(VAlign_Center)
					[
						SNew(STextBlock).Text(FText::FromString(i == 0 ? TEXT("-") : TEXT(""))).Font(SmallFont).ColorAndOpacity(FSlateColor(AccentColor))
					]
				])
		];
	}

	// Patterns: text buttons; crests: their picture from the atlas (4 x 2), the number without it.
	TSharedRef<SUniformGridPanel> Patterns = SNew(SUniformGridPanel).SlotPadding(FMargin(1.f));
	TSharedRef<SUniformGridPanel> Crests = SNew(SUniformGridPanel).SlotPadding(FMargin(1.f));
	for (int32 p = 0; p < AResourceGameState::NumPlayerColorPatterns; ++p)
	{
		Patterns->AddSlot(p % 4, p / 4)
		[
			MakeChoice(AResourceGameState::PlayerColorPatternBase + p, PanelColor, SNew(STextBlock)
				.Text(FText::FromString(AResourceGameState::GetPlayerColorPatternName(p)))
				.Font(SmallFont)
				.ColorAndOpacity(FSlateColor(AccentColor)))
		];
	}
	// Crests: "-" = none, then the crests; the crest is drawn on top of the pattern (clicking it again takes it off).
	for (int32 CrestSlot = 0; CrestSlot <= AResourceGameState::NumPlayerCrests; ++CrestSlot)
	{
		const int32 Index = AResourceGameState::PlayerCrestBase + CrestSlot;
		const int32 Crest = CrestSlot - 1;
		TSharedRef<SWidget> Content = SNew(STextBlock).Text(CrestSlot == 0 ? FText::FromString(TEXT("-")) : FText::AsNumber(CrestSlot))
			.Font(SmallFont).ColorAndOpacity(FSlateColor(AccentColor));
		if (CrestSlot > 0 && LoadedCrestAtlas)
		{
			TSharedPtr<FSlateBrush> Brush = MakeShared<FSlateBrush>();
			Brush->SetResourceObject(LoadedCrestAtlas);
			Brush->ImageSize = FVector2D(26.f, 26.f);
			const float U = (Crest % 4) * 0.25f;
			const float V = (Crest / 4) * 0.5f;
			Brush->SetUVRegion(FBox2f(FVector2f(U, V), FVector2f(U + 0.25f, V + 0.5f)));
			CrestBrushes.Add(Brush);
			Content = SNew(SImage).Image(Brush.Get()).ColorAndOpacity(FSlateColor(AccentColor));
		}
		Crests->AddSlot(CrestSlot % 4, CrestSlot / 4)
		[
			MakeChoice(Index, FLinearColor(0.f, 0.f, 0.f, 1.f), Content)
		];
	}

	// Glow colours (emissive): "-" = the material's own, then the hues - for Xeno the way to tell players apart.
	TSharedRef<SUniformGridPanel> Glows = SNew(SUniformGridPanel).SlotPadding(FMargin(1.f));
	const TArray<FLinearColor>& GlowPalette = AResourceGameState::GetPlayerEmissivePalette();
	for (int32 i = 0; i < GlowPalette.Num(); ++i)
	{
		const FLinearColor Fill = i == 0 ? FLinearColor(0.08f, 0.09f, 0.1f, 1.f) : FLinearColor(GlowPalette[i].R, GlowPalette[i].G, GlowPalette[i].B, 1.f);
		Glows->AddSlot(i % 5, i / 5)
		[
			MakeChoice(AResourceGameState::PlayerEmissiveBase + i, PanelColor, SNew(SBox).WidthOverride(22.f).HeightOverride(16.f)
				[
					SNew(SBorder)
					.BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
					.BorderBackgroundColor(Fill)
					.HAlign(HAlign_Center)
					.VAlign(VAlign_Center)
					[
						SNew(STextBlock).Text(FText::FromString(i == 0 ? TEXT("-") : TEXT(""))).Font(SmallFont).ColorAndOpacity(FSlateColor(AccentColor))
					]
				])
		];
	}

	// Vividness: pastel (left) .. strong (right); sent once on release (one server call, one repaint).
	TSharedRef<SWidget> Vividness = SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 4.f, 0.f)
		[
			SNew(STextBlock).Text(LOCTEXT("CheatVividLow", "Pastel")).Font(SmallFont).ColorAndOpacity(FSlateColor(AccentColor))
		]
		+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
		[
			SNew(SBox).MinDesiredWidth(90.f)
			[
				SNew(SSlider)
				.Value(TAttribute<float>::Create(TAttribute<float>::FGetter::CreateUObject(this, &UCheatWidget::GetVividnessValue)))
				.SliderBarColor(FSlateColor(AccentColor))
				.SliderHandleColor(FSlateColor(AccentColor))
				.OnValueChanged_Lambda([this](float Value) { DraggedVividness = Value; })
				.OnMouseCaptureEnd_Lambda([this]()
				{
					if (DraggedVividness >= 0.f)
					{
						SetPlayerColor(AResourceGameState::PlayerColorVividnessBase
							+ FMath::RoundToInt(DraggedVividness * AResourceGameState::PlayerColorVividnessSteps));
					}
					DraggedVividness = -1.f;
				})
			]
		]
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4.f, 0.f, 0.f, 0.f)
		[
			SNew(STextBlock).Text(LOCTEXT("CheatVividHigh", "Strong")).Font(SmallFont).ColorAndOpacity(FSlateColor(AccentColor))
		];

	return SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 6.f, 0.f, 2.f)[ MakeHeader(LOCTEXT("CheatGlow", "Emissive Colour")) ]
		+ SVerticalBox::Slot().AutoHeight()[ Glows ]
		+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 6.f, 0.f, 2.f)[ MakeHeader(LOCTEXT("CheatColour", "Player Colour")) ]
		+ SVerticalBox::Slot().AutoHeight()[ Colours ]
		+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 2.f, 0.f, 0.f)[ Vividness ]
		+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 6.f, 0.f, 2.f)[ MakeHeader(LOCTEXT("CheatPattern", "Pattern")) ]
		+ SVerticalBox::Slot().AutoHeight()[ Patterns ]
		+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 6.f, 0.f, 2.f)[ MakeHeader(LOCTEXT("CheatCrest", "Crest")) ]
		+ SVerticalBox::Slot().AutoHeight()[ Crests ];
}

FReply UCheatWidget::HandleFogClicked()
{
	ToggleFogOfWar();
	return FReply::Handled();
}

FText UCheatWidget::GetFogLabel() const
{
	const ACustomControllerBase* PC = Cast<ACustomControllerBase>(GetLocalWidgetController());
	return (PC && PC->bFogOfWarCheatDisabled) ? LOCTEXT("CheatFogOff", "Fog of War: off")
	                                          : LOCTEXT("CheatFogOn", "Fog of War: on");
}

FReply UCheatWidget::HandleToggleClicked()
{
	bPanelOpen = !bPanelOpen;
	return FReply::Handled();
}

FReply UCheatWidget::HandleFillClicked()
{
	FillResources();
	return FReply::Handled();
}

FReply UCheatWidget::HandleWinClicked()
{
	WinCurrentLevel();
	return FReply::Handled();
}

EVisibility UCheatWidget::GetPanelVisibility() const
{
	return bPanelOpen ? EVisibility::Visible : EVisibility::Collapsed;
}

FText UCheatWidget::GetToggleLabel() const
{
	// Nur der Pfeil, kein Beschriftungstext - Nutzerwunsch vom 24.09.2026 (Cheats). Mit ToggleTitle davor (Farben).
	const FText Arrow = bPanelOpen ? LOCTEXT("CheatClose", "▲") : LOCTEXT("CheatOpen", "▼");
	return ToggleTitle.IsEmpty() ? Arrow : FText::Format(LOCTEXT("CheatToggleTitled", "{0} {1}"), ToggleTitle, Arrow);
}

TSharedRef<SWidget> UCheatWidget::RebuildWidget()
{
	// The project switch hides only the cheats; the player colour rows stay. A widget left with nothing to show
	// is not built at all (no empty toggle button).
	const bool bCheatsHere = bShowCheats && GetDefault<UCheatWidget>()->bShowCheatWidget;
	if (!bCheatsHere && !bShowPlayerColors)
	{
		// An own collapsed box, not SNullWidget::NullWidget: the shared null widget never dies, and the widget
		// compiler then reports it as a leaked Slate widget of this UWidget.
		MyRoot = SNew(SVerticalBox).Visibility(EVisibility::Collapsed);
		return MyRoot.ToSharedRef();
	}
	bPanelOpen = bStartOpen;

	const FSlateFontInfo Font = FCoreStyle::GetDefaultFontStyle("Bold", FontSize);

	auto MacheKnopf = [this, Font](const TAttribute<FText>& Beschriftung, FOnClicked BeiKlick)
	{
		return SNew(SButton)
			.OnClicked(BeiKlick)
			.ButtonColorAndOpacity(PanelColor)
			.ContentPadding(FMargin(10.f, 5.f))
			.HAlign(HAlign_Center)
			[
				SNew(STextBlock)
				.Text(Beschriftung)
				.Font(Font)
				.ColorAndOpacity(FSlateColor(AccentColor))
			];
	};

	// Content of the fold-out panel: the cheats and/or the player colour rows (bShowCheats / bShowPlayerColors).
	TSharedPtr<SVerticalBox> PanelContent = SNew(SVerticalBox);
	if (bCheatsHere)
	{
		PanelContent->AddSlot().AutoHeight().Padding(0.f, 0.f, 0.f, 4.f)
		[
			MacheKnopf(LOCTEXT("CheatFill", "Fill Resources"), FOnClicked::CreateUObject(this, &UCheatWidget::HandleFillClicked))
		];
		PanelContent->AddSlot().AutoHeight().Padding(0.f, 0.f, 0.f, 4.f)
		[
			MacheKnopf(LOCTEXT("CheatWin", "Win Level"), FOnClicked::CreateUObject(this, &UCheatWidget::HandleWinClicked))
		];
		PanelContent->AddSlot().AutoHeight()
		[
			MacheKnopf(TAttribute<FText>::Create(TAttribute<FText>::FGetter::CreateUObject(this, &UCheatWidget::GetFogLabel)),
				FOnClicked::CreateUObject(this, &UCheatWidget::HandleFogClicked))
		];
	}
	if (bShowPlayerColors)
	{
		PanelContent->AddSlot().AutoHeight()
		[
			BuildPlayerColorSection(Font)
		];
	}

	MyRoot =
		SNew(SVerticalBox)

		// Der schmale Knopf, der immer sichtbar ist.
		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			SNew(SButton)
			.OnClicked(FOnClicked::CreateUObject(this, &UCheatWidget::HandleToggleClicked))
			.ButtonColorAndOpacity(PanelColor)
			.ContentPadding(FMargin(10.f, 4.f))
			.HAlign(HAlign_Center)
			[
				SNew(STextBlock)
				.Text(TAttribute<FText>::Create(
					TAttribute<FText>::FGetter::CreateUObject(this, &UCheatWidget::GetToggleLabel)))
				.Font(Font)
				.ColorAndOpacity(FSlateColor(AccentColor))
			]
		]

		// Das ausklappbare Panel.
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.f, 4.f, 0.f, 0.f)
		[
			SNew(SBorder)
			.BorderBackgroundColor(PanelColor)
			.Padding(FMargin(6.f))
			.Visibility(TAttribute<EVisibility>::Create(
				TAttribute<EVisibility>::FGetter::CreateUObject(this, &UCheatWidget::GetPanelVisibility)))
			[
				PanelContent.ToSharedRef()
			]
		];

	return MyRoot.ToSharedRef();
}

void UCheatWidget::ReleaseSlateResources(bool bReleaseChildren)
{
	Super::ReleaseSlateResources(bReleaseChildren);
	MyRoot.Reset();
	CrestBrushes.Reset();
}

#if WITH_EDITOR
const FText UCheatWidget::GetPaletteCategory()
{
	return LOCTEXT("CheatPalette", "RTSUnitTemplate");
}
#endif

#undef LOCTEXT_NAMESPACE
