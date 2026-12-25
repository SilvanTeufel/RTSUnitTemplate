// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// Unit -> formation slot assignment, moved unchanged out of ACustomControllerBase (22.12.2026).

#include "Core/RTSAssignmentSolver.h"

namespace RTSAssignmentSolver
{
	TArray<int32> SolveHungarian(const TArray<TArray<float>>& Matrix)
	{
	    int n = Matrix.Num();
	    TArray<float> u; u.Init(0.f, n+1);
	    TArray<float> v; v.Init(0.f, n+1);
	    TArray<int32> p; p.Init(0, n+1);
	    TArray<int32> way; way.Init(0, n+1);

	    for (int i = 1; i <= n; ++i)
	    {
	        p[0] = i;
	        int j0 = 0;
	        TArray<float> minv; minv.Init(FLT_MAX, n+1);
	        TArray<bool> used; used.Init(false, n+1);
	        do
	        {
	            used[j0] = true;
	            int i0 = p[j0];
	            float delta = FLT_MAX;
	            int j1 = 0;
	            for (int j = 1; j <= n; ++j)
	            {
	                if (!used[j])
	                {
	                    float cur = Matrix[i0-1][j-1] - u[i0] - v[j];
	                    if (cur < minv[j]) { minv[j] = cur; way[j] = j0; }
	                    if (minv[j] < delta) { delta = minv[j]; j1 = j; }
	                }
	            }
	            for (int j = 0; j <= n; ++j)
	            {
	                if (used[j]) { u[p[j]] += delta; v[j] -= delta; }
	                else { minv[j] -= delta; }
	            }
	            j0 = j1;
	        } while (p[j0] != 0);

	        do
	        {
	            int j1 = way[j0];
	            p[j0] = p[j1];
	            j0 = j1;
	        } while (j0);
	    }

	    TArray<int32> Assignment;
	    Assignment.SetNum(n);
	    for (int j = 1; j <= n; ++j)
	    {
	        if (p[j] > 0) Assignment[p[j] - 1] = j - 1;
	    }
	    return Assignment;
	}

	TArray<int32> SolveGreedy(const TArray<TArray<float>>& Matrix)
	{
	    const int32 n = Matrix.Num();
	    TArray<int32> Assignment;
	    Assignment.Init(0, n);
	    if (n == 0)
	    {
	        return Assignment;
	    }

	    const int32 m = Matrix[0].Num();
	    TArray<bool> SlotTaken;
	    SlotTaken.Init(false, m);

	    for (int32 i = 0; i < n; ++i)
	    {
	        int32 BestSlot = INDEX_NONE;
	        float BestCost = FLT_MAX;
	        for (int32 j = 0; j < m; ++j)
	        {
	            if (!SlotTaken[j] && Matrix[i][j] < BestCost)
	            {
	                BestCost = Matrix[i][j];
	                BestSlot = j;
	            }
	        }

	        // More units than slots: the rest get a valid index round-robin, so the
	        // caller (Offsets[Assign[i]]) does not reach into the void.
	        Assignment[i] = (BestSlot != INDEX_NONE) ? BestSlot : FMath::Min(i, m - 1);
	        if (BestSlot != INDEX_NONE)
	        {
	            SlotTaken[BestSlot] = true;
	        }
	    }

	    return Assignment;
	}
}
