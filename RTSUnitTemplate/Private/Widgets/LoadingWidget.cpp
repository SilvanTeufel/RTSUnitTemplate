// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Widgets/LoadingWidget.h"
#include "Components/ProgressBar.h"
#include "Components/Button.h"
#include "Blueprint/WidgetTree.h"
#include "Framework/Application/SlateApplication.h"
#include "Brushes/SlateRoundedBoxBrush.h"
#include "Kismet/GameplayStatics.h"

#include "GameFramework/GameStateBase.h"
#include "Components/Image.h"
#include "Components/CanvasPanelSlot.h"
#include "Components/PanelWidget.h"
#include "Brushes/SlateColorBrush.h"

void ULoadingWidget::SetupLoadingWidget(float InTotalDuration, float InServerWorldTimeStart)
{
	TotalDuration = InTotalDuration;
	ServerWorldTimeStart = InServerWorldTimeStart;
}

void ULoadingWidget::NativeConstruct()
{
	Super::NativeConstruct();
	if (bKeepButtonsResponsive && WidgetTree)
	{
		WidgetTree->ForEachWidget([](UWidget* Widget)
		{
			if (UButton* Button = Cast<UButton>(Widget))
			{
				Button->SetClickMethod(EButtonClickMethod::MouseDown);
				Button->SetTouchMethod(EButtonTouchMethod::DownAndUp);
			}
		});
		if (APlayerController* PC = GetOwningPlayer())
		{
			PC->SetShowMouseCursor(true);
		}
	}
	if (!bStyleLoadingBar || !LoadingBar)
	{
		return;
	}
	// Dark glass with a thin frame in the HUD's cyan, the fill a glowing strip inset by the frame.
	FProgressBarStyle Style = LoadingBar->GetWidgetStyle();
	Style.SetBackgroundImage(FSlateRoundedBoxBrush(BarBackgroundColor, 3.f, BarFrameColor, 1.5f));
	FSlateRoundedBoxBrush Fill(BarFillColor, 2.f, FLinearColor(0.75f, 0.97f, 1.f, 0.9f), 1.f);
	Fill.Margin = FMargin(0.f);
	Style.SetFillImage(Fill);
	Style.SetMarqueeImage(Fill);
	LoadingBar->SetWidgetStyle(Style);
	LoadingBar->SetFillColorAndOpacity(FLinearColor::White);
	LoadingBar->SetBorderPadding(FVector2D(3.f, 3.f));
}

void ULoadingWidget::UpdateBackgroundLetterbox(const FVector2D& Size)
{
	UCanvasPanelSlot* CanvasSlot = BackgroundImage ? Cast<UCanvasPanelSlot>(BackgroundImage->Slot) : nullptr;
	if (!CanvasSlot || Size.X <= 1.f || Size.Y <= 1.f || Size.Equals(LastLetterboxSize, 0.5f))
	{
		return;
	}
	LastLetterboxSize = Size;
	FSlateBrush Brush = BackgroundImage->GetBrush();
	if (!bBackgroundCaptured)
	{
		OriginalBackgroundLayout = CanvasSlot->GetLayout();
		OriginalBackgroundUV = Brush.GetUVRegion();
		bBackgroundCaptured = true;
	}

	const float Aspect = Size.X / Size.Y;
	const float ImageAspect = Brush.ImageSize.Y > 0.f ? Brush.ImageSize.X / Brush.ImageSize.Y : Aspect;
	const bool bWanted = MaxBackgroundAspect > 0.f && Aspect > MaxBackgroundAspect + 0.01f;
	if (bWanted)
	{
		// The picture in a centred MaxBackgroundAspect box, full height; the part outside that box is cut by UV
		// (no clipping container needed). The black bars are LetterboxBackdrop behind it.
		const FVector2D Box(Size.Y * MaxBackgroundAspect, Size.Y);
		float U = 1.f, V = 1.f;
		if (ImageAspect > MaxBackgroundAspect)
		{
			U = MaxBackgroundAspect / ImageAspect;
		}
		else
		{
			V = ImageAspect / MaxBackgroundAspect;
		}
		Brush.SetUVRegion(FBox2f(FVector2f(0.5f - U * 0.5f, 0.5f - V * 0.5f), FVector2f(0.5f + U * 0.5f, 0.5f + V * 0.5f)));
		BackgroundImage->SetBrush(Brush);
		FAnchorData Layout;
		Layout.Anchors = FAnchors(0.5f, 0.5f);
		Layout.Alignment = FVector2D(0.5f, 0.5f);
		Layout.Offsets = FMargin(0.f, 0.f, Box.X, Box.Y);
		CanvasSlot->SetLayout(Layout);
		bLetterboxActive = true;

		// The bars: LetterboxBackdrop lies behind the picture in the widget's tree.
		if (LetterboxBackdrop)
		{
			LetterboxBackdrop->SetVisibility(ESlateVisibility::HitTestInvisible);
		}
	}
	else if (bLetterboxActive)
	{
		Brush.SetUVRegion(OriginalBackgroundUV);
		BackgroundImage->SetBrush(Brush);
		CanvasSlot->SetLayout(OriginalBackgroundLayout);
		bLetterboxActive = false;
		if (LetterboxBackdrop)
		{
			LetterboxBackdrop->SetVisibility(ESlateVisibility::Collapsed);
		}
	}
}

void ULoadingWidget::NativeTick(const FGeometry& MyGeometry, float InDeltaTime)
{
	Super::NativeTick(MyGeometry, InDeltaTime);
	UpdateBackgroundLetterbox(MyGeometry.GetLocalSize());

	// A capture held by the game viewport swallows every click on the buttons. With no mouse button
	// down nothing needs it any more, so hand it back (checked a few times per second).
	CaptureCheckTime += InDeltaTime;
	if (bKeepButtonsResponsive && CaptureCheckTime >= 0.2f && FSlateApplication::IsInitialized())
	{
		CaptureCheckTime = 0.f;
		FSlateApplication& Slate = FSlateApplication::Get();
		if (Slate.GetPressedMouseButtons().Num() == 0 && Slate.HasAnyMouseCaptor())
		{
			Slate.ReleaseAllPointerCapture();
		}
	}

	if (TotalDuration > 0.f)
	{
		float CurrentServerTime = 0.f;
		if (GetWorld() && GetWorld()->GetGameState())
		{
			CurrentServerTime = GetWorld()->GetGameState()->GetServerWorldTimeSeconds();
		}

		float Elapsed = CurrentServerTime - ServerWorldTimeStart;
		float Progress = FMath::Clamp(Elapsed / TotalDuration, 0.f, 1.f);

		if (LoadingBar)
		{
			LoadingBar->SetPercent(Progress);
		}

		if (Elapsed >= TotalDuration)
		{
			RemoveFromParent();
		}
	}
}
