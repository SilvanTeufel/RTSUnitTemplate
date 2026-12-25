// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "GameFramework/SaveGame.h"
#include "SurvivalScoreSubsystem.generated.h"

/** One entry of the leaderboard. */
USTRUCT(BlueprintType)
struct FSurvivalScoreEntry
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadWrite, Category = "RTSUnitTemplate|Survival")
	FString PlayerName;

	/** Survived time in seconds. */
	UPROPERTY(BlueprintReadWrite, Category = "RTSUnitTemplate|Survival")
	float Seconds = 0.f;

	/** Boss wave reached. */
	UPROPERTY(BlueprintReadWrite, Category = "RTSUnitTemplate|Survival")
	int32 Waves = 0;

	/** Unix time of the run. */
	UPROPERTY(BlueprintReadWrite, Category = "RTSUnitTemplate|Survival")
	int64 UnixTime = 0;
};

/** Save object of the leaderboard - one list per map. */
UCLASS()
class RTSUNITTEMPLATE_API USurvivalScoreSave : public USaveGame
{
	GENERATED_BODY()

public:
	UPROPERTY()
	TMap<FString, FString> MapToJson;
};

/**
 * Keeps track of the best times of endless survival.
 *
 * Always saved locally so the list works without network. Additionally the
 * time can be reported as an EOS stat; the actual ranking then arises in the
 * Epic portal from this stat (a leaderboard there has to point to the same name).
 */
UCLASS()
class RTSUNITTEMPLATE_API USurvivalScoreSubsystem : public UGameInstanceSubsystem
{
	GENERATED_BODY()

public:
	/**
	 * Remembers a run that does NOT belong in the leaderboard (easy difficulty).
	 * The end screen then shows only this time instead of the list (GetScoreboardText).
	 */
	void SetUnrankedRun(const FString& MapName, float Seconds, int32 Waves, const FText& Difficulty);

	/** Enters a run and returns whether it was a new best time. */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Survival")
	bool SubmitScore(const FString& MapName, const FString& PlayerName, float Seconds, int32 Waves);

	/**
	 * The last ranked run on this world's map was a new best time (SubmitScore). The end screen
	 * celebrates it (UWinLoseWidget). OutPreviousBest = 0 if it was the first run on the map.
	 */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Survival", meta = (WorldContext = "WorldContextObject"))
	static bool WasNewHighscore(const UObject* WorldContextObject, float& OutSeconds, float& OutPreviousBest, int32& OutWaves);

	/** Returns the leaderboard of a map, descending by time. */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "RTSUnitTemplate|Survival")
	TArray<FSurvivalScoreEntry> GetScores(const FString& MapName, int32 MaxEntries = 10) const;

	/** Best time of a map in seconds (0 if nothing has been entered yet). */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "RTSUnitTemplate|Survival")
	float GetBestSeconds(const FString& MapName) const;

	/** "1h 23m 45s" - for display in the HUD. */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "RTSUnitTemplate|Survival")
	static FString FormatSeconds(float Seconds);

	/**
	 * Ready-made display text of the leaderboard ("1. Name - 1h 02m 30s (Welle 12)").
	 * Static with WorldContext so a widget can get it in one node; the
	 * map name is determined itself and stripped of the PIE prefix.
	 */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Survival",
		meta = (WorldContext = "WorldContextObject"))
	static FString GetScoreboardText(const UObject* WorldContextObject, int32 MaxEntries = 5);

	/** Name of the EOS stat under which the time is reported. */
	UPROPERTY(BlueprintReadWrite, Category = "RTSUnitTemplate|Survival")
	FString EosStatName = TEXT("SurvivalSeconds");

	/**
	 * The last finished run of this session: map, survived time, boss wave and whether it counted for the best
	 * times (competitive). False when no run finished yet. The online leaderboard upload reads it.
	 */
	bool GetLastRun(FString& OutMap, float& OutSeconds, int32& OutWaves, bool& bOutRanked) const;

	/** How many entries are kept per map. */
	UPROPERTY(BlueprintReadWrite, Category = "RTSUnitTemplate|Survival")
	int32 MaxStoredPerMap = 25;

private:
	static const TCHAR* SlotName() { return TEXT("SurvivalScores"); }

	// The last unranked run (map empty = the last run was ranked).
	FString UnrankedMap;
	float UnrankedSeconds = 0.f;
	int32 UnrankedWaves = 0;
	FText UnrankedDifficulty;
	// The last finished run at all (for GetLastRun).
	FString LastRunMap;
	float LastRunSeconds = 0.f;
	int32 LastRunWaves = 0;
	bool bLastRunRanked = false;
	// The last new best time (map empty = the last run was none).
	FString HighscoreMap;
	float HighscoreSeconds = 0.f;
	float HighscorePrevious = 0.f;
	int32 HighscoreWaves = 0;

	TArray<FSurvivalScoreEntry> LoadList(const FString& MapName) const;
	void SaveList(const FString& MapName, const TArray<FSurvivalScoreEntry>& List) const;
};
