// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "MapSwitchSubsystem.generated.h"

/**
 * Subsystem for managing activated MapSwitch tags per map.
 * Persists during the running session across level travels.
 */
UCLASS()
class RTSUNITTEMPLATE_API UMapSwitchSubsystem : public UGameInstanceSubsystem
{
    GENERATED_BODY()

public:
    UFUNCTION(BlueprintCallable, Category = "Map Switch")
    void MarkSwitchEnabledForMap(const FString& MapLongPackageName, FName SwitchTag);

    UFUNCTION(BlueprintCallable, Category = "Map Switch")
    bool IsSwitchEnabledForMap(const FString& MapLongPackageName, FName SwitchTag) const;

    // Export for SaveGame: copies internal state into a serializable map
    void ExportStateForSave(TMap<FString, TArray<FName>>& OutMap) const;

    // Import from SaveGame: sets internal state
    void ImportStateFromSave(const TMap<FString, TArray<FName>>& InMap);

private:
    // The map key is normalized internally (asset name without PIE prefix)
    FString NormalizeMapKey(const FString& MapIdentifier) const;

    // Key: normalized map name (e.g. "LevelFive"), Value: activated switch tags
    // No UPROPERTY, because nested containers are not supported by UHT and no GC/reflection is needed.
    TMap<FString, TSet<FName>> EnabledSwitchTagsByMap;
};
