// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
// SharedMemoryManager.h
#pragma once

#include "CoreMinimal.h"

#if PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
#endif

struct SharedData
{
	bool bNewGameStateAvailable;
	bool bNewActionAvailable;
	TCHAR GameState[1024];  // Use TCHAR instead of char
	TCHAR Action[1024];     // Use TCHAR instead of char
};

class FSharedMemoryManager
{
public:
	FSharedMemoryManager(const FString& SharedMemoryName, size_t MemorySize);
	~FSharedMemoryManager();

	bool WriteGameState(const FString& GameStateJSON);
	FString ReadAction();

private:
#if PLATFORM_WINDOWS
	HANDLE MappingHandle = nullptr;
#else
	void* MappingHandle = nullptr;
#endif
	SharedData* SharedDataPtr;
};

