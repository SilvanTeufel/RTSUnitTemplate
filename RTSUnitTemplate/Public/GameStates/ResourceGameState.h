// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/GameState.h"
#include "Core/WorkerData.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "GameModes/FullProceduralMapComponent.h"
#include "ResourceGameState.generated.h"

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnKillCountChanged, int32, NewCount);

/**
 *
 */
UCLASS()
class RTSUNITTEMPLATE_API AResourceGameState : public AGameStateBase
{
	GENERATED_BODY()

public:
	// Use replicated properties to share data with clients
	UPROPERTY(Replicated, VisibleAnywhere, BlueprintReadOnly, Category = "RTSUnitTemplate")
	TArray<FResourceArray> TeamResources;

	UPROPERTY(Replicated, VisibleAnywhere, BlueprintReadOnly, Category = "RTSUnitTemplate")
	TArray<bool> IsSupplyLike;

	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

	// Function to handle changes to the replicated TeamResources
	UFUNCTION()
	void OnRep_TeamResources();

	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate")
	void SetTeamResources(TArray<FResourceArray> Resources);

	UPROPERTY(ReplicatedUsing = OnRep_LoadingWidgetConfig, VisibleAnywhere, BlueprintReadOnly, Category = "RTSUnitTemplate")
	FLoadingWidgetConfig LoadingWidgetConfig;

	UPROPERTY(Replicated, VisibleAnywhere, BlueprintReadOnly, Category = "RTSUnitTemplate")
	float MatchStartTime = -1.f;

	UPROPERTY(Replicated, VisibleAnywhere, BlueprintReadOnly, Category = "RTSUnitTemplate")
	bool bStartupFreezeReleased = false;

	UFUNCTION()
	void OnRep_LoadingWidgetConfig();

	/**
	 * Player colour per team (index = TeamId, alpha 0 = none). Every unit and building of that team gets it as
	 * per-instance custom data 44..46 (UUnitVisualManager); the parent materials lay it as patches over the metal,
	 * independent of the material's own Tint. Chosen by the player at match start (UStartLoadoutPlayerComponent).
	 */
	UPROPERTY(ReplicatedUsing = OnRep_TeamColors, VisibleAnywhere, BlueprintReadOnly, Category = "RTSUnitTemplate|PlayerColor")
	TArray<FLinearColor> TeamColors;

	/** Server: sets the colour of a team (alpha 0 = none) and repaints its units. */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|PlayerColor")
	void SetTeamColor(int32 TeamId, FLinearColor Color);

	/** The colour of a team, alpha 0 = none. */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|PlayerColor")
	FLinearColor GetTeamColor(int32 TeamId) const;

	UFUNCTION()
	void OnRep_TeamColors();

	/**
	 * Glow (emissive) colour per team, index = TeamId; black = the material's own glow. Custom data 69..71
	 * (UUnitVisualManager): the parent materials keep the brightness of their emissive and give it this hue. For
	 * Xeno it is the way to tell the players apart (they have no pattern / crest).
	 */
	UPROPERTY(ReplicatedUsing = OnRep_TeamColors, VisibleAnywhere, BlueprintReadOnly, Category = "RTSUnitTemplate|PlayerColor")
	TArray<FLinearColor> TeamEmissiveColors;

	/** Server: sets the glow colour of a team (black = the material's own) and repaints its units. */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|PlayerColor")
	void SetTeamEmissive(int32 TeamId, FLinearColor Color);

	/** The glow colour of a team, black = the material's own. */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|PlayerColor")
	FLinearColor GetTeamEmissive(int32 TeamId) const;

	/** The glow colours a player can choose from (index 0 = the material's own). */
	static const TArray<FLinearColor>& GetPlayerEmissivePalette();

	/** Palette index of a team's glow colour (0 = the material's own, -1 = not from the palette). */
	int32 GetPlayerEmissiveChoice(int32 TeamId) const;

	/**
	 * Vividness of the player colour per team, index = TeamId: 0 = the palette's muted pastel, 1 = fully saturated.
	 * Applied when the colour is written to the units (UUnitVisualManager::WriteTeamColor).
	 */
	UPROPERTY(ReplicatedUsing = OnRep_TeamColors, VisibleAnywhere, BlueprintReadOnly, Category = "RTSUnitTemplate|PlayerColor")
	TArray<float> TeamColorVividness;

	/** Server: sets the vividness (0..1) of a team's player colour and repaints its units. */
	UFUNCTION(BlueprintCallable, Category = "RTSUnitTemplate|PlayerColor")
	void SetTeamColorVividness(int32 TeamId, float Vividness);

	/** Vividness (0..1) of a team's player colour. */
	UFUNCTION(BlueprintPure, Category = "RTSUnitTemplate|PlayerColor")
	float GetTeamColorVividness(int32 TeamId) const;

	/** The player colour as the units show it: the chosen colour, saturated by the team's vividness (alpha kept). */
	FLinearColor GetTeamColorVivid(int32 TeamId) const;

	/** Applies a vividness (0..1) to a colour: pushes its saturation towards 1, keeps hue and brightness. */
	static FLinearColor ApplyColorVividness(const FLinearColor& Colour, float Vividness);

	/** Where the crest sits on each mesh (rows FRTSCrestPlacement, row name = static mesh name). */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "RTSUnitTemplate|PlayerColor")
	TSoftObjectPtr<UDataTable> CrestPlacementTable = TSoftObjectPtr<UDataTable>(FSoftObjectPath(TEXT("/Game/RTSUnits/Textures/PlayerCrests/DT_CrestPlacement.DT_CrestPlacement")));

	/** The colours a player can choose from (index 0 = none). */
	static const TArray<FLinearColor>& GetPlayerColorPalette();

	/**
	 * Patterns of the player colour: 0 paint, 1 camo, 2 stripes, 3 digital camo, 4 top surfaces, 5 small patches,
	 * 6 circuit board, 7 none (bare metal - only the crest shows). On top of it an optional crest (1..NumPlayerCrests, 0 = none) from the crest atlas: on the roof,
	 * on buildings also on the walls; inside the crest no pattern is drawn. TeamColors alpha = EncodeColorStyle.
	 * Drawn by the parent materials (custom data 47).
	 */
	static constexpr int32 NumPlayerColorPatterns = 8;
	static constexpr int32 NumPlayerCrests = 7;
	static constexpr int32 DefaultPlayerColorPattern = 1;

	/** TeamColors alpha: (pattern + 1) + 16 * crest - 0 = no colour. */
	static float EncodeColorStyle(int32 Pattern, int32 Crest)
	{
		return float((FMath::Clamp(Pattern, 0, NumPlayerColorPatterns - 1) + 1) + 16 * FMath::Clamp(Crest, 0, NumPlayerCrests));
	}
	/** False for "no colour" or an invalid value. */
	static bool DecodeColorStyle(float Alpha, int32& OutPattern, int32& OutCrest)
	{
		const int32 Code = FMath::IsFinite(Alpha) ? FMath::RoundToInt(Alpha) : 0;
		OutPattern = (Code & 15) - 1;
		OutCrest = (Code >> 4) & 15;
		return Code >= 1 && Code < 256 && OutPattern >= 0 && OutPattern < NumPlayerColorPatterns && OutCrest <= NumPlayerCrests;
	}

	/** Button label of a pattern ("Camo", ...). */
	static FString GetPlayerColorPatternName(int32 Pattern);

	/**
	 * Server: applies a colour choice of a team - PlayerColorPatternBase + n = pattern n, PlayerCrestBase + n = crest n
	 * (0 = none), PlayerEmissiveBase + n = glow colour n (0 = the material's own), anything else = palette index; the
	 * other parts stay. Shared by the start screen and the cheat panel.
	 */
	void ApplyPlayerColorChoice(int32 TeamId, int32 PaletteIndex);

	/** Palette index of a team's colour (0 = none, -1 = not from the palette), its pattern (-1 = none) and crest (0 = none). */
	void GetPlayerColorChoice(int32 TeamId, int32& OutPaletteIndex, int32& OutPattern, int32& OutCrest) const;

	/** Choice indices (ChoosePlayerColor): PlayerColorPatternBase + pattern, PlayerCrestBase + crest (0 = no crest). */
	static constexpr int32 PlayerColorPatternBase = 100;
	static constexpr int32 PlayerCrestBase = 200;
	static constexpr int32 PlayerEmissiveBase = 300;
	/** PlayerColorVividnessBase + n = vividness n / PlayerColorVividnessSteps (slider in the cheat panel). */
	static constexpr int32 PlayerColorVividnessBase = 400;
	static constexpr int32 PlayerColorVividnessSteps = 100;
	/** Vividness of a team that never chose one (slider half way to "Strong"). */
	static constexpr float DefaultColorVividness = 0.5f;

	/**
	 * Full procedural map (UFullProceduralMapComponent): the terrain seed and every actor the server moved.
	 * A client builds the same terrain from the seed (IRTSProceduralTerrain) and moves its copies of the
	 * placed actors - those do not replicate their movement.
	 */
	UPROPERTY(ReplicatedUsing = OnRep_ProceduralMap, VisibleAnywhere, BlueprintReadOnly, Category = "RTSUnitTemplate|Procedural")
	FRTSProceduralMapState ProceduralMap;

	UFUNCTION()
	void OnRep_ProceduralMap();

	/** The terrain of ProceduralMap.Seed stands on this machine. */
	bool bProceduralTerrainBuilt = false;

	/** Clients: the decoration of the terrain starts this long after the map came in (s). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RTSUnitTemplate|Procedural")
	float ProceduralDecorationDelay = 3.f;

	FTimerHandle ProceduralDecorationTimer;

	/**
	 * Gefallene Einheiten je Team - Index ist die TeamId.
	 *
	 * Bewusst "Verluste je Team" und nicht "Abschuesse je Team": der Todespfad
	 * (AUnitBase::DeadEffectsAndEvents -> ARTSGameModeBase::CheckWinLoseCondition) kennt nur
	 * die sterbende Einheit, keinen Verursacher. Eine Zuordnung zum Toeter gaebe es nur mit
	 * einer neuen Schadensquelle quer durch Projektile, Faehigkeiten und Effektflaechen.
	 *
	 * Fuer die Anzeige reicht das: GetKillsForTeam() summiert die Verluste aller ANDEREN
	 * Teams. In einem Survival mit einem Spielerteam gegen die Xeno ist das genau die Zahl,
	 * die der Spieler als "erledigte Gegner" erwartet.
	 *
	 * Liegt im GameState und nicht im GameMode, weil der GameMode auf dem Client gar nicht
	 * existiert - die Anzeige wuerde dort sonst leer bleiben.
	 */
	UPROPERTY(ReplicatedUsing = OnRep_TeamUnitsLost, VisibleAnywhere, BlueprintReadOnly, Category = "RTSUnitTemplate")
	TArray<int32> TeamUnitsLost;

	UFUNCTION()
	void OnRep_TeamUnitsLost();

	/** Feuert auf dem Server UND auf jedem Client, sobald sich die Zahl aendert. */
	UPROPERTY(BlueprintAssignable, Category = "RTSUnitTemplate")
	FOnKillCountChanged OnKillCountChanged;

	/** Nur auf dem Server aufrufen - der Rest laeuft ueber die Replikation. */
	void AddUnitLoss(int32 TeamId);

	/** Erledigte Gegner aus Sicht von MyTeamId: die Verluste aller anderen Teams. */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "RTSUnitTemplate")
	int32 GetKillsForTeam(int32 MyTeamId) const;

	/** Verluste des eigenen Teams - fuer eine "gefallen/erledigt"-Anzeige. */
	UFUNCTION(BlueprintCallable, BlueprintPure, Category = "RTSUnitTemplate")
	int32 GetLossesForTeam(int32 MyTeamId) const;

private:
	/** Merkt sich je Client die zuletzt gemeldete Zahl, damit OnRep nicht doppelt feuert. */
	int32 ZuletztGemeldeteAbschuesse = -1;
};