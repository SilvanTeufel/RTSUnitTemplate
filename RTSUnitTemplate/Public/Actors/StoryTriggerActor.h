// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Engine/EngineTypes.h"
#include "Engine/DataTable.h"
#include "UObject/SoftObjectPtr.h"
#include "Engine/Texture2D.h"
#include "Materials/MaterialInterface.h"
#include "StoryTriggerActor.generated.h"

class UBoxComponent;
class UPrimitiveComponent;
class UStoryWidgetBase;
class USoundBase;
class UTexture2D;
class UMaterialInterface;
class AUnitBase;

USTRUCT(BlueprintType)
struct FStoryWidgetTable : public FTableRowBase
{
	GENERATED_BODY()

	// Widget class to create (choose a BP subclass of StoryWidgetBase)
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Story)
	TSubclassOf<UStoryWidgetBase> StoryWidgetClass;

	// Sound to play upon first overlap
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Story)
	TObjectPtr<USoundBase> TriggerSound = nullptr;

	// Text shown in the story widget
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Story, meta=(MultiLine=true))
	FText StoryText;

	// Optional image shown in the story widget (hard reference)
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Story)
	TObjectPtr<UTexture2D> StoryImage = nullptr;

	// Optional material shown in the story widget (hard reference; takes precedence over StoryImage if set)
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Story)
	TObjectPtr<UMaterialInterface> StoryMaterial = nullptr;

 // Soft reference variants to reduce cook size; if set, they take precedence over hard refs
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Story)
	TSoftObjectPtr<UTexture2D> StoryImageSoft;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Story)
	TSoftObjectPtr<UMaterialInterface> StoryMaterialSoft;

	// Screen-space offset from center (X=right, Y=down)
	// UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Story)
	// float ScreenOffsetX = 0.f;

	// UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Story)
	// float ScreenOffsetY = 0.f;

	// Auto-remove the widget after this many seconds (<=0 disables auto-remove)
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Story, meta=(ClampMin="0.0"))
	float WidgetLifetimeSeconds = 10.f;

	// If true, keep the widget open until TriggerSound finishes (+ AudioEndExtraDelay) instead of
	// using WidgetLifetimeSeconds. Falls back to WidgetLifetimeSeconds if there is no sound (or a
	// looping/indefinite one).
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Story)
	bool bTillAudioEnds = true;

	// Extra seconds the widget stays open after the audio finishes (only used when bTillAudioEnds).
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Story, meta=(ClampMin="0.0"))
	float AudioEndExtraDelay = 2.5f;
};

DECLARE_DYNAMIC_MULTICAST_DELEGATE(FOnStoryTriggered);
DECLARE_DYNAMIC_MULTICAST_DELEGATE(FOnStoryFinished);

UCLASS()
class RTSUNITTEMPLATE_API AStoryTriggerActor : public AActor
{
	GENERATED_BODY()
public:
	AStoryTriggerActor();

	UPROPERTY(BlueprintAssignable, Category = Story)
	FOnStoryTriggered OnStoryTriggered;

	UPROPERTY(BlueprintAssignable, Category = Story)
	FOnStoryFinished OnStoryFinished;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Story)
    float LowerVolume = 0.4f;

protected:
	virtual void BeginPlay() override;

	/**
	 * Triggers the story manually - without anyone having to enter the trigger area.
	 *
	 * Meant for hooks like OnHealthThresholdCrossed or IsDead. The name is deliberately
	 * the same as on AStoryDialogueTriggerActor, so existing Blueprint wiring does not
	 * have to be redrawn when switching over.
	 */
	UFUNCTION(BlueprintCallable, Category = "Story")
	void TriggerStory();

	/**
	 * Shows story lines WITHOUT an actor having to be in the level.
	 *
	 * Meant as a replacement for UStoryBlueprintLibrary::PlayStoryScene in places where
	 * play continues meanwhile. PlayStoryScene opens the full dialogue
	 * (WBP_StoryDialogue_AH), which takes over input and camera - in a boss fight that means
	 * the player loses control in the middle of combat. This version instead queues the
	 * lines into the StoryTriggerQueue: small picture top left, one character after
	 * another, game keeps running.
	 */
	UFUNCTION(BlueprintCallable, Category = "Story",
	          meta = (WorldContext = "WorldContextObject", AutoCreateRefTerm = "RowIds"))
	static void EnqueueStoryRows(UObject* WorldContextObject, UDataTable* StoryTable,
	                             const TArray<FName>& RowIds,
	                             TSubclassOf<UStoryWidgetBase> FallbackWidgetClass);

	UFUNCTION()
	void OnOverlapBegin(UPrimitiveComponent* OverlappedComp, AActor* OtherActor, UPrimitiveComponent* OtherComp, int32 OtherBodyIndex, bool bFromSweep, const FHitResult& SweepResult);

	// Overlap box used as the lightweight trigger
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = Story)
	TObjectPtr<UBoxComponent> TriggerBox;

	// DataTable and Row Id to load the story data from on BeginPlay
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Story|Data")
	TObjectPtr<UDataTable> StoryDataTable = nullptr;

	// If true, ignore StoryRowId and load a random row from StoryDataTable on BeginPlay
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Story|Data")
	bool UseRandomRow = false;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Story|Data")
	FName StoryRowId;

	/**
	 * Several lines one after another, in array order - for dialogues DURING the game.
	 *
	 * If the list is filled, it wins over StoryRowId and UseRandomRow. Each line is
	 * queued individually into the StoryTriggerQueue; it always shows only ONE widget at a time
	 * and starts the next only when the previous has finished. So never more than
	 * one character speaks at once, and the game keeps running normally meanwhile - unlike the
	 * AStoryDialogueTriggerActor, which takes over input and camera and therefore only belongs in
	 * story levels without gameplay.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Story|Data")
	TArray<FName> StoryRowIds;

	// Widget class to create (choose a BP subclass of StoryWidgetBase)
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = Story)
	TSubclassOf<UStoryWidgetBase> StoryWidgetClass;

	// Sound to play upon first overlap
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = Story)
	TObjectPtr<USoundBase> TriggerSound = nullptr;

	// Text shown in the story widget
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = Story, meta=(MultiLine=true))
	FText StoryText;

	// Optional image shown in the story widget (hard reference)
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = Story)
	TObjectPtr<UTexture2D> StoryImage = nullptr;

	// Optional material shown in the story widget (hard reference; takes precedence over StoryImage if set)
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = Story)
	TObjectPtr<UMaterialInterface> StoryMaterial = nullptr;

 // Soft reference variants for actor overrides as well
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = Story)
	TSoftObjectPtr<UTexture2D> StoryImageSoft;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = Story)
	TSoftObjectPtr<UMaterialInterface> StoryMaterialSoft;

	// If true, the trigger will only fire once and then disable itself
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = Story)
	bool bTriggerOnce = true;

	// Screen-space offset from center (X=right, Y=down)
	// UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = Story)
	// float ScreenOffsetX = 0.f;

	// UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = Story)
	// float ScreenOffsetY = 0.f;

	// Only units with this TeamId will trigger the story
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = Story)
	int32 TeamId = 0;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = Story)
	int32 TriggerTeamId = 0;
	// Auto-remove the widget after this many seconds (<=0 disables auto-remove)
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = Story, meta=(ClampMin="0.0"))
	float WidgetLifetimeSeconds = 10.f;

	// Keep the widget open until TriggerSound finishes (+ AudioEndExtraDelay) instead of the fixed time.
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = Story)
	bool bTillAudioEnds = true;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = Story, meta=(ClampMin="0.0"))
	float AudioEndExtraDelay = 2.5f;

	// Internal flag to ensure single execution
	UPROPERTY(VisibleInstanceOnly, Category = Story)
	bool bHasTriggered = false;

	/**
	 * Repeats the story every this many seconds (> 0). Each repeat rolls a NEW random row when
	 * UseRandomRow is set, so a timer actor walks through the table instead of replaying one line.
	 * Independent of bTriggerOnce and of the trigger box. Only the local player of TeamId sees it.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Story|Repeat", meta = (ClampMin = "0.0"))
	float RepeatIntervalSeconds = 0.f;

	/** Delay before the first repeat. < 0 uses RepeatIntervalSeconds. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Story|Repeat")
	float RepeatFirstDelaySeconds = -1.f;

	/**
	 * Fires when a living unit of TriggerTeamId comes within this radius (> 0), measured from its
	 * Mass position. Mass units carry no collision, so the overlap box alone never sees them.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Story|Proximity", meta = (ClampMin = "0.0"))
	float ProximityRadius = 0.f;

	/** How often the proximity check runs, in seconds. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Story|Proximity", meta = (ClampMin = "0.1"))
	float ProximityCheckInterval = 0.5f;

	/**
	 * Automatic triggers (box, proximity, repeat) stay silent before this many seconds of game time.
	 * Keeps the start of a match free of chatter. TriggerStory (by hand) ignores it.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Story|Pacing", meta = (ClampMin = "0.0"))
	float MinGameTimeSeconds = 0.f;

	/**
	 * Triggers sharing this group keep a common pause: after one of them spoke, the others of the group
	 * wait GroupCooldownSeconds. A blocked proximity / box trigger stays armed and fires later. None = no group.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Story|Pacing")
	FName CooldownGroup;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Story|Pacing", meta = (ClampMin = "0.0", EditCondition = "CooldownGroup != NAME_None"))
	float GroupCooldownSeconds = 120.f;

private:
	// Track the spawned widget to allow timed removal
	UPROPERTY(Transient)
	TObjectPtr<UStoryWidgetBase> ActiveWidget = nullptr;

	FTimerHandle RemoveWidgetTimer;
	FTimerHandle RepeatTimer;
	FTimerHandle ProximityTimer;

	/** Copies a table row into the actor's story fields. bReroll picks a new random row (not the last one). */
	void LoadRow(bool bReroll);

	/** The local player's team matches TeamId - the story is only shown to that side. */
	bool LocalPlayerMatchesTeam() const;

	void HandleRepeat();
	void CheckProximity();

	/** MinGameTimeSeconds and the group pause allow an automatic trigger now. */
	bool PassesPacing() const;

	/** Remembers the moment for the group pause. */
	void MarkPacingFired();

	/** Last random row, so a repeat does not play the same line twice in a row. */
	FName LastRandomRow;

	/** LastRandomRow was drawn but not shown yet - the next repeat shows it instead of drawing anew. */
	bool bRandomRowUnused = false;

	void RemoveActiveWidget();

	/** Queues the story: either the line sequence from StoryRowIds or the one remembered line. */
	void QueueStory();

	/** Builds a queue entry from a table row and queues it. */
	void EnqueueRow(const struct FStoryWidgetTable& TableRow);
};
