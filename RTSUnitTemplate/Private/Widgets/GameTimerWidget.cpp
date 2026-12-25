// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Widgets/GameTimerWidget.h"
#include "Kismet/GameplayStatics.h"
#include "Controller/PlayerController/CameraControllerBase.h"

#include "GameStates/ResourceGameState.h"

void UGameTimerWidget::NativeTick(const FGeometry& MyGeometry, float InDeltaTime)
{
	Super::NativeTick(MyGeometry, InDeltaTime);

	// After win/defeat the server stamps the end time + kills on the controller: freeze both there.
	const ACameraControllerBase* OwnerPC = Cast<ACameraControllerBase>(GetOwningPlayer());
	const bool bMatchEnded = OwnerPC && OwnerPC->MatchEndServerTime >= 0.f;

	if (KillCount)
	{
		// The own team sits on the PlayerController, not on the widget - and even less
		// in the GameState, which only keeps the losses per team.
		int32 Kills = 0;
		if (const AResourceGameState* GS = Cast<AResourceGameState>(GetWorld() ? GetWorld()->GetGameState() : nullptr))
		{
			int32 OwnTeamIndex = 0;
			if (const ACameraControllerBase* PC = Cast<ACameraControllerBase>(GetOwningPlayer()))
			{
				OwnTeamIndex = PC->SelectableTeamId;
			}
			Kills = GS->GetKillsForTeam(OwnTeamIndex);
		}
		if (bMatchEnded && OwnerPC->MatchEndKills >= 0)
		{
			Kills = OwnerPC->MatchEndKills;
		}

		if (Kills != LastShown)
		{
			LastShown = Kills;
			KillCount->SetText(FText::FromString(
				KillCountPrefix.ToString() + FString::FromInt(Kills)));
		}
	}

	if (GameTime)
	{
		float StartTime = 0.f;
		float TotalGameTime = 0.f;

		if (GetWorld() && GetWorld()->GetGameState())
		{
			TotalGameTime = bMatchEnded ? OwnerPC->MatchEndServerTime
				: GetWorld()->GetGameState()->GetServerWorldTimeSeconds();
			if (AResourceGameState* GS = Cast<AResourceGameState>(GetWorld()->GetGameState()))
			{
				StartTime = GS->MatchStartTime;
			}
		}

		if (StartTime < 0.f)
		{
			GameTime->SetText(FText::FromString(TEXT("00:00")));
			return;
		}

		float DisplayTime = FMath::Max(0.f, TotalGameTime - StartTime);

		int32 Minutes = FMath::FloorToInt(DisplayTime / 60.f);
		int32 Seconds = FMath::FloorToInt(FMath::Fmod(DisplayTime, 60.f));

		FString FormattedTime = FString::Printf(TEXT("%02d:%02d"), Minutes, Seconds);
		GameTime->SetText(FText::FromString(FormattedTime));
	}
}
