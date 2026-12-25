// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "RTSWidgetHelpers.generated.h"

class UComboBoxString;
class UUserWidget;
class UDataTable;

/**
 * Small helpers for widget Blueprints that cannot be written cleanly from within
 * a Blueprint.
 *
 * Background on SetComboBoxOptions: UComboBoxString and UComboBoxKey both have
 * ClearOptions/AddOption, and the Blueprint nodes share the same identifier.
 * When generating a graph programmatically it therefore cannot be determined
 * which of the two is meant - the resolver picks the Key variant and the
 * connection fails. A uniquely named call works around this.
 */
UCLASS()
class RTSUNITTEMPLATE_API URTSWidgetHelpers : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/**
	 * Replaces the entries of a ComboBox (String) in one go.
	 *
	 * @param Box       The selection list. Nullptr is silently ignored.
	 * @param Options   The new entries, in this order.
	 * @param bSelectFirst  Then selects the first entry so the list never stands
	 *                      there without a selection.
	 * @return The number of entries set.
	 */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Widgets")
	static int32 SetComboBoxOptions(UComboBoxString* Box, const TArray<FString>& Options,
	                                bool bSelectFirst = true);

	/**
	 * Highlights the active tab of a button bar and dims the others.
	 *
	 * Searches Owner's widget tree for all widgets whose name starts with Prefix and
	 * tints exactly the one named Prefix+ActiveSuffix brightly. This way the
	 * Blueprint needs a single node instead of an if chain per tab.
	 *
	 * @param Owner   The widget with the bar (by default self).
	 * @param Prefix  Name prefix of the tabs, e.g. "Tab".
	 * @param ActiveSuffix  The rest of the name of the active tab, e.g. "Campaign".
	 * @return The number of tabs found.
	 */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Widgets",
	          meta = (DefaultToSelf = "Owner", AdvancedDisplay = "Active,Inactive"))
	static int32 HighlightTabs(UUserWidget* Owner, const FString& Prefix,
	                           const FString& ActiveSuffix,
	                           FLinearColor Active = FLinearColor(1.f, 1.f, 1.f, 1.f),
	                           FLinearColor Inactive = FLinearColor(0.30f, 0.40f, 0.45f, 0.75f));

	/**
	 * Plain text name of a team for display, e.g. 1 -> "Xeno (Team 1)".
	 *
	 * The lobby so far only showed the bare number. The name must remain
	 * translatable back, so the id is always in parentheses at the end - TeamIdFromLabel reads
	 * exactly that again.
	 */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|Widgets")
	static FString TeamLabel(int32 TeamId);

	/** Reads the id from a name created with TeamLabel. -1 if there is none. */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|Widgets")
	static int32 TeamIdFromLabel(const FString& Label);

	/**
	 * Fills a selection list with the plain text names of the given teams.
	 *
	 * @param Box       The selection list.
	 * @param TeamIds   The allowed teams, in this order. Empty = 1 to 4.
	 * @param bSelectFirst  Then selects the first entry - so on campaign and
	 *                  co-op maps with only one allowed team it is set right away.
	 * @return The number of entries.
	 */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Widgets")
	static int32 SetTeamComboOptions(UComboBoxString* Box, const TArray<int32>& TeamIds,
	                                 bool bSelectFirst = true);

	/**
	 * Fills the team selection with the teams the chosen map allows.
	 *
	 * Searches MapTable for the row whose MapsDataAsset carries the same mapName as
	 * SelectedMapName, reads its allowedTeamIds and sets the selection list to them.
	 * If nothing is stored, all four teams remain selectable.
	 *
	 * The fields are on a Blueprint DataAsset and are therefore read via
	 * reflection - so the call in the widget stays a single node.
	 *
	 * @return The number of entries, 0 if the map was not found.
	 */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Widgets")
	static int32 ApplyAllowedTeamsFromTable(UComboBoxString* TeamBox, UDataTable* MapTable,
	                                        const FString& SelectedMapName,
	                                        bool bSelectFirst = true);
};
