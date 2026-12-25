// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "RTSTravelHelpers.generated.h"

/**
 * Level change that takes all players along in multiplayer.
 *
 * Background: BP_StoryStage_AH so far travelled on with OpenLevel. OpenLevel only works
 * locally - if a campaign level is started via the lobby, the host ends up in the game level
 * and the clients stay in the story level. ServerTravel takes everyone along, but is
 * not always available in single player. This function chooses based on the NetMode.
 */
UCLASS()
class RTSUNITTEMPLATE_API URTSTravelHelpers : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/**
	 * Travels to a map - via ServerTravel in a network game, otherwise via OpenLevel.
	 *
	 * @param WorldContextObject  Any object from the world.
	 * @param MapName   Map name or full package path. An already appended "?..."
	 *                  is carried over.
	 * @param ExtraOptions  Additional options, with or without leading "?". The
	 *                  GameMode does NOT need to be here: the campaign levels carry it in
	 *                  their WorldSettings.
	 * @return true if the travel command was issued.
	 */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Travel",
	          meta = (WorldContext = "WorldContextObject", AdvancedDisplay = "ExtraOptions"))
	static bool TravelToMap(const UObject* WorldContextObject, FName MapName,
	                        const FString& ExtraOptions = TEXT(""));
};
