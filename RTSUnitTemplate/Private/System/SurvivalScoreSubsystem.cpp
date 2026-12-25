// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "System/SurvivalScoreSubsystem.h"
#include "Core/RTSLog.h"

#include "Kismet/GameplayStatics.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Engine/Engine.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

namespace
{
	/** The list is stored as JSON in the save object - this keeps the format extensible. */
	TArray<FSurvivalScoreEntry> OffJson(const FString& Json)
	{
		TArray<FSurvivalScoreEntry> ResultValue;
		TArray<TSharedPtr<FJsonValue>> Values;
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Json);
		if (!FJsonSerializer::Deserialize(Reader, Values))
		{
			return ResultValue;
		}
		for (const TSharedPtr<FJsonValue>& RawValue : Values)
		{
			const TSharedPtr<FJsonObject>* Object = nullptr;
			if (!RawValue.IsValid() || !RawValue->TryGetObject(Object))
			{
				continue;
			}
			FSurvivalScoreEntry ListEntry;
			ListEntry.PlayerName = (*Object)->GetStringField(TEXT("name"));
			ListEntry.Seconds = (*Object)->GetNumberField(TEXT("seconds"));
			ListEntry.Waves = (*Object)->GetIntegerField(TEXT("waves"));
			ListEntry.UnixTime = static_cast<int64>((*Object)->GetNumberField(TEXT("time")));
			ResultValue.Add(ListEntry);
		}
		return ResultValue;
	}

	FString AfterJson(const TArray<FSurvivalScoreEntry>& List)
	{
		TArray<TSharedPtr<FJsonValue>> Values;
		for (const FSurvivalScoreEntry& E : List)
		{
			TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
			Object->SetStringField(TEXT("name"), E.PlayerName);
			Object->SetNumberField(TEXT("seconds"), E.Seconds);
			Object->SetNumberField(TEXT("waves"), E.Waves);
			Object->SetNumberField(TEXT("time"), static_cast<double>(E.UnixTime));
			Values.Add(MakeShared<FJsonValueObject>(Object));
		}
		FString Off;
		const TSharedRef<TJsonWriter<>> Schreiber = TJsonWriterFactory<>::Create(&Off);
		FJsonSerializer::Serialize(Values, Schreiber);
		return Off;
	}
}

TArray<FSurvivalScoreEntry> USurvivalScoreSubsystem::LoadList(const FString& MapName) const
{
	if (!UGameplayStatics::DoesSaveGameExist(SlotName(), 0))
	{
		return TArray<FSurvivalScoreEntry>();
	}
	USurvivalScoreSave* Save = Cast<USurvivalScoreSave>(
		UGameplayStatics::LoadGameFromSlot(SlotName(), 0));
	if (!Save)
	{
		return TArray<FSurvivalScoreEntry>();
	}
	const FString* Json = Save->MapToJson.Find(MapName);
	return Json ? OffJson(*Json) : TArray<FSurvivalScoreEntry>();
}

void USurvivalScoreSubsystem::SaveList(const FString& MapName,
                                             const TArray<FSurvivalScoreEntry>& List) const
{
	USurvivalScoreSave* Save = nullptr;
	if (UGameplayStatics::DoesSaveGameExist(SlotName(), 0))
	{
		Save = Cast<USurvivalScoreSave>(UGameplayStatics::LoadGameFromSlot(SlotName(), 0));
	}
	if (!Save)
	{
		Save = Cast<USurvivalScoreSave>(
			UGameplayStatics::CreateSaveGameObject(USurvivalScoreSave::StaticClass()));
	}
	if (!Save)
	{
		return;
	}
	Save->MapToJson.Add(MapName, AfterJson(List));
	UGameplayStatics::SaveGameToSlot(Save, SlotName(), 0);
}

bool USurvivalScoreSubsystem::GetLastRun(FString& OutMap, float& OutSeconds, int32& OutWaves, bool& bOutRanked) const
{
	if (LastRunMap.IsEmpty())
	{
		return false;
	}
	OutMap = LastRunMap;
	OutSeconds = LastRunSeconds;
	OutWaves = LastRunWaves;
	bOutRanked = bLastRunRanked;
	return true;
}

void USurvivalScoreSubsystem::SetUnrankedRun(const FString& MapName, float Seconds, int32 Waves, const FText& Difficulty)
{
	UnrankedMap = MapName;
	HighscoreMap.Reset();
	UnrankedSeconds = Seconds;
	UnrankedWaves = Waves;
	UnrankedDifficulty = Difficulty;
	LastRunMap = MapName;
	LastRunSeconds = Seconds;
	LastRunWaves = Waves;
	bLastRunRanked = false;
}

bool USurvivalScoreSubsystem::SubmitScore(const FString& MapName, const FString& PlayerName,
                                          float Seconds, int32 Waves)
{
	UnrankedMap.Reset();
	HighscoreMap.Reset();
	LastRunMap = MapName;
	LastRunSeconds = Seconds;
	LastRunWaves = Waves;
	bLastRunRanked = true;
	TArray<FSurvivalScoreEntry> List = LoadList(MapName);
	const float SoFar = List.Num() > 0 ? List[0].Seconds : 0.f;

	FSurvivalScoreEntry New;
	New.PlayerName = PlayerName.IsEmpty() ? TEXT("Spieler") : PlayerName;
	New.Seconds = Seconds;
	New.Waves = Waves;
	New.UnixTime = FDateTime::UtcNow().ToUnixTimestamp();
	List.Add(New);

	List.Sort([](const FSurvivalScoreEntry& A, const FSurvivalScoreEntry& B)
	{
		return A.Seconds > B.Seconds;
	});
	if (List.Num() > FMath::Max(1, MaxStoredPerMap))
	{
		List.SetNum(FMath::Max(1, MaxStoredPerMap));
	}
	SaveList(MapName, List);

	const bool bNewBestTime = Seconds > SoFar;
	if (bNewBestTime)
	{
		HighscoreMap = MapName;
		HighscoreSeconds = Seconds;
		HighscorePrevious = SoFar;
		HighscoreWaves = Waves;
	}
	return bNewBestTime;
}

TArray<FSurvivalScoreEntry> USurvivalScoreSubsystem::GetScores(const FString& MapName,
                                                               int32 MaxEntries) const
{
	TArray<FSurvivalScoreEntry> List = LoadList(MapName);
	if (MaxEntries > 0 && List.Num() > MaxEntries)
	{
		List.SetNum(MaxEntries);
	}
	return List;
}

float USurvivalScoreSubsystem::GetBestSeconds(const FString& MapName) const
{
	const TArray<FSurvivalScoreEntry> List = LoadList(MapName);
	return List.Num() > 0 ? List[0].Seconds : 0.f;
}

FString USurvivalScoreSubsystem::FormatSeconds(float Seconds)
{
	const int32 GrandTotal = FMath::Max(0, FMath::FloorToInt(Seconds));
	const int32 Hours = GrandTotal / 3600;
	const int32 Minutes = (GrandTotal % 3600) / 60;
	const int32 Rest = GrandTotal % 60;
	if (Hours > 0)
	{
		return FString::Printf(TEXT("%dh %02dm %02ds"), Hours, Minutes, Rest);
	}
	return FString::Printf(TEXT("%dm %02ds"), Minutes, Rest);
}

bool USurvivalScoreSubsystem::WasNewHighscore(const UObject* WorldContextObject, float& OutSeconds, float& OutPreviousBest, int32& OutWaves)
{
	OutSeconds = 0.f;
	OutPreviousBest = 0.f;
	OutWaves = 0;
	UWorld* WorldPtr = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;
	USurvivalScoreSubsystem* Leaderboard = WorldPtr && WorldPtr->GetGameInstance() ? WorldPtr->GetGameInstance()->GetSubsystem<USurvivalScoreSubsystem>() : nullptr;
	if (!Leaderboard || Leaderboard->HighscoreMap.IsEmpty())
	{
		return false;
	}
	FString Map = WorldPtr->GetMapName();
	Map.RemoveFromStart(WorldPtr->StreamingLevelsPrefix);
	if (Leaderboard->HighscoreMap != Map)
	{
		return false;
	}
	OutSeconds = Leaderboard->HighscoreSeconds;
	OutPreviousBest = Leaderboard->HighscorePrevious;
	OutWaves = Leaderboard->HighscoreWaves;
	return true;
}

FString USurvivalScoreSubsystem::GetScoreboardText(const UObject* WorldContextObject, int32 MaxEntries)
{
	UWorld* WorldPtr = GEngine ? GEngine->GetWorldFromContextObject(
		WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;
	if (!WorldPtr || !WorldPtr->GetGameInstance())
	{
		return FString();
	}
	USurvivalScoreSubsystem* Leaderboard =
		WorldPtr->GetGameInstance()->GetSubsystem<USurvivalScoreSubsystem>();
	if (!Leaderboard)
	{
		return FString();
	}

	FString Map = WorldPtr->GetMapName();
	Map.RemoveFromStart(WorldPtr->StreamingLevelsPrefix);

	// Easy difficulty: only the own time, no leaderboard.
	if (!Leaderboard->UnrankedMap.IsEmpty() && Leaderboard->UnrankedMap == Map)
	{
		return FString::Printf(TEXT("You survived %s (wave %d)\n%s - only Competitive games count for the best times.\n"),
			*FormatSeconds(Leaderboard->UnrankedSeconds), Leaderboard->UnrankedWaves, *Leaderboard->UnrankedDifficulty.ToString());
	}

	const TArray<FSurvivalScoreEntry> List = Leaderboard->GetScores(Map, MaxEntries);
	if (List.Num() == 0)
	{
		return FString();
	}

	FString Text;
	if (!Leaderboard->HighscoreMap.IsEmpty() && Leaderboard->HighscoreMap == Map)
	{
		Text += TEXT("!!!! NEW HIGHSCORE !!!!\n\n");
	}
	Text += TEXT("Best times\n");
	for (int32 i = 0; i < List.Num(); ++i)
	{
		Text += FString::Printf(TEXT("%d. %s - %s (wave %d)\n"), i + 1, *List[i].PlayerName,
			*FormatSeconds(List[i].Seconds), List[i].Waves);
	}
	return Text;
}
