// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
//
// DIAGNOSE (10.12.2026, bleibt bis abbestellt): "RTS.Diag.Unit <Namensteil>" schreibt den Mass-Zustand aller
// passenden Einheiten ins Log - Zustands-Tags, SwitchingState, Bewegungsziel, Tempo, Patrouille, Ziel.
// Anlass: der ScytheWarden-Boss stand im Survive in PatrolRandom still, und weder Python noch die
// Aktor-Felder zeigen, was die Mass-Seite gerade glaubt. Liest nur, aendert nichts.

#include "CoreMinimal.h"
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
			UE_LOG(LogTemp, Warning, TEXT("[UnitDiag] Aufruf: RTS.Diag.Unit <Namensteil>"));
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
				UE_LOG(LogTemp, Warning, TEXT("[UnitDiag] %s: keine gueltige Mass-Entity"), *Unit->GetName());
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
			UE_LOG(LogTemp, Warning,
				TEXT("[UnitDiag] %s Tags=%s Pos=(%.0f,%.0f,%.0f) Switching=%d Timer=%.1f Stored=(%.0f,%.0f) Placeholder=%s"),
				*Unit->GetName(), *CollectStateTags(EM, Entity), Pos.X, Pos.Y, Pos.Z,
				State ? (State->SwitchingState ? 1 : 0) : -1, State ? State->StateTimer : -1.f,
				State ? State->StoredLocation.X : 0.f, State ? State->StoredLocation.Y : 0.f,
				State ? *State->PlaceholderSignal.ToString() : TEXT("-"));
			UE_LOG(LogTemp, Warning,
				TEXT("[UnitDiag] %s Move: Ziel=(%.0f,%.0f) Abstand=%.0f Aktion=%d Wunschtempo=%.0f Slack=%.0f Tempo=%.0f | Patrol WP=(%.0f,%.0f) Radius=%.0f | Ziel gueltig=%d"),
				*Unit->GetName(),
				Move ? Move->Center.X : 0.f, Move ? Move->Center.Y : 0.f,
				Move ? FVector::Dist2D(Pos, Move->Center) : -1.f,
				Move ? static_cast<int32>(Move->GetCurrentAction()) : -1,
				Move ? Move->DesiredSpeed.Get() : -1.f, Move ? Move->SlackRadius : -1.f,
				Velocity ? Velocity->Value.Size2D() : -1.f,
				Patrol ? Patrol->TargetWaypointLocation.X : 0.f, Patrol ? Patrol->TargetWaypointLocation.Y : 0.f,
				Patrol ? Patrol->RandomPatrolRadius : -1.f,
				Target ? (Target->bHasValidTarget ? 1 : 0) : -1);
			if (const FUnitAnimationFragment* Anim = EM.GetFragmentDataPtr<FUnitAnimationFragment>(Entity))
			{
				const float Now = Unit->GetWorld() ? Unit->GetWorld()->GetTimeSeconds() : 0.f;
				UE_LOG(LogTemp, Warning,
					TEXT("[UnitDiag] %s Anim: Zustand=%d Clipwert=%.0f Frames %.0f-%.0f Rate=%.3f seit %.2f s | Prev Clipwert=%.0f Frames %.0f-%.0f | Blend=%.2f"),
					*Unit->GetName(), static_cast<int32>(Anim->LastProcessedState), Anim->TargetStateCustomDataValue,
					Anim->CurrentStartFrame, Anim->CurrentEndFrame, Anim->CurrentPlayRate, Now - Anim->CurrentStartTime,
					Anim->PrevTargetStateCustomDataValue, Anim->PrevStartFrame, Anim->PrevEndFrame, Anim->BlendAlpha);
			}
		}
		UE_LOG(LogTemp, Warning, TEXT("[UnitDiag] '%s': %d Einheit(en)"), *Args[0], Found);
	}

	static FAutoConsoleCommandWithWorldAndArgs DiagUnitCommand(
		TEXT("RTS.Diag.Unit"),
		TEXT("Writes the Mass state (tags, SwitchingState, move target, speed, patrol) of every unit whose name contains the argument."),
		FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&Dump));
}
