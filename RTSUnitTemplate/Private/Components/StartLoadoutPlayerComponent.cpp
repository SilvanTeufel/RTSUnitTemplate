// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Components/StartLoadoutPlayerComponent.h"
#include "GameModes/StartLoadoutComponent.h"
#include "GameModes/RTSGameModeBase.h"
#include "Widgets/StartLoadoutWidget.h"
#include "GameFramework/PlayerController.h"
#include "Engine/World.h"
#include "Characters/Camera/ExtendedCameraBase.h"
#include "Widgets/ControlWidget.h"
#include "Widgets/KeyLayoutWidgets.h"
#include "Controller/Input/RTSKeyBindings.h"
#include "HAL/IConsoleManager.h"
#include "GameStates/ResourceGameState.h"
#include "Controller/PlayerController/ControllerBase.h"
#include "Misc/ConfigCacheIni.h"
#include "TimerManager.h"

bool UStartLoadoutPlayerComponent::OpenKeyLayoutChoiceFirst(UMaterialInterface* CardMaterial, TFunction<void()> Then)
{
	APlayerController* PC = Cast<APlayerController>(GetOwner());
	const URTSKeyBindingSubsystem* Bindings = URTSKeyBindingSubsystem::Get(this);
	if (!bAskKeyLayoutFirst || bKeyLayoutAsked || !PC || !Bindings || Bindings->HasChosenLayout())
	{
		return false;
	}
	// Die Kartentests (RTS.StartLoadout.AutoPick) laufen ohne Klick durch.
	const IConsoleVariable* AutoPick = IConsoleManager::Get().FindConsoleVariable(TEXT("RTS.StartLoadout.AutoPick"));
	if (AutoPick && AutoPick->GetInt() >= 0)
	{
		return false;
	}
	bKeyLayoutAsked = true;
	const AExtendedCameraBase* Camera = Cast<AExtendedCameraBase>(PC->GetPawn());
	return URTSKeyLayoutChoiceWidget::Open(PC, Camera ? Camera->GetKeyboardWidgetClass() : nullptr, CardMaterial, true, MoveTemp(Then)) != nullptr;
}

void UStartLoadoutPlayerComponent::ShowDifficultyWidget(const TArray<FStartLoadoutDifficulty>& Levels, int32 DefaultIndex, const FText& Header, UMaterialInterface* CardMaterial)
{
	APlayerController* PC = Cast<APlayerController>(GetOwner());
	if (!PC)
	{
		return;
	}
	if (DifficultyWidget)
	{
		DifficultyWidget->RemoveFromParent();
	}
	DifficultyWidget = CreateWidget<UStartLoadoutDifficultyWidget>(PC, UStartLoadoutDifficultyWidget::StaticClass());
	if (DifficultyWidget)
	{
		DifficultyWidget->Setup(this, Levels, DefaultIndex, Header, CardMaterial);
		DifficultyWidget->AddToViewport(50);
		PC->SetShowMouseCursor(true);
	}
}

UStartLoadoutPlayerComponent::UStartLoadoutPlayerComponent()
{
	PrimaryComponentTick.bCanEverTick = false;
	SetIsReplicatedByDefault(true);
}

UStartLoadoutPlayerComponent* UStartLoadoutPlayerComponent::FindOrAdd(APlayerController* PC)
{
	if (!PC)
	{
		return nullptr;
	}
	if (UStartLoadoutPlayerComponent* Existing = PC->FindComponentByClass<UStartLoadoutPlayerComponent>())
	{
		return Existing;
	}
	UStartLoadoutPlayerComponent* Comp = NewObject<UStartLoadoutPlayerComponent>(PC, TEXT("StartLoadoutPlayer"));
	Comp->SetIsReplicated(true);
	Comp->RegisterComponent();
	PC->AddInstanceComponent(Comp);
	return Comp;
}

void UStartLoadoutPlayerComponent::Client_OfferLoadout_Implementation(TSubclassOf<UStartLoadoutWidget> InWidgetClass,
	const FStartLoadoutFaction& Faction, const TArray<FName>& RowNames, const TArray<FStartLoadoutSetRow>& Sets, float Seconds, const FText& Header, const FText& Hint)
{
	APlayerController* PC = Cast<APlayerController>(GetOwner());
	if (!PC || !PC->IsLocalController())
	{
		return;
	}
	if (Widget)
	{
		Widget->RemoveFromParent();
		Widget = nullptr;
	}
	TSubclassOf<UStartLoadoutWidget> Class = InWidgetClass ? InWidgetClass : TSubclassOf<UStartLoadoutWidget>(UStartLoadoutWidget::StaticClass());
	Widget = CreateWidget<UStartLoadoutWidget>(PC, Class);
	if (!Widget)
	{
		return;
	}
	if (!Header.IsEmpty())
	{
		Widget->HeaderText = Header;
	}
	Widget->Setup(this, Faction, RowNames, Sets, Seconds, Hint);
	Widget->AddToViewport(50);
	PC->SetShowMouseCursor(true);
	// Karte ohne Schwierigkeitswahl: die Layoutwahl liegt dann ueber den Karten (sie laufen auf Zeit).
	OpenKeyLayoutChoiceFirst(Faction.CardMaterial, nullptr);
	UE_LOG(LogTemp, Log, TEXT("[StartLoadout] %s: selection open, %d set(s), %.0f s."), *PC->GetName(), Sets.Num(), Seconds);
}

void UStartLoadoutPlayerComponent::Client_EndSelection_Implementation(FName ChosenRow)
{
	UE_LOG(LogTemp, Log, TEXT("[StartLoadout] selection over, set %s."), *ChosenRow.ToString());
	if (Widget)
	{
		Widget->RemoveFromParent();
		Widget = nullptr;
	}
}

void UStartLoadoutPlayerComponent::Server_ChooseLoadout_Implementation(FName RowName)
{
	APlayerController* PC = Cast<APlayerController>(GetOwner());
	UWorld* World = GetWorld();
	ARTSGameModeBase* GameMode = World ? Cast<ARTSGameModeBase>(World->GetAuthGameMode()) : nullptr;
	if (PC && GameMode && GameMode->StartLoadout)
	{
		GameMode->StartLoadout->ReceiveChoice(PC, RowName);
	}
}

void UStartLoadoutPlayerComponent::Client_OfferDifficulty_Implementation(const TArray<FStartLoadoutDifficulty>& Levels, int32 DefaultIndex, const FText& Header, UMaterialInterface* CardMaterial)
{
	APlayerController* PC = Cast<APlayerController>(GetOwner());
	if (!PC || !PC->IsLocalController())
	{
		return;
	}
	// Noch keine Tastaturbelegung gespeichert: erst Modern / Classic / User defined, dann die Schwierigkeit.
	TWeakObjectPtr<UStartLoadoutPlayerComponent> WeakThis(this);
	TWeakObjectPtr<UMaterialInterface> WeakMaterial(CardMaterial);
	bDifficultyPending = true;
	if (OpenKeyLayoutChoiceFirst(CardMaterial, [WeakThis, Levels, DefaultIndex, Header, WeakMaterial]()
		{
			UStartLoadoutPlayerComponent* Self = WeakThis.Get();
			if (Self && Self->bDifficultyPending)
			{
				Self->bDifficultyPending = false;
				Self->ShowDifficultyWidget(Levels, DefaultIndex, Header, WeakMaterial.Get());
			}
		}))
	{
		return;
	}
	bDifficultyPending = false;
	ShowDifficultyWidget(Levels, DefaultIndex, Header, CardMaterial);
}

void UStartLoadoutPlayerComponent::Client_EndDifficulty_Implementation()
{
	bDifficultyPending = false;
	if (DifficultyWidget)
	{
		DifficultyWidget->RemoveFromParent();
		DifficultyWidget = nullptr;
	}
}

void UStartLoadoutPlayerComponent::Server_ChooseDifficulty_Implementation(int32 Index)
{
	APlayerController* PC = Cast<APlayerController>(GetOwner());
	UWorld* World = GetWorld();
	ARTSGameModeBase* GameMode = World ? Cast<ARTSGameModeBase>(World->GetAuthGameMode()) : nullptr;
	if (PC && GameMode && GameMode->StartLoadout)
	{
		GameMode->StartLoadout->ReceiveDifficulty(PC, Index);
	}
}

void UStartLoadoutPlayerComponent::ChooseDifficulty(int32 Index)
{
	UE_LOG(LogTemp, Log, TEXT("[StartLoadout] %s sends difficulty %d."), *GetNameSafe(GetOwner()), Index);
	Server_ChooseDifficulty(Index);
}

void UStartLoadoutPlayerComponent::ChoosePlayerColor(int32 PaletteIndex)
{
	if (GConfig)
	{
		const bool bVivid = PaletteIndex >= AResourceGameState::PlayerColorVividnessBase;
		const bool bGlow = !bVivid && PaletteIndex >= AResourceGameState::PlayerEmissiveBase;
		const bool bCrest = !bVivid && !bGlow && PaletteIndex >= AResourceGameState::PlayerCrestBase;
		const bool bPattern = !bVivid && !bGlow && !bCrest && PaletteIndex >= AResourceGameState::PlayerColorPatternBase;
		if (bVivid)
		{
			GConfig->SetInt(TEXT("RTSUnitTemplate"), TEXT("PlayerColorVividness"), PaletteIndex - AResourceGameState::PlayerColorVividnessBase, GGameUserSettingsIni);
		}
		else if (bGlow)
		{
			GConfig->SetInt(TEXT("RTSUnitTemplate"), TEXT("PlayerEmissive"), PaletteIndex - AResourceGameState::PlayerEmissiveBase, GGameUserSettingsIni);
		}
		else GConfig->SetInt(TEXT("RTSUnitTemplate"), bCrest ? TEXT("PlayerColorCrest") : bPattern ? TEXT("PlayerColorPattern") : TEXT("PlayerColorIndex"),
			bCrest ? PaletteIndex - AResourceGameState::PlayerCrestBase
			: bPattern ? PaletteIndex - AResourceGameState::PlayerColorPatternBase : PaletteIndex, GGameUserSettingsIni);
		GConfig->Flush(false, GGameUserSettingsIni);
	}
	Server_ChoosePlayerColor(PaletteIndex);
}

int32 UStartLoadoutPlayerComponent::GetSavedPlayerColorIndex()
{
	int32 Index = -1;
	if (GConfig)
	{
		GConfig->GetInt(TEXT("RTSUnitTemplate"), TEXT("PlayerColorIndex"), Index, GGameUserSettingsIni);
	}
	return Index;
}

void UStartLoadoutPlayerComponent::Server_ChoosePlayerColor_Implementation(int32 PaletteIndex)
{
	const AControllerBase* PC = Cast<AControllerBase>(GetOwner());
	AResourceGameState* GS = GetWorld() ? GetWorld()->GetGameState<AResourceGameState>() : nullptr;
	if (!PC || !GS || PC->SelectableTeamId <= 0)
	{
		return;
	}
	// PlayerColorPatternBase + n = pattern n (kept in the alpha: pattern + 1), anything else = a palette colour.
	GS->ApplyPlayerColorChoice(PC->SelectableTeamId, PaletteIndex);
}

void UStartLoadoutPlayerComponent::ChooseLoadout(FName RowName)
{
	UE_LOG(LogTemp, Log, TEXT("[StartLoadout] %s sends %s."), *GetNameSafe(GetOwner()), *RowName.ToString());
	Server_ChooseLoadout(RowName);
}

void UStartLoadoutPlayerComponent::BeginPlay()
{
	Super::BeginPlay();
	const APlayerController* PC = Cast<APlayerController>(GetOwner());
	if (PC && PC->IsLocalController() && GetWorld())
	{
		GetWorld()->GetTimerManager().SetTimer(SavedColorTimer, this, &UStartLoadoutPlayerComponent::SendSavedPlayerColors, 0.5f, true, 0.2f);
	}
}

void UStartLoadoutPlayerComponent::SendSavedPlayerColors()
{
	const AControllerBase* PC = Cast<AControllerBase>(GetOwner());
	const bool bReady = PC && PC->SelectableTeamId > 0 && GetWorld() && GetWorld()->GetGameState<AResourceGameState>();
	if (!bReady && ++SavedColorTries < 40)
	{
		return;	// the team is not known yet - try again
	}
	if (GetWorld())
	{
		GetWorld()->GetTimerManager().ClearTimer(SavedColorTimer);
	}
	if (!bReady)
	{
		UE_LOG(LogTemp, Warning, TEXT("[PlayerColor] %s: no team after 20 s - saved colours not sent."), *GetNameSafe(GetOwner()));
		return;
	}
	auto ReadSaved = [](const TCHAR* Key, int32 Default)
	{
		int32 Value = Default;
		if (GConfig)
		{
			GConfig->GetInt(TEXT("RTSUnitTemplate"), Key, Value, GGameUserSettingsIni);
		}
		return Value;
	};
	// Colour first: it brings the default pattern, the pattern and crest go on top of it.
	const int32 Colour = ReadSaved(TEXT("PlayerColorIndex"), DefaultPlayerColor);
	if (Colour > 0)
	{
		Server_ChoosePlayerColor(FMath::Clamp(Colour, 0, AResourceGameState::GetPlayerColorPalette().Num() - 1));
	}
	const int32 Pattern = ReadSaved(TEXT("PlayerColorPattern"), -1);
	if (Pattern >= 0 && Pattern < AResourceGameState::NumPlayerColorPatterns)
	{
		Server_ChoosePlayerColor(AResourceGameState::PlayerColorPatternBase + Pattern);
	}
	const int32 Crest = ReadSaved(TEXT("PlayerColorCrest"), DefaultPlayerCrest);
	if (Crest > 0)
	{
		Server_ChoosePlayerColor(AResourceGameState::PlayerCrestBase + FMath::Clamp(Crest, 0, AResourceGameState::NumPlayerCrests));
	}
	const int32 Glow = ReadSaved(TEXT("PlayerEmissive"), DefaultPlayerEmissive);
	if (Glow > 0)
	{
		Server_ChoosePlayerColor(AResourceGameState::PlayerEmissiveBase + FMath::Clamp(Glow, 0, AResourceGameState::GetPlayerEmissivePalette().Num() - 1));
	}
	const int32 Vividness = ReadSaved(TEXT("PlayerColorVividness"), -1);
	if (Vividness >= 0)
	{
		Server_ChoosePlayerColor(AResourceGameState::PlayerColorVividnessBase + FMath::Clamp(Vividness, 0, AResourceGameState::PlayerColorVividnessSteps));
	}
	UE_LOG(LogTemp, Log, TEXT("[PlayerColor] %s team %d: colour %d, pattern %d, crest %d, glow %d, vividness %d sent."),
		*GetNameSafe(GetOwner()), PC->SelectableTeamId, Colour, Pattern, Crest, Glow, Vividness);
}

void UStartLoadoutPlayerComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (GetWorld())
	{
		GetWorld()->GetTimerManager().ClearTimer(SavedColorTimer);
	}
	if (Widget)
	{
		Widget->RemoveFromParent();
		Widget = nullptr;
	}
	Super::EndPlay(EndPlayReason);
}
