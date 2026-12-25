// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Widgets/RTSWidgetHelpers.h"
#include "Core/RTSLog.h"

#include "Components/Button.h"
#include "Blueprint/UserWidget.h"
#include "Blueprint/WidgetTree.h"
#include "Components/ComboBoxString.h"
#include "Engine/DataTable.h"
#include "Widgets/LobbyAISlotsWidget.h"
#include "UObject/UObjectIterator.h"

int32 URTSWidgetHelpers::SetComboBoxOptions(UComboBoxString* Box,
                                            const TArray<FString>& Options,
                                            bool bSelectFirst)
{
	if (!Box)
	{
		return 0;
	}

	Box->ClearOptions();
	for (const FString& O : Options)
	{
		Box->AddOption(O);
	}
	Box->RefreshOptions();

	if (bSelectFirst && Options.Num() > 0)
	{
		Box->SetSelectedOption(Options[0]);
	}

	return Options.Num();
}

int32 URTSWidgetHelpers::HighlightTabs(UUserWidget* Owner, const FString& Prefix,
                                       const FString& ActiveSuffix,
                                       FLinearColor Active, FLinearColor Inactive)
{
	if (!Owner || !Owner->WidgetTree || Prefix.IsEmpty())
	{
		return 0;
	}

	const FString ActiveName = Prefix + ActiveSuffix;
	int32 FoundResult = 0;

	Owner->WidgetTree->ForEachWidget([&](UWidget* W)
	{
		if (!W)
		{
			return;
		}
		const FString Name = W->GetName();
		// Only the buttons themselves, not their labels: those are named Prefix+X+"Label".
		if (!Name.StartsWith(Prefix) || Name.EndsWith(TEXT("Label")))
		{
			return;
		}
		if (!W->IsA<UButton>())
		{
			return;
		}
		++FoundResult;
		Cast<UButton>(W)->SetColorAndOpacity(Name.Equals(ActiveName) ? Active : Inactive);
	});

	return FoundResult;
}

FString URTSWidgetHelpers::TeamLabel(int32 TeamId)
{
	// The two playable factions have names, everything above stays neutral.
	switch (TeamId)
	{
	case 1:  return TEXT("Xeno (Team 1)");
	case 2:  return TEXT("Singularians (Team 2)");
	default: return FString::Printf(TEXT("Team %d"), TeamId);
	}
}

int32 URTSWidgetHelpers::TeamIdFromLabel(const FString& Label)
{
	// The id is at the end in parentheses ("... (Team 2)") or the text is already a number.
	int32 Start = INDEX_NONE;
	if (Label.FindLastChar(TEXT(' '), Start) && Start + 1 < Label.Len())
	{
		const FString Rest = Label.Mid(Start + 1).Replace(TEXT(")"), TEXT(""));
		if (Rest.IsNumeric())
		{
			return FCString::Atoi(*Rest);
		}
	}
	return Label.IsNumeric() ? FCString::Atoi(*Label) : -1;
}

int32 URTSWidgetHelpers::SetTeamComboOptions(UComboBoxString* Box,
                                             const TArray<int32>& TeamIds, bool bSelectFirst)
{
	if (!Box)
	{
		return 0;
	}

	TArray<int32> Ids = TeamIds;
	if (Ids.Num() == 0)
	{
		// No setting on the map: allow all four, as before.
		Ids = { 1, 2, 3, 4 };
	}

	TArray<FString> NameText;
	NameText.Reserve(Ids.Num());
	for (int32 Id : Ids)
	{
		NameText.Add(TeamLabel(Id));
	}

	return SetComboBoxOptions(Box, NameText, bSelectFirst);
}

namespace
{
	/** Searches a property regardless of upper/lower case. */
	FProperty* FindPropertyLoosely(const UStruct* Structure, const TCHAR* Name)
	{
		if (!Structure)
		{
			return nullptr;
		}
		for (TFieldIterator<FProperty> It(Structure); It; ++It)
		{
			if (It->GetName().Equals(Name, ESearchCase::IgnoreCase))
			{
				return *It;
			}
		}
		return nullptr;
	}

	/** The MapsDataAsset of a table row: the first object reference in the row struct. */
	UObject* GetAssetFromRow(const UScriptStruct* RowStruct, const uint8* RowData)
	{
		if (!RowStruct || !RowData)
		{
			return nullptr;
		}
		for (TFieldIterator<FObjectPropertyBase> It(RowStruct); It; ++It)
		{
			if (UObject* RawValue = It->GetObjectPropertyValue_InContainer(RowData))
			{
				return RawValue;
			}
		}
		return nullptr;
	}
}

int32 URTSWidgetHelpers::ApplyAllowedTeamsFromTable(UComboBoxString* TeamBox,
                                                    UDataTable* MapTable,
                                                    const FString& SelectedMapName,
                                                    bool bSelectFirst)
{
	if (!TeamBox || !MapTable || SelectedMapName.IsEmpty())
	{
		return 0;
	}

	const UScriptStruct* RowStruct = MapTable->GetRowStruct();
	for (const TPair<FName, uint8*>& TableRow : MapTable->GetRowMap())
	{
		UObject* Asset = GetAssetFromRow(RowStruct, TableRow.Value);
		if (!Asset)
		{
			continue;
		}

		// Compare the map's name (the field is an FText).
		FString Name;
		if (const FTextProperty* NameProp =
				CastField<FTextProperty>(FindPropertyLoosely(Asset->GetClass(), TEXT("mapName"))))
		{
			Name = NameProp->GetPropertyValue_InContainer(Asset).ToString();
		}
		if (!Name.Equals(SelectedMapName, ESearchCase::IgnoreCase))
		{
			continue;
		}

		TArray<int32> Teams;
		if (const FArrayProperty* ArrProp = CastField<FArrayProperty>(
				FindPropertyLoosely(Asset->GetClass(), TEXT("allowedTeamIds"))))
		{
			if (CastField<FIntProperty>(ArrProp->Inner))
			{
				FScriptArrayHelper Helper(ArrProp, ArrProp->ContainerPtrToValuePtr<void>(Asset));
				for (int32 i = 0; i < Helper.Num(); ++i)
				{
					Teams.Add(*reinterpret_cast<int32*>(Helper.GetRawPtr(i)));
				}
			}
		}

		// The AI player setting of the same lobby offers the same teams.
		for (TObjectIterator<ULobbyAISlotsWidget> It; It; ++It)
		{
			if (It->GetWorld() == TeamBox->GetWorld() && !It->HasAnyFlags(RF_ClassDefaultObject))
			{
				It->SetTeams(Teams);
			}
		}
		return SetTeamComboOptions(TeamBox, Teams, bSelectFirst);
	}

	return 0;
}
