// Copyright 2022 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Hud/PathProviderHUD.h"
#include "Characters/Camera/CameraBase.h"
#include "Core/UnitData.h"
#include "GameFramework/PlayerController.h"
#include "Actors/EffectArea.h"
#include "Actors/UnitSpawnPlatform.h"
#include "ControllerBase.h"
#include "WidgetController.generated.h"

/**
 * 
 */
UCLASS()
class RTSUNITTEMPLATE_API AWidgetController : public AControllerBase
{
	GENERATED_BODY()

public:

	// ------------------------------------------------------------------------------------------
	// Developer help. Used by the UCheatWidget to fulfil the current victory condition.
	// Must go via the server: victory handling sits in the GameMode, which does not exist
	// on a client - a direct call would have no effect in a network game.
	// ------------------------------------------------------------------------------------------
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = "RTSUnitTemplate|Cheat")
	void Server_CheatWinCurrentLevel();

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
		void SaveLevel(const FString& SlotName);

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
		void LoadLevel(const FString& SlotName);
	
	/**
	 * Level up / reset talents / invest a point for the SELECTED units. Called on the owning client: it sends its own
	 * selection to the server, because a remote client's selection does not exist there (these used to be server RPCs
	 * reading the server-side SelectedUnits, so they only ever worked for the listen-server host).
	 */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
		void LevelUp();
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
		void ResetTalents();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
		void HandleInvestment(int32 InvestmentState);

	UFUNCTION(Server, Reliable)
		void Server_LevelUpUnits(const TArray<AUnitBase*>& Units);

	UFUNCTION(Server, Reliable)
		void Server_ResetTalentsUnits(const TArray<AUnitBase*>& Units);

	UFUNCTION(Server, Reliable)
		void Server_HandleInvestmentUnits(const TArray<AUnitBase*>& Units, int32 InvestmentState);


	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
		void SaveLevelUnit(const int32 UnitIndex, const FString& SlotName);
	
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
		void LoadLevelUnit(const int32 UnitIndex, const FString& SlotName);

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
		void LoadLevelUnitByTag(const int32 UnitIndex, const FString& SlotName);
	
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
		void LevelUpUnit(const int32 UnitIndex);

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
		void LevelUpUnitByTag(const int32 UnitIndex);
	
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
		void ResetTalentsUnit(const int32 UnitIndex);

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
		void ResetTalentsUnitByTag(const int32 UnitIndex);

	
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
		void HandleInvestmentUnit(const int32 UnitIndex, int32 InvestmentState);

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
		void HandleInvestmentUnitByTagServer(const int32 UnitIndex,int32 InvestmentState);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
		void HandleInvestmentUnitByTag(const int32 UnitIndex,int32 InvestmentState);
	
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void SpendAbilityPoints(EGASAbilityInputID AbilityID, int Ability, const int32 UnitIndex);

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void SpendAbilityPointsByTag(EGASAbilityInputID AbilityID, int Ability, const int32 UnitIndex);

	/** The unit class chosen in the AbilityChooser (Units.Tier.1-4), set by the widget.
	 *
	 *  If valid, SpendAbilityPointsByTag writes into the template of THIS class instead of
	 *  into the TalentTag of the clicked unit. Without this all four tabs showed and set
	 *  the same, because the unit stays the same when switching. */
	UPROPERTY(BlueprintReadWrite, Category = RTSUnitTemplate)
	FGameplayTag ChooserTierTag;

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void ResetAbility(const int32 UnitIndex);

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void ResetAbilityByTag(const int32 UnitIndex);
	
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void SaveAbility(const int32 UnitIndex, const FString& SlotName);

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void LoadAbility(const int32 UnitIndex, const FString& SlotName);

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void LoadAbilityByTag(const int32 UnitIndex, const FString& SlotName);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	float GetResource(int TeamId, EResourceType RType);

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void ModifyResource(EResourceType ResourceType, int32 TeamId, float Amount);

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void AddWorkerToResource(EResourceType ResourceType, int TeamId);

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void RemoveWorkerFromResource(EResourceType ResourceType, int TeamId);

	/** Range limit for the automatic resource choice of this player's workers (uu, <= 0 = unlimited). Uses the server's team id. */
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void Server_SetMaxResourceDistance(float Distance);
protected:
	/** Runs Action on every unit of the same team and TalentTag as the unit with UnitIndex (shared body of the *ByTag functions).
	 *  Does nothing when this controller may not command that unit (see CanCommandUnit). */
	void ForEachUnitSharingTalentTag(const int32 UnitIndex, TFunctionRef<void(AUnitBase*)> Action);

	/**
	 * Server-side guard of the unit RPCs: the local controller (listen-server host) and AI controllers may command any
	 * unit, exactly as before; a remote client only units of its own team (SelectableTeamId).
	 */
	bool CanCommandUnit(const AUnitBase* Unit) const;
};

