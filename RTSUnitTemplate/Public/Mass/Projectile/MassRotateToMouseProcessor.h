// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once

#include "MassProcessor.h"
#include "MassEntityQuery.h"
#include "MassRotateToMouseProcessor.generated.h"

UCLASS()
class RTSUNITTEMPLATE_API UMassRotateToMouseProcessor : public UMassProcessor
{
	GENERATED_BODY()
public:
	UMassRotateToMouseProcessor();
protected:
	virtual void ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;
	virtual void InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager) override;
private:
	void HandleMouseUpdateSignal(FName SignalName, TConstArrayView<FMassEntityHandle> Entities);
	FMassEntityQuery EntityQuery;

	// ================================================================================================
	// LUX-ANPASSUNG (17.08.2026) - was a "static" in Execute() and therefore the reason why
	// the server sometimes no longer adopted the client rotation at all (the workaround was an
	// editor restart). A static lives as long as the PROCESS, while world time starts at 0 again
	// on every PIE start. After a longer session there was thus a time in the
	// future here, the throttle "CurrentTime - LastServerTickTime > 0.05" never became true again, and
	// because the value is ONLY updated in this branch, it could not recover either.
	// In addition, server and client world shared the same static in PIE.
	// As a member it now belongs to its respective world and restarts with it.
	// ================================================================================================
	float LastServerTickTime = 0.f;

	// DIAGNOSTICS [RotDiag] - throttle, also a member (see above).
	float LastRotDiagTime = 0.f;
};
