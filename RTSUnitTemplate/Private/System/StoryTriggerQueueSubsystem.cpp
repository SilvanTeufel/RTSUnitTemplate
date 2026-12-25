// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "System/StoryTriggerQueueSubsystem.h"
#include "Core/RTSLog.h"
#include "Widgets/StoryWidgetBase.h"
#include "Kismet/GameplayStatics.h"
#include "Components/AudioComponent.h"
#include "TimerManager.h"
#include "Engine/World.h"
#include "Engine/Engine.h"
#include "Engine/StreamableManager.h"
#include "Engine/AssetManager.h"
#include "Actors/StoryTriggerActor.h"
#include "Components/StoryTriggerComponent.h"
#include "Engine/DataTable.h"
#include "Sound/SoundClass.h"
#include "Sound/SoundBase.h"
#include "Characters/Camera/ExtendedCameraBase.h"
#include "Blueprint/UserWidget.h"
#include "EngineUtils.h"
#include "Misc/ConfigCacheIni.h"

UStoryTriggerQueueSubsystem::UStoryTriggerQueueSubsystem()
{
}

FName UStoryTriggerQueueSubsystem::DrawRandomRow(const UDataTable* Table)
{
	if (!Table)
	{
		return NAME_None;
	}
	const TArray<FName> RowNames = Table->GetRowNames();
	if (RowNames.Num() == 0)
	{
		return NAME_None;
	}

	FRandomRowDeck& Deck = RandomRowDecks.FindOrAdd(FSoftObjectPath(Table));
	// Rows removed from the table since the deck was dealt must not come out of it.
	Deck.Remaining.RemoveAll([&RowNames](const FName& Row) { return !RowNames.Contains(Row); });

	if (Deck.Remaining.Num() == 0)
	{
		Deck.Remaining = RowNames;
		for (int32 Index = Deck.Remaining.Num() - 1; Index > 0; --Index)
		{
			Deck.Remaining.Swap(Index, FMath::RandRange(0, Index));
		}
		// Drawn from the back: keep the line that ended the last round away from the start of this one.
		if (Deck.Remaining.Num() > 1 && Deck.Remaining.Last() == Deck.Last)
		{
			Deck.Remaining.Swap(Deck.Remaining.Num() - 1, FMath::RandRange(0, Deck.Remaining.Num() - 2));
		}
	}

	Deck.Last = Deck.Remaining.Pop(EAllowShrinking::No);
	return Deck.Last;
}

FName UStoryTriggerQueueSubsystem::DrawRandomRowFor(const UObject* WorldContext, const UDataTable* Table)
{
	if (const UWorld* World = WorldContext ? WorldContext->GetWorld() : nullptr)
	{
		if (UGameInstance* GI = World->GetGameInstance())
		{
			if (UStoryTriggerQueueSubsystem* Queue = GI->GetSubsystem<UStoryTriggerQueueSubsystem>())
			{
				return Queue->DrawRandomRow(Table);
			}
		}
	}
	const TArray<FName> RowNames = Table ? Table->GetRowNames() : TArray<FName>();
	return RowNames.Num() > 0 ? RowNames[FMath::RandRange(0, RowNames.Num() - 1)] : NAME_None;
}

void UStoryTriggerQueueSubsystem::Deinitialize()
{
	ClearActive();
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(NextStoryTimerHandle);
		World->GetTimerManager().ClearTimer(MusicRestoreTimerHandle);
		World->GetTimerManager().ClearTimer(FollowUpTimerHandle);
	}
	Pending.Empty();
	Super::Deinitialize();
}

bool UStoryTriggerQueueSubsystem::AreStoryWidgetsEnabled()
{
	bool bEnabled = true;
	if (GConfig)
	{
		GConfig->GetBool(TEXT("StoryQueue"), TEXT("ShowStoryWidgets"), bEnabled, GGameUserSettingsIni);
	}
	return bEnabled;
}

void UStoryTriggerQueueSubsystem::SkipDisabledStories()
{
	Pending.Empty();
	if (ActiveWidget)
	{
		return; // ClearActive reports the end once the current one closes.
	}
	// Next tick: the sources lower the music on OnStoryTriggered right AFTER they enqueued.
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(this, [this]()
		{
			if (!ActiveWidget && Pending.Num() == 0)
			{
				ReportStoryEndToAll();
			}
		}));
	}
}

void UStoryTriggerQueueSubsystem::SetDefaultSoundVolume(float Volume)
{
	DefaultSoundVolume = Volume;
}

void UStoryTriggerQueueSubsystem::SetMasterVolume(float Volume)
{
	if (MasterSoundClass)
	{
		MasterSoundClass->Properties.Volume = Volume;
	}
}

float UStoryTriggerQueueSubsystem::GetMasterVolume() const
{
	if (MasterSoundClass)
	{
		return MasterSoundClass->Properties.Volume;
	}
	return 1.0f;
}

void UStoryTriggerQueueSubsystem::EnqueueStory(const FStoryQueueItem& Item)
{
	Pending.Add(Item);

	// Remember the source - see SourcesSinceIdle in the header. Whoever turns down the music
	// when triggering has to learn about the end even if another source has become
	// the active one in between.
	if (Item.TriggeringSource.IsValid())
	{
		SourcesSinceIdle.AddUnique(Item.TriggeringSource);
	}

	TryPlayNext();
}

void UStoryTriggerQueueSubsystem::ReportStoryEndToAll()
{
	TSet<UObject*> Reported;
	for (const TWeakObjectPtr<UObject>& SupplySource : SourcesSinceIdle)
	{
		if (!SupplySource.IsValid())
		{
			continue;
		}

		if (AStoryTriggerActor* Actor = Cast<AStoryTriggerActor>(SupplySource.Get()))
		{
			Actor->OnStoryFinished.Broadcast();
		}
		else if (UStoryTriggerComponent* Comp = Cast<UStoryTriggerComponent>(SupplySource.Get()))
		{
			Comp->OnStoryFinished.Broadcast();
		}
		Reported.Add(SupplySource.Get());
	}

	SourcesSinceIdle.Empty();

	// A source that lowered the music can be gone by now (a boss with its trigger, a destroyed
	// actor) - then nobody restored it and the music stayed quiet until the level changed.
	// All trigger actors share the one cassette and RestoreVolume is idempotent, so every
	// trigger actor still in the world is told as well.
	if (UWorld* World = GetWorld())
	{
		for (TActorIterator<AStoryTriggerActor> It(World); It; ++It)
		{
			if (IsValid(*It) && !Reported.Contains(*It))
			{
				It->OnStoryFinished.Broadcast();
			}
		}
	}
}

void UStoryTriggerQueueSubsystem::ClearActive()
{
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearTimer(ActiveTimerHandle);
		World->GetTimerManager().ClearTimer(FollowUpTimerHandle);
	}

	// 03.10.2026: OnStoryFinished is NOT sent per item any more while more stories are waiting.
	// The source BPs restore the music on it - mid-queue that raised the music for the next
	// story, and the next story never lowered it again (it had broadcast OnStoryTriggered
	// already when it was enqueued). The end of the whole queue below notifies everyone.
	if (bIsStoryActive)
	{
		bIsStoryActive = false;
		GlobalSoundMultiplier = 1.0f;
	}

	if (ActiveWidget)
	{
		ActiveWidget->SetVisibility(ESlateVisibility::Collapsed);
		ActiveWidget = nullptr;
	}

	// If nothing is left in the queue, the narration has really ended: then ALL
	// sources get their OnStoryFinished, not only the last active one. Without that the music
	// lowered by an earlier source stayed quiet (see SourcesSinceIdle in the header).
	if (Pending.Num() == 0)
	{
		ReportStoryEndToAll();
	}
}

void UStoryTriggerQueueSubsystem::TryPlayNext()
{
	if (ActiveWidget)
	{
		return; // Already showing something
	}

	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	if (World->GetTimerManager().IsTimerActive(NextStoryTimerHandle))
	{
		return; // Waiting for delay
	}

	if (Pending.Num() == 0)
	{
		return;
	}

	if (!AreStoryWidgetsEnabled())
	{
		SkipDisabledStories();
		return;
	}

	CurrentItem = Pending[0];
	Pending.RemoveAt(0);

	FStoryQueueItem Item = CurrentItem;

	// Fallback: if no widget class provided, default to base class
	if (!Item.WidgetClass)
	{
		Item.WidgetClass = UStoryWidgetBase::StaticClass();
	}

	// FIX (22.08.2026): only lower the volume once the story
	// really runs.
	//
	// Before, bIsStoryActive = true and GlobalSoundMultiplier = LowerVolume were already here,
	// i.e. BEFORE two exits: the missing PlayerController directly below and the case
	// that no widget comes about. If one of them was taken, the volume stayed at
	// 0.4 and there was neither a widget nor a close timer that would ever have raised it
	// again - ClearActive() is only reached via this timer. The music then stayed
	// quiet until the level change.
	//
	// Both are therefore only set further below, right when arming the timer that also
	// removes it again. State and its teardown belong together.

	// A story widget belongs in a LOCAL viewport. On a dedicated server, however,
	// GetPlayerController(World, 0) returns the controller of the REMOTE player - no
	// controller there is local. CreateWidget then rejects it ("Only Local Player Controllers can be
	// assigned to widgets") and the story is still noted as running. So explicitly
	// fetch the first local controller and do not even start without one.
	APlayerController* PC = GEngine ? GEngine->GetFirstLocalPlayerController(World) : nullptr;
	if (!PC)
	{
		return;
	}

	UStoryWidgetBase* Widget = nullptr;
	if (AExtendedCameraBase* Cam = Cast<AExtendedCameraBase>(PC->GetPawn()))
	{
		if (Cam->StoryWidget)
		{
			Widget = Cam->StoryWidget;
		}
	}

	if (!Widget)
	{
		Widget = CreateWidget<UStoryWidgetBase>(PC, Item.WidgetClass);
		if (Widget)
		{
			Widget->AddToViewport();
			Widget->SetAlignmentInViewport(FVector2D(0.5f, 0.5f));

			int32 SizeX = 0, SizeY = 0;
			PC->GetViewportSize(SizeX, SizeY);
			const FVector2D CenterPos(0.5f * SizeX, 0.5f * SizeY);
			Widget->SetPositionInViewport(CenterPos, false);
		}
	}

	if (!Widget)
	{
		TryPlayNext();
		return;
	}

	// Resolve soft references (prefer soft over hard)
	UTexture2D* ResolvedTexture = Item.Image;
	UMaterialInterface* ResolvedMaterial = Item.Material;
	if (Item.MaterialSoft.IsValid() || Item.MaterialSoft.ToSoftObjectPath().IsValid())
	{
		ResolvedMaterial = Item.MaterialSoft.LoadSynchronous();
	}
	if (!ResolvedMaterial && (Item.ImageSoft.IsValid() || Item.ImageSoft.ToSoftObjectPath().IsValid()))
	{
		ResolvedTexture = Item.ImageSoft.LoadSynchronous();
	}

	Widget->SetVisibility(ESlateVisibility::Visible);
	Widget->StartStory(Item.Text, ResolvedTexture, ResolvedMaterial);

	// The length of all audio of this item: Sound, then each follow-up after FollowUpGap. 0 = none / looping.
	float AudioSeconds = 0.f;
	if (Item.Sound)
	{
		PlayVoice(Item.Sound);
		// ActiveWidget is still the previous one here (set below) - start the voice on the new widget directly.
		Widget->BeginVoice();
		AudioSeconds = Item.Sound->GetDuration();
		const float Gap = FMath::Max(0.f, Item.FollowUpGap);
		for (const USoundBase* FollowUp : Item.FollowUpSounds)
		{
			const float Dur = FollowUp ? FollowUp->GetDuration() : 0.f;
			if (Dur > 0.f && Dur < INDEFINITELY_LOOPING_DURATION && AudioSeconds < INDEFINITELY_LOOPING_DURATION)
			{
				AudioSeconds += Gap + Dur;
			}
		}
		NextFollowUp = 0;
		World->GetTimerManager().ClearTimer(FollowUpTimerHandle);
		if (Item.FollowUpSounds.Num() > 0 && AudioSeconds > 0.f && Item.Sound->GetDuration() < INDEFINITELY_LOOPING_DURATION)
		{
			World->GetTimerManager().SetTimer(FollowUpTimerHandle, this, &UStoryTriggerQueueSubsystem::PlayNextFollowUp,
				FMath::Max(Item.Sound->GetDuration() + Gap, 0.01f), false);
		}
	}

	// Lip-sync: the portrait talks exactly as long as the voice line (and its follow-ups) plays.
	if (Item.Sound && AudioSeconds > 0.f && AudioSeconds < INDEFINITELY_LOOPING_DURATION)
	{
		Widget->SetSpeakingForSeconds(AudioSeconds);
	}

	ActiveWidget = Widget;

	// From here on the story is certainly visible and the close timer is armed below -
	// only now may the rest of the soundscape get quieter (see note above).
	bIsStoryActive = true;
	if (!Item.Sound)
	{
		// Nothing is spoken: the other voices stay as loud as they are.
		GlobalSoundMultiplier = 1.0f;
	}
	else if (Item.TriggeringSource.IsValid())
	{
		if (AStoryTriggerActor* Actor = Cast<AStoryTriggerActor>(Item.TriggeringSource.Get()))
		{
			GlobalSoundMultiplier = Actor->LowerVolume;
		}
		else if (UStoryTriggerComponent* Comp = Cast<UStoryTriggerComponent>(Item.TriggeringSource.Get()))
		{
			GlobalSoundMultiplier = Comp->LowerVolume;
		}
	}
	else
	{
		GlobalSoundMultiplier = 0.4f; // Default lowering
	}

	// Close-timer: by default keep the widget open until the audio finishes (+ AudioEndExtraDelay).
	// Fall back to the fixed LifetimeSeconds when bTillAudioEnds is off, there is no sound, or the
	// sound loops indefinitely (GetDuration returns INDEFINITELY_LOOPING_DURATION).
	float DisplayTime = Item.LifetimeSeconds;
	World->GetTimerManager().ClearTimer(MusicRestoreTimerHandle);
	if (Item.bTillAudioEnds && Item.Sound)
	{
		const float Dur = AudioSeconds;
		if (Dur > 0.f && Dur < INDEFINITELY_LOOPING_DURATION)
		{
			DisplayTime = Dur + FMath::Max(0.f, Item.AudioEndExtraDelay);
			// The text may stay up a little longer for reading; the music comes back shortly after
			// the voice ends (the cassette fades it up).
			World->GetTimerManager().SetTimer(MusicRestoreTimerHandle, this,
				&UStoryTriggerQueueSubsystem::OnMusicRestoreDue, Dur + MusicRestoreDelay, false);
		}
	}

	// A close timer must ALWAYS be armed. FStoryQueueItem::LifetimeSeconds defaults to 0 and
	// bTillAudioEnds to true, so any entry without a sound (or with an indefinitely looping one)
	// ended up here with DisplayTime == 0. The old code then simply skipped the timer, ActiveWidget
	// stayed set forever, and TryPlayNext() bailed out at its first check - one silent entry
	// blocked the whole rest of the queue and nobody spoke again.
	if (DisplayTime <= 0.f)
	{
		DisplayTime = FallbackDisplaySeconds;
	}
	World->GetTimerManager().SetTimer(ActiveTimerHandle, this, &UStoryTriggerQueueSubsystem::OnActiveLifetimeFinished, DisplayTime, false);
}

void UStoryTriggerQueueSubsystem::PlayVoice(USoundBase* Sound)
{
	UWorld* World = GetWorld();
	if (!World || !Sound)
	{
		return;
	}
	// A component instead of PlaySound2D: only a component reports the loudness of what it plays, and the delegate
	// has to be bound BEFORE Play (UAudioComponent::PlayInternal turns the envelope on only when it is bound).
	if (UAudioComponent* Voice = UGameplayStatics::CreateSound2D(World, Sound))
	{
		// Fast envelope (engine default releases over 100 ms - the mouth closed visibly late).
		Voice->EnvelopeFollowerAttackTime = 5;
		Voice->EnvelopeFollowerReleaseTime = 30;
		Voice->OnAudioSingleEnvelopeValueNative.AddUObject(this, &UStoryTriggerQueueSubsystem::OnVoiceEnvelope);
		// The real end of the line: only now may the mouth close (it keeps talking while the audio plays).
		Voice->OnAudioFinishedNative.AddWeakLambda(this, [this](UAudioComponent*)
		{
			if (ActiveWidget)
			{
				ActiveWidget->EndVoice();
			}
		});
		if (ActiveWidget)
		{
			ActiveWidget->BeginVoice();
		}
		Voice->Play();
		return;
	}
	UGameplayStatics::PlaySound2D(World, Sound);
}

void UStoryTriggerQueueSubsystem::OnVoiceEnvelope(const UAudioComponent* Component, const USoundWave* Wave, const float Value)
{
	if (ActiveWidget)
	{
		ActiveWidget->SetVoiceEnvelope(Value);
	}
}

void UStoryTriggerQueueSubsystem::PlayNextFollowUp()
{
	UWorld* World = GetWorld();
	if (!World || !ActiveWidget)
	{
		return;
	}
	// Skip empty or unplayable entries; play the next one and arm the timer for the one after it.
	while (CurrentItem.FollowUpSounds.IsValidIndex(NextFollowUp))
	{
		USoundBase* Sound = CurrentItem.FollowUpSounds[NextFollowUp++];
		const float Dur = Sound ? Sound->GetDuration() : 0.f;
		if (Dur <= 0.f || Dur >= INDEFINITELY_LOOPING_DURATION)
		{
			continue;
		}
		PlayVoice(Sound);
		if (CurrentItem.FollowUpSounds.IsValidIndex(NextFollowUp))
		{
			World->GetTimerManager().SetTimer(FollowUpTimerHandle, this, &UStoryTriggerQueueSubsystem::PlayNextFollowUp,
				Dur + FMath::Max(0.f, CurrentItem.FollowUpGap), false);
		}
		return;
	}
}

void UStoryTriggerQueueSubsystem::OnMusicRestoreDue()
{
	// Only when nothing else is waiting - otherwise the next line follows and the music stays down.
	// ClearActive later notifies again; RestoreVolume ignores the repeat.
	if (Pending.Num() == 0)
	{
		ReportStoryEndToAll();
	}
}

void UStoryTriggerQueueSubsystem::OnNextStoryDelayFinished()
{
	// 19.10.2026: the pause timer called TryPlayNext directly. During its own callback,
	// however, IsTimerActive still reports it as active (status Executing) - TryPlayNext bailed out at the
	// pause check, and the next story stayed put forever. With a non-empty
	// queue ReportStoryEndToAll never came either: the music stayed quiet (seen with the
	// WinCondition announcement of Cmdr. Vael right after a Philosophy line).
	NextStoryTimerHandle.Invalidate();
	TryPlayNext();
}

void UStoryTriggerQueueSubsystem::OnActiveLifetimeFinished()
{
	ClearActive();

	// Add 3s delay before proceeding to next item
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().SetTimer(NextStoryTimerHandle, this, &UStoryTriggerQueueSubsystem::OnNextStoryDelayFinished, 3.0f, false);
	}
}
