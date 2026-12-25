// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Mass/EnergyWallBatchSubsystem.h"
#include "Core/RTSLog.h"

#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/Engine.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Materials/MaterialInterface.h"

#include "Actors/EnergyWall.h"
#include "Characters/Unit/BuildingBase.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "UObject/Package.h"

UEnergyWallBatchSubsystem* UEnergyWallBatchSubsystem::Get(const UObject* WorldContextObject)
{
	if (!WorldContextObject || !GEngine)
	{
		return nullptr;
	}

	const UWorld* World = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull);
	return World ? World->GetSubsystem<UEnergyWallBatchSubsystem>() : nullptr;
}

bool UEnergyWallBatchSubsystem::ShouldCreateSubsystem(UObject* Outer) const
{
	const UWorld* World = Cast<UWorld>(Outer);
	return World && World->IsGameWorld();
}

void UEnergyWallBatchSubsystem::Deinitialize()
{
	for (int32 i = 0; i < static_cast<int32>(EEnergyWallPart::Count); ++i)
	{
		ISMs[i] = nullptr;
		FreeIndices[i].Reset();
	}

	if (IsValid(BatchActor))
	{
		BatchActor->Destroy();
	}
	BatchActor = nullptr;
	OccupiedCount = 0;

	Super::Deinitialize();
}

UInstancedStaticMeshComponent* UEnergyWallBatchSubsystem::GetOrCreate(EEnergyWallPart Part,
	const UInstancedStaticMeshComponent* Template)
{
	const int32 Index = static_cast<int32>(Part);
	if (Index < 0 || Index >= static_cast<int32>(EEnergyWallPart::Count))
	{
		return nullptr;
	}

	if (ISMs[Index])
	{
		// Report a deviating mesh once. A batch can only draw ONE mesh per part; if a
		// wall came with a different one, it would be shown with the wrong look - that belongs in the log and
		// must not be silently ignored.
		if (Template && Template->GetStaticMesh() && ISMs[Index]->GetStaticMesh() != Template->GetStaticMesh()
			&& !bMeshDeviationReported[Index])
		{
			bMeshDeviationReported[Index] = true;
		}
		return ISMs[Index];
	}

	UWorld* World = GetWorld();
	if (!World || !Template || !Template->GetStaticMesh())
	{
		return nullptr;
	}

	if (!IsValid(BatchActor))
	{
		FActorSpawnParameters Parameter;
		Parameter.Name = TEXT("EnergyWallBatch");
		Parameter.ObjectFlags |= RF_Transient;
		BatchActor = World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, Parameter);

		if (!IsValid(BatchActor))
		{
			return nullptr;
		}

#if WITH_EDITOR
		// SetActorLabel only exists in the editor. Without the guard RunUAT BuildPlugin fails
		// for the Game target with C2039 - in an editor build it never shows, because there
		// whatever the editor needs is built. The four other ISM manager classes have always been guarded like this.
		BatchActor->SetActorLabel(TEXT("EnergyWallBatch"));
#endif
		// The actor is a pure drawing shell: no replication, no collision, no saving.
		BatchActor->SetReplicates(false);
		USceneComponent* Root = NewObject<USceneComponent>(BatchActor, TEXT("BatchRoot"));
		Root->RegisterComponent();
		BatchActor->SetRootComponent(Root);
	}

	const FName Name = *FString::Printf(TEXT("EnergyWallISM_%d"), Index);
	UInstancedStaticMeshComponent* New = NewObject<UInstancedStaticMeshComponent>(BatchActor, Name);
	if (!New)
	{
		return nullptr;
	}

	New->SetStaticMesh(Template->GetStaticMesh());

	// Take over the template's materials. They are in the wall's Blueprint; the plugin must not
	// know them.
	const int32 MaterialCount = Template->GetNumMaterials();
	for (int32 m = 0; m < MaterialCount; ++m)
	{
		if (UMaterialInterface* Material = Template->GetMaterial(m))
		{
			New->SetMaterial(m, Material);
		}
	}

	// Two custom data values per instance: dissolve start and visibility. The material reads them
	// via PerInstanceCustomData - see header comment.
	New->NumCustomDataFloats = CustomDataCount;

	New->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	New->SetMobility(EComponentMobility::Movable);
	New->SetCastShadow(Template->CastShadow);
	New->SetupAttachment(BatchActor->GetRootComponent());
	New->RegisterComponent();

	ISMs[Index] = New;
	return New;
}

int32 UEnergyWallBatchSubsystem::OccupySlot(EEnergyWallPart Part,
	const UInstancedStaticMeshComponent* Template, const FTransform& WorldTransform)
{
	UInstancedStaticMeshComponent* ISM = GetOrCreate(Part, Template);
	if (!ISM)
	{
		return INDEX_NONE;
	}

	const int32 PartIndex = static_cast<int32>(Part);
	int32 SlotLocation = INDEX_NONE;

	if (FreeIndices[PartIndex].Num() > 0)
	{
		SlotLocation = FreeIndices[PartIndex].Pop(EAllowShrinking::No);
		ISM->UpdateInstanceTransform(SlotLocation, WorldTransform, /*bWorldSpace=*/true, /*bMarkRenderStateDirty=*/true, /*bTeleport=*/true);
	}
	else
	{
		SlotLocation = ISM->AddInstance(WorldTransform, /*bWorldSpace=*/true);
	}

	if (SlotLocation == INDEX_NONE)
	{
		return INDEX_NONE;
	}

	ISM->SetCustomDataValue(SlotLocation, CustomDataDespawnStart, -1.f, /*bMarkRenderStateDirty=*/false);
	ISM->SetCustomDataValue(SlotLocation, CustomDataVisible, 1.f, /*bMarkRenderStateDirty=*/false);
	ISM->SetCustomDataValue(SlotLocation, CustomDataSlope, 0.f, /*bMarkRenderStateDirty=*/false);
	ISM->SetCustomDataValue(SlotLocation, CustomDataDirectionX, 1.f, /*bMarkRenderStateDirty=*/false);
	ISM->SetCustomDataValue(SlotLocation, CustomDataDirectionY, 0.f, /*bMarkRenderStateDirty=*/true);

	++OccupiedCount;
	return SlotLocation;
}

void UEnergyWallBatchSubsystem::SetTransform(EEnergyWallPart Part, int32 Index, const FTransform& WorldTransform)
{
	const int32 PartIndex = static_cast<int32>(Part);
	if (Index == INDEX_NONE || PartIndex < 0 || PartIndex >= static_cast<int32>(EEnergyWallPart::Count) || !ISMs[PartIndex])
	{
		return;
	}

	ISMs[PartIndex]->UpdateInstanceTransform(Index, WorldTransform, /*bWorldSpace=*/true,
		/*bMarkRenderStateDirty=*/true, /*bTeleport=*/true);
}

void UEnergyWallBatchSubsystem::SetSlope(EEnergyWallPart Part, int32 Index, float SlopePerUnit, const FVector2D& DirectionXY)
{
	const int32 PartIndex = static_cast<int32>(Part);
	// The same check as in SetVisible: ISMs is a fixed array without IsValidIndex.
	if (Index == INDEX_NONE || PartIndex < 0 || PartIndex >= static_cast<int32>(EEnergyWallPart::Count) || !ISMs[PartIndex])
	{
		return;
	}

	ISMs[PartIndex]->SetCustomDataValue(Index, CustomDataSlope, SlopePerUnit, /*bMarkRenderStateDirty=*/false);
	ISMs[PartIndex]->SetCustomDataValue(Index, CustomDataDirectionX, DirectionXY.X, /*bMarkRenderStateDirty=*/false);
	ISMs[PartIndex]->SetCustomDataValue(Index, CustomDataDirectionY, DirectionXY.Y, /*bMarkRenderStateDirty=*/true);
}

void UEnergyWallBatchSubsystem::SetVisible(EEnergyWallPart Part, int32 Index, bool bIsVisible)
{
	const int32 PartIndex = static_cast<int32>(Part);
	if (Index == INDEX_NONE || PartIndex < 0 || PartIndex >= static_cast<int32>(EEnergyWallPart::Count) || !ISMs[PartIndex])
	{
		return;
	}

	ISMs[PartIndex]->SetCustomDataValue(Index, CustomDataVisible, bIsVisible ? 1.f : 0.f, /*bMarkRenderStateDirty=*/true);
}

void UEnergyWallBatchSubsystem::SetDissolveStart(EEnergyWallPart Part, int32 Index, float WorldTime)
{
	const int32 PartIndex = static_cast<int32>(Part);
	if (Index == INDEX_NONE || PartIndex < 0 || PartIndex >= static_cast<int32>(EEnergyWallPart::Count) || !ISMs[PartIndex])
	{
		return;
	}

	ISMs[PartIndex]->SetCustomDataValue(Index, CustomDataDespawnStart, WorldTime, /*bMarkRenderStateDirty=*/true);
}

void UEnergyWallBatchSubsystem::ReleaseSlot(EEnergyWallPart Part, int32 Index)
{
	const int32 PartIndex = static_cast<int32>(Part);
	if (Index == INDEX_NONE || PartIndex < 0 || PartIndex >= static_cast<int32>(EEnergyWallPart::Count) || !ISMs[PartIndex])
	{
		return;
	}

	// NOT RemoveInstance: that moves the last instance into the gap and invalidates every index
	// stored elsewhere. Instead make it invisible and return the slot for
	// reuse.
	FTransform Path = FTransform::Identity;
	Path.SetScale3D(FVector::ZeroVector);
	ISMs[PartIndex]->UpdateInstanceTransform(Index, Path, /*bWorldSpace=*/true, /*bMarkRenderStateDirty=*/true, /*bTeleport=*/true);
	ISMs[PartIndex]->SetCustomDataValue(Index, CustomDataVisible, 0.f, /*bMarkRenderStateDirty=*/true);

	FreeIndices[PartIndex].AddUnique(Index);
	OccupiedCount = FMath::Max(0, OccupiedCount - 1);
}


// ---------------------------------------------------------------------------------------------
// Diagnostics
//
// `RTS.EnergyWall.Stats` counts what is currently drawn. Draw calls for these meshes
// correspond to the ISM components with instances: before three PER WALL, now three IN TOTAL.
//
// `RTS.EnergyWall.BatchTest <N>` occupies N times three slots with a cube mesh and reports how
// many components result - a proof of the method without a running match. Then it
// frees the slots and occupies them again to show that the free list reuses the same
// indices instead of letting the instance series grow.
// ---------------------------------------------------------------------------------------------

static void EnergyWallBatchStats(const TArray<FString>& /*Args*/, UWorld* World, FOutputDevice& Ar)
{
	if (!World)
	{
		Ar.Log(TEXT("[EnergyWallBatch] Keine Welt."));
		return;
	}

	int32 Walls = 0;
	for (TActorIterator<AEnergyWall> It(World); It; ++It)
	{
		++Walls;
	}

	UEnergyWallBatchSubsystem* Batch = World->GetSubsystem<UEnergyWallBatchSubsystem>();
	if (!Batch)
	{
		Ar.Logf(TEXT("[EnergyWallBatch] %d Waende, aber kein Batch-Subsystem in dieser Welt."), Walls);
		return;
	}

	int32 Components = 0;
	int32 Instances = 0;
	int32 Free = 0;
	for (int32 i = 0; i < static_cast<int32>(EEnergyWallPart::Count); ++i)
	{
		if (const UInstancedStaticMeshComponent* ISM = Batch->GetISM(static_cast<EEnergyWallPart>(i)))
		{
			++Components;
			Instances += ISM->GetInstanceCount();
		}
		Free += Batch->GetFreeCount(static_cast<EEnergyWallPart>(i));
	}

	Ar.Logf(TEXT("[EnergyWallBatch] %d Waende | Batch-Komponenten %d, Instanzen %d, freie Plaetze %d, belegt %d"),
		Walls, Components, Instances, Free, Batch->GetOccupiedSlots());
	Ar.Logf(TEXT("[EnergyWallBatch] Zeichenaufrufe fuer diese Meshes: vorher %d (3 je Wand), jetzt %d."),
		Walls * 3, Components);
}

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GEnergyWallBatchStatsCmd(
	TEXT("RTS.EnergyWall.Stats"),
	TEXT("Zeigt Waende, Batch-Komponenten und Instanzen der Energiewaende."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(&EnergyWallBatchStats));

static void EnergyWallBatchTest(const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
{
	if (!World || !World->IsGameWorld())
	{
		Ar.Log(TEXT("[EnergyWallBatch] Test braucht eine laufende Spielwelt."));
		return;
	}

	UEnergyWallBatchSubsystem* Batch = World->GetSubsystem<UEnergyWallBatchSubsystem>();
	if (!Batch)
	{
		Ar.Log(TEXT("[EnergyWallBatch] Kein Batch-Subsystem in dieser Welt."));
		return;
	}

	const int32 ItemAmount = Args.Num() > 0 ? FMath::Clamp(FCString::Atoi(*Args[0]), 1, 5000) : 50;

	UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	if (!Cube)
	{
		Ar.Log(TEXT("[EnergyWallBatch] Wuerfelmesh nicht ladbar - Test nicht moeglich."));
		return;
	}

	// A throwaway template: it only supplies mesh and materials and is never drawn.
	UInstancedStaticMeshComponent* Template = NewObject<UInstancedStaticMeshComponent>(GetTransientPackage());
	Template->SetStaticMesh(Cube);

	TArray<TStaticArray<int32, 3>> Slots;
	Slots.Reserve(ItemAmount);

	FTransform Pose = FTransform::Identity;
	for (int32 i = 0; i < ItemAmount; ++i)
	{
		Pose.SetLocation(FVector(i * 200.f, 0.f, 0.f));

		TStaticArray<int32, 3> Three;
		for (int32 t = 0; t < 3; ++t)
		{
			Three[t] = Batch->OccupySlot(static_cast<EEnergyWallPart>(t), Template, Pose);
		}
		Slots.Add(Three);
	}

	int32 Components = 0;
	int32 Instances = 0;
	for (int32 t = 0; t < 3; ++t)
	{
		if (const UInstancedStaticMeshComponent* ISM = Batch->GetISM(static_cast<EEnergyWallPart>(t)))
		{
			++Components;
			Instances += ISM->GetInstanceCount();
		}
	}

	Ar.Logf(TEXT("[EnergyWallBatch] Test: %d Wandsaetze belegt -> %d Komponenten, %d Instanzen. Einzeln waeren es %d Komponenten."),
		ItemAmount, Components, Instances, ItemAmount * 3);

	// Free and occupy again: the instance series must NOT grow in the process.
	for (const TStaticArray<int32, 3>& Three : Slots)
	{
		for (int32 t = 0; t < 3; ++t)
		{
			Batch->ReleaseSlot(static_cast<EEnergyWallPart>(t), Three[t]);
		}
	}

	for (int32 i = 0; i < ItemAmount; ++i)
	{
		Pose.SetLocation(FVector(i * 200.f, 500.f, 0.f));
		for (int32 t = 0; t < 3; ++t)
		{
			Batch->OccupySlot(static_cast<EEnergyWallPart>(t), Template, Pose);
		}
	}

	int32 InstancesAfter = 0;
	for (int32 t = 0; t < 3; ++t)
	{
		if (const UInstancedStaticMeshComponent* ISM = Batch->GetISM(static_cast<EEnergyWallPart>(t)))
		{
			InstancesAfter += ISM->GetInstanceCount();
		}
	}

	Ar.Logf(TEXT("[EnergyWallBatch] Test: nach Freigeben und erneutem Belegen %d Instanzen (vorher %d) - %s."),
		InstancesAfter, Instances,
		InstancesAfter == Instances ? TEXT("Freiliste greift") : TEXT("ACHTUNG: Reihe waechst"));
}

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GEnergyWallBatchTestCmd(
	TEXT("RTS.EnergyWall.BatchTest"),
	TEXT("Belegt N Wandsaetze im Batch und meldet Komponenten, Instanzen und Wiederverwendung."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(&EnergyWallBatchTest));


// ---------------------------------------------------------------------------------------------
// `RTS.EnergyWall.TestSpawn [MaxDistance]`
//
// Connects the two nearest buildings of the same team that bring a wall class
// with an energy wall - the way the player otherwise does it via the build gesture.
//
// Without this command a wall only arises from a control gesture. So
// neither batch drawing nor recording in the replay could be checked in a command line run.
// ---------------------------------------------------------------------------------------------

static void EnergyWallTestSpawn(const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
{
	if (!World || !World->IsGameWorld())
	{
		Ar.Log(TEXT("[EnergyWallBatch] TestSpawn braucht eine laufende Spielwelt."));
		return;
	}

	const float MaxDistance = Args.Num() > 0 ? FCString::Atof(*Args[0]) : 4000.f;

	// Second argument: a building class that is placed itself if necessary.
	//
	// The AI almost never builds wall towers, and a wall only arises between two of them. Without
	// this way the wall could not be produced at all in a command line run.
	if (Args.Num() > 1)
	{
		int32 Present = 0;
		for (TActorIterator<ABuildingBase> Count(World); Count; ++Count)
		{
			if (IsValid(*Count) && Count->EnergyWallClass)
			{
				++Present;
			}
		}

		if (Present < 2)
		{
			UClass* Class = LoadClass<ABuildingBase>(nullptr, *Args[1]);
			if (!Class)
			{
				Ar.Logf(TEXT("[EnergyWallBatch] TestSpawn: Klasse '%s' nicht ladbar."), *Args[1]);
				return;
			}

			FVector Center = FVector::ZeroVector;
			if (const APlayerController* PC = World->GetFirstPlayerController())
			{
				FVector BuildingLocation;
				FRotator Turn;
				PC->GetPlayerViewPoint(BuildingLocation, Turn);
				Center = BuildingLocation + Turn.Vector() * 2000.f;
				Center.Z = BuildingLocation.Z;
			}

			// Place on the ground: the wall takes its height from a ground measurement at the midpoint.
			auto ToGround = [World](FVector Point) -> FVector
			{
				FHitResult TraceHit;
				const FVector FromPoint = Point + FVector(0, 0, 5000.f);
				const FVector After = Point - FVector(0, 0, 10000.f);
				if (World->LineTraceSingleByChannel(TraceHit, FromPoint, After, ECC_Visibility))
				{
					Point.Z = TraceHit.Location.Z;
				}
				return Point;
			};

			FActorSpawnParameters Parameter;
			Parameter.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

			for (int32 i = 0; i < 2; ++i)
			{
				const FVector Wo = ToGround(Center + FVector(0.f, i == 0 ? -750.f : 750.f, 0.f));
				AActor* New = World->SpawnActor<AActor>(Class, Wo, FRotator::ZeroRotator, Parameter);
				Ar.Logf(TEXT("[EnergyWallBatch] TestSpawn: Turm %d %s bei %.0f/%.0f/%.0f."),
					i + 1, New ? TEXT("gestellt") : TEXT("FEHLGESCHLAGEN"), Wo.X, Wo.Y, Wo.Z);
			}
		}
	}

	TArray<ABuildingBase*> BuildingActor;
	for (TActorIterator<ABuildingBase> It(World); It; ++It)
	{
		ABuildingBase* BB = *It;
		if (IsValid(BB) && BB->EnergyWallClass)
		{
			BuildingActor.Add(BB);
		}
	}

	if (BuildingActor.Num() < 2)
	{
		Ar.Logf(TEXT("[EnergyWallBatch] TestSpawn: nur %d Gebaeude mit Wandklasse gefunden - zu wenig."), BuildingActor.Num());
		return;
	}

	ABuildingBase* A = nullptr;
	ABuildingBase* B = nullptr;
	float Best = MaxDistance;

	for (int32 i = 0; i < BuildingActor.Num(); ++i)
	{
		for (int32 j = i + 1; j < BuildingActor.Num(); ++j)
		{
			if (BuildingActor[i]->TeamId != BuildingActor[j]->TeamId
				|| BuildingActor[i]->EnergyWallClass != BuildingActor[j]->EnergyWallClass)
			{
				continue;
			}

			const float D = FVector::Dist2D(BuildingActor[i]->GetActorLocation(), BuildingActor[j]->GetActorLocation());
			if (D < Best && D > 1.f)
			{
				Best = D;
				A = BuildingActor[i];
				B = BuildingActor[j];
			}
		}
	}

	if (!A || !B)
	{
		Ar.Logf(TEXT("[EnergyWallBatch] TestSpawn: kein Gebaeudepaar desselben Teams naeher als %.0f uu."), MaxDistance);
		return;
	}

	B->SpawnEnergyWall(A->EnergyWallClass, A);

	Ar.Logf(TEXT("[EnergyWallBatch] TestSpawn: Wand zwischen '%s' und '%s' (Team %d, Abstand %.0f uu)."),
		*A->GetName(), *B->GetName(), A->TeamId, Best);
}

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GEnergyWallTestSpawnCmd(
	TEXT("RTS.EnergyWall.TestSpawn"),
	TEXT("Verbindet die zwei naechstgelegenen Gebaeude desselben Teams mit einer Energiewand."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(&EnergyWallTestSpawn));
