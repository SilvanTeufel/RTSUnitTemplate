// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

// File-local helpers and console variables of UActorTransformSyncProcessor, shared by its split .cpp files (22.12.2026, moved unchanged;
// static functions -> inline, shared variables -> one definition in ActorTransformSyncProcessor.cpp + extern here).
// Private header: include it after the headers the including .cpp already pulls in.

extern TAutoConsoleVariable<int32> CVarRTS_SkmDiag;

namespace ActorTransformSyncProcessorDetail {}
using namespace ActorTransformSyncProcessorDetail;


