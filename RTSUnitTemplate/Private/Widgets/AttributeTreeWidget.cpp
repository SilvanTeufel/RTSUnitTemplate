// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Widgets/AttributeTreeWidget.h"
#include "Core/RTSLog.h"
#include "GameStates/UpgradeGameState.h"
#include "EngineUtils.h"
#include "Widgets/SAttributeTreeWidget.h"
#include "Characters/Unit/LevelUnit.h"
#include "Characters/Camera/ExtendedCameraBase.h"
#include "Engine/DataTable.h"
#include "Engine/Texture2D.h"
#include "GameFramework/PlayerController.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "Kismet/GameplayStatics.h"
#include "Brushes/SlateColorBrush.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "GAS/AutoAbility.h"

// A Slate brush material MUST have Material Domain = "User Interface". This is enforced only at shader
// permutation level (the Slate material shaders compile solely for MD_UI) and FSlateBrush's own ensure
// checks the CLASS only - so a Surface-domain material sails through, finds no shader, and draws
// NOTHING: no crash, no checkerboard, no log, indistinguishable from "no material set". That is
// undiagnosable in the Details panel, hence this guard.
// IsUIMaterial() is virtual on UMaterialInterface and UMaterialInstance forwards it to Parent, so this
// is correct for UMaterial, material instances and MIDs alike.
static void WarnIfNotUIMaterial(const FSlateBrush& Brush, const TCHAR* PropName, const UObject* Owner)
{
	if (UMaterialInterface* Mat = Cast<UMaterialInterface>(Brush.GetResourceObject()))
	{
	}
}

UAttributeTreeWidget::UAttributeTreeWidget()
{
	// Byte-identical to the brush the SWidget used to hard-code: DrawAs=Image, ImageType=NoImage,
	// Margin=0, TintColor=White. White * BackgroundColor == BackgroundColor, so existing content
	// renders exactly as before.
	BackgroundBrush = FSlateColorBrush(FLinearColor::White);
	// Non-zero base size so a later flip to Draw As = Box 9-slices sensibly. Inert for the default: the
	// 9-quad path is gated on DrawType != Image && Margin != 0, and tiling is NoTile.
	BackgroundBrush.ImageSize = FVector2f(64.f, 64.f);

	// No border until opted in -> preserves today's look exactly. Must be set explicitly: FSlateBrush's
	// default ctor is DrawAs=Image / ImageSize 32x32, which would paint an opaque white box over every
	// existing tree on first run.
	BorderBrush.DrawAs = ESlateBrushDrawType::NoDrawType;
	BorderBrush.TintColor = FSlateColor(FLinearColor::White);
	// Ready-to-use 9-slice: for a MATERIAL, ImageSize is the ONLY size source (no texture to measure)
	// and corners = ImageSize * Margin. At the engine's 32x32 default a large frame would get 8px
	// corners and read as "the border is broken"; at ImageSize 0 they collapse entirely.
	BorderBrush.ImageSize = FVector2f(256.f, 256.f);
	BorderBrush.Margin = FMargin(0.25f);
}

TSharedRef<SWidget> UAttributeTreeWidget::RebuildWidget()
{
	MyTree = SNew(SAttributeTreeWidget)
		.RingSpacing(RingSpacing)
		.NodeRadius(NodeRadius)
		.TooltipDelaySeconds(TooltipDelaySeconds)
		.LockedColor(LockedColor)
		.AvailableColor(AvailableColor)
		.PartialColor(PartialColor)
		.FullColor(FullColor)
		.LinkColor(LinkColor)
		.RingColor(RingColor)
		.BackgroundColor(BackgroundColor)
		.bFillViewport(bFillViewport)
		// Address of this UObject's own UPROPERTY - the UBorder pattern verbatim. Never a temporary:
		// the UPROPERTY is the GC anchor for whatever material/texture the brush holds.
		.BackgroundBrush(&BackgroundBrush)
		.BorderBrush(&BorderBrush)
		.BorderPadding(BorderPadding)
		.NodeFontSize(NodeFontSize)
		.CountFontSize(CountFontSize)
		.TooltipTitleFontSize(TooltipTitleFontSize)
		.TooltipBodyFontSize(TooltipBodyFontSize)
		.TooltipMaxWidth(TooltipMaxWidth)
		.TooltipPadding(TooltipPadding)
		.TooltipIconSize(TooltipIconSize)
		.TooltipIconGap(TooltipIconGap)
		.OnGetNodePoints(FAttrTreeGetNodePoints::CreateUObject(this, &UAttributeTreeWidget::HandleGetNodePoints))
		.OnGetAvailablePoints(FAttrTreeGetAvailablePoints::CreateUObject(this, &UAttributeTreeWidget::HandleGetAvailablePoints))
		.OnGetHeaderText(FAttrTreeGetHeaderText::CreateUObject(this, &UAttributeTreeWidget::HandleGetHeaderText))
		.OnIsUnlocked(FAttrTreeIsUnlocked::CreateUObject(this, &UAttributeTreeWidget::HandleIsUnlocked))
		.OnInvest(FAttrTreeOnInvest::CreateUObject(this, &UAttributeTreeWidget::HandleInvest))
		.OnReset(FAttrTreeOnReset::CreateUObject(this, &UAttributeTreeWidget::HandleReset))
		.OnClose(FAttrTreeOnClose::CreateUObject(this, &UAttributeTreeWidget::HandleClose))
		.CanClose_UObject(this, &UAttributeTreeWidget::HandleCanClose);

	RefreshNodes();
	return MyTree.ToSharedRef();
}

void UAttributeTreeWidget::ReleaseSlateResources(bool bReleaseChildren)
{
	// Null the borrowed brush pointers BEFORE dropping our reference. Reached from UVisual::BeginDestroy,
	// i.e. while this UObject's brush memory is still fully valid. If anything else still holds a shared
	// ref to the SWidget it now paints its own fallback instead of reading freed UObject memory.
	if (MyTree.IsValid())
	{
		MyTree->SetPanelStyle(nullptr, nullptr, BackgroundColor, BorderPadding);
	}
	Super::ReleaseSlateResources(bReleaseChildren);
	MyTree.Reset();
}

void UAttributeTreeWidget::SynchronizeProperties()
{
	Super::SynchronizeProperties();
	// Re-push panel style so Details-panel edits live-update: UWidget::PostEditChangeProperty calls
	// SynchronizeProperties and never RebuildWidget, so construction-only SLATE_ARGUMENTs never refresh.
	// SCOPE, DELIBERATE: only the background/border style is pushed. The other style values (RingSpacing,
	// node colours, fonts, tooltip metrics) stay construction-only, so the Details panel IS inconsistent
	// by design. Extending it means one SWidget setter each, plus Invalidate(Layout) rather than Paint
	// for RingSpacing/NodeRadius - they feed ComputeDesiredSize and the brushes/fonts cached in Construct.
	if (MyTree.IsValid())
	{
		WarnIfNotUIMaterial(BackgroundBrush, TEXT("BackgroundBrush"), this);
		WarnIfNotUIMaterial(BorderBrush, TEXT("BorderBrush"), this);
		MyTree->SetPanelStyle(&BackgroundBrush, &BorderBrush, BackgroundColor, BorderPadding);
	}
	RefreshNodes();
}

#if WITH_EDITOR
void UAttributeTreeWidget::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	// Super drives SynchronizeProperties -> live update + the Material-Domain warning.
	Super::PostEditChangeProperty(PropertyChangedEvent);
}
#endif

void UAttributeTreeWidget::SetBackgroundBrush(const FSlateBrush& InBrush)
{
	BackgroundBrush = InBrush;
	WarnIfNotUIMaterial(BackgroundBrush, TEXT("BackgroundBrush"), this);
	if (MyTree.IsValid())
	{
		MyTree->SetPanelStyle(&BackgroundBrush, &BorderBrush, BackgroundColor, BorderPadding);
	}
}

void UAttributeTreeWidget::SetBackgroundBrushFromMaterial(UMaterialInterface* Material)
{
	BackgroundBrush.SetResourceObject(Material);
	WarnIfNotUIMaterial(BackgroundBrush, TEXT("BackgroundBrush"), this);
	if (MyTree.IsValid())
	{
		MyTree->SetPanelStyle(&BackgroundBrush, &BorderBrush, BackgroundColor, BorderPadding);
	}
}

void UAttributeTreeWidget::SetBorderBrush(const FSlateBrush& InBrush)
{
	BorderBrush = InBrush;
	WarnIfNotUIMaterial(BorderBrush, TEXT("BorderBrush"), this);
	if (MyTree.IsValid())
	{
		MyTree->SetPanelStyle(&BackgroundBrush, &BorderBrush, BackgroundColor, BorderPadding);
	}
}

void UAttributeTreeWidget::SetBorderBrushFromMaterial(UMaterialInterface* Material)
{
	BorderBrush.SetResourceObject(Material);
	WarnIfNotUIMaterial(BorderBrush, TEXT("BorderBrush"), this);
	if (MyTree.IsValid())
	{
		MyTree->SetPanelStyle(&BackgroundBrush, &BorderBrush, BackgroundColor, BorderPadding);
	}
}

void UAttributeTreeWidget::SetBackgroundColor(FLinearColor InColor)
{
	BackgroundColor = InColor;
	if (MyTree.IsValid())
	{
		MyTree->SetPanelStyle(&BackgroundBrush, &BorderBrush, BackgroundColor, BorderPadding);
	}
}

void UAttributeTreeWidget::SetBorderPadding(FMargin InPadding)
{
	BorderPadding = InPadding;
	if (MyTree.IsValid())
	{
		MyTree->SetPanelStyle(&BackgroundBrush, &BorderBrush, BackgroundColor, BorderPadding);
	}
}

UMaterialInstanceDynamic* UAttributeTreeWidget::GetBackgroundDynamicMaterial()
{
	UMaterialInterface* Material = Cast<UMaterialInterface>(BackgroundBrush.GetResourceObject());
	if (!Material)
	{
		return nullptr;
	}
	// Cast-to-MID first and return it if we already wrapped: without this guard every call re-wraps and
	// leaks a MID chain. (UBorder::GetDynamicMaterial does exactly this.)
	UMaterialInstanceDynamic* DynamicMaterial = Cast<UMaterialInstanceDynamic>(Material);
	if (!DynamicMaterial)
	{
		// `this` (the UWidget) is the Outer - the Outer IS the keep-alive for the MID.
		DynamicMaterial = UMaterialInstanceDynamic::Create(Material, this);
		BackgroundBrush.SetResourceObject(DynamicMaterial);
		if (MyTree.IsValid())
		{
			MyTree->SetPanelStyle(&BackgroundBrush, &BorderBrush, BackgroundColor, BorderPadding);
		}
	}
	return DynamicMaterial;
}

UMaterialInstanceDynamic* UAttributeTreeWidget::GetBorderDynamicMaterial()
{
	UMaterialInterface* Material = Cast<UMaterialInterface>(BorderBrush.GetResourceObject());
	if (!Material)
	{
		return nullptr;
	}
	UMaterialInstanceDynamic* DynamicMaterial = Cast<UMaterialInstanceDynamic>(Material);
	if (!DynamicMaterial)
	{
		DynamicMaterial = UMaterialInstanceDynamic::Create(Material, this);
		BorderBrush.SetResourceObject(DynamicMaterial);
		if (MyTree.IsValid())
		{
			MyTree->SetPanelStyle(&BackgroundBrush, &BorderBrush, BackgroundColor, BorderPadding);
		}
	}
	return DynamicMaterial;
}

void UAttributeTreeWidget::SetTargetUnit(ALevelUnit* InUnit)
{
	TargetUnit = InUnit;
	RefreshNodes();
}

void UAttributeTreeWidget::RefreshNodes()
{
	if (!MyTree.IsValid())
	{
		return;
	}

	TArray<FAttributeTreeSlateNode> SlateNodes;

	// The table comes from the TEAM, not from a display unit: since 20.09.2026 the widget
	// knows no unit at all any more, only tags.
	const AUpgradeGameState* GameStateRef = TeamGameState();
	const UDataTable* Table = GameStateRef ? GameStateRef->FindTeamAttributeTreeTable(MyTeamId()) : nullptr;
	if (Table)
	{
		const TArray<FName> RowNames = Table->GetRowNames();
		SlateNodes.Reserve(RowNames.Num());
		for (const FName& RowName : RowNames)
		{
			const FAttributeTreeNodeRow* Row = Table->FindRow<FAttributeTreeNodeRow>(RowName, TEXT("AttributeTreeUI"), /*bWarnIfMissing=*/false);
			if (!Row)
			{
				continue;
			}
			// NO tag filter any more - the tree shows ALL rows.
			//
			// Until 11.09.2026 it was filtered here by DoesAttributeTreeNodeMatchUnit. So you
			// only ever saw the subtree of the currently selected unit, i.e. four branches with nothing but
			// T1 labels, and the other tiers stayed invisible. What is meant, however, is ONE
			// tree that starts in the middle and has five branches: T0 buildings, T1 to T4 units.
			//
			// The tag on the node still decides WHO gets the upgrade - ALevelUnit::InvestInAttributeTreeNode
			// checks that itself for each unit. It just no longer
			// decides what can be SEEN.

			FAttributeTreeSlateNode N;
			N.Id           = RowName;
			N.PrevId       = Row->PrevId;
			N.Ring         = Row->Ring;
			N.Angle        = Row->Angle;
			N.MaxPoints    = FMath::Max(1, Row->MaxPoints);
			N.DisplayName  = Row->DisplayName;
			N.ToolTipTitle = Row->ToolTipTitle;
			N.ToolTipText  = Row->ToolTipText;
			N.BaseColor    = Row->NodeColor;

			// Tier of the branch from the row name: "T2_03", "AA_T2_Mid" -> 2.
			{
				const FString Name = RowName.ToString();
				for (int32 Pos = 0; Pos + 1 < Name.Len(); ++Pos)
				{
					const bool bStartOk = Pos == 0 || Name[Pos - 1] == TCHAR('_');
					const bool bEndOk = Pos + 2 >= Name.Len() || Name[Pos + 2] == TCHAR('_');
					if (Name[Pos] == TCHAR('T') && FChar::IsDigit(Name[Pos + 1]) && bStartOk && bEndOk)
					{
						N.Branch = Name[Pos + 1] - TCHAR('0');
						break;
					}
				}
				if (N.Branch != INDEX_NONE)
				{
					N.BranchColor = TierColors.IsValidIndex(N.Branch) ? TierColors[N.Branch] : N.BaseColor;
					N.BranchLabel = TierLabels.IsValidIndex(N.Branch) ? TierLabels[N.Branch] : FText::FromString(FString::Printf(TEXT("T%d"), N.Branch));
				}
			}

			UTexture2D* NodeIcon = Row->Icon;
			N.bAutoAbility = Row->bAutoAbilitySlot;
			if (Row->bAutoAbilitySlot)
			{
				// Auto ability node: the ability drawn for this team (replicated), its text and icon.
				const int32 TeamId = MyTeamId();
				const FTreeAutoAbilityPick* Pick = GameStateRef->FindTreeAutoAbilityPick(TeamId, RowName);
				const UAutoAbility* Ability = Pick && Pick->Ability ? Pick->Ability->GetDefaultObject<UAutoAbility>() : nullptr;
				const FText TypeName = Row->DisplayName.IsEmpty() ? FText::FromString(Row->UnitTag.ToString()) : Row->DisplayName;
				if (Ability)
				{
					const bool bByCard = GameStateRef->HasAutoAbilityFrom(TeamId, Pick->Ability, true);
					N.DisplayName = Ability->GetAutoName();
					N.ToolTipTitle = FText::Format(NSLOCTEXT("AttributeTree", "AutoTitle", "Auto ability: {0} ({1})"), Ability->GetAutoName(), TypeName);
					FText Body = FText::Format(NSLOCTEXT("AttributeTree", "AutoBody", "Switches this automatic ability on for every unit of this type ({0}) - the ones you have and every one you build later.\n\n{1}"),
						TypeName, Ability->GetAutoDescription(bByCard ? 0.5f : 1.f));
					if (bByCard)
					{
						Body = FText::Format(NSLOCTEXT("AttributeTree", "AutoBodyByCard", "{0}\n\nYou chose it as a card already: taking it here halves its cooldown."), Body);
					}
					N.ToolTipText = Body;
					NodeIcon = Ability->AbilityIcon ? Ability->AbilityIcon : NodeIcon;
				}
				else
				{
					N.ToolTipTitle = FText::Format(NSLOCTEXT("AttributeTree", "AutoTitleOpen", "Auto ability ({0})"), TypeName);
					N.ToolTipText = NSLOCTEXT("AttributeTree", "AutoOpen", "A random automatic ability for this unit type, drawn when the match starts.");
				}
			}

			if (NodeIcon)
			{
				N.IconBrush.SetResourceObject(NodeIcon);
				N.IconBrush.ImageSize = FVector2D(NodeRadius * 1.6f, NodeRadius * 1.6f);
				N.IconBrush.DrawAs = ESlateBrushDrawType::Image;
				N.bHasIcon = true;
			}

			SlateNodes.Add(MoveTemp(N));
		}
	}

	// Prove that ALL rows are drawn and not only the subtree of one tier.
	// Without this line it cannot be told from outside whether the tree is complete or
	// the old tag filter still applies - exactly that was the reported bug.
	// Redraw when the drawn / granted auto abilities change (they replicate after the widget is built).
	if (GameStateRef && BoundGameState.Get() != GameStateRef)
	{
		if (AUpgradeGameState* Old = BoundGameState.Get())
		{
			Old->OnAutoAbilitiesChanged.RemoveAll(this);
		}
		AUpgradeGameState* Mutable = const_cast<AUpgradeGameState*>(GameStateRef);
		Mutable->OnAutoAbilitiesChanged.AddUObject(this, &UAttributeTreeWidget::RefreshNodes);
		BoundGameState = Mutable;
	}


	MyTree->SetNodes(MoveTemp(SlateNodes));
}

// REMOVED on 20.09.2026: CurrentTarget, VertreterFuer and VertreterFuerKnoten.
//
// The widget no longer knows a unit, only tags and the team pool. The three functions
// were the core of the reported bug: CurrentTarget unconditionally returned the once
// remembered GefundenesZiel (RefreshNodes never cleared it), while
// investing via VertreterFuerKnoten booked on a DIFFERENT unit. So display and
// booking permanently referred to different units.

int32 UAttributeTreeWidget::HandleGetNodePoints(FName NodeId) const
{
	// The invested tier belongs to the TEAM, not to a unit. Units keep on
	// recording what has arrived at THEM - irrelevant for the display.
	const AUpgradeGameState* GameStateRef = TeamGameState();
	return GameStateRef ? GameStateRef->GetTeamAttributeTreeNodePoints(MyTeamId(), NodeId) : 0;
}

int32 UAttributeTreeWidget::MyTeamId() const
{
	const ACameraControllerBase* CameraPawn = Cast<const ACameraControllerBase>(GetOwningPlayer());
	return CameraPawn ? CameraPawn->SelectableTeamId : -1;
}

const AUpgradeGameState* UAttributeTreeWidget::TeamGameState() const
{
	const UWorld* WorldPtr = GetWorld();
	return WorldPtr ? WorldPtr->GetGameState<AUpgradeGameState>() : nullptr;
}

int32 UAttributeTreeWidget::HandleGetAvailablePoints() const
{
	// The pool OF THE TEAM, since 20.09.2026.
	//
	// Previously this line read the stock of ONE unit while HandleInvest booked on another
	// - hence the reported display that never moved. There is now only one
	// pool, and this is it.
	const AUpgradeGameState* GameStateRef = TeamGameState();
	return GameStateRef ? GameStateRef->GetTeamAttributeTreePoints(MyTeamId()) : 0;
}

FString UAttributeTreeWidget::HandleGetHeaderText() const
{
	const int32 TeamId = MyTeamId();
	const AUpgradeGameState* GameStateRef = TeamGameState();
	if (TeamId < 1 || !GameStateRef)
	{
		// Say WHY empty. "No unit selected" left open whether nothing was clicked or
		// whether no tree exists at all.
		return FString(TEXT("No team assigned yet - the attribute tree belongs to the team"));
	}

	const int32 Available = GameStateRef->GetTeamAttributeTreePoints(TeamId);
	const int32 Spent = GameStateRef->GetTeamUsedAttributeTreePoints(TeamId);

	// The team size stays in the line so it is visible that a click affects all matching
	// units and not a single one.
	int32 TeamUnits = 0;
	if (const UWorld* WorldPtr = GetWorld())
	{
		for (TActorIterator<ALevelUnit> It(WorldPtr); It; ++It)
		{
			const ALevelUnit* Other = *It;
			if (IsValid(Other) && Other->TeamId == TeamId && Other->AttributeTreeDataTable)
			{
				++TeamUnits;
			}
		}
	}

	FString Tick;
	if (const ACameraControllerBase* CameraPawn = Cast<ACameraControllerBase>(GetOwningPlayer()))
	{
		if (CameraPawn->TalentPointInterval > 0.f && CameraPawn->TalentPointsPerInterval > 0)
		{
			const float Seconds = CameraPawn->TalentPointInterval;
			Tick = (Seconds >= 60.f)
				? FString::Printf(TEXT("   |   +%d every %.0f min"),
					CameraPawn->TalentPointsPerInterval, Seconds / 60.f)
				: FString::Printf(TEXT("   |   +%d every %.0f s"),
					CameraPawn->TalentPointsPerInterval, Seconds);
		}
		else
		{
			// Say it clearly - otherwise you wait for points that never come.
			Tick = FString(TEXT("   |   no periodic grant"));
		}
	}

	return FString::Printf(
		TEXT("Attribute points: %d available, %d spent   |   Team %d: %d units%s"),
		Available, Spent, TeamId, TeamUnits, *Tick);
}

bool UAttributeTreeWidget::HandleIsUnlocked(FName NodeId) const
{
	const AUpgradeGameState* GameStateRef = TeamGameState();
	return GameStateRef ? GameStateRef->IsTeamAttributeTreeNodeUnlocked(MyTeamId(), NodeId) : false;
}

void UAttributeTreeWidget::HandleInvest(FName NodeId)
{
	// There is nothing left to check locally: stock, unlock and cap belong to the team
	// and are decided on the server. A pre-check here would be a second truth.
	if (const APlayerController* PC = GetOwningPlayer())
	{
		if (AExtendedCameraBase* Camera = Cast<AExtendedCameraBase>(PC->GetPawn()))
		{
			Camera->Server_InvestTeamAttributeTreeNode(NodeId);
		}
	}
}

bool UAttributeTreeWidget::HandleCanClose() const
{
	const ACameraControllerBase* PC = Cast<ACameraControllerBase>(GetOwningPlayer());
	return !PC || !PC->IsTalentPauseHoldingTree();
}

void UAttributeTreeWidget::HandleClose()
{
	if (!HandleCanClose())
	{
		return;
	}
	// Closing means: back to the start view, not just "make invisible".
	//
	// If there were only SetVisibility(Collapsed) here, TabMode would stay at 4 - the
	// next Tab press would then jump to 0 and the player would have one more view to
	// cycle through than expected. AExtendedCameraBase::ShowStartScreen instead resets the
	// mode and lets UpdateTabModeUI clean up the rest.
	if (const APlayerController* PC = GetOwningPlayer())
	{
		if (AExtendedCameraBase* Camera = Cast<AExtendedCameraBase>(PC->GetPawn()))
		{
			Camera->ShowStartScreen();
			return;
		}
	}

	// Without a camera pawn, at least remove itself from view.
	SetVisibility(ESlateVisibility::Collapsed);
}

void UAttributeTreeWidget::HandleReset()
{
	if (const APlayerController* PC = GetOwningPlayer())
	{
		if (AExtendedCameraBase* Camera = Cast<AExtendedCameraBase>(PC->GetPawn()))
		{
			Camera->Server_ResetTeamAttributeTree();
		}
	}
}
