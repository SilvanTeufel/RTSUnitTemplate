// Copyright 2023 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Actors/Waypoint.h"
#include "Engine/SkeletalMesh.h"
#include "Materials/MaterialInstance.h"
#include "Core/UnitData.h"
#include "Core/WorkerData.h"
#include "GameFramework/GameModeBase.h"
#include "GameplayEffect.h"
#include "Characters/Unit/SpeakingUnit.h"
#include "Developer/GraphColor/Private/appconst.h"
#include "GameplayTagContainer.h"
#include "RTSGameModeBase.generated.h"

class ARLAgent;
class ACameraControllerBase;
class APlayerStartBase;
class ARTSBTController;
class AController;
class UBehaviorTree;
class UWorld;
class AUnitBase;
class AWinLoseConfigActor;
class ULoadingWidget;

/** Fires when the loading screen has finished and the match visibly begins. */
DECLARE_DYNAMIC_MULTICAST_DELEGATE(FRTSOnLoadingScreenFinished);

USTRUCT(BlueprintType)
struct FTimerHandleMapping
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, Category = "Timer")
	int32 Id = 0;

	UPROPERTY(VisibleAnywhere, Category = "Timer")
	FTimerHandle Timer;

	UPROPERTY(VisibleAnywhere, Category = "Timer")
	bool SkipTimer = false;
};
USTRUCT()
struct FTagCountMap
{
	GENERATED_BODY()

	UPROPERTY()
	TMap<FGameplayTag, int32> TagCounts;
};

UCLASS()
class RTSUNITTEMPLATE_API ARTSGameModeBase : public AGameModeBase
{
	GENERATED_BODY()

public:
	ARTSGameModeBase();

	/** Procedural ponds (water drawn by the landscape material, navmesh blocked). Off by default - bEnabled. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "RTSUnitTemplate|Procedural")
	TObjectPtr<class UProceduralPondComponent> ProceduralPonds;

	/**
	 * Full procedural map: terrain, main bases, spawn points and waypoints at random at every match start.
	 * Off by default - bEnabled. Needs a level actor with IRTSProceduralTerrain (the terrain comes from the game).
	 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "RTSUnitTemplate|Procedural")
	TObjectPtr<class UFullProceduralMapComponent> FullProcedural;

	/**
	 * Start loadout: at match start every player picks a card set (workers, army, tech and production building) from
	 * a data table, AI players at random. Off by default - bEnabled. See UStartLoadoutComponent.
	 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "RTSUnitTemplate|StartLoadout")
	TObjectPtr<class UStartLoadoutComponent> StartLoadout;

	/** Places the procedural ponds - after the procedural resources (AResourceGameMode::StartPlay), before any BeginPlay. */
	virtual void StartPlay() override;

	/**
	 * ONLY FOR MEASUREMENT RUNS. 0 = off, every match runs with real randomness as in game.
	 * A value != 0 sets the global randomness to this seed on EVERY match start.
	 *
	 * Why this is needed: the engine calls RandInit/SRandInit exactly ONCE at
	 * process start (LaunchEngineLoop.cpp, FEngineLoop::PreInit). `-FixedSeed` thus makes
	 * the PROCESS reproducible, but the second PIE run in the same editor
	 * simply continues in the random stream - two runs are never comparable.
	 * Only a seed per match allows the paired comparison: the same match
	 * once with and once without the change under test.
	 *
	 * Default 0, so this is guaranteed to change nothing in game.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Messung")
	int32 FixedRandomStartValue = 0;

	// Pawn class to use when spawning AI players for AI PlayerStarts
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "RTSUnitTemplate|AI")
	TSubclassOf<ARLAgent> AIPlayerPawnClass;

 // PlayerController class to use when spawning AI players (must derive from ACameraControllerBase)
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "RTSUnitTemplate|AI")
	TSubclassOf<ACameraControllerBase> AIPlayerControllerClass;

	// Optional: AI orchestrator controller class (non-possessing) that runs the Behavior Tree
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "RTSUnitTemplate|AI")
	TSubclassOf<ARTSBTController> AIOrchestratorClass;

	// Optional: Behavior Tree to assign to the orchestrator if its StrategyBehaviorTree is not set
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "RTSUnitTemplate|AI")
	TObjectPtr<UBehaviorTree> AIBehaviorTree;
	
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate")
	void ApplyCustomizationsFromPlayerStart(APlayerController* PC, const APlayerStartBase* CustomStart);
		
	virtual void GetLifetimeReplicatedProps(TArray< FLifetimeProperty > & OutLifetimeProps) const override;
	
	UPROPERTY(BlueprintReadWrite, Category = RTSUnitTemplate)
	TArray<FTimerHandleMapping> SpawnTimerHandleMap;
	
	UPROPERTY(Replicated, BlueprintReadWrite, Category = RTSUnitTemplate)
	int TimerIndex = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool DisableSpawn = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float DelaySpawnTableTime = 0.f;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	int GatherControllerTimer = 2.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float LoadingTimePerUnit = 0.025f;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	float MaxLoadingTime = 40.f;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|UI")
	TSubclassOf<class ULoadingWidget> LoadingWidgetClass;

	/**
	 * Fires once the loading widget's duration has elapsed - the moment the player actually sees
	 * the level. Anything that must not happen behind the loading screen (starting a scripted
	 * battle, a capture, a cinematic) should hang off this instead of BeginPlay.
	 */
	UPROPERTY(BlueprintAssignable, Category = RTSUnitTemplate)
	FRTSOnLoadingScreenFinished OnLoadingScreenFinished;

	UFUNCTION()
	void HandleLoadingScreenFinished();

	UPROPERTY()
	int32 LoadingWidgetTriggerId = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RTSUnitTemplate|WinLose")
	TArray<AWinLoseConfigActor*> WinLoseConfigActors;

	FTimerHandle WinLoseTimerHandle;

	void CheckWinLoseConditionTimer();

	UPROPERTY(BlueprintReadOnly, Category = "RTSUnitTemplate|WinLose")
	AWinLoseConfigActor* WinLoseConfigActor; // Primary or first found config actor

	/** True once the match was decided (won or lost) - nothing new (card offers, ...) should start after that. */
	bool IsWinLoseTriggered() const { return bWinLoseTriggered; }

	bool bWinLoseTriggered = false;
	bool bInitialSpawnFinished = false;
	bool bBuildingsEverExisted = false;

	UPROPERTY()
	TMap<FGameplayTag, int32> TagsDestroyedCountMap;

	UPROPERTY()
	TMap<FGameplayTag, int32> TagsAliveCountMap;

	UPROPERTY()
	TMap<int32, FTagCountMap> TeamTagsDestroyedCountMap;

	UPROPERTY()
	TMap<int32, FTagCountMap> TeamTagsAliveCountMap;

	/** Tags (per team / overall) that were alive at least once. Never cleared: a unit that dies before
	 *  bInitialSpawnFinished (or leaves without a counted death) is missing from the destroyed maps, and
	 *  "Alive 0 + Destroyed 0" used to mean "never existed" - the match could not be lost any more. */
	UPROPERTY()
	TMap<FGameplayTag, int32> TagsEverAliveMap;

	UPROPERTY()
	TMap<int32, FTagCountMap> TeamTagsEverAliveMap;

	bool IsAnyUnitWithTagAlive(const FGameplayTag& Tag, const TMap<FGameplayTag, int32>& AliveTagCounts) const;

	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|WinLose")
	void InitializeWinLoseConfigActors();

	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|WinLose")
	void UpdateTagProgressForConfig(AWinLoseConfigActor* Config);

	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|WinLose")
	virtual float GetResource(int32 TeamId, EResourceType ResourceType) const;

	virtual void CheckWinLoseCondition(AUnitBase* DestroyedUnit = nullptr);

	void TriggerWinLoseForPlayer(ACameraControllerBase* PC, bool bWon, AWinLoseConfigActor* Config);

	/**
	 * Is there anyone besides this player in the match for whom victory or defeat has NOT yet
	 * been decided?
	 *
	 * Exactly the condition under which spectating makes sense at all: if no game is running for anyone
	 * any more, there is nothing to see either. Only meaningful server side - a client does not know the
	 * other PlayerControllers.
	 *
	 * @param Ausser  The player asking; he does not count himself.
	 */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|Spectator")
	bool AreOtherPlayersStillPlaying(ACameraControllerBase* Except) const;

	/**
	 * Triggers victory or defeat for a whole team from outside.
	 *
	 * Intended for win conditions that cannot be expressed via the EWinLoseCondition
	 * enum - e.g. "reach a certain point on the map". A trigger in the
	 * level calls this, instead of the enum growing for every special case.
	 *
	 * @param TeamId  The team being scored.
	 * @param bWon    true = victory, false = defeat.
	 */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|WinLose")
	void TriggerWinLoseForTeam(int32 TeamId, bool bWon);

	/** Set for one TriggerWinLoseForTeam call: show the result window at once instead of after Win/LoseDelay
	 *  (Surrender - the player asked for it, nothing is left to watch first). */
	bool bNextWinLoseImmediate = false;

	/** Records the survived time in the survival leaderboard (endless maps only). */
	void ReportSurvivalTime(ACameraControllerBase* PC);

	// Enter read-only spectate for the given controller (called on the defeat branch of TriggerWinLoseForPlayer).
	// Base implementation is an intentional no-op so all existing games are unaffected;
	// AExodusGameMode overrides this to swap the defeated player's pawn for a spectator camera.
	UFUNCTION(BlueprintCallable, Category="RTSUnitTemplate|Spectator")
	virtual void EnterSpectate(AController* Controller, bool bRevealAll);

	UFUNCTION(NetMulticast, Reliable)
	void Multicast_TriggerWinLoseUI(bool bWon, TSubclassOf<class UWinLoseWidget> InWidgetClass, const FString& InMapName, FName DestinationSwitchTagToEnable);
	
	virtual void BeginPlay() override;

	void ReleaseEffectAreas();

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void DataTableTimerStart();
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool PathfindingIsRdy = false;

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	bool IsPathfindingRdy(){ return PathfindingIsRdy; };
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void NavInitialisation();
	
	virtual void PostLogin(APlayerController* NewPlayer) override;

	virtual void HandleSeamlessTravelPlayer(AController*& C) override;
	
	void SetupLoadingWidgetForPlayer(APlayerController* NewPlayer);
	
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void SetTeamIdAndDefaultWaypoint(int Id, AWaypoint* Waypoint, ACameraControllerBase* CameraControllerBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void FillUnitArrays();
	
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void SetTeamIdsAndWaypoints();

	/** True once SetTeamIdsAndWaypoints has run. Whoever joins afterwards is set up individually. */
	UPROPERTY(BlueprintReadOnly, Category = RTSUnitTemplate)
	bool bControllersGathered = false;

	/** Automatically set up players who join after GatherControllerTimer (PostLogin). Off for GameModes with their own team logic. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	bool bInitializeLateJoiners = true;

	/**
	 * Sets up a player who connected only after GatherControllerTimer (PostLogin / Seamless Travel):
	 * team, PlayerStart, camera, HUD, fog, minimap, WinLose - the same chain as in SetTeamIdsAndWaypoints.
	 * Does nothing if the controller is already set up (bRTSPlayerInitialized).
	 */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	bool InitializeLateJoiningPlayer(ACameraControllerBase* CameraControllerBase);

protected:
	/** Per-player part of SetTeamIdsAndWaypoints. Removes the chosen start from PlayerStarts and increments PlayerIndex. */
	bool SetupHumanController(ACameraControllerBase* CameraControllerBase, TArray<APlayerStartBase*>& PlayerStarts, class UPlayerTeamSubsystem* TeamSubsystem, int32& PlayerIndex);

	/** Waits after PostLogin until the player has camera pawn and PlayerState, then sets him up. */
	void TryInitializeLateJoiner(TWeakObjectPtr<ACameraControllerBase> CameraControllerBase, int32 Attempt);

	/** Non-AI starts left free during gathering - for players joining later. */
	UPROPERTY(Transient)
	TArray<TObjectPtr<APlayerStartBase>> FreePlayerStarts;

	/** Next index for Character.CameraUnit.N and the start fallback choice. */
	int32 NextPlayerIndex = 0;

public:
	
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void SetupTimerFromDataTable(FVector Location, AUnitBase* UnitToChase);

	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void SetupUnitsFromDataTable(FVector Location, AUnitBase* UnitToChase, const TArray<class UDataTable*>& UnitTable); // , int TeamId, const FString& WaypointTag, int32 UnitIndex = 0, AUnitBase* SummoningUnit = nullptr, int SummonIndex = -1
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	FTimerHandleMapping GetTimerHandleMappingById(int32 SearchId);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SetSkipTimerMappingById(int32 SearchId, bool Value);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void SpawnUnitFromDataTable(int id, FVector Location, AUnitBase* UnitToChase); // , int TeamId, AWaypoint* Waypoint = nullptr

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	AUnitBase* SpawnSingleUnitFromDataTable(int id, FVector Location, AUnitBase* UnitToChase, int TeamId, AWaypoint* Waypoint = nullptr);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	bool IsUnitWithIndexDead(int32 UnitIndex);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	bool RemoveDeadUnitWithIndexFromDataSet(int32 UnitIndex);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	int32 CheckAndRemoveDeadUnits(int32 SpawnParaId);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	AUnitBase* SpawnSingleUnit(FUnitSpawnParameter SpawnParameter, FVector Location, AUnitBase* UnitToChase, int TeamId, AWaypoint* Waypoint = nullptr);

	
	UFUNCTION(Server, Reliable, BlueprintCallable, Category = RTSUnitTemplate)
	void SpawnUnits(FUnitSpawnParameter SpawnParameter, FVector Location, AUnitBase* UnitToChase); // , int TeamId, AWaypoint* Waypoint = nullptr, int32 UnitIndex = 0, AUnitBase* SummoningUnit = nullptr, int SummonIndex = -1

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	int AddUnitIndexAndAssignToAllUnitsArray(AUnitBase* UnitBase);

	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	int AssignNewHighestIndex(AUnitBase* Unit);

	UPROPERTY(BlueprintReadWrite, Category = RTSUnitTemplate)
	int32 HighestUnitIndex = 0;
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void AddUnitIndexAndAssignToAllUnitsArrayWithIndex(AUnitBase* UnitBase, int32 Index, FUnitSpawnParameter SpawnParameter);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	void AssignWaypointToUnit(AUnitBase* UnitBase, const FString& WaypointTag);
	
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	FVector CalcLocation(FVector Offset, FVector MinRange, FVector MaxRange);

	/**
	 * Live head count of a team. Pass bInvert = true to count every unit whose TeamId is
	 * NOT InTeamId (used for "all opponents" when no explicit opponent team is configured).
	 * Counts only valid, non-dead units from AllUnits, so hand-placed units count too.
	 */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	int32 CountAliveUnitsForTeam(int32 InTeamId, bool bInvert = false) const;

	/**
	 * Multiplier the adaptive reinforcement loop wants to apply to a row right now.
	 * Returns 1.0 when the row has bAdaptiveSpawn off, so callers can multiply blindly.
	 */
	UFUNCTION(BlueprintCallable, Category = RTSUnitTemplate)
	float GetAdaptiveSpawnMultiplier(const FUnitSpawnParameter& SpawnParameter) const;

	// --- Player pressure (survival): enemy waves follow how well the player is doing ---------------------

	/**
	 * Enemy spawn rows (TeamId != PressureTeamId) get PlayerPressureMultiplier on their wave size and cap:
	 * down to -PressureMaxReduction while the pressured team loses many units (optionally up to +PressureMaxBonus
	 * with a high income and few losses, see bPressureIncomeRaisesWaves). Measured over PressureWindowSeconds every
	 * PressureUpdateInterval from two counters (worker deliveries, unit losses) - nothing scans per frame.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Pressure")
	bool bUsePlayerPressureSpawns = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Pressure", meta = (EditCondition = "bUsePlayerPressureSpawns"))
	int32 PressureTeamId = 2;

	/** Off (default): only lost units change the waves (they can only get easier). On: a high income with few losses adds up to PressureMaxBonus. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Pressure", meta = (EditCondition = "bUsePlayerPressureSpawns"))
	bool bPressureIncomeRaisesWaves = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Pressure", meta = (EditCondition = "bUsePlayerPressureSpawns", ClampMin = "0"))
	float PressureMaxBonus = 0.5f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Pressure", meta = (EditCondition = "bUsePlayerPressureSpawns", ClampMin = "0", ClampMax = "0.95"))
	float PressureMaxReduction = 0.5f;

	/** Gathered resources per minute (all types) at which the bonus starts ... */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Pressure", meta = (EditCondition = "bUsePlayerPressureSpawns", ClampMin = "0"))
	float PressureIncomeNeutralPerMinute = 800.f;

	/** ... and at which it is full (when the team also loses nothing). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Pressure", meta = (EditCondition = "bUsePlayerPressureSpawns", ClampMin = "1"))
	float PressureIncomeHighPerMinute = 2000.f;

	/** Share of the team's units lost within the window that means the full reduction (0.2 = a fifth). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Pressure", meta = (EditCondition = "bUsePlayerPressureSpawns", ClampMin = "0.01"))
	float PressureLossShareForFullReduction = 0.2f;

	/** Seconds from match start in which the waves can only get easier, never harder: the opening economy is no proof of a good defence. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Pressure", meta = (EditCondition = "bUsePlayerPressureSpawns", ClampMin = "0"))
	float PressureGraceSeconds = 300.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Pressure", meta = (EditCondition = "bUsePlayerPressureSpawns", ClampMin = "10"))
	float PressureWindowSeconds = 120.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Pressure", meta = (EditCondition = "bUsePlayerPressureSpawns", ClampMin = "1"))
	float PressureUpdateInterval = 5.f;

	/** The multiplier rises at most this much per update, so waves never jump up... */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Pressure", meta = (EditCondition = "bUsePlayerPressureSpawns", ClampMin = "0.01"))
	float PressureMaxStep = 0.01f;

	/** ... and falls at most this much per update: relief after losses comes quickly. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Pressure", meta = (EditCondition = "bUsePlayerPressureSpawns", ClampMin = "0.01"))
	float PressureMaxStepDown = 0.15f;

	/** Current factor on enemy waves (1 = neutral). */
	UPROPERTY(VisibleInstanceOnly, BlueprintReadOnly, Category = "RTSUnitTemplate|Pressure")
	float PlayerPressureMultiplier = 1.f;

	/** Server: a worker delivered mined resources for TeamId (the income the pressure measures). */
	void NoteGatheredResources(int32 InTeamId, float Amount);

	/** Factor for a spawn row: PlayerPressureMultiplier for enemy rows, else 1. */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|Pressure")
	float GetPressureSpawnMultiplier(const FUnitSpawnParameter& SpawnParameter) const;

	/**
	 * Late-game enemy levels: from EnemyLevelBonusStartSeconds of match time on, every unit the spawn system
	 * spawns for a team without a human player gets +EnemyLevelBonusPerStep levels, and EnemyLevelBonusPerStep
	 * more every EnemyLevelBonusIntervalSeconds (20:00 +3, 23:00 +6, ...). Their level cap is lifted to
	 * EnemyLevelBonusMaxLevel (normal units stop at LevelUpData.MaxCharacterLevel).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|EnemyLevelBonus")
	bool bUseEnemyLevelBonus = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|EnemyLevelBonus", meta = (EditCondition = "bUseEnemyLevelBonus", ClampMin = "0"))
	float EnemyLevelBonusStartSeconds = 1200.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|EnemyLevelBonus", meta = (EditCondition = "bUseEnemyLevelBonus", ClampMin = "1"))
	float EnemyLevelBonusIntervalSeconds = 180.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|EnemyLevelBonus", meta = (EditCondition = "bUseEnemyLevelBonus", ClampMin = "1"))
	int32 EnemyLevelBonusPerStep = 3;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|EnemyLevelBonus", meta = (EditCondition = "bUseEnemyLevelBonus", ClampMin = "1"))
	int32 EnemyLevelBonusMaxLevel = 25;

	/** Extra levels for an enemy unit spawned now (0 before EnemyLevelBonusStartSeconds or when disabled). */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|EnemyLevelBonus")
	int32 GetEnemyLevelBonus() const;

	/** Whether a human player controls TeamId (their units never get the enemy level bonus). */
	bool IsHumanPlayerTeam(int32 InTeamId) const;

	/** Server: raises a freshly spawned enemy unit by GetEnemyLevelBonus() (after its attribute setup). */
	void ApplyEnemyLevelBonus(class AUnitBase* Unit, int32 EarnedLevel);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TArray<FUnitSpawnData> UnitSpawnDataSets;

	/**
	 * Highest level the units of a spawn row (by Id) have reached. Rows with LoadLevelAfterSpawn start their
	 * new units at this level - a boss that comes back keeps what it earned last time.
	 */
	TMap<int32, int32> EarnedLevelBySpawnId;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RTSUnitTemplate)
	TArray<class UDataTable*> UnitSpawnParameters;

	UPROPERTY(BlueprintReadWrite, Category = RTSUnitTemplate)
	int32 HighestSquadId = 0;

	UPROPERTY(Replicated, BlueprintReadWrite, Category = RTSUnitTemplate)
	TArray <AActor*> AllUnits;

	UPROPERTY(Replicated, BlueprintReadWrite, Category = RTSUnitTemplate)
	TArray <AActor*> CameraUnits;
	
	UPROPERTY(BlueprintReadWrite, Category = RTSUnitTemplate)
	TArray <AWorkingUnitBase*> WorkingUnits;
	
	UPROPERTY(BlueprintReadWrite, Category = RTSUnitTemplate)
	TArray <ASpeakingUnit*> SpeakingUnits;


	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

	

private:
	/** Total resources delivered by workers, per team id. */
	TArray<float> TeamGatheredTotal;

	struct FPressureSample
	{
		double Time = 0.0;
		float Gathered = 0.f;
		int32 Lost = 0;
	};
	TArray<FPressureSample> PressureSamples;
	FTimerHandle PressureTimer;
	double LastPressureLogTime = -1000.0;

	void UpdatePlayerPressure();
};