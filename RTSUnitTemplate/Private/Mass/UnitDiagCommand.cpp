// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
//
// DIAGNOSTIC (10.12.2026, stays until cancelled): "RTS.Diag.Unit <name part>" writes the Mass state of all
// matching units to the log - state tags, SwitchingState, movement target, speed, patrol, target.
// Reason: the ScytheWarden boss stood still in PatrolRandom in Survive, and neither Python nor the
// actor fields show what the Mass side currently believes. Read-only, changes nothing.

#include "CoreMinimal.h"
#include "Core/RTSLog.h"
#include "HAL/IConsoleManager.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "MassEntitySubsystem.h"
#include "MassEntityManager.h"
#include "MassCommonFragments.h"
#include "MassMovementFragments.h"
#include "MassNavigationFragments.h"
#include "Mass/UnitMassTag.h"
#include "Mass/MassActorBindingComponent.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Animations/UnitAnimationProcessor.h"

namespace UnitDiag
{
	static FString CollectStateTags(const FMassEntityManager& EM, const FMassEntityHandle Entity)
	{
		struct FTagName { const UScriptStruct* Type; const TCHAR* Name; };
		const FTagName Tags[] = {
			{ FMassStateIdleTag::StaticStruct(), TEXT("Idle") },
			{ FMassStateChaseTag::StaticStruct(), TEXT("Chase") },
			{ FMassStateAttackTag::StaticStruct(), TEXT("Attack") },
			{ FMassStatePauseTag::StaticStruct(), TEXT("Pause") },
			{ FMassStateRunTag::StaticStruct(), TEXT("Run") },
			{ FMassStatePatrolTag::StaticStruct(), TEXT("Patrol") },
			{ FMassStatePatrolRandomTag::StaticStruct(), TEXT("PatrolRandom") },
			{ FMassStatePatrolIdleTag::StaticStruct(), TEXT("PatrolIdle") },
			{ FMassStateCastingTag::StaticStruct(), TEXT("Casting") },
			{ FMassStateIsAttackedTag::StaticStruct(), TEXT("IsAttacked") },
			{ FMassStateStopMovementTag::StaticStruct(), TEXT("StopMovement") },
			{ FMassStateStopXYMovementTag::StaticStruct(), TEXT("StopXY") },
			{ FMassStateNeedsInitialKickTag::StaticStruct(), TEXT("NeedsInitialKick") },
			{ FMassStateFrozenTag::StaticStruct(), TEXT("Frozen") },
			{ FMassStateRootedTag::StaticStruct(), TEXT("Rooted") },
			{ FMassStateDeadTag::StaticStruct(), TEXT("Dead") },
		};
		FString Out;
		for (const FTagName& Tag : Tags)
		{
			if (DoesEntityHaveTag(EM, Entity, Tag.Type))
			{
				Out += Out.IsEmpty() ? Tag.Name : FString(TEXT(",")) + Tag.Name;
			}
		}
		return Out.IsEmpty() ? TEXT("-") : Out;
	}

	static void Dump(const TArray<FString>& Args, UWorld* World)
	{
		if (!World || Args.Num() == 0)
		{
			return;
		}
		UMassEntitySubsystem* MassSubsystem = World->GetSubsystem<UMassEntitySubsystem>();
		if (!MassSubsystem)
		{
			return;
		}
		const FMassEntityManager& EM = MassSubsystem->GetEntityManager();

		int32 Found = 0;
		for (TActorIterator<AMassUnitBase> It(World); It; ++It)
		{
			AMassUnitBase* Unit = *It;
			if (!IsValid(Unit) || !Unit->GetName().Contains(Args[0]) || !Unit->MassActorBindingComponent)
			{
				continue;
			}
			const FMassEntityHandle Entity = Unit->MassActorBindingComponent->GetMassEntityHandle();
			if (!EM.IsEntityValid(Entity))
			{
				continue;
			}
			++Found;

			const FTransformFragment* Transform = EM.GetFragmentDataPtr<FTransformFragment>(Entity);
			const FMassAIStateFragment* State = EM.GetFragmentDataPtr<FMassAIStateFragment>(Entity);
			const FMassMoveTargetFragment* Move = EM.GetFragmentDataPtr<FMassMoveTargetFragment>(Entity);
			const FMassVelocityFragment* Velocity = EM.GetFragmentDataPtr<FMassVelocityFragment>(Entity);
			const FMassPatrolFragment* Patrol = EM.GetFragmentDataPtr<FMassPatrolFragment>(Entity);
			const FMassAITargetFragment* Target = EM.GetFragmentDataPtr<FMassAITargetFragment>(Entity);

			const FVector Pos = Transform ? Transform->GetTransform().GetLocation() : FVector::ZeroVector;
			if (const FUnitAnimationFragment* Anim = EM.GetFragmentDataPtr<FUnitAnimationFragment>(Entity))
			{
				const float Now = Unit->GetWorld() ? Unit->GetWorld()->GetTimeSeconds() : 0.f;
			}
		}
	}

	static FAutoConsoleCommandWithWorldAndArgs DiagUnitCommand(
		TEXT("RTS.Diag.Unit"),
		TEXT("Writes the Mass state (tags, SwitchingState, move target, speed, patrol) of every unit whose name contains the argument."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&Dump));
}
