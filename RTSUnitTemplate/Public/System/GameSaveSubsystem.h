// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "Characters/Unit/UnitBase.h"
#include "Save/RTSSaveGame.h"
#include "GameSaveSubsystem.generated.h"

class URTSSaveGame;

DECLARE_MULTICAST_DELEGATE_TwoParams(FOnUnitSaveLoad, AUnitBase*, FUnitSaveData&);

/**
 * Subsystem for saving and loading game states incl. map change.
 */
UCLASS()
class RTSUNITTEMPLATE_API UGameSaveSubsystem : public UGameInstanceSubsystem
{
    GENERATED_BODY()

public:
    virtual void Initialize(FSubsystemCollectionBase& Collection) override;
    virtual void Deinitialize() override;

    /**
     * Gets ONLY the unlocks of the MapSwitch targets from the latest save game.
     *
     * What for: if you restart the game, you stand in front of locked portals in the menu again,
     * although the progress has long been saved. The state lives in UMapSwitchSubsystem
     * and does go into every save game, but so far it only came back via LoadGameFromSlot
     * - and that TRAVELS to the saved map. Whoever wants to stay in the menu could
     * not get it at all.
     *
     * Hence this narrow path: it reads only MapEnabledSwitchTags and does not touch
     * units, resources or the map. The menu level stays.
     *
     * "Latest" here literally means the largest SavedUnixTimeSeconds - NOT the
     * save game with the furthest progress. Whoever jumps back should also jump back.
     *
     * @return true if a save game was found and applied.
     */
    UFUNCTION(BlueprintCallable, Category="Save")
    bool RestoreUnlocksFromLatestSave();

    /**
     * The counterpart to RestoreUnlocksFromLatestSave: writes back ONLY the unlocks.
     *
     * What for: UMapSwitchSubsystem::MarkSwitchEnabledForMap stores the tag only in
     * memory. It was only persisted on the next full SaveCurrentGame - whoever
     * went through the cave and then quit the game stood in front of the locked
     * boss target again on the next start.
     *
     * It writes into the LATEST existing save game, i.e. the same one the
     * read side takes from. Everything else in it stays unchanged - map, units, resources
     * are neither read nor overwritten. If there is no save game at all yet, one
     * is created that only carries map, timestamp and the unlocks.
     *
     * Deliberately NOT via SaveCurrentGame: that would write the state of the running map
     * into it - on map change thus a half torn-down state.
     *
     * @return true if something was written.
     */
    UFUNCTION(BlueprintCallable, Category="Save")
    bool PersistUnlocksToLatestSave();

    /**
     * Starts a new game WITHOUT deleting anything.
     *
     * Creates a fresh save game without progress. Because it carries the latest timestamp,
     * it is the one RestoreUnlocksFromLatestSave finds on the next start - the
     * portals are thus closed again. The previous save games remain and can be
     * loaded again at any time.
     *
     * Deliberately NOT via SaveCurrentGame: that would write the state of the currently open map
     * into it - in the menu thus its actors. A new game should be empty, not a
     * copy of the menu.
     *
     * @param SlotName Name of the new save game. Empty takes a unique "NewGame" name.
     * @return The name actually used, or empty on failure.
     */
    UFUNCTION(BlueprintCallable, Category="Save")
    FString StartNewGame(const FString& SlotName);

    /**
     * Deletes ALL save games and resets the unlocks - new game.
     *
     * Removes the .sav files that IsSaveGameFile recognises as save games. Everything else in the
     * folder (abilities per unit, replays, index files) stays untouched; measured, there are
     * over seven thousand files there, very few of which are save games.
     *
     * @return Number of deleted save games.
     */
    UFUNCTION(BlueprintCallable, Category="Save")
    int32 ResetAllProgress();

    FOnUnitSaveLoad OnUnitSave;
    FOnUnitSaveLoad OnUnitLoad;

    UFUNCTION(BlueprintCallable, Category="Save")
    void SaveCurrentGame(const FString& SlotName);

    UFUNCTION(BlueprintCallable, Category="Save")
    void LoadGameFromSlot(const FString& SlotName);

    // Returns all existing slots (file names without .sav)
    UFUNCTION(BlueprintCallable, Category="Save")
    TArray<FString> GetAllSaveSlots() const;

    // Reads metadata of a slot (returns true on success)
    UFUNCTION(BlueprintCallable, Category="Save")
    /**
     * Looks only at the file header: does this look like a save game?
     *
     * Without this pre-check LoadSaveSummary loads EVERY file in the save folder completely -
     * including replays over 30 MB. That is exactly what caused the long wait of the SaveGame widget.
     */
    bool IsSaveGameFile(const FString& SlotName) const;

    bool LoadSaveSummary(const FString& SlotName, FString& OutMapAssetName, FString& OutLongPackageName, int64& OutUnixTime) const;

    UFUNCTION(BlueprintCallable, Category="Save")
    void SetPendingQuickSave(bool bPending);

    UFUNCTION(BlueprintCallable, Category="Save")
    FString GetUniqueSaveSlotName(const FString& BaseName) const;

    // Fallback class for spawning missing units (configurable in editor/INI)
    UPROPERTY(EditDefaultsOnly, Category="Save")
    TSubclassOf<AUnitBase> DefaultUnitClass;

private:
    UPROPERTY()
    URTSSaveGame* PendingLoadedSave = nullptr;

    FString PendingSlotName;

    bool bPendingQuickSave = false;

    void ApplyLoadedData(UWorld* LoadedWorld, URTSSaveGame* SaveData);

    /** Once per session: the unlocks have already been fetched. */
    bool bUnlocksRestored = false;

    /**
     * Finds the latest save game - largest SavedUnixTimeSeconds, not furthest progress.
     *
     * Extracted so that the read and write side of the unlocks necessarily hit the same
     * save game. Two copies of the same search would be exactly the kind of divergence that
     * only shows up when progress disappears.
     *
     * The pre-selection goes by FILE date and opens at most MaxCandidates files:
     * the save folder does not only contain save games (measured 7860 files, almost all
     * ability files per unit, plus replays). The decision is then made by the
     * timestamp stored in the save game.
     */
    FString FindNewestSaveGame(int64& OutTimestamp, int32& OutChecked,
                                     int32& OutCandidates) const;

    // Callback when a map was loaded
    void OnPostLoadMapWithWorld(UWorld* LoadedWorld);
};
