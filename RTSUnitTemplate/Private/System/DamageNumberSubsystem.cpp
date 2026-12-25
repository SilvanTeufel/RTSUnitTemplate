// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "System/DamageNumberSubsystem.h"
#include "Engine/World.h"

void UDamageNumberSubsystem::AddNumber(const FVector& WorldLocation, float Damage,
                                       FLinearColor HighColor, FLinearColor LowColor, float ColorOffset)
{
	const UWorld* World = GetWorld();
	if (!World || Damage <= 0.f)
	{
		return;
	}

	if (Entries.Num() < Capacity)
	{
		Entries.SetNum(Capacity);
	}

	FDamageNumberEntry& Entry = Entries[NextIndex];
	NextIndex = (NextIndex + 1) % Capacity;

	Entry.StartLocation = WorldLocation + FVector(0.f, 0.f, HeightOffset);
	Entry.Damage = Damage;
	Entry.HighColor = HighColor;
	Entry.LowColor = LowColor;
	Entry.ColorOffset = ColorOffset;
	Entry.SpawnTime = World->GetTimeSeconds();
	Entry.bActive = true;

	// Roll the lateral drift ONCE instead of every frame.
	//
	// The old actor drew a new random value between -10 and +10 every tick - a jitter that
	// got faster with the frame rate and on average led nowhere. A fixed direction per
	// number looks the same on screen but is independent of the frame rate and costs
	// nothing.
	const float Angle = FMath::FRandRange(0.f, 2.f * PI);
	const float Speed = FMath::FRandRange(20.f, 60.f);
	Entry.DriftPerSecond = FVector2D(FMath::Cos(Angle), FMath::Sin(Angle)) * Speed;
}
