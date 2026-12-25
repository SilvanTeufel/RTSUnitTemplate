// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "AIExpansionSite.generated.h"

class UBillboardComponent;

/**
  * Hand-placed site where the AI may build a base.
  *
  * The expansion logic in AExtendedControllerBase finds these actors via the tag
  * "AIExpansionSite". Previously the tag alone was enough, so every team could use every marker
  * - the Xeno expanded all over the map. Via AllowedTeamIds
  * it can now be set per site who may build there.
  *
  * The tag is set in the constructor, but a manually tagged actor still works
  * too: it then counts as "open to all teams".
  */
UCLASS()
class RTSUNITTEMPLATE_API AAIExpansionSite : public AActor
{
	GENERATED_BODY()

public:
	AAIExpansionSite();

	/** The tag by which the expansion logic finds these actors. */
	static const FName ExpansionSiteTag;

	/**
	  * Which teams may build a base here.
	  *
	  * Empty list = every team may. Otherwise only the listed TeamIds.
	  */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TArray<int32> AllowedTeamIds;

	/** Empty AllowedTeamIds allow every team; otherwise the TeamId must be contained. */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	bool IsTeamAllowed(int32 TeamId) const;

	/**
	  * Team check for an arbitrary marker actor.
	  *
	  * If the actor is not an AAIExpansionSite (so only manually tagged), it counts as open
	  * to all teams - so existing levels stay unchanged.
	  */
	static bool IsTeamAllowedForActor(const AActor* Marker, int32 TeamId);

protected:
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	TObjectPtr<USceneComponent> SceneRoot;

#if WITH_EDITORONLY_DATA
	/** Only for handling in the editor - invisible in game. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = RTSUnitTemplate)
	TObjectPtr<UBillboardComponent> Billboard;
#endif
};
