// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// AExtendedCameraBase: win condition display and narration (split from ExtendedCameraBase.cpp, 22.12.2026 - no logic change).

#include "Characters/Camera/ExtendedCameraBase.h"
#include "Core/RTSLog.h"
#include "GameFramework/PlayerController.h"
#include "Framework/Application/SlateApplication.h"
#include "EngineUtils.h"
#include "Actors/WinLoseConfigActor.h"
#include "Characters/Unit/BuildingBase.h"
#include "Characters/Unit/WorkingUnitBase.h"
#include "Components/SkeletalMeshComponent.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "Hud/PathProviderHUD.h"
#include "GameModes/ResourceGameMode.h"
#include "GameStates/ResourceGameState.h"
#include "GameStates/UpgradeGameState.h"
#include "GAS/GAS.h"
#include "Widgets/AbilityChooser.h"
#include "Widgets/ResourceWidget.h"
#include "Widgets/TaggedUnitSelector.h"
#include "Widgets/TalentChooser.h"
#include "Widgets/UnitWidgetSelector.h"
#include "Widgets/AttributeTreeWidget.h"
#include "Characters/Unit/LevelUnit.h"
#include "Widgets/SoundControlWidget.h"
#include "Widgets/WinConditionWidget.h"
#include "Widgets/WinLoseWidget.h"
#include "Core/RTSUnitTemplateSettings.h"
#include "Core/WinConditionNarration.h"
#include "System/StoryTriggerQueueSubsystem.h"
#include "Actors/StoryTriggerActor.h"
#include "Engine/DataTable.h"
#include "Sound/SoundBase.h"
#include "Widgets/StoryWidgetBase.h"
#include "Blueprint/WidgetBlueprintLibrary.h"
#include "Blueprint/UserWidget.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Text/STextBlock.h"
#include "Styling/CoreStyle.h"
#include "Engine/GameViewportClient.h"
#include "Engine/Engine.h"
#include "Controller/Input/RTSKeyBindings.h"
#include "Widgets/ControlWidget.h"
#include "Widgets/KeyLayoutWidgets.h"
#include "EnhancedInputSubsystems.h"
#include "InputMappingContext.h"


bool AExtendedCameraBase::InitializeWinConditionDisplay()
{
	ACameraControllerBase* MyPC = Cast<ACameraControllerBase>(GetController());
	int32 MyTeamId = MyPC ? MyPC->SelectableTeamId : -1;

	// Always bind to all config actors' changes
	for (TActorIterator<AWinLoseConfigActor> It(GetWorld()); It; ++It)
	{
		AWinLoseConfigActor* Config = *It;
		if (Config)
		{
			Config->OnWinConditionChanged.RemoveDynamic(this, &AExtendedCameraBase::OnWinConditionChanged);
			Config->OnWinConditionChanged.AddDynamic(this, &AExtendedCameraBase::OnWinConditionChanged);
			Config->OnTagProgressUpdated.RemoveDynamic(this, &AExtendedCameraBase::OnTagProgressUpdated);
			Config->OnTagProgressUpdated.AddDynamic(this, &AExtendedCameraBase::OnTagProgressUpdated);
		}
	}

	AWinLoseConfigActor* TargetConfig = AWinLoseConfigActor::GetWinLoseConfigForTeam(this, MyTeamId);
	if (TargetConfig)
	{
		float Delay = TargetConfig->InitialDisplayDelay;
		float Duration = TargetConfig->GameStartDisplayDuration;

		// Prolong initial delay while the LoadingWidget is active
		if (UWorld* World = GetWorld())
		{
			if (AResourceGameState* GS = World->GetGameState<AResourceGameState>())
			{
				const float Now = GS->GetServerWorldTimeSeconds();
				float ExtraDelay = 0.f;
				if (GS->MatchStartTime > 0.f)
				{
					ExtraDelay = FMath::Max(0.f, GS->MatchStartTime - Now);
				}
				else if (GS->LoadingWidgetConfig.Duration > 0.f)
				{
					// Fallback if MatchStartTime isn't set yet
					const float EndTime = GS->LoadingWidgetConfig.ServerWorldTimeStart + GS->LoadingWidgetConfig.Duration;
					ExtraDelay = FMath::Max(0.f, EndTime - Now);
				}
				Delay += ExtraDelay;
			}
		}

		GetWorldTimerManager().ClearTimer(InitialWinConditionDelayTimerHandle);

		// The narrator explains it once at the start (after the loading screen, like the goal widget). This
		// init is retried every half second until the whole HUD is up - so plan it only once.
		if (!bWinConditionStartNarrated && !GetWorldTimerManager().IsTimerActive(WinConditionNarrationTimerHandle))
		{
			ScheduleWinConditionNarration(URTSUnitTemplateSettings::Get()->NarrationDelay + FMath::Max(0.f, Delay - TargetConfig->InitialDisplayDelay), true);
		}
		
		if (Delay > 0)
		{
			TWeakObjectPtr<AExtendedCameraBase> WeakThis(this);
			GetWorldTimerManager().SetTimer(InitialWinConditionDelayTimerHandle, [WeakThis, Duration]()
			{
				if (AExtendedCameraBase* StrongThis = WeakThis.Get())
				{
					StrongThis->ShowWinConditionWidget(Duration);
				}
			}, Delay, false);
		}
		else
		{
			ShowWinConditionWidget(Duration);
		}
		return true;
	}
	return false;
}

void AExtendedCameraBase::ShowWinConditionWidget(float Duration)
{
	// See WinConditionWidgetClass: if a HUD without WinConditionWidget runs on this map,
	// it is created here once.
	// If meanwhile a HUD has set its own widget, the fallback removes its own.
	if (FallbackWinConditionWidget && WinConditionWidget && WinConditionWidget != FallbackWinConditionWidget)
	{
		FallbackWinConditionWidget->RemoveFromParent();
		FallbackWinConditionWidget = nullptr;
	}

	const bool bHadWidget = (WinConditionWidget != nullptr);
	const TCHAR* Origin = TEXT("vom HUD erzeugt");

	// FIRST look for the already existing widget instead of creating a new one.
	//
	// A widget placed in the HUD sits in its place and has its size. A self
	// created one ends up full screen over it via AddToViewport - exactly that was seen on
	// 21.09.2026. But the HUD only sets the pointer on the pawn in certain cases;
	// so here the widget inventory is checked before something new is created.
	if (!WinConditionWidget)
	{
		TArray<UUserWidget*> FoundItems;
		UWidgetBlueprintLibrary::GetAllWidgetsOfClass(this, FoundItems, UWinConditionWidget::StaticClass(), false);

		// DIAGNOSTICS (stays until cancelled): WHICH widgets are found and whether they hang in
		// a HUD or freely in the viewport. A freely hanging one fills the screen -
		// exactly because of that it was not recognizable on 21.09.2026 that the search found
		// its own fallback widget again.
		for (UUserWidget* CandidateEntry : FoundItems)
		{
		}

		// If the search finds NOTHING, the next question is whether a HUD runs at all. Without
		// this list one guesses which widget is missing.
		if (FoundItems.Num() == 0)
		{
			TArray<UUserWidget*> AllWidgets;
			UWidgetBlueprintLibrary::GetAllWidgetsOfClass(this, AllWidgets, UUserWidget::StaticClass(), false);
			FString NameText;
			for (const UUserWidget* W : AllWidgets)
			{
				NameText += FString::Printf(TEXT("%s, "), *GetNameSafe(W ? W->GetClass() : nullptr));
			}
		}

		for (UUserWidget* CandidateEntry : FoundItems)
		{
			UWinConditionWidget* AsVictoryGoal = Cast<UWinConditionWidget>(CandidateEntry);
			if (!AsVictoryGoal || AsVictoryGoal == FallbackWinConditionWidget)
			{
				// The own fallback widget does not count as a find - otherwise the search finds
				// exactly the full-screen widget again that it is meant to replace.
				continue;
			}
			WinConditionWidget = AsVictoryGoal;
			Origin = TEXT("im HUD gefunden");
			break;
		}
	}

	// Only if none really exists does the pawn create one.
	if (!WinConditionWidget && WinConditionWidgetClass)
	{
		if (APlayerController* OwningPC = Cast<APlayerController>(GetController()))
		{
			WinConditionWidget = CreateWidget<UWinConditionWidget>(OwningPC, WinConditionWidgetClass);
			if (WinConditionWidget)
			{
				WinConditionWidget->AddToViewport();
				FallbackWinConditionWidget = WinConditionWidget;
				Origin = TEXT("ueber den Rueckfall selbst angelegt");
			}
		}
	}

	// The success case is reported too: the absence of an error message is no proof that
	// something happened.

	// DIAGNOSTICS (stays until cancelled): without it a missing widget looks the same as
	// a pressed button without effect - and exactly this case occurred on
	// 21.09.2026.
	if (!WinConditionWidget)
	{
		return;
	}

	if (WinConditionWidget)
	{
		// SelfHitTestInvisible, not HitTestInvisible: the widget itself still lets clicks through
		// to the game, but its close button ("X") must be clickable.
		WinConditionWidget->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
		WinConditionWidget->ResetAutoClose();

		GetWorldTimerManager().ClearTimer(WinConditionDisplayTimerHandle);
		if (Duration > 0)
		{
			GetWorldTimerManager().SetTimer(WinConditionDisplayTimerHandle, this, &AExtendedCameraBase::HideWinConditionWidget, Duration, false);
		}
	}
}

void AExtendedCameraBase::HideWinConditionWidget()
{
	if (WinConditionWidget != nullptr && TabMode != 3)
	{
		WinConditionWidget->SetVisibility(ESlateVisibility::Collapsed);
	}
}

void AExtendedCameraBase::OnWinConditionChanged(AWinLoseConfigActor* Config, EWinLoseCondition NewCondition)
{
	if (!Config) return;

	ACameraControllerBase* MyPC = Cast<ACameraControllerBase>(GetController());
	int32 MyTeamId = MyPC ? MyPC->SelectableTeamId : -1;

	// Only show if the config is relevant to us
	if (Config->TeamId == MyTeamId || Config->TeamId == 0)
	{
		ShowWinConditionWidget(Config->WinConditionDisplayDuration);
		ScheduleWinConditionNarration(URTSUnitTemplateSettings::Get()->NarrationChangeDelay, false);
	}
}

void AExtendedCameraBase::ScheduleWinConditionNarration(float Delay, bool bGameStart)
{
	const ACameraControllerBase* MyPC = Cast<ACameraControllerBase>(GetController());
	if (!URTSUnitTemplateSettings::Get()->bNarrateWinConditions || !MyPC || !MyPC->IsLocalController())
	{
		return;
	}
	TWeakObjectPtr<AExtendedCameraBase> WeakThis(this);
	GetWorldTimerManager().SetTimer(WinConditionNarrationTimerHandle, [WeakThis, bGameStart]()
	{
		if (AExtendedCameraBase* StrongThis = WeakThis.Get())
		{
			StrongThis->NarrateWinCondition(bGameStart);
		}
	}, FMath::Max(Delay, 0.01f), false);
}

void AExtendedCameraBase::NarrateWinCondition(bool bGameStart)
{
	const URTSUnitTemplateSettings* Settings = URTSUnitTemplateSettings::Get();
	const ACameraControllerBase* MyPC = Cast<ACameraControllerBase>(GetController());
	UGameInstance* GameInstance = GetGameInstance();
	if (!Settings->bNarrateWinConditions || !MyPC || !MyPC->IsLocalController() || !GameInstance)
	{
		return;
	}
	const AWinLoseConfigActor* Config = AWinLoseConfigActor::GetWinLoseConfigForTeam(this, MyPC->SelectableTeamId);
	UStoryTriggerQueueSubsystem* Queue = GameInstance->GetSubsystem<UStoryTriggerQueueSubsystem>();
	if (!Config || !Queue)
	{
		return;
	}
	if (bGameStart)
	{
		bWinConditionStartNarrated = true;
	}

	// The narrator of the player's faction: the first FactionNarrators entry whose tags one of the player's
	// own units carries; empty fields (and no match) use the default narrator.
	const FFactionNarrator* Faction = nullptr;
	if (Settings->FactionNarrators.Num() > 0)
	{
		for (TActorIterator<AUnitBase> It(GetWorld()); It && !Faction; ++It)
		{
			if (It->TeamId != MyPC->SelectableTeamId)
			{
				continue;
			}
			for (const FFactionNarrator& Entry : Settings->FactionNarrators)
			{
				if (!Entry.FactionTags.IsEmpty() && It->UnitTags.HasAny(Entry.FactionTags))
				{
					Faction = &Entry;
					break;
				}
			}
		}
	}
	const EWinConditionNarrationStyle Style = Faction ? Faction->Style : Settings->NarrationStyle;
	const FText& Name = Faction && !Faction->Name.IsEmpty() ? Faction->Name : Settings->NarratorName;
	const TSoftClassPtr<UStoryWidgetBase>& WidgetSoft = Faction && !Faction->WidgetClass.IsNull() ? Faction->WidgetClass : Settings->NarratorWidgetClass;
	const bool bOwnPortrait = Faction && (!Faction->Material.IsNull() || !Faction->Image.IsNull());
	const TSoftObjectPtr<UMaterialInterface> Material = bOwnPortrait ? Faction->Material : Settings->NarratorMaterial;
	const TSoftObjectPtr<UTexture2D> Image = bOwnPortrait ? Faction->Image : Settings->NarratorImage;

	// The resource names the goal widget shows, so both say the same.
	const TMap<EResourceType, FText>* ResourceNames = WinConditionWidget ? &WinConditionWidget->ResourceDisplayNames : nullptr;
	const TArray<FString> Sentences = WinConditionNarration::BuildSentences(Config, bGameStart, Style, ResourceNames);
	for (const FString& Sentence : Sentences)
	{
	}
	const FString Speaker = Name.ToString();
	UClass* WidgetClass = WidgetSoft.LoadSynchronous();

	// The recording of each sentence (NarrationVoiceTable, looked up by text); null = shown only.
	TArray<USoundBase*> Voices;
	Voices.Reserve(Sentences.Num());
	for (const FString& Sentence : Sentences)
	{
		Voices.Add(FindNarrationVoice(Sentence));
	}

	// Sentences into messages as WinConditionNarration::ToMessages does (a sentence is never split) - but
	// a message keeps the recordings of its sentences: they play one after another in its window.
	struct FMessage { FString Text; TArray<USoundBase*> Sounds; int32 Silent = 0; };
	TArray<FMessage> Messages;
	for (int32 i = 0; i < Sentences.Num(); ++i)
	{
		const FString& S = Sentences[i];
		if (Messages.Num() == 0 || Messages.Last().Text.Len() + 1 + S.Len() > Settings->NarrationMaxCharsPerMessage)
		{
			Messages.AddDefaulted();
		}
		FMessage& M = Messages.Last();
		M.Text = M.Text.IsEmpty() ? S : M.Text + TEXT(" ") + S;
		if (Voices[i])
		{
			M.Sounds.Add(Voices[i]);
		}
		else
		{
			++M.Silent;
		}
	}

	bool bSpoken = false;
	for (const FMessage& Message : Messages)
	{
		FStoryQueueItem Item;
		Item.WidgetClass = WidgetClass;
		Item.Text = FText::FromString(Speaker.IsEmpty() ? Message.Text : Speaker + TEXT(":\n") + Message.Text);
		Item.MaterialSoft = Material;
		Item.ImageSoft = Image;
		TArray<FString> Words;
		Message.Text.ParseIntoArrayWS(Words);
		Item.LifetimeSeconds = FMath::Max(Settings->NarrationMinSeconds, Words.Num() * Settings->NarrationSecondsPerWord);
		Item.bTillAudioEnds = false;
		if (Message.Sounds.Num() > 0)
		{
			Item.Sound = Message.Sounds[0];
			Item.FollowUpSounds.Append(Message.Sounds.GetData() + 1, Message.Sounds.Num() - 1);
			// Fully spoken: the window closes shortly after the voice. A sentence without a recording
			// still needs its reading time - then the longer of both.
			float AudioSeconds = 0.f;
			for (const USoundBase* Sound : Message.Sounds)
			{
				AudioSeconds += Sound->GetDuration() + Item.FollowUpGap;
			}
			Item.bTillAudioEnds = Message.Silent == 0;
			Item.AudioEndExtraDelay = 1.f;
			Item.LifetimeSeconds = FMath::Max(Item.LifetimeSeconds, AudioSeconds + 1.f);
			bSpoken = true;
		}
		Queue->EnqueueStory(Item);
	}

	// The music goes down for a spoken line like for every story: the trigger actors share the cassette
	// (their Blueprints lower it on OnStoryTriggered); the queue raises it again at its end for all of them.
	if (bSpoken)
	{
		for (TActorIterator<AStoryTriggerActor> It(GetWorld()); It; ++It)
		{
			if (IsValid(*It) && It->OnStoryTriggered.IsBound())
			{
				It->OnStoryTriggered.Broadcast();
				break;
			}
		}
	}
}

USoundBase* AExtendedCameraBase::FindNarrationVoice(const FString& Sentence)
{
	if (!NarrationVoices.IsSet())
	{
		NarrationVoices.Emplace();
		if (const UDataTable* Table = URTSUnitTemplateSettings::Get()->NarrationVoiceTable.LoadSynchronous())
		{
			if (Table->GetRowStruct() && Table->GetRowStruct()->IsChildOf(FWinConditionVoiceRow::StaticStruct()))
			{
				for (const TPair<FName, uint8*>& Row : Table->GetRowMap())
				{
					const FWinConditionVoiceRow* Voice = reinterpret_cast<const FWinConditionVoiceRow*>(Row.Value);
					if (Voice && !Voice->Sound.IsNull() && !Voice->Text.IsEmpty())
					{
						NarrationVoices->Add(Voice->Text.TrimStartAndEnd().ToLower(), Voice->Sound);
					}
				}
			}
		}
	}
	const TSoftObjectPtr<USoundBase>* Found = NarrationVoices->Find(Sentence.TrimStartAndEnd().ToLower());
	return Found ? Found->LoadSynchronous() : nullptr;
}

void AExtendedCameraBase::OnTagProgressUpdated(AWinLoseConfigActor* Config)
{
	if (!Config) return;

	ACameraControllerBase* MyPC = Cast<ACameraControllerBase>(GetController());
	int32 MyTeamId = MyPC ? MyPC->SelectableTeamId : -1;

	// Only show if the config is relevant to us
	if (Config->TeamId == MyTeamId || Config->TeamId == 0)
	{
		ShowWinConditionWidget(Config->WinConditionDisplayDuration);
	}
}
