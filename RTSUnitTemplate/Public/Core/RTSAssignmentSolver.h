// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

/**
 * Assignment of N units to formation slots on an N x M cost matrix (Matrix[unit][slot]), moved unchanged out of
 * ACustomControllerBase on 22.12.2026. Pure functions - no world, no units, easy to test (RTSUnitTemplate.Formation.*).
 */
namespace RTSAssignmentSolver
{
	/** Optimal assignment (Hungarian algorithm, O(n^3)). Result[unit] = slot. Expects a square matrix. */
	RTSUNITTEMPLATE_API TArray<int32> SolveHungarian(const TArray<TArray<float>>& Matrix);

	/**
	 * Greedy assignment, O(n*m): each unit in order takes the cheapest still free slot. More units than slots: the rest
	 * get a valid index (min(i, m-1)) so callers indexing Offsets[Result[i]] stay in range.
	 * Used above ACustomControllerBase::FormationHungarianMaxUnits.
	 */
	RTSUNITTEMPLATE_API TArray<int32> SolveGreedy(const TArray<TArray<float>>& Matrix);
}
