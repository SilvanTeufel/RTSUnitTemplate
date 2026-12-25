// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// Logic tests (24.12.2026) for pure helpers that had real bugs: player colour encoding (Xeno tinted by uninitialised
// team colours, 05.12.2026) and the logistics dock slots (shuttles jammed on one edge point, 23.12.2026).

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Engine/World.h"
#include "GameStates/ResourceGameState.h"
#include "System/LogisticsSubsystem.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace RTSLogicTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	bool IsUnitColour(const FLinearColor& Colour)
	{
		return FMath::IsFinite(Colour.R) && FMath::IsFinite(Colour.G) && FMath::IsFinite(Colour.B)
			&& Colour.R >= 0.f && Colour.R <= 1.f && Colour.G >= 0.f && Colour.G <= 1.f && Colour.B >= 0.f && Colour.B <= 1.f;
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Colour style code (TeamColors alpha, custom data 47): every pattern/crest pair survives encode -> decode,
// invalid codes are rejected (the material would draw garbage).
// ---------------------------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRTSColorStyleCodeTest, "RTSUnitTemplate.Logic.PlayerColor.StyleCode", RTSLogicTests::TestFlags)

bool FRTSColorStyleCodeTest::RunTest(const FString& Parameters)
{
	for (int32 Pattern = 0; Pattern < AResourceGameState::NumPlayerColorPatterns; ++Pattern)
	{
		for (int32 Crest = 0; Crest <= AResourceGameState::NumPlayerCrests; ++Crest)
		{
			int32 OutPattern = -1;
			int32 OutCrest = -1;
			const float Code = AResourceGameState::EncodeColorStyle(Pattern, Crest);
			const bool bValid = AResourceGameState::DecodeColorStyle(Code, OutPattern, OutCrest);
			TestTrue(FString::Printf(TEXT("pattern %d crest %d decodes"), Pattern, Crest), bValid);
			TestEqual(FString::Printf(TEXT("pattern %d crest %d: pattern"), Pattern, Crest), OutPattern, Pattern);
			TestEqual(FString::Printf(TEXT("pattern %d crest %d: crest"), Pattern, Crest), OutCrest, Crest);
			// Bit 8 (+256 buildings) and bit 9 (+512 crest placement) must stay free.
			TestTrue(FString::Printf(TEXT("pattern %d crest %d: code < 256"), Pattern, Crest), Code >= 1.f && Code < 256.f);
		}
	}
	// Out-of-range input is clamped, never produces an invalid code.
	int32 P = 0;
	int32 C = 0;
	TestTrue(TEXT("clamped pattern/crest decode"), AResourceGameState::DecodeColorStyle(AResourceGameState::EncodeColorStyle(99, 99), P, C));
	TestEqual(TEXT("clamped pattern"), P, AResourceGameState::NumPlayerColorPatterns - 1);
	TestEqual(TEXT("clamped crest"), C, AResourceGameState::NumPlayerCrests);

	// Invalid codes = "no colour".
	TestFalse(TEXT("0 = no colour"), AResourceGameState::DecodeColorStyle(0.f, P, C));
	TestFalse(TEXT("NaN"), AResourceGameState::DecodeColorStyle(std::numeric_limits<float>::quiet_NaN(), P, C));
	TestFalse(TEXT("infinity"), AResourceGameState::DecodeColorStyle(std::numeric_limits<float>::infinity(), P, C));
	TestFalse(TEXT("256 and above"), AResourceGameState::DecodeColorStyle(256.f, P, C));
	TestFalse(TEXT("negative"), AResourceGameState::DecodeColorStyle(-3.f, P, C));
	TestFalse(TEXT("pattern nibble past the last pattern"), AResourceGameState::DecodeColorStyle(float(AResourceGameState::NumPlayerColorPatterns + 1), P, C));
	TestFalse(TEXT("crest past the last crest"), AResourceGameState::DecodeColorStyle(float(1 + 16 * (AResourceGameState::NumPlayerCrests + 1)), P, C));
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Palettes and vividness: every choosable colour is a valid unit colour, vividness keeps alpha and stays in 0..1.
// ---------------------------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRTSColorPaletteTest, "RTSUnitTemplate.Logic.PlayerColor.Palettes", RTSLogicTests::TestFlags)

bool FRTSColorPaletteTest::RunTest(const FString& Parameters)
{
	const TArray<FLinearColor>& Palette = AResourceGameState::GetPlayerColorPalette();
	const TArray<FLinearColor>& Glow = AResourceGameState::GetPlayerEmissivePalette();
	TestTrue(TEXT("colour palette has choices"), Palette.Num() > 1);
	TestTrue(TEXT("glow palette has choices"), Glow.Num() > 1);
	for (int32 i = 0; i < Palette.Num(); ++i)
	{
		TestTrue(FString::Printf(TEXT("colour %d in 0..1"), i), RTSLogicTests::IsUnitColour(Palette[i]));
		for (const float Vividness : { 0.f, 0.5f, 1.f })
		{
			const FLinearColor Input(Palette[i].R, Palette[i].G, Palette[i].B, 18.f);
			const FLinearColor Vivid = AResourceGameState::ApplyColorVividness(Input, Vividness);
			TestTrue(FString::Printf(TEXT("colour %d vividness %.1f in 0..1"), i, Vividness), RTSLogicTests::IsUnitColour(Vivid));
			TestEqual(FString::Printf(TEXT("colour %d vividness %.1f keeps alpha"), i, Vividness), Vivid.A, 18.f);
		}
		TestTrue(FString::Printf(TEXT("colour %d vividness 0 unchanged"), i),
			AResourceGameState::ApplyColorVividness(Palette[i], 0.f).Equals(Palette[i]));
	}
	for (int32 i = 0; i < Glow.Num(); ++i)
	{
		TestTrue(FString::Printf(TEXT("glow %d in 0..1"), i), RTSLogicTests::IsUnitColour(Glow[i]));
	}
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Colour choices on the game state: one team's choice leaves every other team at "no colour" (zeroed, not garbage),
// pattern / crest / colour choices change only their own part.
// ---------------------------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRTSColorChoiceTest, "RTSUnitTemplate.Logic.PlayerColor.Choices", RTSLogicTests::TestFlags)

bool FRTSColorChoiceTest::RunTest(const FString& Parameters)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	if (!TestNotNull(TEXT("World"), World))
	{
		return false;
	}
	AResourceGameState* GameState = World->SpawnActor<AResourceGameState>();
	if (!TestNotNull(TEXT("GameState"), GameState))
	{
		World->DestroyWorld(false);
		return false;
	}

	const TArray<FLinearColor>& Palette = AResourceGameState::GetPlayerColorPalette();
	const int32 Team = 3;
	const int32 ColourIndex = FMath::Min(2, Palette.Num() - 1);
	GameState->ApplyPlayerColorChoice(Team, ColourIndex);

	// Teams below the chosen one were created by the resize: they must be exactly "no colour".
	for (int32 Other = 0; Other < Team; ++Other)
	{
		const FLinearColor Colour = GameState->GetTeamColor(Other);
		TestTrue(FString::Printf(TEXT("team %d stays without colour"), Other), Colour.Equals(FLinearColor(0.f, 0.f, 0.f, 0.f), 1.e-6f));
	}
	TestTrue(TEXT("team without entry has no colour"), GameState->GetTeamColor(Team + 5).Equals(FLinearColor(0.f, 0.f, 0.f, 0.f), 1.e-6f));

	int32 OutIndex = -1;
	int32 OutPattern = -1;
	int32 OutCrest = -1;
	GameState->GetPlayerColorChoice(Team, OutIndex, OutPattern, OutCrest);
	TestEqual(TEXT("colour choice"), OutIndex, ColourIndex);
	TestEqual(TEXT("default pattern"), OutPattern, AResourceGameState::DefaultPlayerColorPattern);
	TestEqual(TEXT("no crest"), OutCrest, 0);

	GameState->ApplyPlayerColorChoice(Team, AResourceGameState::PlayerColorPatternBase + 4);
	GameState->ApplyPlayerColorChoice(Team, AResourceGameState::PlayerCrestBase + 3);
	GameState->GetPlayerColorChoice(Team, OutIndex, OutPattern, OutCrest);
	TestEqual(TEXT("pattern choice keeps colour"), OutIndex, ColourIndex);
	TestEqual(TEXT("pattern choice"), OutPattern, 4);
	TestEqual(TEXT("crest choice"), OutCrest, 3);

	GameState->ApplyPlayerColorChoice(Team, AResourceGameState::PlayerCrestBase);
	GameState->GetPlayerColorChoice(Team, OutIndex, OutPattern, OutCrest);
	TestEqual(TEXT("crest removed"), OutCrest, 0);
	TestEqual(TEXT("crest removal keeps pattern"), OutPattern, 4);

	// Team 0 (neutral) never gets a colour.
	GameState->ApplyPlayerColorChoice(0, ColourIndex);
	TestTrue(TEXT("team 0 stays without colour"), GameState->GetTeamColor(0).Equals(FLinearColor(0.f, 0.f, 0.f, 0.f), 1.e-6f));

	World->DestroyWorld(false);
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Logistics dock slots: free edge point is kept, claimed spots are skipped alternating left/right with at least
// Spacing between shuttles, never further round than 0.6 pi, all taken = queue at the edge point.
// ---------------------------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRTSLogisticsDockSlotTest, "RTSUnitTemplate.Logic.Logistics.DockSlots", RTSLogicTests::TestFlags)

bool FRTSLogisticsDockSlotTest::RunTest(const FString& Parameters)
{
	const FVector Center(1000.f, 2000.f, 50.f);
	const FVector Edge(1500.f, 2000.f, 80.f);	// radius 500 on +X
	const float Spacing = 140.f;

	TestTrue(TEXT("nothing claimed -> edge point"),
		ULogisticsSubsystem::FindFreeRingSlot(Center, Edge, Spacing, {}).Equals(Edge));

	const FVector Far(Center.X - 500.f, Center.Y, Edge.Z);	// opposite side, does not block
	TestTrue(TEXT("claim on the far side -> edge point"),
		ULogisticsSubsystem::FindFreeRingSlot(Center, Edge, Spacing, { Far }).Equals(Edge));

	// Fill the slots one shuttle after another, as the dispatcher does.
	TArray<FVector> Claimed;
	for (int32 Shuttle = 0; Shuttle < 6; ++Shuttle)
	{
		const FVector Slot = ULogisticsSubsystem::FindFreeRingSlot(Center, Edge, Spacing, Claimed);
		TestEqual(FString::Printf(TEXT("shuttle %d keeps edge height"), Shuttle), Slot.Z, Edge.Z);
		TestEqual(FString::Printf(TEXT("shuttle %d on the ring"), Shuttle), FVector::Dist2D(Slot, Center), 500.0, 0.5);
		for (const FVector& Spot : Claimed)
		{
			TestTrue(FString::Printf(TEXT("shuttle %d keeps spacing"), Shuttle), FVector::Dist2D(Spot, Slot) >= Spacing - 0.01);
		}
		const FVector ToSlot = (Slot - Center).GetSafeNormal2D();
		const double Angle = FMath::Acos(FMath::Clamp(FVector::DotProduct(ToSlot, FVector::XAxisVector), -1.0, 1.0));
		TestTrue(FString::Printf(TEXT("shuttle %d stays on the approach side"), Shuttle), Angle <= UE_PI * 0.6 + 0.001);
		if (Shuttle == 1)
		{
			TestTrue(TEXT("second shuttle goes to one side"), FMath::Abs(Slot.Y - Edge.Y) > 1.0);
		}
		if (Shuttle == 2)
		{
			TestTrue(TEXT("third shuttle goes to the other side"), (Slot.Y - Center.Y) * (Claimed[1].Y - Center.Y) < 0.0);
		}
		Claimed.Add(Slot);
	}

	// Ring full on the approach side -> queue at the edge point.
	TArray<FVector> Full;
	for (int32 i = -40; i <= 40; ++i)
	{
		Full.Add(Center + FVector::XAxisVector.RotateAngleAxisRad(i * 0.05f, FVector::UpVector) * 500.f);
	}
	TestTrue(TEXT("all taken -> edge point"), ULogisticsSubsystem::FindFreeRingSlot(Center, Edge, Spacing, Full).Equals(Edge));

	// Edge point on the centre (degenerate base) -> edge point, no NaN.
	TestTrue(TEXT("zero radius -> edge point"), ULogisticsSubsystem::FindFreeRingSlot(Center, Center, Spacing, { Edge }).Equals(Center));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
