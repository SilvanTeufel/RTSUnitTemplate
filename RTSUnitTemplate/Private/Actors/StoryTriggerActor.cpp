// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Actors/StoryTriggerActor.h"
#include "Core/RTSLog.h"
#include "Components/BoxComponent.h"
#include "Kismet/GameplayStatics.h"
#include "Characters/Unit/UnitBase.h"
#include "Widgets/StoryWidgetBase.h"
#include "TimerManager.h"
#include "Controller/PlayerController/ControllerBase.h"
#include "System/StoryTriggerQueueSubsystem.h"
#include "Engine/GameInstance.h"
#include "Engine/Engine.h"
#include "Engine/DataTable.h"
#include "EngineUtils.h"
#include "Core/UnitData.h"
#include "Actors/WinLoseConfigActor.h"

namespace
{
	// Which row sequences of EnqueueStoryRows already ran, per world (weak: a restart shows them again).
	TMap<TWeakObjectPtr<UWorld>, TSet<FString>> PlayedFollow;

	// Last game time a CooldownGroup spoke, per world.
	TMap<TWeakObjectPtr<UWorld>, TMap<FName, double>> GroupLastFiredTimes;
}

AStoryTriggerActor::AStoryTriggerActor()
{
    PrimaryActorTick.bCanEverTick = false;
    bReplicates = true;

    TriggerBox = CreateDefaultSubobject<UBoxComponent>(TEXT("TriggerBox"));
    RootComponent = TriggerBox;

    TriggerBox->SetBoxExtent(FVector(45.f, 45.f, 90.f));
    TriggerBox->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
    TriggerBox->SetCollisionResponseToAllChannels(ECollisionResponse::ECR_Ignore);
    TriggerBox->SetCollisionResponseToChannel(ECC_Pawn, ECollisionResponse::ECR_Overlap);
    TriggerBox->SetGenerateOverlapEvents(true);
    TriggerBox->SetHiddenInGame(true);
}

void AStoryTriggerActor::BeginPlay()
{
    Super::BeginPlay();

    // Load row from DataTable: either a random row (if UseRandomRow) or by StoryRowId.
    // With a row sequence (StoryRowIds) this is skipped - it is only read at trigger time.
    LoadRow(false);

    if (TriggerBox)
    {
        TriggerBox->OnComponentBeginOverlap.AddDynamic(this, &AStoryTriggerActor::OnOverlapBegin);
    }

    if (UWorld* World = GetWorld())
    {
        if (RepeatIntervalSeconds > 0.f)
        {
            const float FirstDelay = RepeatFirstDelaySeconds >= 0.f ? RepeatFirstDelaySeconds : RepeatIntervalSeconds;
            World->GetTimerManager().SetTimer(RepeatTimer, this, &AStoryTriggerActor::HandleRepeat,
                                              RepeatIntervalSeconds, true, FMath::Max(0.01f, FirstDelay));
        }
        if (ProximityRadius > 0.f)
        {
            World->GetTimerManager().SetTimer(ProximityTimer, this, &AStoryTriggerActor::CheckProximity,
                                              FMath::Max(0.1f, ProximityCheckInterval), true);
        }
    }
}

void AStoryTriggerActor::LoadRow(bool bReroll)
{
    if (!StoryDataTable || StoryRowIds.Num() > 0)
    {
        return;
    }

    // A table of another row type (e.g. a StoryModule FStoryLineRow table) finds no row at all and
    // the widget shows its placeholder "This is a StoryText" without audio - say so instead.
    if (StoryDataTable->GetRowStruct() && !StoryDataTable->GetRowStruct()->IsChildOf(FStoryWidgetTable::StaticStruct()))
    {
        UE_LOG(LogRTSActor, Error, TEXT("[Story] '%s': StoryDataTable '%s' has row type '%s', expected FStoryWidgetTable."),
               *GetName(), *StoryDataTable->GetName(), *StoryDataTable->GetRowStruct()->GetName());
        return;
    }

    static const FString ContextString(TEXT("StoryTriggerActor_Load"));
    const FStoryWidgetTable* Row = nullptr;
    if (UseRandomRow)
    {
        // A row drawn but never shown yet (BeginPlay) is kept for the first repeat - otherwise every
        // map start would throw one line of the deck away unheard.
        if (!bReroll || !bRandomRowUnused)
        {
            // Shuffled deck per table in the game instance: all lines once before any repeats, no
            // line twice in a row, and the round carries over map changes (UStoryTriggerQueueSubsystem).
            LastRandomRow = UStoryTriggerQueueSubsystem::DrawRandomRowFor(this, StoryDataTable);
            bRandomRowUnused = true;
        }
        if (!LastRandomRow.IsNone())
        {
            Row = StoryDataTable->FindRow<FStoryWidgetTable>(LastRandomRow, ContextString, true);
        }
    }
    else if (!StoryRowId.IsNone())
    {
        Row = StoryDataTable->FindRow<FStoryWidgetTable>(StoryRowId, ContextString, true);
    }

    if (Row)
    {
        StoryWidgetClass = Row->StoryWidgetClass;
        TriggerSound = Row->TriggerSound;
        StoryText = Row->StoryText;
        StoryImage = Row->StoryImage;
        StoryMaterial = Row->StoryMaterial;
        StoryImageSoft = Row->StoryImageSoft;
        StoryMaterialSoft = Row->StoryMaterialSoft;
        WidgetLifetimeSeconds = Row->WidgetLifetimeSeconds;
        bTillAudioEnds = Row->bTillAudioEnds;
        AudioEndExtraDelay = Row->AudioEndExtraDelay;
    }
}

bool AStoryTriggerActor::LocalPlayerMatchesTeam() const
{
    APlayerController* LocalPC = UGameplayStatics::GetPlayerController(GetWorld(), 0);
    const AControllerBase* LocalRTSController = LocalPC ? Cast<AControllerBase>(LocalPC) : nullptr;
    return LocalRTSController && LocalRTSController->SelectableTeamId == TeamId;
}

bool AStoryTriggerActor::PassesPacing() const
{
    const UWorld* World = GetWorld();
    if (!World)
    {
        return false;
    }
    const double Now = World->GetTimeSeconds();
    if (Now < MinGameTimeSeconds)
    {
        return false;
    }
    if (!CooldownGroup.IsNone())
    {
        if (const TMap<FName, double>* Groups = GroupLastFiredTimes.Find(World))
        {
            if (const double* Last = Groups->Find(CooldownGroup))
            {
                return Now - *Last >= GroupCooldownSeconds;
            }
        }
    }
    return true;
}

void AStoryTriggerActor::MarkPacingFired()
{
    UWorld* World = GetWorld();
    if (World && !CooldownGroup.IsNone())
    {
        GroupLastFiredTimes.FindOrAdd(World).Add(CooldownGroup, World->GetTimeSeconds());
    }
}

void AStoryTriggerActor::HandleRepeat()
{
    if (!LocalPlayerMatchesTeam() || !PassesPacing())
    {
        return;
    }
    MarkPacingFired();
    LoadRow(true);
    QueueStory();
}

void AStoryTriggerActor::CheckProximity()
{
    if (bTriggerOnce && bHasTriggered)
    {
        GetWorldTimerManager().ClearTimer(ProximityTimer);
        return;
    }
    if (!LocalPlayerMatchesTeam() || !PassesPacing())
    {
        return;
    }

    const FVector Here = GetActorLocation();
    const float RadiusSq = FMath::Square(ProximityRadius);
    for (TActorIterator<AUnitBase> It(GetWorld()); It; ++It)
    {
        const AUnitBase* Unit = *It;
        if (!IsValid(Unit) || Unit->TeamId != TriggerTeamId || Unit->bIsBuilding)
        {
            continue;
        }
        if (Unit->GetUnitState() == UnitData::Dead)
        {
            continue;
        }
        if (FVector::DistSquared2D(Unit->GetMassActorLocation(), Here) <= RadiusSq)
        {
            bHasTriggered = true;
            MarkPacingFired();
            if (bTriggerOnce)
            {
                GetWorldTimerManager().ClearTimer(ProximityTimer);
                if (TriggerBox)
                {
                    TriggerBox->SetGenerateOverlapEvents(false);
                    TriggerBox->SetCollisionEnabled(ECollisionEnabled::NoCollision);
                }
            }
            QueueStory();
            return;
        }
    }
}

void AStoryTriggerActor::OnOverlapBegin(UPrimitiveComponent* OverlappedComp, AActor* OtherActor, UPrimitiveComponent* OtherComp, int32 OtherBodyIndex, bool bFromSweep, const FHitResult& SweepResult)
{
    if (bTriggerOnce && bHasTriggered)
    {
        return;
    }

    AUnitBase* Unit = Cast<AUnitBase>(OtherActor);
    if (!Unit)
    {
        return;
    }

    // Team gate: only trigger for units with matching team id
    if (Unit->TeamId != TriggerTeamId)
    {
        return;
    }

    // Local player team gate: only show for players whose controller team matches
    APlayerController* LocalPC = UGameplayStatics::GetPlayerController(GetWorld(), 0);
    AControllerBase* LocalRTSController = LocalPC ? Cast<AControllerBase>(LocalPC) : nullptr;
    if (!LocalRTSController || LocalRTSController->SelectableTeamId != TeamId)
    {
        // Do not show UI/sound for other teams' players
        return;
    }

    // Too early or the group just spoke: stay armed (the next overlap may fire it).
    if (!PassesPacing())
    {
        return;
    }

    bHasTriggered = true;
    MarkPacingFired();

    // Disable further overlaps to save resources
    if (TriggerBox && bTriggerOnce)
    {
        TriggerBox->SetGenerateOverlapEvents(false);
        TriggerBox->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    }

    QueueStory();
}


void AStoryTriggerActor::TriggerStory()
{
    if (bTriggerOnce && bHasTriggered)
    {
        return;
    }

    bHasTriggered = true;

    // Triggered by hand means: no team gate. Whoever places the call knows what he wants.
    // The trigger area is disabled anyway, so the scene does not come again later
    // by walking in.
    if (TriggerBox && bTriggerOnce)
    {
        TriggerBox->SetGenerateOverlapEvents(false);
        TriggerBox->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    }

    QueueStory();
}


void AStoryTriggerActor::QueueStory()
{
    bRandomRowUnused = false;

    // Several rows? Then queue each one individually. The queue plays them one after another
    // and keeps only one widget open at a time - so never more than one character speaks.
    if (StoryRowIds.Num() > 0 && StoryDataTable)
    {
        static const FString Context(TEXT("StoryTriggerActor_Folge"));
        int32 Queued = 0;
        bool bWithSound = false;
        for (const FName& RowId : StoryRowIds)
        {
            if (RowId.IsNone())
            {
                continue;
            }
            if (const FStoryWidgetTable* TableRow = StoryDataTable->FindRow<FStoryWidgetTable>(RowId, Context, true))
            {
                EnqueueRow(*TableRow);
                ++Queued;
                bWithSound |= TableRow->TriggerSound != nullptr;
            }
            else
            {
            }
        }

        if (Queued > 0)
        {
            // Without any audio nothing speaks - the music (cassette, game sounds) stays as loud as it is.
            if (bWithSound)
            {
                OnStoryTriggered.Broadcast();
            }
            return;
        }

        // Not a single row found: better show the remembered single row than nothing at all.
    }

    // Old behaviour: the one row remembered in BeginPlay.
    if (UWorld* World = GetWorld())
    {
        if (UGameInstance* GI = World->GetGameInstance())
        {
            if (UStoryTriggerQueueSubsystem* Queue = GI->GetSubsystem<UStoryTriggerQueueSubsystem>())
            {
                FStoryQueueItem Item;
                Item.WidgetClass = StoryWidgetClass;
                Item.Text = StoryText;
                Item.Image = StoryImage.Get();
                Item.Material = StoryMaterial.Get();
                Item.ImageSoft = StoryImageSoft;
                Item.MaterialSoft = StoryMaterialSoft;
                Item.LifetimeSeconds = WidgetLifetimeSeconds;
                Item.Sound = TriggerSound;
                Item.bTillAudioEnds = bTillAudioEnds;
                Item.AudioEndExtraDelay = AudioEndExtraDelay;
                Item.TriggeringSource = this;
                Queue->EnqueueStory(Item);
                if (Item.Sound)
                {
                    OnStoryTriggered.Broadcast();   // music only goes down for a spoken line
                }
            }
        }
    }
}


void AStoryTriggerActor::EnqueueStoryRows(UObject* WorldContextObject, UDataTable* StoryTable,
                                          const TArray<FName>& RowIds,
                                          TSubclassOf<UStoryWidgetBase> FallbackWidgetClass)
{
	if (!StoryTable || RowIds.Num() == 0)
	{
		return;
	}

	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::LogAndReturnNull) : nullptr;
	UGameInstance* GI = World ? World->GetGameInstance() : nullptr;
	UStoryTriggerQueueSubsystem* Queue = GI ? GI->GetSubsystem<UStoryTriggerQueueSubsystem>() : nullptr;
	if (!Queue)
	{
		return;
	}

	// ONE row sequence runs only once per match. The bosses call this in IsDead - but in endless survival a new boss
	// comes wave after wave (plus the small Krakens), and the dialogue Cog-9 / Vael looped endlessly.
	FString Follow = StoryTable->GetPathName();
	for (const FName& RowId : RowIds)
	{
		Follow += TEXT("|") + RowId.ToString();
	}
	for (auto It = PlayedFollow.CreateIterator(); It; ++It)
	{
		if (!It.Key().IsValid())
		{
			It.RemoveCurrent();
		}
	}
	TSet<FString>& Played = PlayedFollow.FindOrAdd(World);
	if (Played.Contains(Follow))
	{
		return;
	}
	Played.Add(Follow);

	// No story dialogue in endless survival (the time enters the leaderboard): there Vael instead speaks one of
	// her philosophy lines - via the actor that draws them randomly in the level anyway.
	bool bSurvival = false;
	for (TActorIterator<AWinLoseConfigActor> It(World); It && !bSurvival; ++It)
	{
		bSurvival = It->bReportSurvivalScore;
	}
	if (bSurvival)
	{
		AStoryTriggerActor* Line = nullptr;
		for (TActorIterator<AStoryTriggerActor> It(World); It; ++It)
		{
			if (It->UseRandomRow && It->StoryDataTable && It->StoryDataTable != StoryTable && (!Line || It->RepeatIntervalSeconds > 0.f))
			{
				Line = *It;
			}
		}
		if (Line)
		{
			Line->HandleRepeat();
		}
		return;
	}

	static const FString Context(TEXT("StoryTriggerActor_Statisch"));
	for (const FName& RowId : RowIds)
	{
		if (RowId.IsNone())
		{
			continue;
		}

		const FStoryWidgetTable* TableRow = StoryTable->FindRow<FStoryWidgetTable>(RowId, Context, true);
		if (!TableRow)
		{
			continue;
		}

		FStoryQueueItem Item;
		Item.WidgetClass = TableRow->StoryWidgetClass ? TableRow->StoryWidgetClass : FallbackWidgetClass;
		Item.Text = TableRow->StoryText;
		Item.Image = TableRow->StoryImage;
		Item.Material = TableRow->StoryMaterial;
		Item.ImageSoft = TableRow->StoryImageSoft;
		Item.MaterialSoft = TableRow->StoryMaterialSoft;
		Item.LifetimeSeconds = TableRow->WidgetLifetimeSeconds;
		Item.Sound = TableRow->TriggerSound;
		Item.bTillAudioEnds = TableRow->bTillAudioEnds;
		Item.AudioEndExtraDelay = TableRow->AudioEndExtraDelay;
		Queue->EnqueueStory(Item);
	}
}


void AStoryTriggerActor::EnqueueRow(const FStoryWidgetTable& TableRow)
{
    UWorld* World = GetWorld();
    UGameInstance* GI = World ? World->GetGameInstance() : nullptr;
    UStoryTriggerQueueSubsystem* Queue = GI ? GI->GetSubsystem<UStoryTriggerQueueSubsystem>() : nullptr;
    if (!Queue)
    {
        return;
    }

    FStoryQueueItem Item;
    // The widget class may stay empty in the table - then the one set on the actor applies.
    Item.WidgetClass = TableRow.StoryWidgetClass ? TableRow.StoryWidgetClass : StoryWidgetClass;
    Item.Text = TableRow.StoryText;
    Item.Image = TableRow.StoryImage;
    Item.Material = TableRow.StoryMaterial;
    Item.ImageSoft = TableRow.StoryImageSoft;
    Item.MaterialSoft = TableRow.StoryMaterialSoft;
    Item.LifetimeSeconds = TableRow.WidgetLifetimeSeconds;
    Item.Sound = TableRow.TriggerSound;
    Item.bTillAudioEnds = TableRow.bTillAudioEnds;
    Item.AudioEndExtraDelay = TableRow.AudioEndExtraDelay;
    Item.TriggeringSource = this;
    Queue->EnqueueStory(Item);
}


void AStoryTriggerActor::RemoveActiveWidget()
{
    if (UWorld* World = GetWorld())
    {
        World->GetTimerManager().ClearTimer(RemoveWidgetTimer);
    }

    if (ActiveWidget)
    {
        ActiveWidget->RemoveFromParent();
        ActiveWidget = nullptr;
    }
}
