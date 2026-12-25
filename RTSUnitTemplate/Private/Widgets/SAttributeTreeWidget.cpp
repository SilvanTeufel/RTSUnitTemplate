// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Widgets/SAttributeTreeWidget.h"
#include "Rendering/DrawElements.h"
#include "Styling/CoreStyle.h"
#include "Brushes/SlateRoundedBoxBrush.h"
#include "Brushes/SlateColorBrush.h"
#include "Fonts/FontMeasure.h"
#include "Framework/Application/SlateApplication.h"
#include "Widgets/SViewport.h"
#include "Widgets/SOverlay.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Images/SImage.h"
#include "Materials/MaterialInterface.h"

// Resolves the MakeBox tint for a panel brush.
//   TEXTURE / colour brushes: Slate multiplies the tint in (SlateElementPixelShader.usf:318,
//     "FinalColor = BaseColor * InVertex.Color"), so keep the legacy BrushTint * BackgroundColor. With
//     the default white brush that is White * BackgroundColor == BackgroundColor, i.e. byte-identical
//     to the pre-material behaviour - existing content needs no migration.
//   MATERIAL brushes: Slate NEVER multiplies the tint into a material. The material path outputs
//     GetMaterialEmissive/GetMaterialOpacity (SlateElementPixelShader.usf:245-251) and only offers the
//     tint to the graph as the VertexColor node (:194). Folding a near-black BackgroundColor in would
//     therefore not dim it, while BackgroundColor.A = 0 WOULD silently cull the whole draw - a material
//     you just assigned would vanish with no log. So a material honours only the brush's own Tint,
//     which defaults to White: renders as authored, never culled, and the Tint field stays live as the
//     material's VertexColor input (exactly how UImage behaves). To drive a material's colour, use
//     UAttributeTreeWidget::GetBackgroundDynamicMaterial() and set parameters.
static FLinearColor ResolveBrushTint(const FSlateBrush* Brush, const FLinearColor& InBackgroundColor, const FWidgetStyle& InWidgetStyle)
{
	const FLinearColor BrushTint = Brush->GetTint(InWidgetStyle);
	return (Cast<UMaterialInterface>(Brush->GetResourceObject()) != nullptr) ? BrushTint : (BrushTint * InBackgroundColor);
}

void SAttributeTreeWidget::Construct(const FArguments& InArgs)
{
	RingSpacing         = InArgs._RingSpacing;
	NodeRadius          = InArgs._NodeRadius;
	TooltipDelaySeconds = InArgs._TooltipDelaySeconds;
	LockedColor         = InArgs._LockedColor;
	AvailableColor      = InArgs._AvailableColor;
	PartialColor        = InArgs._PartialColor;
	FullColor           = InArgs._FullColor;
	LinkColor           = InArgs._LinkColor;
	RingColor           = InArgs._RingColor;
	TooltipTitleFontSize= InArgs._TooltipTitleFontSize;
	TooltipBodyFontSize = InArgs._TooltipBodyFontSize;
	TooltipMaxWidth     = InArgs._TooltipMaxWidth;
	TooltipPadding      = InArgs._TooltipPadding;
	TooltipIconSize     = InArgs._TooltipIconSize;
	TooltipIconGap      = InArgs._TooltipIconGap;
	BackgroundColor     = InArgs._BackgroundColor;
	bFillViewport       = InArgs._bFillViewport;

	// Plain fillable white box; the owned fallback used when the UMG wrapper supplies no brush.
	BackgroundBrush = FSlateColorBrush(FLinearColor::White);

	BackgroundBrushPtr = InArgs._BackgroundBrush;
	BorderBrushPtr     = InArgs._BorderBrush;
	BorderPadding      = InArgs._BorderPadding;

	OnGetNodePointsDelegate     = InArgs._OnGetNodePoints;
	OnGetAvailablePointsDelegate= InArgs._OnGetAvailablePoints;
	OnIsUnlockedDelegate        = InArgs._OnIsUnlocked;
	OnInvestDelegate            = InArgs._OnInvest;
	OnResetDelegate             = InArgs._OnReset;
	OnCloseDelegate             = InArgs._OnClose;
	CanCloseAttr                = InArgs._CanClose;

	NodeBackgroundBrush = FSlateRoundedBoxBrush(FLinearColor::White, NodeRadius, FVector2D(NodeRadius * 2.f, NodeRadius * 2.f));

	NodeFont  = FCoreStyle::GetDefaultFontStyle("Bold", InArgs._NodeFontSize);
	CountFont = FCoreStyle::GetDefaultFontStyle("Bold", InArgs._CountFontSize);
	BranchFont = FCoreStyle::GetDefaultFontStyle("Bold", FMath::Max(InArgs._NodeFontSize * 2, 16));

	SetCanTick(true);
	// Tick() is unreliable under Slate global invalidation; an active timer always runs.
	RegisterActiveTimer(0.f, FWidgetActiveTimerDelegate::CreateSP(this, &SAttributeTreeWidget::HandleActiveTimer));

	ChildSlot
	[
		SNew(SOverlay)
		.Visibility(EVisibility::HitTestInvisible)
		+ SOverlay::Slot()
		.HAlign(HAlign_Left)
		.VAlign(VAlign_Top)
		[
			SAssignNew(TooltipContainer, SBox)
			.Visibility(EVisibility::Collapsed)
			.MaxDesiredWidth(320.f)
			[
				SNew(SBorder)
				.BorderImage(FCoreStyle::Get().GetBrush("ToolPanel.GroupBorder"))
				.Padding(FMargin(8.f))
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot()
					.AutoHeight()
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot()
						.AutoWidth()
						.VAlign(VAlign_Center)
						.Padding(0.f, 0.f, 6.f, 0.f)
						[
							SAssignNew(TooltipIcon, SImage)
							.Image(&TooltipIconBrush)
						]
						+ SHorizontalBox::Slot()
						.AutoWidth()
						.VAlign(VAlign_Center)
						[
							SAssignNew(TooltipTitle, STextBlock)
							.Font(FCoreStyle::GetDefaultFontStyle("Bold", 11))
						]
					]
					+ SVerticalBox::Slot()
					.AutoHeight()
					.Padding(0.f, 4.f, 0.f, 0.f)
					[
						SAssignNew(TooltipBody, STextBlock)
						.AutoWrapText(true)
						.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
					]
					+ SVerticalBox::Slot()
					.AutoHeight()
					.Padding(0.f, 4.f, 0.f, 0.f)
					[
						SAssignNew(TooltipPoints, STextBlock)
						.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
						.ColorAndOpacity(FSlateColor(FLinearColor(0.7f, 0.9f, 1.f, 1.f)))
					]
				]
			]
		]
	];
}

void SAttributeTreeWidget::SetNodes(TArray<FAttributeTreeSlateNode> InNodes)
{
	Nodes = MoveTemp(InNodes);
	IdToIndex.Reset();
	MaxRing = 0;
	for (int32 i = 0; i < Nodes.Num(); ++i)
	{
		IdToIndex.Add(Nodes[i].Id, i);
		MaxRing = FMath::Max(MaxRing, Nodes[i].Ring);
	}

	// Branch sectors: circular mean of the node angles, then the spread on both sides of it
	// (a branch may straddle 0/360 degrees).
	Branches.Reset();
	TMap<int32, TArray<int32>> NodesPerBranch;
	for (int32 i = 0; i < Nodes.Num(); ++i)
	{
		if (Nodes[i].Branch != INDEX_NONE && Nodes[i].Ring > 0)
		{
			NodesPerBranch.FindOrAdd(Nodes[i].Branch).Add(i);
		}
	}
	NodesPerBranch.KeySort([](int32 A, int32 B) { return A < B; });
	for (const TPair<int32, TArray<int32>>& Pair : NodesPerBranch)
	{
		FVector2D Sum = FVector2D::ZeroVector;
		for (const int32 Index : Pair.Value)
		{
			const float A = FMath::DegreesToRadians(Nodes[Index].Angle);
			Sum += FVector2D(FMath::Sin(A), FMath::Cos(A));
		}
		FBranchInfo Info;
		Info.CenterAngle = FMath::RadiansToDegrees(FMath::Atan2(Sum.X, Sum.Y));
		Info.MinRing = TNumericLimits<int32>::Max();
		for (const int32 Index : Pair.Value)
		{
			const FAttributeTreeSlateNode& Node = Nodes[Index];
			const float Delta = FMath::FindDeltaAngleDegrees(Info.CenterAngle, Node.Angle);
			Info.MinDelta = FMath::Min(Info.MinDelta, Delta);
			Info.MaxDelta = FMath::Max(Info.MaxDelta, Delta);
			Info.MinRing = FMath::Min(Info.MinRing, Node.Ring);
			Info.MaxRing = FMath::Max(Info.MaxRing, Node.Ring);
			if (Info.Label.IsEmpty())
			{
				Info.Label = Node.BranchLabel;
				Info.Color = Node.BranchColor;
			}
		}
		Branches.Add(Info);
	}
	HoveredNodeIndex = INDEX_NONE;
	HoverElapsed = 0.f;
	PanOffset = FVector2D::ZeroVector;
	bIsPanning = false;
	if (TooltipContainer.IsValid())
	{
		TooltipContainer->SetVisibility(EVisibility::Collapsed);
	}
	Invalidate(EInvalidateWidgetReason::Layout);
}

void SAttributeTreeWidget::SetPanelStyle(const FSlateBrush* InBackgroundBrush, const FSlateBrush* InBorderBrush,
	const FLinearColor& InBackgroundColor, const FMargin& InBorderPadding)
{
	BackgroundBrushPtr = InBackgroundBrush;
	BorderBrushPtr     = InBorderBrush;
	BackgroundColor    = InBackgroundColor;
	BorderPadding      = InBorderPadding;
	// Paint, not Layout: none of these feed ComputeDesiredSize.
	Invalidate(EInvalidateWidgetReason::Paint);
}

int32 SAttributeTreeWidget::PaintPanelBorder(const FGeometry& AllottedGeometry, FSlateWindowElementList& OutDrawElements,
	int32 LayerId, const FWidgetStyle& InWidgetStyle) const
{
	// Frames the WIDGET RECT, never the ring: the ring pans with the mouse and its radius is
	// DataTable-driven, so a ring-tracking frame would slide off-screen while dragging and resize per
	// unit. Matches the Reset button's fixed-screen-space convention. "Screen frame" vs "panel frame"
	// needs no branch here - that is the hosting container's job (see bFillViewport).
	if (!BorderBrushPtr || BorderBrushPtr->DrawAs == ESlateBrushDrawType::NoDrawType)
	{
		return LayerId;
	}

	const FVector2D LocalSize = AllottedGeometry.GetLocalSize();
	const FVector2D Size(
		(float)LocalSize.X - BorderPadding.Left - BorderPadding.Right,
		(float)LocalSize.Y - BorderPadding.Top - BorderPadding.Bottom);
	if (Size.X <= 0.f || Size.Y <= 0.f)
	{
		return LayerId;
	}

	// Tinted with the border brush's own tint only - deliberately NOT multiplied by BackgroundColor, so
	// "frame only, no dim" (BackgroundColor.A = 0) keeps the frame. The two brushes gate independently.
	FSlateDrawElement::MakeBox(OutDrawElements, LayerId,
		AllottedGeometry.ToPaintGeometry(Size, FSlateLayoutTransform(1.f, FVector2D(BorderPadding.Left, BorderPadding.Top))),
		BorderBrushPtr, ESlateDrawEffect::None, BorderBrushPtr->GetTint(InWidgetStyle));
	return LayerId + 1;
}

FVector2D SAttributeTreeWidget::GetNodeLocalCenter(const FAttributeTreeSlateNode& Node, const FVector2D& LocalSize) const
{
	const FVector2D Center = LocalSize * 0.5f + PanOffset;
	const float R = (float)Node.Ring * RingSpacing;
	const float A = FMath::DegreesToRadians(Node.Angle);
	return Center + FVector2D(FMath::Sin(A), -FMath::Cos(A)) * R;
}

int32 SAttributeTreeWidget::HitTestNode(const FVector2D& LocalPos, const FVector2D& LocalSize) const
{
	const float HitRadiusSq = FMath::Square(NodeRadius + 2.f);
	for (int32 i = 0; i < Nodes.Num(); ++i)
	{
		const FVector2D C = GetNodeLocalCenter(Nodes[i], LocalSize);
		if (FVector2D::DistSquared(LocalPos, C) <= HitRadiusSq)
		{
			return i;
		}
	}
	return INDEX_NONE;
}

int32 SAttributeTreeWidget::GetNodePoints(FName Id) const
{
	return OnGetNodePointsDelegate.IsBound() ? OnGetNodePointsDelegate.Execute(Id) : 0;
}

FSlateRect SAttributeTreeWidget::ResetButtonRect(const FVector2D& LocalSize) const
{
	// Fixed screen-space button in the top-left corner (not affected by pan).
	const float W = 96.f, H = 26.f, M = 10.f;
	return FSlateRect(M, M, M + W, M + H);
}

FSlateRect SAttributeTreeWidget::CloseButtonRect(const FVector2D& LocalSize) const
{
	// Counterpart to ResetButtonRect, but top RIGHT - also fixed in screen space.
	const float W = 96.f, H = 26.f, M = 10.f;
	return FSlateRect(LocalSize.X - M - W, M, LocalSize.X - M, M + H);
}

FSlateRect SAttributeTreeWidget::BackToGameButtonRect(const FVector2D& LocalSize) const
{
	// Bottom right, much bigger than the small one at the top - see header comment in the header file.
	const float W = 240.f, H = 56.f, M = 24.f;
	return FSlateRect(LocalSize.X - M - W, LocalSize.Y - M - H, LocalSize.X - M, LocalSize.Y - M);
}

bool SAttributeTreeWidget::IsUnlocked(FName Id) const
{
	return OnIsUnlockedDelegate.IsBound() ? OnIsUnlockedDelegate.Execute(Id) : true;
}

FVector2D SAttributeTreeWidget::ComputeDesiredSize(float) const
{
	const float R = (float)FMath::Max(MaxRing, 1) * RingSpacing + NodeRadius + 12.f;
	FVector2D Desired(R * 2.f, R * 2.f);

	// Grow to at least the game-viewport size so the dimmed backdrop fills the screen and the ring
	// stays centred, no matter how the hosting container is sized. Only helps auto-sizing containers;
	// a fixed-size Canvas slot still wins, so set the container to fill for full coverage.
	if (bFillViewport && FSlateApplication::IsInitialized())
	{
		const TSharedPtr<SViewport> GameViewport = FSlateApplication::Get().GetGameViewport();
		if (GameViewport.IsValid())
		{
			const FVector2D VP = GameViewport->GetTickSpaceGeometry().GetLocalSize();
			Desired.X = FMath::Max(Desired.X, VP.X);
			Desired.Y = FMath::Max(Desired.Y, VP.Y);
		}
	}
	return Desired;
}

int32 SAttributeTreeWidget::OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect,
	FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const
{
	CachedGeometry = AllottedGeometry;
	const FVector2D LocalSize = AllottedGeometry.GetLocalSize();
	const FVector2D Center = LocalSize * 0.5f + PanOffset;
	const FPaintGeometry WholeGeom = AllottedGeometry.ToPaintGeometry();

	// --- Full-rect backdrop ---
	// PURELY VISUAL. Clicks are absorbed by this widget's Visibility (the hit-test grid entry is added
	// in the non-virtual SWidget::Paint, BEFORE OnPaint runs) plus OnMouseButtonDown returning Handled;
	// culling this box does NOT let clicks through to the game world. (An earlier comment here claimed
	// it did - that was wrong.) No alpha guard: MakeBox already culls NoDrawType, dead resource objects
	// and tint alpha below KINDA_SMALL_NUMBER itself, and a hand-rolled guard here would silently
	// delete a material whose BackgroundColor happens to be transparent.
	{
		const FSlateBrush* Bg = BackgroundBrushPtr ? BackgroundBrushPtr : &BackgroundBrush;
		FSlateDrawElement::MakeBox(OutDrawElements, LayerId, WholeGeom,
			Bg, ESlateDrawEffect::None, ResolveBrushTint(Bg, BackgroundColor, InWidgetStyle));
	}

	int32 Layer = LayerId + 1;

	// --- Header line: available points and grant tick -----------------------------------
	//
	// Neither was shown anywhere so far. OnGetAvailablePoints was wired, but never
	// queried - so you saw neither how many points you have nor that any
	// arrive at all. Exactly that was the impression "I get no points": they are granted
	// (ACameraControllerBase::GrantPeriodicTalentPoints, default every 60 s per unit), only
	// nobody showed it.
	if (OnGetAvailablePointsDelegate.IsBound() || OnGetHeaderTextDelegate.IsBound())
	{
		const TSharedRef<FSlateFontMeasure> MessService =
			FSlateApplication::Get().GetRenderer()->GetFontMeasureService();
		const FSlateFontInfo HeadFont = FCoreStyle::GetDefaultFontStyle("Bold", TooltipTitleFontSize);

		FString Head;
		if (OnGetHeaderTextDelegate.IsBound())
		{
			Head = OnGetHeaderTextDelegate.Execute();
		}
		else
		{
			Head = FString::Printf(TEXT("Points: %d"), OnGetAvailablePointsDelegate.Execute());
		}

		if (!Head.IsEmpty())
		{
			const FVector2D HeadMass = MessService->Measure(Head, HeadFont);

			// NEXT TO the reset button, not above it.
			//
			// Both sat in the upper left corner so far: the button at (10,10)-(106,36), the
			// header line at (12,10). So they overlapped completely - reported on
			// 10.09.2026. The start position now comes from ResetButtonRect itself, so that a
			// change of the button size cannot bring the overlap back.
			const FSlateRect ButtonArea = ResetButtonRect(LocalSize);
			const float SpacingDistance = 12.f;
			const FVector2D HeadPos(
				ButtonArea.Right + SpacingDistance,
				ButtonArea.Top + FMath::Max(0.f, (ButtonArea.GetSize().Y - HeadMass.Y) * 0.5f));

			// Dark backing so the line stays readable on any background.
			FSlateDrawElement::MakeBox(OutDrawElements, Layer,
				AllottedGeometry.ToPaintGeometry(HeadMass + FVector2D(16.f, 8.f),
					FSlateLayoutTransform(1.f, HeadPos - FVector2D(8.f, 4.f))),
				FCoreStyle::Get().GetBrush("WhiteBrush"), ESlateDrawEffect::None,
				FLinearColor(0.f, 0.f, 0.f, 0.55f));

			FSlateDrawElement::MakeText(OutDrawElements, Layer + 1,
				AllottedGeometry.ToPaintGeometry(HeadMass, FSlateLayoutTransform(1.f, HeadPos)),
				Head, HeadFont, ESlateDrawEffect::None, AvailableColor);

			Layer += 2;
		}
	}

	// --- 0. Empty-state placeholder ---
	if (Nodes.Num() == 0)
	{
		const int32 Segments = 72;
		const float R = RingSpacing;
		TArray<FVector2D> Points;
		Points.Reserve(Segments + 1);
		for (int32 s = 0; s <= Segments; ++s)
		{
			const float A = (2.f * PI * (float)s) / (float)Segments;
			Points.Add(Center + FVector2D(FMath::Sin(A), -FMath::Cos(A)) * R);
		}
		FSlateDrawElement::MakeLines(OutDrawElements, Layer, WholeGeom, Points, ESlateDrawEffect::None, AvailableColor, true, 2.f);

		const float Size = NodeRadius * 2.f;
		const FVector2D TopLeft = Center - FVector2D(NodeRadius, NodeRadius);
		FSlateDrawElement::MakeBox(OutDrawElements, Layer + 1,
			AllottedGeometry.ToPaintGeometry(FVector2D(Size, Size), FSlateLayoutTransform(1.f, TopLeft)),
			&NodeBackgroundBrush, ESlateDrawEffect::None, LockedColor);

		const TSharedRef<FSlateFontMeasure> FM = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();
		const FString Msg = TEXT("AttributeTree: kein DataTable zugewiesen");
		const FVector2D TextSize = FM->Measure(Msg, NodeFont);
		FSlateDrawElement::MakeText(OutDrawElements, Layer + 2,
			AllottedGeometry.ToPaintGeometry(TextSize, FSlateLayoutTransform(1.f, Center + FVector2D(-TextSize.X * 0.5f, NodeRadius + 6.f))),
			Msg, NodeFont, ESlateDrawEffect::None, FLinearColor::White);

		// The border must draw on this exit path too - "no unit selected" is exactly the state you sit
		// in while authoring the material. Returns Layer + 3 unchanged when no border is set.
		const int32 EmptyStateLayer = PaintPanelBorder(AllottedGeometry, OutDrawElements, Layer + 3, InWidgetStyle);
		return SCompoundWidget::OnPaint(Args, AllottedGeometry, MyCullingRect, OutDrawElements, EmptyStateLayer, InWidgetStyle, bParentEnabled);
	}

	// --- 1. Faint ring guide circles ---
	{
		const int32 Segments = 72;
		for (int32 Ring = 1; Ring <= MaxRing; ++Ring)
		{
			const float R = (float)Ring * RingSpacing;
			TArray<FVector2D> Points;
			Points.Reserve(Segments + 1);
			for (int32 s = 0; s <= Segments; ++s)
			{
				const float A = (2.f * PI * (float)s) / (float)Segments;
				Points.Add(Center + FVector2D(FMath::Sin(A), -FMath::Cos(A)) * R);
			}
			FSlateDrawElement::MakeLines(OutDrawElements, Layer, WholeGeom, Points, ESlateDrawEffect::None, RingColor, true, 1.5f);
		}
	}
	++Layer;

	// --- 1b. Branch marking (T0..T4): tinted ring guides inside each sector, an outer arc and a label ---
	if (Branches.Num() > 0)
	{
		const TSharedRef<FSlateFontMeasure> BranchFontMeasure = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();
		const float PadDegrees = 7.f;
		const float ArcRadius = (float)MaxRing * RingSpacing + NodeRadius + 18.f;
		auto Arc = [&Center](float Radius, float FromDeg, float ToDeg)
		{
			TArray<FVector2D> Points;
			const int32 Steps = FMath::Max(2, FMath::CeilToInt((ToDeg - FromDeg) / 3.f));
			for (int32 s = 0; s <= Steps; ++s)
			{
				const float A = FMath::DegreesToRadians(FMath::Lerp(FromDeg, ToDeg, (float)s / (float)Steps));
				Points.Add(Center + FVector2D(FMath::Sin(A), -FMath::Cos(A)) * Radius);
			}
			return Points;
		};
		for (const FBranchInfo& Branch : Branches)
		{
			const float From = Branch.CenterAngle + Branch.MinDelta - PadDegrees;
			const float To = Branch.CenterAngle + Branch.MaxDelta + PadDegrees;

			FLinearColor Guide = Branch.Color;
			Guide.A = 0.28f;
			for (int32 Ring = FMath::Max(1, Branch.MinRing); Ring <= Branch.MaxRing; ++Ring)
			{
				FSlateDrawElement::MakeLines(OutDrawElements, Layer, WholeGeom, Arc((float)Ring * RingSpacing, From, To),
					ESlateDrawEffect::None, Guide, true, 2.5f);
			}

			FLinearColor Band = Branch.Color;
			Band.A = 0.9f;
			FSlateDrawElement::MakeLines(OutDrawElements, Layer, WholeGeom, Arc(ArcRadius, From, To),
				ESlateDrawEffect::None, Band, true, 5.f);

			if (!Branch.Label.IsEmpty())
			{
				const FString LabelText = Branch.Label.ToString();
				const FVector2D TextSize = BranchFontMeasure->Measure(LabelText, BranchFont);
				const float A = FMath::DegreesToRadians(Branch.CenterAngle);
				const FVector2D Direction(FMath::Sin(A), -FMath::Cos(A));
				// Push the label out by half its extent along the direction so it never sits on the arc.
				const float Extent = FMath::Abs(Direction.X) * TextSize.X * 0.5f + FMath::Abs(Direction.Y) * TextSize.Y * 0.5f;
				const FVector2D LabelCenter = Center + Direction * (ArcRadius + 10.f + Extent);
				FSlateDrawElement::MakeText(OutDrawElements, Layer + 1,
					AllottedGeometry.ToPaintGeometry(TextSize, FSlateLayoutTransform(1.f, LabelCenter - TextSize * 0.5f)),
					LabelText, BranchFont, ESlateDrawEffect::None, Branch.Color);
			}
		}
		Layer += 2;
	}

	// --- 2. Links (child -> parent) ---
	{
		for (const FAttributeTreeSlateNode& Node : Nodes)
		{
			if (Node.PrevId.IsNone())
			{
				continue;
			}
			const int32* ParentIdx = IdToIndex.Find(Node.PrevId);
			if (!ParentIdx || !Nodes.IsValidIndex(*ParentIdx))
			{
				continue;
			}
			const FVector2D ChildC = GetNodeLocalCenter(Node, LocalSize);
			const FVector2D ParentC = GetNodeLocalCenter(Nodes[*ParentIdx], LocalSize);

			const int32 Pts = GetNodePoints(Node.Id);
			// Locked links carry a hint of the branch colour, so the path of each tier reads at a glance.
			FLinearColor C = Node.Branch != INDEX_NONE ? FMath::Lerp(LinkColor, Node.BranchColor, 0.45f) : LinkColor;
			C.A = 1.f;
			if (Pts >= FMath::Max(1, Node.MaxPoints)) { C = FullColor; }
			else if (IsUnlocked(Node.Id))            { C = C * 1.6f; C.A = 1.f; }

			TArray<FVector2D> Line;
			Line.Add(ParentC);
			Line.Add(ChildC);
			FSlateDrawElement::MakeLines(OutDrawElements, Layer, WholeGeom, Line, ESlateDrawEffect::None, C, true, 3.f);
		}
	}
	++Layer;

	// --- 3. Nodes ---
	const int32 NodeLayer = Layer;
	const int32 IconLayer = Layer + 1;
	const int32 TextLayer = Layer + 2;
	const TSharedRef<FSlateFontMeasure> FontMeasure = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();

	for (const FAttributeTreeSlateNode& Node : Nodes)
	{
		const FVector2D C = GetNodeLocalCenter(Node, LocalSize);
		const int32 Pts = GetNodePoints(Node.Id);
		const int32 MaxPts = FMath::Max(1, Node.MaxPoints);
		const bool bUnlocked = IsUnlocked(Node.Id);

		FLinearColor StateColor;
		if (!bUnlocked)            StateColor = LockedColor;
		else if (Pts <= 0)         StateColor = AvailableColor;
		else if (Pts >= MaxPts)    StateColor = FullColor;
		else                       StateColor = PartialColor;

		// Auto ability slot: pulsing gold halo, a bright gold ring and four orbiting sparks, so these nodes read as
		// the special ones at a glance (27.11.2026).
		if (Node.bAutoAbility)
		{
			const double T = FPlatformTime::Seconds();
			const float Pulse = 0.5f + 0.5f * FMath::Sin(float(T) * 3.2f);
			const FLinearColor Gold(1.f, 0.78f, 0.22f, 1.f);
			auto Circle = [&](float R, const FLinearColor& Col, float Thickness)
			{
				TArray<FVector2D> Pts;
				const int32 Seg = 48;
				Pts.Reserve(Seg + 1);
				for (int32 k = 0; k <= Seg; ++k)
				{
					const float A = 2.f * PI * float(k) / float(Seg);
					Pts.Add(C + FVector2D(FMath::Cos(A), FMath::Sin(A)) * R);
				}
				FSlateDrawElement::MakeLines(OutDrawElements, NodeLayer, AllottedGeometry.ToPaintGeometry(), Pts, ESlateDrawEffect::None, Col, true, Thickness);
			};
			// Soft glow: wide faint rings outside, getting stronger towards the node.
			for (int32 g = 0; g < 4; ++g)
			{
				const float R = NodeRadius + 4.f + g * 3.f + Pulse * 2.f;
				Circle(R, Gold * FLinearColor(1.f, 1.f, 1.f, (0.32f - g * 0.07f) * (0.55f + 0.45f * Pulse)), 3.f);
			}
			Circle(NodeRadius + 2.5f, Gold * FLinearColor(1.f, 1.f, 1.f, 0.85f + 0.15f * Pulse), 2.5f);
			// Orbiting sparks.
			const float Spin = float(T) * 1.4f;
			const float SparkR = NodeRadius + 7.f;
			for (int32 k = 0; k < 4; ++k)
			{
				const float A = Spin + k * HALF_PI;
				const FVector2D P = C + FVector2D(FMath::Cos(A), FMath::Sin(A)) * SparkR;
				const float SparkSize = 5.f;
				FSlateDrawElement::MakeBox(OutDrawElements, NodeLayer,
					AllottedGeometry.ToPaintGeometry(FVector2D(SparkSize, SparkSize), FSlateLayoutTransform(1.f, P - FVector2D(SparkSize * 0.5f))),
					FCoreStyle::Get().GetBrush("WhiteBrush"), ESlateDrawEffect::None, FLinearColor(1.f, 0.93f, 0.6f, 0.95f));
			}
		}

		// Outer rim (branch identity colour).
		{
			const float Size = NodeRadius * 2.f;
			const FVector2D TopLeft = C - FVector2D(NodeRadius, NodeRadius);
			FSlateDrawElement::MakeBox(OutDrawElements, NodeLayer,
				AllottedGeometry.ToPaintGeometry(FVector2D(Size, Size), FSlateLayoutTransform(1.f, TopLeft)),
				&NodeBackgroundBrush, ESlateDrawEffect::None, Node.BaseColor);
		}
		// Inner disc (state colour).
		{
			const float Inner = FMath::Max(4.f, NodeRadius - 3.f);
			const float Size = Inner * 2.f;
			const FVector2D TopLeft = C - FVector2D(Inner, Inner);
			FSlateDrawElement::MakeBox(OutDrawElements, NodeLayer,
				AllottedGeometry.ToPaintGeometry(FVector2D(Size, Size), FSlateLayoutTransform(1.f, TopLeft)),
				&NodeBackgroundBrush, ESlateDrawEffect::None, StateColor);
		}

		// Icon (dim when locked).
		if (Node.bHasIcon)
		{
			const float IconSize = FMath::Max(6.f, (NodeRadius - 6.f) * 2.f);
			const FVector2D TopLeft = C - FVector2D(IconSize * 0.5f, IconSize * 0.5f);
			const FLinearColor IconTint = bUnlocked ? FLinearColor::White : FLinearColor(0.5f, 0.5f, 0.5f, 0.7f);
			FSlateDrawElement::MakeBox(OutDrawElements, IconLayer,
				AllottedGeometry.ToPaintGeometry(FVector2D(IconSize, IconSize), FSlateLayoutTransform(1.f, TopLeft)),
				&Node.IconBrush, ESlateDrawEffect::None, IconTint);
		}

		// Points count "x/max".
		{
			const FString CountStr = FString::Printf(TEXT("%d/%d"), Pts, MaxPts);
			const FVector2D TextSize = FontMeasure->Measure(CountStr, CountFont);
			const FVector2D TextPos = C + FVector2D(-TextSize.X * 0.5f, NodeRadius - 2.f);
			FSlateDrawElement::MakeText(OutDrawElements, TextLayer,
				AllottedGeometry.ToPaintGeometry(TextSize, FSlateLayoutTransform(1.f, TextPos)),
				CountStr, CountFont, ESlateDrawEffect::None, FLinearColor::White);
		}
	}

	Layer = TextLayer + 1;

	// --- 3b. Reset button (fixed top-left, not panned) ---
	if (OnResetDelegate.IsBound())
	{
		const FSlateRect R = ResetButtonRect(LocalSize);
		const FVector2D BtnSize(R.GetSize().X, R.GetSize().Y);
		const FVector2D BtnTL(R.Left, R.Top);
		FSlateDrawElement::MakeBox(OutDrawElements, Layer,
			AllottedGeometry.ToPaintGeometry(BtnSize, FSlateLayoutTransform(1.f, BtnTL)),
			&NodeBackgroundBrush, ESlateDrawEffect::None, FLinearColor(0.55f, 0.16f, 0.16f, 0.95f));

		const TSharedRef<FSlateFontMeasure> FM = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();
		const FString Msg = NSLOCTEXT("AttributeTree", "Reset", "Reset").ToString();
		const FVector2D TS = FM->Measure(Msg, NodeFont);
		FSlateDrawElement::MakeText(OutDrawElements, Layer + 1,
			AllottedGeometry.ToPaintGeometry(TS, FSlateLayoutTransform(1.f, FVector2D(R.Left + (BtnSize.X - TS.X) * 0.5f, R.Top + (BtnSize.Y - TS.Y) * 0.5f))),
			Msg, NodeFont, ESlateDrawEffect::None, FLinearColor::White);
		Layer += 2;
	}

	// --- 3b2. Close button (fixed top right, does not move when panning) ---
	if (ShowsClose())
	{
		const FSlateRect R = CloseButtonRect(LocalSize);
		const FVector2D BtnSize(R.GetSize().X, R.GetSize().Y);
		const FVector2D BtnTL(R.Left, R.Top);
		FSlateDrawElement::MakeBox(OutDrawElements, Layer,
			AllottedGeometry.ToPaintGeometry(BtnSize, FSlateLayoutTransform(1.f, BtnTL)),
			&NodeBackgroundBrush, ESlateDrawEffect::None, FLinearColor(0.05f, 0.26f, 0.30f, 0.95f));

		const TSharedRef<FSlateFontMeasure> FM = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();
		const FString Msg = NSLOCTEXT("AttributeTree", "Close", "Close").ToString();
		const FVector2D TS = FM->Measure(Msg, NodeFont);
		FSlateDrawElement::MakeText(OutDrawElements, Layer + 1,
			AllottedGeometry.ToPaintGeometry(TS, FSlateLayoutTransform(1.f, FVector2D(R.Left + (BtnSize.X - TS.X) * 0.5f, R.Top + (BtnSize.Y - TS.Y) * 0.5f))),
			Msg, NodeFont, ESlateDrawEffect::None, FLinearColor::White);
		Layer += 2;
	}

	// --- 3b3. Big "Back to Game" button, fixed bottom right ---
	if (ShowsClose())
	{
		const FSlateRect R = BackToGameButtonRect(LocalSize);
		const FVector2D BtnSize(R.GetSize().X, R.GetSize().Y);
		const FVector2D BtnTL(R.Left, R.Top);
		FSlateDrawElement::MakeBox(OutDrawElements, Layer,
			AllottedGeometry.ToPaintGeometry(BtnSize, FSlateLayoutTransform(1.f, BtnTL)),
			&NodeBackgroundBrush, ESlateDrawEffect::None, FLinearColor(0.07f, 0.34f, 0.40f, 0.98f));

		const TSharedRef<FSlateFontMeasure> FM = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();
		const FString Msg = NSLOCTEXT("AttributeTree", "BackToGame", "Back to Game").ToString();

		// Bigger font than on the small button - it should be readable from a distance.
		FSlateFontInfo BigFont = NodeFont;
		BigFont.Size = FMath::Max(NodeFont.Size + 6, 16);

		const FVector2D TS = FM->Measure(Msg, BigFont);
		FSlateDrawElement::MakeText(OutDrawElements, Layer + 1,
			AllottedGeometry.ToPaintGeometry(TS, FSlateLayoutTransform(1.f,
				FVector2D(R.Left + (BtnSize.X - TS.X) * 0.5f, R.Top + (BtnSize.Y - TS.Y) * 0.5f))),
			Msg, BigFont, ESlateDrawEffect::None, FLinearColor::White);
		Layer += 2;
	}

	// --- 3c. Optional border frame (over the tree, under the tooltip) ---
	Layer = PaintPanelBorder(AllottedGeometry, OutDrawElements, Layer, InWidgetStyle);

	// --- 4. Hover tooltip (drawn directly, on top) ---
	PaintNodeTooltip(AllottedGeometry, OutDrawElements, Layer);
	Layer += 8;

	return SCompoundWidget::OnPaint(Args, AllottedGeometry, MyCullingRect, OutDrawElements, Layer, InWidgetStyle, bParentEnabled);
}

void SAttributeTreeWidget::Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime)
{
	SCompoundWidget::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);
	// Hover timing is driven by HandleActiveTimer (Tick can be skipped under invalidation).
}

EActiveTimerReturnType SAttributeTreeWidget::HandleActiveTimer(double InCurrentTime, float InDeltaTime)
{
	// Accumulate hover time against the node set by OnMouseMove, then repaint (drives the tooltip
	// reliably even when Tick is skipped under Slate global invalidation).
	if (!bIsPanning && Nodes.IsValidIndex(HoveredNodeIndex))
	{
		HoverElapsed += InDeltaTime;
	}
	Invalidate(EInvalidateWidgetReason::Paint);
	return EActiveTimerReturnType::Continue;
}

static TArray<FString> WrapTooltipText(const FString& Text, const FSlateFontInfo& Font, float MaxWidth, const TSharedRef<FSlateFontMeasure>& FM)
{
	TArray<FString> Lines;
	TArray<FString> Paras;
	Text.ParseIntoArray(Paras, TEXT("\n"), false);
	for (const FString& Para : Paras)
	{
		TArray<FString> Words;
		Para.ParseIntoArray(Words, TEXT(" "), true);
		if (Words.Num() == 0) { Lines.Add(TEXT("")); continue; }
		FString Cur;
		for (const FString& W : Words)
		{
			const FString Test = Cur.IsEmpty() ? W : Cur + TEXT(" ") + W;
			if (FM->Measure(Test, Font).X <= MaxWidth) { Cur = Test; }
			else { if (!Cur.IsEmpty()) { Lines.Add(Cur); } Cur = W; }
		}
		Lines.Add(Cur);
	}
	return Lines;
}

void SAttributeTreeWidget::PaintNodeTooltip(const FGeometry& AllottedGeometry, FSlateWindowElementList& OutDrawElements, int32 LayerId) const
{
	if (!Nodes.IsValidIndex(HoveredNodeIndex) || HoverElapsed < TooltipDelaySeconds)
	{
		return;
	}
	const FAttributeTreeSlateNode& Node = Nodes[HoveredNodeIndex];
	const TSharedRef<FSlateFontMeasure> FM = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();
	const FSlateFontInfo TitleFont = FCoreStyle::GetDefaultFontStyle("Bold", TooltipTitleFontSize);
	const FSlateFontInfo BodyFont  = FCoreStyle::GetDefaultFontStyle("Regular", TooltipBodyFontSize);

	const float Pad = TooltipPadding;
	const float MaxTextW = TooltipMaxWidth;
	const float IconSz  = Node.bHasIcon ? TooltipIconSize : 0.f;
	const float IconGap = Node.bHasIcon ? TooltipIconGap : 0.f;

	const FString Title  = (Node.ToolTipTitle.IsEmpty() ? Node.DisplayName : Node.ToolTipTitle).ToString();
	const FString Points = FString::Printf(TEXT("Points: %d / %d"), GetNodePoints(Node.Id), FMath::Max(1, Node.MaxPoints));
	const TArray<FString> BodyLines = Node.ToolTipText.IsEmpty() ? TArray<FString>() : WrapTooltipText(Node.ToolTipText.ToString(), BodyFont, MaxTextW, FM);

	const FVector2D TitleSz  = FM->Measure(Title, TitleFont);
	const FVector2D PointsSz = FM->Measure(Points, BodyFont);
	const float BodyLineH = (float)FM->GetMaxCharacterHeight(BodyFont) + 2.f;
	float TextW = FMath::Max((float)TitleSz.X, (float)PointsSz.X);
	for (const FString& L : BodyLines) { TextW = FMath::Max(TextW, (float)FM->Measure(L, BodyFont).X); }
	TextW = FMath::Min(TextW, MaxTextW);

	const float HeaderH = FMath::Max((float)TitleSz.Y, IconSz);
	const float BoxW = Pad * 2.f + IconSz + IconGap + TextW;
	const float BoxH = Pad * 2.f + HeaderH + (BodyLines.Num() > 0 ? (6.f + BodyLines.Num() * BodyLineH) : 0.f) + 6.f + (float)PointsSz.Y;

	const FVector2D Size = AllottedGeometry.GetLocalSize();
	FVector2D Pos = LocalMousePos + FVector2D(18.f, 18.f);
	Pos.X = FMath::Clamp(Pos.X, 2.f, FMath::Max(2.f, Size.X - BoxW - 2.f));
	Pos.Y = FMath::Clamp(Pos.Y, 2.f, FMath::Max(2.f, Size.Y - BoxH - 2.f));

	FSlateDrawElement::MakeBox(OutDrawElements, LayerId,
		AllottedGeometry.ToPaintGeometry(FVector2D(BoxW, BoxH), FSlateLayoutTransform(1.f, Pos)),
		&NodeBackgroundBrush, ESlateDrawEffect::None, FLinearColor(0.03f, 0.03f, 0.05f, 0.97f));
	FSlateDrawElement::MakeBox(OutDrawElements, LayerId + 1,
		AllottedGeometry.ToPaintGeometry(FVector2D(4.f, BoxH), FSlateLayoutTransform(1.f, Pos)),
		&NodeBackgroundBrush, ESlateDrawEffect::None, Node.BaseColor);

	const float CurX = Pos.X + Pad;
	float CurY = Pos.Y + Pad;
	if (Node.bHasIcon)
	{
		FSlateDrawElement::MakeBox(OutDrawElements, LayerId + 2,
			AllottedGeometry.ToPaintGeometry(FVector2D(IconSz, IconSz), FSlateLayoutTransform(1.f, FVector2D(CurX, CurY))),
			&Node.IconBrush, ESlateDrawEffect::None, FLinearColor::White);
	}
	FSlateDrawElement::MakeText(OutDrawElements, LayerId + 2,
		AllottedGeometry.ToPaintGeometry(TitleSz, FSlateLayoutTransform(1.f, FVector2D(CurX + IconSz + IconGap, CurY + (HeaderH - TitleSz.Y) * 0.5f))),
		Title, TitleFont, ESlateDrawEffect::None, FLinearColor::White);
	CurY += HeaderH + (BodyLines.Num() > 0 ? 6.f : 0.f);
	for (const FString& L : BodyLines)
	{
		FSlateDrawElement::MakeText(OutDrawElements, LayerId + 2,
			AllottedGeometry.ToPaintGeometry(FVector2D(TextW, BodyLineH), FSlateLayoutTransform(1.f, FVector2D(Pos.X + Pad, CurY))),
			L, BodyFont, ESlateDrawEffect::None, FLinearColor(0.85f, 0.85f, 0.88f, 1.f));
		CurY += BodyLineH;
	}
	CurY += 6.f;
	FSlateDrawElement::MakeText(OutDrawElements, LayerId + 2,
		AllottedGeometry.ToPaintGeometry(PointsSz, FSlateLayoutTransform(1.f, FVector2D(Pos.X + Pad, CurY))),
		Points, BodyFont, ESlateDrawEffect::None, FLinearColor(0.55f, 0.8f, 1.f, 1.f));
}

void SAttributeTreeWidget::RefreshTooltip()
{
	if (!TooltipContainer.IsValid())
	{
		return;
	}

	if (!Nodes.IsValidIndex(HoveredNodeIndex) || HoverElapsed < TooltipDelaySeconds)
	{
		TooltipContainer->SetVisibility(EVisibility::Collapsed);
		return;
	}

	const FAttributeTreeSlateNode& Node = Nodes[HoveredNodeIndex];

	if (TooltipTitle.IsValid())
	{
		const FText Title = Node.ToolTipTitle.IsEmpty() ? Node.DisplayName : Node.ToolTipTitle;
		TooltipTitle->SetText(Title);
	}
	if (TooltipBody.IsValid())
	{
		TooltipBody->SetText(Node.ToolTipText);
		TooltipBody->SetVisibility(Node.ToolTipText.IsEmpty() ? EVisibility::Collapsed : EVisibility::HitTestInvisible);
	}
	if (TooltipPoints.IsValid())
	{
		const int32 Pts = GetNodePoints(Node.Id);
		TooltipPoints->SetText(FText::Format(NSLOCTEXT("AttributeTree", "Points", "Points: {0} / {1}"), FText::AsNumber(Pts), FText::AsNumber(FMath::Max(1, Node.MaxPoints))));
	}
	if (TooltipIcon.IsValid())
	{
		if (Node.bHasIcon)
		{
			TooltipIconBrush = Node.IconBrush;
			TooltipIconBrush.ImageSize = FVector2D(28.f, 28.f);
			TooltipIcon->SetVisibility(EVisibility::HitTestInvisible);
		}
		else
		{
			TooltipIcon->SetVisibility(EVisibility::Collapsed);
		}
	}

	TooltipContainer->SetRenderTransform(FSlateRenderTransform(FVector2f((float)LocalMousePos.X + 18.f, (float)LocalMousePos.Y + 18.f)));
	TooltipContainer->SetVisibility(EVisibility::HitTestInvisible);
}

FReply SAttributeTreeWidget::OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	if (MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton)
	{
		const FVector2D Local = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());

		// The big back button bottom right - same effect as the small one at the top.
		if (ShowsClose() && BackToGameButtonRect(MyGeometry.GetLocalSize()).ContainsPoint(Local))
		{
			OnCloseDelegate.Execute();
			return FReply::Handled();
		}

		// Close button (fixed top right) takes precedence over nodes and panning, like Reset.
		if (ShowsClose() && CloseButtonRect(MyGeometry.GetLocalSize()).ContainsPoint(Local))
		{
			OnCloseDelegate.Execute();
			return FReply::Handled();
		}

		// Reset button (fixed top-left) takes priority over nodes/pan.
		if (OnResetDelegate.IsBound() && ResetButtonRect(MyGeometry.GetLocalSize()).ContainsPoint(Local))
		{
			OnResetDelegate.Execute();
			return FReply::Handled();
		}

		const int32 Idx = HitTestNode(Local, MyGeometry.GetLocalSize());
		if (Nodes.IsValidIndex(Idx))
		{
			OnInvestDelegate.ExecuteIfBound(Nodes[Idx].Id);
			return FReply::Handled();
		}

		// Empty space -> start dragging (pan) the whole tree.
		bIsPanning = true;
		PanMouseStart = Local;
		PanOffsetStart = PanOffset;
		HoveredNodeIndex = INDEX_NONE;
		if (TooltipContainer.IsValid())
		{
			TooltipContainer->SetVisibility(EVisibility::Collapsed);
		}
		return FReply::Handled().CaptureMouse(SharedThis(this));
	}
	return FReply::Unhandled();
}

FReply SAttributeTreeWidget::OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	if (bIsPanning && MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton)
	{
		bIsPanning = false;
		return FReply::Handled().ReleaseMouseCapture();
	}
	return FReply::Unhandled();
}

FReply SAttributeTreeWidget::OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	LocalMousePos = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
	if (bIsPanning)
	{
		PanOffset = PanOffsetStart + (LocalMousePos - PanMouseStart);
		return FReply::Handled();
	}
	const int32 Idx = HitTestNode(LocalMousePos, MyGeometry.GetLocalSize());
	if (Idx != HoveredNodeIndex)
	{
		HoveredNodeIndex = Idx;
		HoverElapsed = 0.f;
	}
	return FReply::Unhandled();
}

void SAttributeTreeWidget::OnMouseLeave(const FPointerEvent& MouseEvent)
{
	SCompoundWidget::OnMouseLeave(MouseEvent);
	HoveredNodeIndex = INDEX_NONE;
	HoverElapsed = 0.f;
	if (TooltipContainer.IsValid())
	{
		TooltipContainer->SetVisibility(EVisibility::Collapsed);
	}
}
