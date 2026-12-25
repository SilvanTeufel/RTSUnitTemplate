// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

// Part 10/10 of UnitMassTag.h (split 22.12.2026, content unchanged): push weight helpers.
// Include "Mass/UnitMassTag.h" to get everything; the parts include each other in their original order.

#include "Mass/UnitTagReplication.h"

/**
 * How two units share making way for each other (separation push, attack nudge, avoidance), relative to two equal
 * units (= 1 each, the behaviour before 12.12.2026). Clearly heavier (HeavyRatio times or more): the heavy unit does
 * not move at all and the light one makes way alone (2). In between: by the weight ratio. User decision: a tank
 * pushes soldiers away completely.
 */
namespace RTSPushWeight
{
	constexpr float HeavyRatio = 2.f;

	inline void Shares(const float WeightA, const float WeightB, float& OutShareA, float& OutShareB)
	{
		const float A = FMath::Max(WeightA, KINDA_SMALL_NUMBER);
		const float B = FMath::Max(WeightB, KINDA_SMALL_NUMBER);
		if (A >= B * HeavyRatio)
		{
			OutShareA = 0.f;
			OutShareB = 2.f;
		}
		else if (B >= A * HeavyRatio)
		{
			OutShareA = 2.f;
			OutShareB = 0.f;
		}
		else
		{
			OutShareA = 2.f * B / (A + B);
			OutShareB = 2.f * A / (A + B);
		}
	}
}
