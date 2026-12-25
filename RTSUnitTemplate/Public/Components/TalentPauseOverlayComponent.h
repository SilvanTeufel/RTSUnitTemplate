// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "Containers/Ticker.h"
#include "TalentPauseOverlayComponent.generated.h"

class ACameraControllerBase;
class UAudioComponent;
class SWidget;

/**
 * Client-side screen overlays of the player controller (22.12.2026, moved unchanged out of ACameraControllerBase):
 * the talent point toast, the red warning toast, the talent pause countdown and the music that keeps playing
 * during the talent pause.
 *
 * Runtime state only. The tuning (TalentPointToastSeconds, WarningToast*, TalentPause*, ...) and the Client RPCs stay
 * on ACameraControllerBase, so no Blueprint value and no network path moves; the RPCs forward here. Created on first
 * use (never part of a Blueprint or the CDO) and not replicated - everything here is local to the owning client.
 */
UCLASS(ClassGroup = (RTSUnitTemplate), Within = CameraControllerBase)
class RTSUNITTEMPLATE_API UTalentPauseOverlayComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	UTalentPauseOverlayComponent();

	/** "+N Talent Points (M units)" at the top, removed after TalentPointToastSeconds real seconds. */
	void ShowTalentPointToast(int32 Points, int32 UnitCount);

	/** Red warning in the middle of the screen (e.g. "Not enough Energy"), WarningToastSeconds long. */
	void ShowWarningToast(const FText& Text);

	/** Talent pause starts: countdown (Seconds < 0 = no time limit), bOpenTree -> open the attribute tree. */
	void BeginTalentPause(float Seconds, bool bOpenTree);

	/** Talent pause is over: remove the countdown, release the music and close the tree if the pause opened it. */
	void EndTalentPause();

	/** Other pauses that keep the music running (start loadout selection). */
	void SetPauseMusicKeepsPlaying(bool bKeepPlaying);

	/** True while the talent pause waits for this player's choice (the tree cannot be closed then). */
	bool IsTalentPauseHoldingTree() const;

private:
	ACameraControllerBase* GetController() const;

	void HideTalentPointToast();
	void HideWarningToast();
	void HideTalentPauseTimer();
	void SetTalentPauseMusicKeepsPlaying(bool bKeepPlaying);

	TSharedPtr<SWidget> TalentPointToast;
	TSharedPtr<SWidget> WarningToast;

	TSharedPtr<SWidget> TalentPauseTimerWidget;
	double TalentPauseClientEndTime = 0.0;
	/** This client's team has to choose in the running talent pause (BeginTalentPause bOpenTree). */
	bool bTalentPauseChoosing = false;
	bool bTalentPauseOpenedTree = false;

	TArray<TWeakObjectPtr<UAudioComponent>> TalentPauseMusicComponents;
	FTSTicker::FDelegateHandle TalentPauseClientTicker;
};
