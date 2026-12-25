// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"

// MEASUREMENT THAT SURVIVES IN SHIPPING (24.09.2026).
//
// UE_LOG is compiled out in Shipping - see AstraHelix.Target.cs: bUseLoggingInShipping cannot
// be set with the installed binary engine because it forces a SHARED build environment.
// So nothing can be measured via the log in Shipping.
//
// FFileHelper is not compiled out. This helper appends a line to a file under
// Saved/; this makes causes specific to Shipping provable instead of guessed.
//
// Deliberately unbuffered and without cache: the measured events are rare (once per
// binding, once per construction progress step). Whoever measures something per frame with it slows the game.
namespace RTSFileMeasurement
{
	/**
	 * Switch for ALL CSV measurements. Default: OFF.
	 *
	 * The measurements have served their purpose (supply balance and ability diagnostics are
	 * proven), so the game no longer writes files. The call sites stay
	 * unchanged - they are the actual value, not the files. With
	 * "rts.csv.messung 1" on the console everything is back immediately, without a rebuild.
	 *
	 * DELIBERATELY without a cached pointer: if the variable is only registered after the first call,
	 * a cached null pointer would kill the measurement permanently. The lookup
	 * costs nothing compared to a file access, and the calls are rare.
	 */
	inline bool MeasurementActive()
	{
		const IConsoleVariable* Switch =
			IConsoleManager::Get().FindConsoleVariable(TEXT("rts.csv.messung"));
		return Switch != nullptr && Switch->GetInt() != 0;
	}

	inline void Write(const TCHAR* FileName, const FString& TableRow)
	{
		if (!MeasurementActive())
		{
			return;
		}

		const FString Path = FPaths::ProjectSavedDir() / FileName;
		FFileHelper::SaveStringToFile(
			TableRow + LINE_TERMINATOR,
			*Path,
			FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM,
			&IFileManager::Get(),
			EFileWrite::FILEWRITE_Append);
	}
}
