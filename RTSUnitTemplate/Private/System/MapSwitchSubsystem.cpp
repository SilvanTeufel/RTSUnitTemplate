// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "System/MapSwitchSubsystem.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"

FString UMapSwitchSubsystem::NormalizeMapKey(const FString& MapIdentifier) const
{
    if (MapIdentifier.IsEmpty())
    {
        return FString();
    }

    // 1) Try to get the asset name from a long package name
    FString AssetName = FPackageName::GetLongPackageAssetName(MapIdentifier);

    // 2) Fallback: use the basename (also works for paths and simple names)
    if (AssetName.IsEmpty())
    {
        AssetName = FPaths::GetBaseFilename(MapIdentifier);
    }

    // 3) Remove the PIE prefix "UEDPIE_<n>_" if present
    if (AssetName.StartsWith(TEXT("UEDPIE_")))
    {
        const int32 FirstUnderscore = AssetName.Find(TEXT("_"));
        const int32 SecondUnderscore = AssetName.Find(TEXT("_"), ESearchCase::CaseSensitive, ESearchDir::FromStart, FirstUnderscore + 1);
        if (SecondUnderscore != INDEX_NONE)
        {
            AssetName = AssetName.Mid(SecondUnderscore + 1);
        }
    }

    return AssetName;
}

void UMapSwitchSubsystem::MarkSwitchEnabledForMap(const FString& MapLongPackageName, FName SwitchTag)
{
    if (MapLongPackageName.IsEmpty() || SwitchTag.IsNone())
    {
        return;
    }

    const FString Key = NormalizeMapKey(MapLongPackageName);
    TSet<FName>& EnabledSet = EnabledSwitchTagsByMap.FindOrAdd(Key);
    EnabledSet.Add(SwitchTag);
}

bool UMapSwitchSubsystem::IsSwitchEnabledForMap(const FString& MapLongPackageName, FName SwitchTag) const
{
    if (MapLongPackageName.IsEmpty() || SwitchTag.IsNone())
    {
        return false;
    }

    const FString Key = NormalizeMapKey(MapLongPackageName);
    if (const TSet<FName>* FoundSet = EnabledSwitchTagsByMap.Find(Key))
    {
        return FoundSet->Contains(SwitchTag);
    }

    return false;
}

void UMapSwitchSubsystem::ExportStateForSave(TMap<FString, TArray<FName>>& OutMap) const
{
    OutMap.Empty(EnabledSwitchTagsByMap.Num());
    for (const TPair<FString, TSet<FName>>& Pair : EnabledSwitchTagsByMap)
    {
        TArray<FName> Names;
        Names.Reserve(Pair.Value.Num());
        for (const FName& Name : Pair.Value)
        {
            Names.Add(Name);
        }
        OutMap.Add(Pair.Key, MoveTemp(Names));
    }
}

void UMapSwitchSubsystem::ImportStateFromSave(const TMap<FString, TArray<FName>>& InMap)
{
    EnabledSwitchTagsByMap.Empty(InMap.Num());
    for (const TPair<FString, TArray<FName>>& Pair : InMap)
    {
        TSet<FName>& SetRef = EnabledSwitchTagsByMap.FindOrAdd(Pair.Key);
        for (const FName& Name : Pair.Value)
        {
            SetRef.Add(Name);
        }
    }
}
