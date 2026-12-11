// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.


#include "GameStates/ResourceGameState.h"
#include "Net/UnrealNetwork.h"
#include "Widgets/LoadingWidget.h"
#include "Controller/PlayerController/CameraControllerBase.h"
#include "GameModes/RTSProceduralTerrain.h"
#include "TimerManager.h"
#include "Subsystems/UnitVisualManager.h"

const TArray<FLinearColor>& AResourceGameState::GetPlayerColorPalette()
{
	static const TArray<FLinearColor> Palette = {
		// Muted, military pastels - the material darkens them further (TeamColorBrightness). Alpha = pattern + 1
		// (UUnitVisualManager::TeamColorCustomDataIndex + 3), set when the colour is chosen.
		FLinearColor(0.f, 0.f, 0.f, 0.f),          // none
		FLinearColor(0.3f, 0.47f, 0.78f, 1.f),     // slate blue
		FLinearColor(0.7f, 0.36f, 0.31f, 1.f),     // brick red
		FLinearColor(0.74f, 0.62f, 0.42f, 1.f),    // desert tan
		FLinearColor(0.5f, 0.56f, 0.33f, 1.f),     // olive drab
		FLinearColor(0.42f, 0.58f, 0.47f, 1.f),    // sage green
		FLinearColor(0.35f, 0.58f, 0.6f, 1.f),     // dark teal
		FLinearColor(0.55f, 0.44f, 0.6f, 1.f),     // dusty mauve
		FLinearColor(0.85f, 0.8f, 0.64f, 1.f),     // bone
	};
	return Palette;
}

const TArray<FLinearColor>& AResourceGameState::GetPlayerEmissivePalette()
{
	static const TArray<FLinearColor> Palette = {
		// Hue only - the material keeps the brightness of its own glow (linear, max channel 1).
		FLinearColor(0.f, 0.f, 0.f, 0.f),          // the material's own
		FLinearColor(0.f, 0.35f, 1.f, 1.f),        // cyan blue (the Singularian glow, FactionGlowColor)
		FLinearColor(0.08f, 0.14f, 1.f, 1.f),      // blue
		FLinearColor(0.15f, 1.f, 0.2f, 1.f),       // green
		FLinearColor(1.f, 0.85f, 0.1f, 1.f),       // yellow
		FLinearColor(1.f, 0.4f, 0.04f, 1.f),       // orange
		FLinearColor(1.f, 0.06f, 0.06f, 1.f),      // red
		FLinearColor(1.f, 0.1f, 0.75f, 1.f),       // magenta
		FLinearColor(0.55f, 0.2f, 1.f, 1.f),       // violet
		FLinearColor(1.f, 1.f, 1.f, 1.f),          // white
	};
	return Palette;
}

void AResourceGameState::SetTeamEmissive(int32 TeamId, FLinearColor Color)
{
	if (!HasAuthority() || TeamId < 0 || TeamId > 64)
	{
		return;
	}
	if (TeamEmissiveColors.Num() <= TeamId)
	{
		TeamEmissiveColors.SetNumZeroed(TeamId + 1);
	}
	TeamEmissiveColors[TeamId] = Color;
	ForceNetUpdate();
	OnRep_TeamColors();
}

FLinearColor AResourceGameState::GetTeamEmissive(int32 TeamId) const
{
	return TeamEmissiveColors.IsValidIndex(TeamId) ? TeamEmissiveColors[TeamId] : FLinearColor(0.f, 0.f, 0.f, 0.f);
}

int32 AResourceGameState::GetPlayerEmissiveChoice(int32 TeamId) const
{
	const FLinearColor Colour = GetTeamEmissive(TeamId);
	const TArray<FLinearColor>& Palette = GetPlayerEmissivePalette();
	for (int32 i = 0; i < Palette.Num(); ++i)
	{
		if (FMath::Abs(Palette[i].R - Colour.R) + FMath::Abs(Palette[i].G - Colour.G) + FMath::Abs(Palette[i].B - Colour.B) < 0.01f)
		{
			return i;
		}
	}
	return -1;
}

void AResourceGameState::SetTeamColorVividness(int32 TeamId, float Vividness)
{
	if (!HasAuthority() || TeamId < 0 || TeamId > 64)
	{
		return;
	}
	while (TeamColorVividness.Num() <= TeamId)
	{
		// Teams that never chose one keep the default (not 0 = pastel).
		TeamColorVividness.Add(DefaultColorVividness);
	}
	TeamColorVividness[TeamId] = FMath::Clamp(Vividness, 0.f, 1.f);
	ForceNetUpdate();
	OnRep_TeamColors();
}

float AResourceGameState::GetTeamColorVividness(int32 TeamId) const
{
	return TeamColorVividness.IsValidIndex(TeamId) ? FMath::Clamp(TeamColorVividness[TeamId], 0.f, 1.f) : DefaultColorVividness;
}

FLinearColor AResourceGameState::ApplyColorVividness(const FLinearColor& Colour, float Vividness)
{
	const float V = FMath::Clamp(Vividness, 0.f, 1.f);
	if (V <= 0.f || !FMath::IsFinite(Colour.R) || !FMath::IsFinite(Colour.G) || !FMath::IsFinite(Colour.B))
	{
		return Colour;
	}
	// HSV (x = hue, y = saturation, z = value): saturation towards 1, hue and brightness stay.
	FLinearColor Hsv = FLinearColor(Colour.R, Colour.G, Colour.B, 1.f).LinearRGBToHSV();
	Hsv.G = FMath::Lerp(Hsv.G, 1.f, V);
	FLinearColor Result = Hsv.HSVToLinearRGB();
	Result.A = Colour.A;
	return Result;
}

FLinearColor AResourceGameState::GetTeamColorVivid(int32 TeamId) const
{
	return ApplyColorVividness(GetTeamColor(TeamId), GetTeamColorVividness(TeamId));
}

FString AResourceGameState::GetPlayerColorPatternName(int32 Pattern)
{
	static const TCHAR* Names[NumPlayerColorPatterns] = {
		TEXT("Paint"), TEXT("Camo"), TEXT("Stripes"), TEXT("Digital"), TEXT("Top"), TEXT("Patches"), TEXT("Circuit"), TEXT("None") };
	return Pattern >= 0 && Pattern < NumPlayerColorPatterns ? FString(Names[Pattern]) : FString();
}

void AResourceGameState::ApplyPlayerColorChoice(int32 TeamId, int32 PaletteIndex)
{
	if (!HasAuthority() || TeamId <= 0)
	{
		return;
	}
	if (PaletteIndex >= PlayerColorVividnessBase)
	{
		SetTeamColorVividness(TeamId, float(FMath::Clamp(PaletteIndex - PlayerColorVividnessBase, 0, PlayerColorVividnessSteps)) / PlayerColorVividnessSteps);
		return;
	}
	if (PaletteIndex >= PlayerEmissiveBase)
	{
		const TArray<FLinearColor>& Glow = GetPlayerEmissivePalette();
		SetTeamEmissive(TeamId, Glow[FMath::Clamp(PaletteIndex - PlayerEmissiveBase, 0, Glow.Num() - 1)]);
		return;
	}
	FLinearColor Colour = GetTeamColor(TeamId);
	int32 Pattern = DefaultPlayerColorPattern;
	int32 Crest = 0;
	if (!DecodeColorStyle(Colour.A, Pattern, Crest))
	{
		Pattern = DefaultPlayerColorPattern;
		Crest = 0;
	}
	if (PaletteIndex >= PlayerCrestBase)
	{
		Crest = FMath::Clamp(PaletteIndex - PlayerCrestBase, 0, NumPlayerCrests);
	}
	else if (PaletteIndex >= PlayerColorPatternBase)
	{
		Pattern = FMath::Clamp(PaletteIndex - PlayerColorPatternBase, 0, NumPlayerColorPatterns - 1);
	}
	else
	{
		const TArray<FLinearColor>& Palette = GetPlayerColorPalette();
		Colour = Palette[FMath::Clamp(PaletteIndex, 0, Palette.Num() - 1)];
	}
	Colour.A = EncodeColorStyle(Pattern, Crest);
	SetTeamColor(TeamId, Colour);
}

void AResourceGameState::GetPlayerColorChoice(int32 TeamId, int32& OutPaletteIndex, int32& OutPattern, int32& OutCrest) const
{
	const FLinearColor Colour = GetTeamColor(TeamId);
	if (!DecodeColorStyle(Colour.A, OutPattern, OutCrest))
	{
		OutPattern = -1;
		OutCrest = 0;
	}
	OutPaletteIndex = -1;
	const TArray<FLinearColor>& Palette = GetPlayerColorPalette();
	for (int32 i = 0; i < Palette.Num(); ++i)
	{
		if (FMath::Abs(Palette[i].R - Colour.R) + FMath::Abs(Palette[i].G - Colour.G) + FMath::Abs(Palette[i].B - Colour.B) < 0.01f)
		{
			OutPaletteIndex = i;
			break;
		}
	}
}

void AResourceGameState::SetTeamColor(int32 TeamId, FLinearColor Color)
{
	if (!HasAuthority() || TeamId < 0 || TeamId > 64)
	{
		return;
	}
	if (TeamColors.Num() <= TeamId)
	{
		// Zeroed: FLinearColor's default constructor leaves the floats uninitialised - the other teams (Xeno) got
		// garbage as their colour and were tinted (05.12.2026).
		TeamColors.SetNumZeroed(TeamId + 1);
	}
	TeamColors[TeamId] = Color;
	ForceNetUpdate();
	OnRep_TeamColors();
}

FLinearColor AResourceGameState::GetTeamColor(int32 TeamId) const
{
	return TeamColors.IsValidIndex(TeamId) ? TeamColors[TeamId] : FLinearColor(0.f, 0.f, 0.f, 0.f);
}

void AResourceGameState::OnRep_TeamColors()
{
	if (UWorld* World = GetWorld())
	{
		if (UUnitVisualManager* Visuals = World->GetSubsystem<UUnitVisualManager>())
		{
			Visuals->RefreshTeamColors();
		}
	}
}

void AResourceGameState::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(AResourceGameState, TeamResources);
	DOREPLIFETIME(AResourceGameState, IsSupplyLike);
	DOREPLIFETIME(AResourceGameState, LoadingWidgetConfig);
	DOREPLIFETIME(AResourceGameState, ProceduralMap);
	DOREPLIFETIME(AResourceGameState, TeamColors);
	DOREPLIFETIME(AResourceGameState, TeamEmissiveColors);
	DOREPLIFETIME(AResourceGameState, TeamColorVividness);
	DOREPLIFETIME(AResourceGameState, MatchStartTime);
	DOREPLIFETIME(AResourceGameState, bStartupFreezeReleased);
	DOREPLIFETIME(AResourceGameState, TeamUnitsLost);
}

void AResourceGameState::AddUnitLoss(int32 TeamId)
{
	if (!HasAuthority() || TeamId < 0)
	{
		return;
	}

	// Der Index IST die TeamId, deshalb bis dorthin auffuellen statt anzuhaengen - sonst
	// zeigt ein spaeter auftretendes Team auf den Zaehler eines anderen.
	if (TeamUnitsLost.Num() <= TeamId)
	{
		TeamUnitsLost.SetNumZeroed(TeamId + 1);
	}
	TeamUnitsLost[TeamId]++;

	// OnRep laeuft nur auf den Clients; auf dem Server (und im Einzelspieler) muss der
	// Aufruf von Hand kommen, sonst sieht der Host seine eigene Zahl nie.
	OnRep_TeamUnitsLost();
}

int32 AResourceGameState::GetKillsForTeam(int32 MyTeamId) const
{
	int32 Summe = 0;
	for (int32 i = 0; i < TeamUnitsLost.Num(); ++i)
	{
		if (i != MyTeamId)
		{
			Summe += TeamUnitsLost[i];
		}
	}
	return Summe;
}

int32 AResourceGameState::GetLossesForTeam(int32 MyTeamId) const
{
	return TeamUnitsLost.IsValidIndex(MyTeamId) ? TeamUnitsLost[MyTeamId] : 0;
}

void AResourceGameState::OnRep_TeamUnitsLost()
{
	// Die Zahl haengt am Team des lokalen Spielers - ohne ihn gibt es nichts zu melden
	// (dedizierter Server).
	UWorld* Welt = GetWorld();
	if (!Welt)
	{
		return;
	}

	for (FConstPlayerControllerIterator It = Welt->GetPlayerControllerIterator(); It; ++It)
	{
		ACameraControllerBase* PC = Cast<ACameraControllerBase>(It->Get());
		if (!PC || !PC->IsLocalPlayerController())
		{
			continue;
		}

		const int32 Jetzt = GetKillsForTeam(PC->SelectableTeamId);
		if (Jetzt != ZuletztGemeldeteAbschuesse)
		{
			ZuletztGemeldeteAbschuesse = Jetzt;
			OnKillCountChanged.Broadcast(Jetzt);
		}
		return;
	}
}

void AResourceGameState::OnRep_ProceduralMap()
{
	if (HasAuthority() || ProceduralMap.Seed == 0)
	{
		return;
	}
	if (!bProceduralTerrainBuilt)
	{
		bProceduralTerrainBuilt = true;
		TArray<AActor*> Providers;
		UFullProceduralMapComponent::FindTerrainProviders(GetWorld(), Providers);
		for (AActor* Provider : Providers)
		{
			IRTSProceduralTerrain::Execute_GenerateProceduralTerrain(Provider, ProceduralMap.Seed, false);
		}
		// The decoration a moment later: by then the server's resources and buildings have come in (PCG keeps clear of them).
		TWeakObjectPtr<AResourceGameState> WeakThis(this);
		GetWorldTimerManager().SetTimer(ProceduralDecorationTimer, FTimerDelegate::CreateLambda([WeakThis]()
		{
			if (!WeakThis.IsValid()) return;
			TArray<AActor*> Ready;
			UFullProceduralMapComponent::FindTerrainProviders(WeakThis->GetWorld(), Ready);
			for (AActor* Provider : Ready)
			{
				IRTSProceduralTerrain::Execute_OnProceduralMapReady(Provider);
			}
		}), FMath::Max(0.01f, ProceduralDecorationDelay), false);
	}
	for (const FRTSProceduralRelocation& Relocation : ProceduralMap.Relocations)
	{
		if (IsValid(Relocation.Actor) && !Relocation.Actor->GetActorLocation().Equals(Relocation.Location, 1.f))
		{
			UFullProceduralMapComponent::MoveActor(Relocation.Actor, Relocation.Location);
		}
	}
}

void AResourceGameState::OnRep_LoadingWidgetConfig()
{
	for (FConstPlayerControllerIterator It = GetWorld()->GetPlayerControllerIterator(); It; ++It)
	{
		if (ACameraControllerBase* CameraPC = Cast<ACameraControllerBase>(It->Get()))
		{
			if (CameraPC->IsLocalPlayerController())
			{
				CameraPC->CheckForLoadingWidget();
			}
		}
	}
}

void AResourceGameState::OnRep_TeamResources()
{
	// Handle any logic needed when TeamResources updates, such as notifying UI elements to refresh.
}

void AResourceGameState::SetTeamResources(TArray<FResourceArray> Resources)
{
	TeamResources = Resources;
}
