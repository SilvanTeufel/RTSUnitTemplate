// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "GameStates/ResourceGameState.h"
#include "Net/Serialization/FastArraySerializer.h"
#include "Containers/Ticker.h"
#include "Characters/Unit/LevelUnit.h"  // FAttributeTreeNodeState
#include "UpgradeGameState.generated.h"

USTRUCT(BlueprintType)
struct FUpgradeStatus : public FFastArraySerializerItem
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Upgrades")
    FString Name;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Upgrades")
    bool Researched = false;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Upgrades")
    TSubclassOf<UGameplayEffect> InvestmentEffect;
};

USTRUCT(BlueprintType)
struct FTeamUpgrades : public FFastArraySerializer
{
    GENERATED_BODY()

    UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Upgrades")
    TArray<FUpgradeStatus> Upgrades;

    /** Marks an individual item as dirty for replication */
    void MarkItemDirty(FUpgradeStatus& Item) { FFastArraySerializer::MarkItemDirty(Item); }

    /** Marks the entire array as dirty for replication */
    void MarkArrayDirty() { FFastArraySerializer::MarkArrayDirty(); }
};

/**
  * Point stock and invested levels of ONE team.
  *
  * Until 20.09.2026 both were per unit (ALevelUnit::AttributeTreePoints and
  * ::AttributeTreeNodes). That did not work: the display read the pot of one unit, the
  * investment booked on another, and every newly spawned unit started at zero.
  * So the stock belongs to the team - the effect to the node's tag.
  *
  * Deliberately in the GameState and not in a subsystem: subsystems do not replicate
  * (that was the cause of the allied health bar flicker), but the widget draws on
  * the client.
  */
USTRUCT(BlueprintType)
struct FTeamAttributeTree
{
    GENERATED_BODY()

    /** Free points of the team. */
    UPROPERTY(BlueprintReadOnly, Category = "Attribute Tree")
    int32 AvailablePoints = 0;

    /** Points already spent - basis for the refund on reset. */
    UPROPERTY(BlueprintReadOnly, Category = "Attribute Tree")
    int32 UsedPoints = 0;

    /** Invested levels per node. Only nodes with more than 0 points are in here. */
    UPROPERTY(BlueprintReadOnly, Category = "Attribute Tree")
    TArray<FAttributeTreeNodeState> Nodes;
};

class UAutoAbility;

/** An automatic ability a team has switched on for one unit type - by card, in the attribute tree, or both. */
USTRUCT(BlueprintType)
struct FTeamAutoAbilityGrant
{
    GENERATED_BODY()

    UPROPERTY(BlueprintReadOnly, Category = "Auto Abilities")
    int32 TeamId = 0;

    /** Units.Tier.N - every unit carrying it gets the ability. */
    UPROPERTY(BlueprintReadOnly, Category = "Auto Abilities")
    FGameplayTag UnitTag;

    UPROPERTY(BlueprintReadOnly, Category = "Auto Abilities")
    TSubclassOf<UAutoAbility> Ability;

    UPROPERTY(BlueprintReadOnly, Category = "Auto Abilities")
    bool bFromCard = false;

    UPROPERTY(BlueprintReadOnly, Category = "Auto Abilities")
    bool bFromTree = false;
};

/** The ability drawn for an auto ability node of a team's attribute tree (FAttributeTreeNodeRow::bAutoAbilitySlot). */
USTRUCT(BlueprintType)
struct FTreeAutoAbilityPick
{
    GENERATED_BODY()

    UPROPERTY(BlueprintReadOnly, Category = "Auto Abilities")
    int32 TeamId = 0;

    UPROPERTY(BlueprintReadOnly, Category = "Auto Abilities")
    FName NodeId;

    UPROPERTY(BlueprintReadOnly, Category = "Auto Abilities")
    FGameplayTag UnitTag;

    UPROPERTY(BlueprintReadOnly, Category = "Auto Abilities")
    TSubclassOf<UAutoAbility> Ability;
};

UCLASS()
class RTSUNITTEMPLATE_API AUpgradeGameState : public AResourceGameState
{
    GENERATED_BODY()

public:
    // ----------------------------------------------------------------------
    //  Automatic abilities per team (14.11.2026). Cards (UStartLoadoutComponent::
    //  AutoAbilityCardSets) and auto nodes of the attribute tree unlock a UAutoAbility for
    //  a unit type; UAutoAbilitySubsystem distributes them to the units. Replicated,
    //  because tree tooltips and cards on the client show what was drawn.
    // ----------------------------------------------------------------------

    UPROPERTY(ReplicatedUsing = OnRep_AutoAbilities, VisibleAnywhere, BlueprintReadOnly, Category = "Auto Abilities")
    TArray<FTeamAutoAbilityGrant> TeamAutoAbilityGrants;

    UPROPERTY(ReplicatedUsing = OnRep_AutoAbilities, VisibleAnywhere, BlueprintReadOnly, Category = "Auto Abilities")
    TArray<FTreeAutoAbilityPick> TreeAutoAbilityPicks;

    UFUNCTION()
    void OnRep_AutoAbilities();

    /** Grants or picks changed (server and clients) - the tree widget redraws its auto ability nodes. */
    FSimpleMulticastDelegate OnAutoAbilitiesChanged;

    /** Server: counts every change - the subsystem re-syncs the units when it moves. */
    int32 AutoAbilityVersion = 0;

    /** Server: switches the ability on for every unit of the team with UnitTag (bFromCard = card, else tree). */
    UFUNCTION(BlueprintCallable, Category = "Auto Abilities")
    void GrantTeamAutoAbility(int32 TeamId, FGameplayTag UnitTag, TSubclassOf<UAutoAbility> Ability, bool bFromCard);

    /** Server: the tree's share goes (tree reset); card grants stay. */
    void RemoveTreeAutoAbilities(int32 TeamId);

    /** 0.5 when the team has the ability by card AND from the tree (any unit type), else 1. */
    UFUNCTION(BlueprintPure, Category = "Auto Abilities")
    float GetAutoAbilityCooldownMultiplier(int32 TeamId, TSubclassOf<UAutoAbility> Ability) const;

    /** Does the team have the ability by card (bCard) / from the tree? */
    UFUNCTION(BlueprintPure, Category = "Auto Abilities")
    bool HasAutoAbilityFrom(int32 TeamId, TSubclassOf<UAutoAbility> Ability, bool bCard) const;

    const FTreeAutoAbilityPick* FindTreeAutoAbilityPick(int32 TeamId, FName NodeId) const;

    /** Server: draws the abilities of the team's auto ability tree nodes (once per team). */
    void EnsureTreeAutoAbilityPicks(int32 TeamId);

    /** Server: the team invested in an auto ability node - grants its drawn ability. */
    bool ApplyTreeAutoAbilityNode(int32 TeamId, FName NodeId);

    AUpgradeGameState();

    // Array of team upgrades
    UPROPERTY(ReplicatedUsing = OnRep_TeamUpgrades, VisibleAnywhere, BlueprintReadOnly, Category = "Upgrades")
    TArray<FTeamUpgrades> TeamUpgradesArray;

    virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

    UFUNCTION()
    void OnRep_TeamUpgrades();

    // Main setter
    UFUNCTION(BlueprintCallable, Category = "Upgrades")
    void SetTeamUpgrades(int32 TeamId, const TArray<FUpgradeStatus>& Upgrades);

    // Individual upgrade management
    UFUNCTION(BlueprintCallable, Category = "Upgrades")
    void SetUpgradeResearched(int32 TeamId, int32 UpgradeIndex, bool bResearched);

    UFUNCTION(BlueprintCallable, Category = "Upgrades")
    TSubclassOf<UGameplayEffect> GetUpgradeInvestmentEffect(int32 TeamId, const FString& UpgradeName) const;
    
    UFUNCTION(BlueprintCallable, Category = "Upgrades")
    void AddUpgradeToTeam(int32 TeamId, const FUpgradeStatus& Upgrade);

    UFUNCTION(BlueprintCallable, Category = "Upgrades")
    bool GetUpgradeResearchedStatus(int32 TeamId, FString UpgradeName) const;

    UFUNCTION(BlueprintCallable, Category = "Upgrades")
    void ResearchUpgradeByName(int32 TeamId, FString UpgradeName);

    // ----------------------------------------------------------------------
    //  Attribute tree per team
    //
    //  Indexed like TeamUpgradesArray: TeamIndex = TeamId - 1, TeamId starts at 1.
    //  All write access only on the server; replication carries the result to the
    //  client, where the widget draws.
    // ----------------------------------------------------------------------

    UPROPERTY(ReplicatedUsing = OnRep_TeamAttributeTrees, VisibleAnywhere, BlueprintReadOnly, Category = "Attribute Tree")
    TArray<FTeamAttributeTree> TeamAttributeTrees;

    UFUNCTION()
    void OnRep_TeamAttributeTrees();

    /** Puts points into the team's pot. Server only. */
    UFUNCTION(BlueprintCallable, Category = "Attribute Tree")
    void GrantTeamAttributeTreePoints(int32 TeamId, int32 Count);

    /** Free points of the team. 0 if the team has no entry yet. */
    UFUNCTION(BlueprintPure, Category = "Attribute Tree")
    int32 GetTeamAttributeTreePoints(int32 TeamId) const;

    /** Points of the team already spent. */
    UFUNCTION(BlueprintPure, Category = "Attribute Tree")
    int32 GetTeamUsedAttributeTreePoints(int32 TeamId) const;

    /** Levels the team invested in this node (0 if never invested). */
    UFUNCTION(BlueprintPure, Category = "Attribute Tree")
    int32 GetTeamAttributeTreeNodePoints(int32 TeamId, FName NodeId) const;

    /** All invested nodes of the team - basis for applying them to newly spawned units. */
    UFUNCTION(BlueprintPure, Category = "Attribute Tree")
    TArray<FAttributeTreeNodeState> GetTeamAttributeTreeNodes(int32 TeamId) const;

    /**
      * Books ONE point onto the node and deducts it from the stock. Server only.
      *
      * Checks ONLY the bookkeeping (stock available, MaxPoints not exceeded). Whether the
      * node is unlocked is decided by the caller - only it knows the DataTable.
      *
      * @return true if it was actually booked.
      */
    UFUNCTION(BlueprintCallable, Category = "Attribute Tree")
    bool InvestTeamAttributeTreeNode(int32 TeamId, FName NodeId, int32 MaxPoints);

    /** Refunds all spent points and empties the team's nodes. Server only. */
    UFUNCTION(BlueprintCallable, Category = "Attribute Tree")
    void ResetTeamAttributeTree(int32 TeamId);

    /**
      * The team's tree table - the first unit of the team that carries one.
      *
      * The tree is the same table for all units of a team; which unit provides it
      * therefore does not matter.
      */
    UFUNCTION(BlueprintPure, Category = "Attribute Tree")
    const UDataTable* FindTeamAttributeTreeTable(int32 TeamId) const;

    /**
      * Is the node unlocked in THE TEAM's tree?
      *
      * Deliberately checked against the team state and not a unit: since the switch to the
      * shared pot the precondition belongs to the team. A unit that joins later
      * has an empty tree of its own and would fail every check against itself.
      */
    UFUNCTION(BlueprintPure, Category = "Attribute Tree")
    bool IsTeamAttributeTreeNodeUnlocked(int32 TeamId, FName NodeId) const;

    // ----------------------------------------------------------------------
    //  Talent pause (01.11.2026): when a team gets a new point, the game halts until
    //  every waiting team has chosen or the time has run out. Server only. The clients
    //  learn of it via ACameraControllerBase::Client_BeginTalentPause / Client_EndTalentPause -
    //  RPCs instead of replication, because world time stands still during the pause and properties
    //  therefore do not reliably arrive.
    // ----------------------------------------------------------------------

    /**
      * Pauses the game (or extends the list of waiting teams of a running pause)
      * and opens the attribute tree for the requester's team. A pause that already came from
      * the menu stays untouched - then nothing happens.
      */
    void RequestTalentPause(class ACameraControllerBase* Requester, float Seconds);

    /**
      * The team has invested a point. It is only done when it has no points left (or
      * nothing is investable anymore) - if it is then the last waiting one, the game continues.
      */
    void NotifyTalentPauseChoice(int32 TeamId);

    /** Ends the talent pause immediately (time up or all have chosen). */
    void EndTalentPause(const TCHAR* Reason);

    bool IsTalentPauseActive() const { return bTalentPauseActive; }

    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

    /**
      * The game keeps running this long (real time) after the announcement before it halts.
      * The clients switch the music to UI sound during this time: if the engine pauses first,
      * it pauses the music firmly until the pause ends - and its play time still keeps running
      * as UI sound, so that at the end of the song the next one came (reported 02.11.2026).
      */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attribute Tree")
    float TalentPauseAudioLeadSeconds = 0.3f;

    /**
     * The talent pause countdown only runs with more than one human player. Alone nobody waits for anyone,
     * so the pause holds until the player has chosen (27.11.2026).
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attribute Tree")
    bool bTalentPauseTimeLimitOnlyInMultiplayer = true;

private:
    bool bTalentPauseActive = false;

    /** The running talent pause has no time limit (single player, bTalentPauseTimeLimitOnlyInMultiplayer). */
    bool bTalentPauseUnlimited = false;

    /** Is the game already halted (SetPause done)? Before that only the lead time runs. */
    bool bTalentPauseFrozen = false;

    /** Real time at which the game is paused. */
    double TalentPauseFreezeTime = 0.0;

    /** Who triggered the pause (for SetPause). */
    TWeakObjectPtr<class ACameraControllerBase> TalentPauseRequester;

    /** Teams whose tree auto abilities were drawn. */
    TSet<int32> TreePicksRolled;

    void AutoAbilitiesChanged();

    /** Does the team still have points and something to put them into? */
    bool TeamCanStillInvest(int32 TeamId) const;

    /** End of the pause in real time (FPlatformTime) - world time stands still. */
    double TalentPauseEndTime = 0.0;

    /** Teams that still have to choose. */
    TSet<int32> TalentPauseWaitingTeams;

    /** Also runs during the pause (unlike the world's TimerManager). */
    FTSTicker::FDelegateHandle TalentPauseTicker;

    bool TickTalentPause(float DeltaTime);

    /** CanUnpause of the pause: so the pause menu does not lift the talent pause early. */
    bool CanUnpauseTalentPause();

    /** Makes sure the entry exists and returns it. Server only. */
    FTeamAttributeTree* FindOrAddTeamAttributeTree(int32 TeamId);

    /** Read-only access without creating; nullptr if the team has no entry. */
    const FTeamAttributeTree* FindTeamAttributeTree(int32 TeamId) const;
};
