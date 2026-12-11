// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "MassEntityQuery.h"
#include "UObject/WeakObjectPtr.h"
#include "FollowedUnitMarkerProcessor.generated.h"

class AUnitBase;

/** A unit that living units follow - drawn by the HUD (AHUDBase::DrawFollowedLeaders). */
struct FFollowedLeaderMark
{
	TWeakObjectPtr<AUnitBase> Unit;
	float Radius = 70.f;
	FLinearColor Colour = FLinearColor::White;
};

/**
 * Finds the units that at least one living unit follows (follow command, AUnitBase::FollowUnit) - one pass over the
 * units every UpdateInterval seconds. The HUD draws a thin ring with three turning chevrons under each (09.12.2026:
 * drawn like the selection instead of a decal - thinner lines, no component per unit). Units summoned by their leader
 * (SummonedUnitsDataSet, e.g. the Sovereign's interceptors) do not count. Runs where a local player looks at the game;
 * by default only for leaders of the local player's team.
 * Settings: [/Script/RTSUnitTemplate.FollowedUnitMarkerProcessor] in DefaultGame.ini.
 */
UCLASS(config = Game)
class RTSUNITTEMPLATE_API UFollowedUnitMarkerProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UFollowedUnitMarkerProcessor();

	/** The leaders of the last pass in this world (empty when none). */
	static const TArray<FFollowedLeaderMark>& GetMarks(const UWorld* World);

	/** Line width of the ring and chevrons in pixels (read by the HUD). */
	UPROPERTY(Config, EditDefaultsOnly, Category = "RTSUnitTemplate|Follow")
	float LineThickness = 1.5f;

	/** Height of the ring relative to the capsule bottom (uu). Negative = lower; the HUD lines have no depth test,
	 *  so the ring is drawn even below the ground and simply sits lower on screen. */
	UPROPERTY(Config, EditDefaultsOnly, Category = "RTSUnitTemplate|Follow")
	float MarkerZOffset = -40.f;

protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

	/** Seconds between two checks. */
	UPROPERTY(Config, EditDefaultsOnly, Category = "RTSUnitTemplate|Follow")
	float UpdateInterval = 1.5f;

	/** Colour without a team colour. */
	UPROPERTY(Config, EditDefaultsOnly, Category = "RTSUnitTemplate|Follow")
	FLinearColor MarkerColor = FLinearColor(0.25f, 0.6f, 1.f, 1.f);

	/** Ring radius = unit radius (capsule / box) x this. */
	UPROPERTY(Config, EditDefaultsOnly, Category = "RTSUnitTemplate|Follow")
	float RadiusScale = 1.3f;

	/** Smallest ring radius (uu) - small units would get a tiny ring otherwise. */
	UPROPERTY(Config, EditDefaultsOnly, Category = "RTSUnitTemplate|Follow")
	float MinRadius = 70.f;

	/** Only leaders of the local player's team (the followers of enemy bosses are not marked). */
	UPROPERTY(Config, EditDefaultsOnly, Category = "RTSUnitTemplate|Follow")
	bool bOnlyLocalTeam = true;

private:
	FMassEntityQuery FollowerQuery;
	float TimeSinceLastRun = 0.f;
};
