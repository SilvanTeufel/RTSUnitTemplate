// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/SaveGame.h"
#include "Core/UnitData.h"
#include "Core/Talents.h"
#include "Core/WorkerData.h"
#include "UObject/SoftObjectPath.h"
#include "Actors/WorkArea.h"
#include "Actors/WinLoseConfigActor.h"
#include "RTSSaveGame.generated.h"

USTRUCT(BlueprintType)
struct FCameraSaveData
{
    GENERATED_BODY()

    UPROPERTY()
    FVector Location = FVector::ZeroVector;

    UPROPERTY()
    FRotator Rotation = FRotator::ZeroRotator;
};

USTRUCT(BlueprintType)
struct FAbilitySaveData
{
    GENERATED_BODY()

    // Ability class to identify which ability this refers to
    UPROPERTY()
    FSoftClassPath AbilityClass;

    // Optional: key used by ability gating system
    UPROPERTY()
    FString AbilityKey;

    // Saved owner-level toggles
    UPROPERTY()
    bool bOwnerDisabled = false;

    UPROPERTY()
    bool bOwnerForceEnabled = false;
};

// Persisted per-node investment of the radial attribute tree (mirrors ALevelUnit::FAttributeTreeNodeState).
// Kept as a bespoke save struct so the save format stays decoupled from the gameplay class header.
USTRUCT(BlueprintType)
struct FAttributeTreeNodeSaveData
{
    GENERATED_BODY()

    UPROPERTY()
    FName NodeId = NAME_None;

    UPROPERTY()
    int32 Points = 0;
};

// One entry of AUnitBase::SummonedUnitsDataSet. The summoned unit is referenced by its saved
// UnitIndex (stable across a load) and, as fallback, by the actor name it had when the game was saved.
USTRUCT(BlueprintType)
struct FSummonedUnitSaveData
{
    GENERATED_BODY()

    UPROPERTY()
    int32 Id = 0;

    UPROPERTY()
    int32 UnitIndex = INDEX_NONE;

    UPROPERTY()
    FString ActorName;

    UPROPERTY()
    FUnitSpawnParameter SpawnParameter;
};

USTRUCT(BlueprintType)
struct FUnitSaveData
{
    GENERATED_BODY()

    // Optional identifying index (if present)
    UPROPERTY()
    int32 UnitIndex = INDEX_NONE;

    // Actor name as fallback
    UPROPERTY()
    FString ActorName;

    // Soft class path of the unit, to spawn it again exactly
    UPROPERTY()
    FSoftClassPath UnitClassPath;

    // Team ID and selectability of the unit
    UPROPERTY()
    uint8 TeamId = 0;

    UPROPERTY()
    bool bIsSelectable = true;

    // Saved state and placeholder state of the unit
    UPROPERTY()
    TEnumAsByte<UnitData::EState> UnitState = UnitData::Idle;

    UPROPERTY()
    TEnumAsByte<UnitData::EState> UnitStatePlaceholder = UnitData::Idle;

    UPROPERTY()
    FVector Location = FVector::ZeroVector;

    UPROPERTY()
    FRotator Rotation = FRotator::ZeroRotator;

    // Directly saved level and attribute data (instead of separate save games)
    UPROPERTY()
    FLevelData LevelData;

    UPROPERTY()
    FLevelUpData LevelUpData;

    UPROPERTY()
    FAttributeSaveData AttributeSaveData;

    // Per-node investment of the radial attribute talent tree (AttributeTreeWidget).
    // Restored as raw state: the resulting GAS attribute values are already captured in
    // AttributeSaveData, so this must NOT be re-invested on load.
    UPROPERTY()
    TArray<FAttributeTreeNodeSaveData> AttributeTreeNodes;

    // REMOVED on 20.09.2026: AttributeTreePoints and UsedAttributeTreePoints per unit.
    // The pool now belongs to the team and lives in URTSSaveGame::TeamAttributeTrees.

    // Saved abilities states for this unit
    UPROPERTY()
    TArray<FAbilitySaveData> Abilities;

    UPROPERTY()
    TMap<FString, FString> SerializedModuleData;

    // Logistics: what a CollectOnly base holds and what a logistics unit carries, per EResourceType
    // (index = enum value). Empty for everything else - and in saves made before logistics existed.
    UPROPERTY()
    TArray<float> StoredResources;

    UPROPERTY()
    TArray<float> LogisticsCargo;

    // Converter: the picked conversion and the input not converted yet (its output is in StoredResources).
    UPROPERTY()
    bool bHasConversion = false;

    UPROPERTY()
    uint8 ConversionInput = 0;

    UPROPERTY()
    uint8 ConversionOutput = 0;

    UPROPERTY()
    float ConversionInputStock = 0.f;

    // The living units this unit has summoned (its SummonedUnitsDataSet). Without it every summon
    // limit counted from zero after a load and summoners produced their units a second time.
    UPROPERTY()
    TArray<FSummonedUnitSaveData> SummonedUnits;
};

/**
 * Runtime state of a win condition (added 02.09.2026).
 * Without it a save game resets progress towards the goal: which section is currently
 * running and how much of it is done was not in any slot so far.
 */
USTRUCT()
struct FWinLoseSaveData
{
    GENERATED_BODY()

    UPROPERTY()
    int32 TeamId = 0;

    /** Name of the actor, to find the right one again with several configurations. */
    UPROPERTY()
    FString ActorName;

    UPROPERTY()
    int32 CurrentWinConditionIndex = 0;

    UPROPERTY()
    TArray<FTagProgress> TagProgress;
};

USTRUCT(BlueprintType)
struct FMapSwitchTagsForMap
{
    GENERATED_BODY()

    // Normalised map key (asset name, e.g. "LevelFive")
    UPROPERTY()
    FString MapKey;

    // Enabled tags for this map
    UPROPERTY()
    TArray<FName> Tags;
};

USTRUCT(BlueprintType)
struct FWorkAreaSaveData
{
    GENERATED_BODY()

    // Identifikation
    UPROPERTY()
    FString Tag;

    // Class and transform
    UPROPERTY()
    FSoftClassPath WorkAreaClass;

    UPROPERTY()
    FVector Location = FVector::ZeroVector;

    UPROPERTY()
    FRotator Rotation = FRotator::ZeroRotator;

    UPROPERTY()
    FVector Scale3D = FVector(1.f, 1.f, 1.f);

    // Properties
    UPROPERTY()
    int32 TeamId = 0;

    UPROPERTY()
    bool IsNoBuildZone = false;

    UPROPERTY()
    TEnumAsByte<WorkAreaData::WorkAreaType> Type = WorkAreaData::Primary;

    UPROPERTY()
    FSoftClassPath WorkResourceClass;

    UPROPERTY()
    FSoftClassPath BuildingClass;

    UPROPERTY()
    FSoftClassPath BuildingControllerClass;

    UPROPERTY()
    float BuildTime = 5.f;

    UPROPERTY()
    float CurrentBuildTime = 0.0f;

    UPROPERTY()
    float AvailableResourceAmount = 0.f;

    UPROPERTY()
    float MaxAvailableResourceAmount = 0.f;

    UPROPERTY()
    float BuildZOffset = 0.f;

    UPROPERTY()
    bool PlannedBuilding = false;

    UPROPERTY()
    bool StartedBuilding = false;

    UPROPERTY()
    bool DestroyAfterBuild = true;

    UPROPERTY()
    FBuildingCost ConstructionCost;

    UPROPERTY()
    float ResetStartBuildTime = 25.f;

    UPROPERTY()
    float ControlTimer = 0.f;

    UPROPERTY()
    bool IsPaid = false;

    UPROPERTY()
    FSoftClassPath AreaEffectClass;
};

/**
 * The attribute tree of ONE team in the save game.
 *
 * Deliberately two parallel lists instead of a list of pairs: that way this header does not need the
 * node structure from LevelUnit.h, which would otherwise travel along with every user of the save
 * game.
 */
USTRUCT()
struct FTeamAttributeTreeSaveData
{
    GENERATED_BODY()

    UPROPERTY()
    int32 TeamId = 0;

    UPROPERTY()
    int32 AvailablePoints = 0;

    UPROPERTY()
    int32 UsedPoints = 0;

    UPROPERTY()
    TArray<FName> NodeIds;

    UPROPERTY()
    TArray<int32> NodePoints;
};

UCLASS()
class RTSUNITTEMPLATE_API URTSSaveGame : public USaveGame
{
    GENERATED_BODY()

public:
    // Long package name of the map (e.g. "/Game/Maps/MyMap")
    UPROPERTY()
    FString SavedMapLongPackageName;

    // Time of saving (UTC, Unix seconds)
    UPROPERTY()
    int64 SavedUnixTimeSeconds = 0;

    // Camera data (player 0)
    UPROPERTY()
    FCameraSaveData CameraData;

    // Unit data
    UPROPERTY()
    TArray<FUnitSaveData> Units;

    // WorkAreas on the field
    UPROPERTY()
    TArray<FWorkAreaSaveData> WorkAreas;

    // Enabled MapSwitch tags per map (MapKey normalised: asset name)
    UPROPERTY()
    TArray<FMapSwitchTagsForMap> MapEnabledSwitchTags;

    // Team resource economy (banked resources, capacities and worker distribution per team).
    // Server-authoritative copy taken from AResourceGameMode::TeamResources. Empty on saves made
    // before this field existed, so the loader must skip restore when empty.
    UPROPERTY()
    TArray<FResourceArray> TeamResources;

    // Progress of the win conditions per team.
    UPROPERTY()
    TArray<FWinLoseSaveData> WinLoseStates;

    /**
     * Elapsed play time. World->GetTimeSeconds() starts at 0 again on loading -
     * a condition "survive N seconds" and the 60 s interval of talent points would otherwise
     * start over.
     */
    UPROPERTY()
    float SavedGameTimeSeconds = 0.f;

    /**
     * Attribute tree per team - pool, spent points and the invested nodes.
     *
     * Empty for save games from before 20.09.2026; the loader then skips the
     * restore. Conversely: the points that had been stored PER UNIT until then
     * are lost in such saves - that is the knowingly accepted consequence
     * of switching to a shared pool.
     */
    UPROPERTY()
    TArray<FTeamAttributeTreeSaveData> TeamAttributeTrees;
};
