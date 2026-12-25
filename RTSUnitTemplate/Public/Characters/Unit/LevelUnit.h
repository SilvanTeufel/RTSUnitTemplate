// Copyright 2023 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "GASUnit.h"
#include "TimerManager.h"
#include "Engine/DataTable.h"
#include "GameplayTagContainer.h"
#include "LevelUnit.generated.h"

class UTexture2D;
class UAutoAbility;

// ---------------------------------------------------------------------------
//  Radial Attribute Tree
//  A DataTable-driven, ring-shaped tree (alternative to the TalentChooser) that
//  invests the unit's talent points (LevelData.TalentPoints) into attributes.
// ---------------------------------------------------------------------------

/** Which unit attribute a node invests into (mirrors ALevelUnit::InvestPointInto* and UTalentChooser). */
UENUM(BlueprintType)
enum class EAttributeTreeStat : uint8
{
	Stamina         UMETA(DisplayName = "Stamina"),
	AttackPower     UMETA(DisplayName = "Attack Power"),
	Willpower       UMETA(DisplayName = "Willpower"),
	Haste           UMETA(DisplayName = "Haste"),
	Armor           UMETA(DisplayName = "Armor"),
	MagicResistance UMETA(DisplayName = "Magic Resistance")
};

/** One node of the radial attribute tree. The row NAME is the node's Id. */
USTRUCT(BlueprintType)
struct FAttributeTreeNodeRow : public FTableRowBase
{
	GENERATED_BODY()

	// --- Graph ---
	/** Parent node's row name. NAME_None = a root node (usually Ring 0). Several rows may share a PrevId to branch. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attribute Tree|Graph")
	FName PrevId = NAME_None;

	/** Ring index: 0 = centre, 1 = first ring, 2 = second ring, ... */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attribute Tree|Graph")
	int32 Ring = 0;

	/** Angle on the ring in degrees. 0/360 = straight up (12 o'clock), 90 = right, 180 = down, 270 = left. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attribute Tree|Graph")
	float Angle = 0.f;

	// --- Attribute the node invests into ---
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attribute Tree|Attribute")
	EAttributeTreeStat Attribute = EAttributeTreeStat::Stamina;

	/** If set, this node only applies to units whose TalentTag equals, or whose UnitTags contain, this tag.
	 *  Leave empty (invalid) to apply to every unit. Lets one tree hold unit-type-specific talents. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attribute Tree|Attribute")
	FGameplayTag UnitTag;

	// --- Investment rules ---
	/** How many points can be sunk into this node. Children unlock only once this node is full. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attribute Tree|Investment", meta = (ClampMin = "1"))
	int32 MaxPoints = 1;

	/** Reserved for future use; each invest currently spends one talent point. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attribute Tree|Investment", meta = (ClampMin = "1"))
	int32 PointCost = 1;

	// --- Presentation ---
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attribute Tree|Presentation")
	FText DisplayName;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attribute Tree|Presentation")
	FText ToolTipTitle;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attribute Tree|Presentation", meta = (MultiLine = true))
	FText ToolTipText;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attribute Tree|Presentation")
	UTexture2D* Icon = nullptr;

	/** Base tint of the node disc (state shading is applied on top). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attribute Tree|Presentation")
	FLinearColor NodeColor = FLinearColor(0.15f, 0.55f, 0.95f, 1.f);

	// --- Automatic ability slot ---
	/** The node gives no attribute: it switches on an automatic ability for every unit with UnitTag. Which one is
	 *  drawn per team at match start from AutoAbilityPool (AUpgradeGameState::TreeAutoAbilityPicks). DisplayName is
	 *  the name of the unit type then ("Infantry"). Use MaxPoints 1. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attribute Tree|Auto Ability")
	bool bAutoAbilitySlot = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attribute Tree|Auto Ability", meta = (EditCondition = "bAutoAbilitySlot"))
	TArray<TSubclassOf<UAutoAbility>> AutoAbilityPool;
};

/** Replicated per-node investment state for the attribute tree (NodeId = the row name). */
USTRUCT(BlueprintType)
struct FAttributeTreeNodeState
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "Attribute Tree")
	FName NodeId = NAME_None;

	UPROPERTY(BlueprintReadOnly, Category = "Attribute Tree")
	int32 Points = 0;
};

/**
 * ALevelUnit is a child class of AGASUnit that includes leveling and talent point functionality.
 */
UCLASS()
class RTSUNITTEMPLATE_API ALevelUnit : public AGASUnit
{
	GENERATED_BODY()

public:
	//ALevelUnit();
	virtual void Tick(float DeltaTime) override;

	virtual void BeginPlay() override;

	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

	UPROPERTY(Replicated, BlueprintReadOnly, VisibleAnywhere, Category = "Leveling")
	int32 UnitIndex = INDEX_NONE;

	UFUNCTION(BlueprintCallable, Category = "Leveling")
	void SetUnitIndex(int32 NewIndex);
	
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Leveling")
	bool IsDoingMagicDamage = false;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Leveling")
	bool AutoLeveling = true;
	// Properties to store the unit's level and talent points

	UPROPERTY(ReplicatedUsing = OnRep_LevelData, EditAnywhere, BlueprintReadOnly, Category = "Leveling")
	FLevelData LevelData;

	UFUNCTION()
	void OnRep_LevelData(const FLevelData& OldLevelData);

	UFUNCTION(BlueprintCallable, Category = "Leveling")
	void SetLevelData(
	int32 Experience,
	int32 CharacterLevel,
	int32 TalentPoints,
	int32 UsedTalentPoints,
	int32 AbilityPoints,
	int32 UsedAbilityPoints)
	{
		LevelData.Experience = Experience;
		LevelData.CharacterLevel = CharacterLevel;
		LevelData.TalentPoints = TalentPoints;
		LevelData.UsedTalentPoints = UsedTalentPoints;
		LevelData.AbilityPoints = AbilityPoints;
		LevelData.UsedAbilityPoints = UsedAbilityPoints;
	}
	
	UPROPERTY(Replicated, EditAnywhere, BlueprintReadOnly, Category = "Leveling")
	FLevelUpData LevelUpData;

	UFUNCTION(BlueprintCallable, Category = "Leveling")
	int GetCharacterLevel() const
	{
		return LevelData.CharacterLevel;
	}
	
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Leveling")
	float RegenerationTimer = 0;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Leveling")
	float RegenerationDelayTime = 1.f;

	// Gameplay Effects for talent point investment
	UPROPERTY(Replicated, EditDefaultsOnly, BlueprintReadWrite, Category = "Leveling")
	TSubclassOf<UGameplayEffect> StaminaInvestmentEffect;

	UPROPERTY(Replicated, EditDefaultsOnly, BlueprintReadWrite, Category = "Leveling")
	TSubclassOf<UGameplayEffect> AttackPowerInvestmentEffect;

	UPROPERTY(Replicated, EditDefaultsOnly, BlueprintReadWrite, Category = "Leveling")
	TSubclassOf<UGameplayEffect> WillpowerInvestmentEffect;

	UPROPERTY(Replicated, EditDefaultsOnly, BlueprintReadWrite, Category = "Leveling")
	TSubclassOf<UGameplayEffect> HasteInvestmentEffect;

	UPROPERTY(Replicated, EditDefaultsOnly, BlueprintReadWrite, Category = "Leveling")
	TSubclassOf<UGameplayEffect> ArmorInvestmentEffect;

	UPROPERTY(Replicated, EditDefaultsOnly, BlueprintReadWrite, Category = "Leveling")
	TSubclassOf<UGameplayEffect> MagicResistanceInvestmentEffect;

	// Array of Custom Effects
	UPROPERTY(Replicated, EditDefaultsOnly, BlueprintReadWrite, Category = "Leveling")
	TArray<TSubclassOf<UGameplayEffect>> CustomEffects;

	UFUNCTION(BlueprintImplementableEvent, Category = RTSUnitTemplate)
	void OnLevelUp(int NewLevel);
	// Methods for handling leveling up and investing talent points
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = "Leveling")
	void LevelUp();

	UFUNCTION(BlueprintCallable, Category = "Leveling")
	void AutoLevelUp();

	/**
	 * Server: lifts the unit to TargetLevel (or MaxCharacterLevel) at once, investing the talent points like
	 * AutoLevelUp - for units that come back with the level they had earned. Nothing happens below its level.
	 */
	UFUNCTION(BlueprintCallable, Category = "Leveling")
	void RaiseToLevel(int32 TargetLevel);

	/**
	 * May a level-up refill health?
	 *
	 * Default OFF. Until 21.09.2026 a unit was back at full
	 * health after every level-up - an unintended full healer in sustained combat. The refill does not
	 * originate in a single place, but as a side effect of the attribute upgrade
	 * (MaxHealth rises, the health value moves along). That is why the value is remembered here
	 * and restored after the level-up, instead of guessing at the cause.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Level")
	bool bFullHealOnLevelUp = false;

	/** Restores the health value remembered before the level-up. See bFullHealOnLevelUp. */
	void RestoreHealthAfterLevelUp(float HealthBeforeLevelUp);

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Leveling")
	TArray<int32> AutolevelConfig = {1, 1, 1, 1, 1, 0};
	
	UFUNCTION(BlueprintCallable, Category = "Leveling")
	void SetLevel(int32 CharLevel);
	
	UFUNCTION(BlueprintCallable, Category = "Leveling")
	void InvestPointIntoStamina();
	
	UFUNCTION(BlueprintCallable, Category = "Leveling")
	void InvestPointIntoAttackPower();
	
	UFUNCTION(BlueprintCallable, Category = "Leveling")
	void InvestPointIntoWillPower();

	UFUNCTION(BlueprintCallable, Category = "Leveling")
	void InvestPointIntoHaste();

	UFUNCTION(BlueprintCallable, Category = "Leveling")
	void InvestPointIntoArmor();

	UFUNCTION(BlueprintCallable, Category = "Leveling")
	void InvestPointIntoMagicResistance();

	UFUNCTION(BlueprintCallable, Category = "Leveling")
	void ResetTalents();

	UFUNCTION(BlueprintCallable, Category = "Leveling")
	void ResetLevel();

	UFUNCTION(BlueprintCallable, Category = "Leveling")
	void SaveLevelDataAndAttributes(const FString& SlotName);

	UFUNCTION(BlueprintCallable, Category = "Leveling")
	void LoadLevelDataAndAttributes(const FString& SlotName);
//protected:
	// Helper method to handle the actual attribute increase when a point is invested
	UFUNCTION(BlueprintCallable, Category = "Leveling")
	void ApplyInvestmentEffect(const TSubclassOf<UGameplayEffect>& InvestmentEffect);

	/** Server: Amount damage (> 0) as an instant EffectDamage GameplayEffect on this unit (shield first, indicator). */
	void ApplyDamageAsEffect(float Amount);

	// ---------------------------------------------------------------------
	//  Radial Attribute Tree (alternative to the TalentChooser)
	//
	//  OWN point pool, separate from the TalentChooser.
	//
	//  Until 10.09.2026 the tree paid from LevelData.TalentPoints - the same pot that also
	//  serves the TalentChooser, the unit-specific attribute window and above all
	//  AutoLevelUp(). AutoLevelUp invests on its own until the pot is empty,
	//  so the tree constantly showed 0 points: the timed grant added 5, the
	//  self-upgrade spent them again at once. Exactly that was the reported "something sets
	//  the points to 0 automatically" and the jumping between 5 and 10.
	//
	//  The tree therefore keeps its own pool. The attribute values themselves stay shared -
	//  Stamina, AttackPower and the others know no origin -, only the POINTS are separate.
	// ---------------------------------------------------------------------

	/** DataTable of FAttributeTreeNodeRow describing the ring-shaped tree. Set in the editor (present on server & client). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attribute Tree")
	UDataTable* AttributeTreeDataTable = nullptr;

	/** Per-node invested points (replicated). Only nodes with >0 points are stored. */
	UPROPERTY(Replicated, BlueprintReadOnly, Category = "Attribute Tree")
	TArray<FAttributeTreeNodeState> AttributeTreeNodes;

	// REMOVED on 20.09.2026: AttributeTreePoints, UsedAttributeTreePoints and
	// GrantAttributeTreePoints.
	//
	// The pool now belongs to the TEAM (AUpgradeGameState::FTeamAttributeTree). Two pots -
	// one per unit, one per team - would be two truths about the same thing; exactly that
	// caused the reported bug that the display showed 3 points but only 2 could be
	// assigned. The unit still keeps AttributeTreeNodes: that is its bookkeeping of
	// what has arrived at IT, and the basis of the re-grant.

	/**
	 * Applies ONE level of the node to this unit - without point cost.
	 *
	 * Counterpart to InvestInAttributeTreeNode: there the unit pays itself, here the TEAM has
	 * already paid (AUpgradeGameState::InvestTeamAttributeTreeNode) and this unit only
	 * gets the effect. The node's tag still decides whether it is meant.
	 *
	 * @return true if the level was actually applied.
	 */
	UFUNCTION(BlueprintCallable, Category = "Attribute Tree")
	bool ApplyAttributeTreeNodeFromTeam(FName NodeId);

	/**
	 * Catches up on all levels already invested by the own team.
	 *
	 * This is the re-grant for newly spawned units: they arrive mid-match and
	 * would otherwise have none of what the team has long paid for. Brings every node to the
	 * team's state and skips what this unit already has - calling it several times is
	 * therefore harmless.
	 */
	UFUNCTION(BlueprintCallable, Category = "Attribute Tree")
	void SyncAttributeTreeFromTeam();

private:
	/**
	 * Waits for the team number and then catches up.
	 *
	 * BeginPlay alone is not enough: TeamId is set in many places only AFTER the spawn
	 * (UnitSpawnPlatform, BuildingBase, UnitBase::SetTeamId and others). A re-grant directly
	 * in BeginPlay would therefore regularly run against TeamId = 0 and do nothing, without
	 * that being noticed anywhere. This loop retries until the number is there.
	 */
	UFUNCTION()
	void RetrySyncAttributeTreeFromTeam();

	/** Runs until the team number is set - see RetrySyncAttributeTreeFromTeam. */
	FTimerHandle AttributeTreeSyncTimer;

	/** Remaining attempts of the re-grant. */
	int32 AttributeTreeSyncAttemptsLeft = 20;

public:

	/** Points invested into a specific node (0 if none). */
	UFUNCTION(BlueprintPure, Category = "Attribute Tree")
	int32 GetAttributeTreeNodePoints(FName NodeId) const;

	/** A node is unlocked when it is a root, or its parent (PrevId) is fully invested. */
	UFUNCTION(BlueprintPure, Category = "Attribute Tree")
	bool IsAttributeTreeNodeUnlocked(FName NodeId) const;

	/** True when the node is unlocked, not yet full, and the unit still has an ATTRIBUTE TREE point. */
	UFUNCTION(BlueprintPure, Category = "Attribute Tree")
	bool CanInvestInAttributeTreeNode(FName NodeId) const;

	/**
	 * Is there still any node this unit CAN invest in?
	 *
	 * Not the same as AttributeTreePoints > 0: via TalentTag/UnitTags a node belongs to
	 * certain unit types (DoesAttributeTreeNodeMatchUnit). A unit without a matching
	 * node keeps its points forever - whoever only queries the pool gets a permanent
	 * "yes". Exactly that is why the button never stopped pulsing on 19.09.2026.
	 */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = RTSUnitTemplate)
	bool HasInvestableAttributeTreeNode() const;

	/** Look up a node row by Id (row name). Returns nullptr if missing. */
	const FAttributeTreeNodeRow* FindAttributeTreeRow(FName NodeId) const;

	/** True if the node applies to this unit: its UnitTag is empty, or matches the unit's TalentTag / UnitTags. */
	UFUNCTION(BlueprintPure, Category = "Attribute Tree")
	bool DoesAttributeTreeNodeMatchUnit(const FAttributeTreeNodeRow& Row) const;

	// REMOVED on 20.09.2026: InvestInAttributeTreeNode. Investing goes through the team -
	// see ApplyAttributeTreeNodeFromTeam and Server_InvestTeamAttributeTreeNode.

	/**
	 * Server-authoritative: clears the nodes and refunds the tree's points.
	 *
	 * Additionally calls ResetTalents(). This is INTENTIONAL and no relapse into the shared pot:
	 * both ways write into the SAME attributes (Stamina, AttackPower, ...), and nowhere is it
	 * tracked which point contributed which share. Whoever sets the attributes to zero
	 * must therefore also refund the talent points - otherwise they would be lost without replacement.
	 */
	UFUNCTION(BlueprintCallable, Category = "Attribute Tree")
	void ResetAttributeTree();

protected:
	/** Dispatches to the matching InvestPointInto* function. Returns false only for an invalid enum. */
	bool ApplyAttributeTreeStat(EAttributeTreeStat Stat);

	/**
	 * Raises an attribute WITHOUT touching talent points - the tree's way.
	 *
	 * InvestPointInto* checks LevelData.TalentPoints and deducts from it; the tree used
	 * to go through exactly these functions and thereby shared the pool. Here only the
	 * gameplay effect is applied, InvestInAttributeTreeNode does the accounting from its own
	 * pool. Returns false if the attribute is already at MaxTalentsPerStat or the effect
	 * is missing - the node may grow further anyway, see there.
	 */
	bool ApplyAttributeTreeEffectOnly(EAttributeTreeStat Stat);

public:

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Leveling")
	bool OpenHealthWidget = false;

	/**
	 * Is a deliberate talent/attribute tree investment currently running on this unit?
	 *
	 * WHAT FOR: an investment changes real attributes, and via stamina also the
	 * health. To AUnitBase::OnAttributeChanged and the visibility processor this looks like
	 * damage or healing - suddenly healthbars appeared everywhere. From the attribute alone the
	 * occasion cannot be told apart; only the investing spot knows it. So it marks
	 * it, instead of the display guessing.
	 *
	 * NOT A TIME WINDOW but a bracket around the call: the attribute change happens
	 * synchronously in ApplyGameplayEffectToSelf. An earlier attempt with a one-second lockout
	 * failed, because AutoLevelUp() runs on the regeneration tick and so could land
	 * outside the window. A counter instead of a bool, so that nested investments
	 * (AutoLevelUp invests several times in a row) do not release each other.
	 *
	 * Damage and healing in combat remain untouched - there the counter is 0.
	 */
	int32 ActiveInvestments = 0;

	/** true while an investment is running. For Blueprints and the visibility processor. */
	UFUNCTION(BlueprintPure, Category = RTSUnitTemplate)
	bool IsInvestmentActive() const { return ActiveInvestments > 0; }

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Leveling")
	bool bShowLevelOnly = false;

	UPROPERTY(BlueprintReadOnly, Category = "Leveling")
	FString CachedLevelString;

	void UpdateCachedLevelString();

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Leveling")
	float HealthWidgetDisplayDuration = 0.0f;

	UFUNCTION(BlueprintCallable, Category = "Leveling")
	void LevelVisibilityCheck();

	UFUNCTION(BlueprintCallable, Category = "Leveling")
	virtual bool UpdateLevelUpTimestamp() { return false; }
};
