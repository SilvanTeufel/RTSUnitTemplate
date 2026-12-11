// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#include "Mass/MassUnitHoverProcessor.h"
#include "Controller/PlayerController/CustomControllerBase.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Characters/Unit/UnitBase.h"
#include "MassEntityManager.h"
#include "MassExecutionContext.h"
#include "MassCommonFragments.h"
#include "MassActorSubsystem.h"
#include "MassSignalSubsystem.h"
#include "Mass/MassUnitVisualFragments.h"
#include "Mass/UnitMassTag.h"
#include "Mass/Signals/MySignals.h"
#include "Engine/World.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/SkeletalMesh.h"
#include "GameFramework/Character.h"
#include "Async/Async.h"
#include "MassEntitySubsystem.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "HAL/IConsoleManager.h"
#include "DrawDebugHelpers.h"
#include "Camera/PlayerCameraManager.h"
#include "Core/RTSUnitGeometry.h"
#include "PhysicsEngine/BodySetup.h"
#include "Chaos/TriangleMeshImplicitObject.h"

static TAutoConsoleVariable<float> CVarHoverInterval(
	TEXT("rts.hover.interval"),
	-1.f,
	TEXT("Abstand zwischen zwei Hover-Pruefungen in Sekunden. -1 = Wert aus dem Prozessor ")
	TEXT("(HoverUpdateInterval, Vorgabe 0,02). Kleiner = schneller, aber teurer."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarHoverDiag(
	TEXT("rts.hover.diag"),
	0,
	TEXT("1 = meldet alle 5 s, wie weit die Hover-Trefferkapsel vom gemerkten Bodenwert abweicht."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarHoverDebugDraw(
	TEXT("rts.hover.debugdraw"),
	0,
	TEXT("1 = zeichnet fuer die ueberfahrene Einheit die drei Hover-Formen: Kapsel gruen, ")
	TEXT("BoxCollision-Box blau, Mesh-Box gelb; die getroffene Form dick. 2 = zusaetzlich den ")
	TEXT("Vorfilter-Zylinder (grau) jedes Kandidaten. Praeziser Hover (bPreciseHover): magenta Punkt = ")
	TEXT("Dreieck getroffen, roter Punkt = Form getroffen, aber leere Ecke (verworfen)."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarHoverScreenTolerance(
	TEXT("rts.hover.screentolerance"),
	10.f,
	TEXT("Pixels a mouse may miss a unit's hover shape and still hover it (same on screen at every zoom). 0 = exact shapes only. ")
	TEXT("Buildings with bPreciseHover keep their exact outline."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarHoverSelfTest(
	TEXT("rts.hover.selftest"),
	0,
	TEXT("1 = once: aims at the drawn mesh of every unit on screen and logs [HoverTest] hit rates (with and without screen tolerance)."),
	ECVF_Default);

// DIE DREI HOVER-FORMEN (01.10.2026).
//
// Nutzervorgabe: Hover = Strahl trifft die echte Kapsel ODER die echte BoxCollision-Box ODER die
// Mesh-Box - jede nur aus ihren EIGENEN Massen, der vorderste Treffer gewinnt.
//
// Die Geometrie selbst steht seit 01.10.2026 (zweiter Durchgang) in RTSUnitGeometry: derselbe Satz
// Formen dient auch dem Einrasten und der Pfadpruefung der EnergyWall. Gebaeude sind dort an
// LastGroundLocation verankert statt am FTransformFragment - dessen Z lag bei einem Teil der
// Gebaeude eine Kapselhalbhoehe zu tief, und genau so tief lag der Hover am WallTower.
namespace HoverShapes = RTSUnitGeometry;

// PRECISE HOVER (bPreciseHover, buildings): the hover shapes are boxes and capsules - for an L-shaped or round building
// their empty corners caught the mouse. Units with bPreciseHover additionally need the ray to hit a real triangle.
//
// Not LineTraceComponent: on an ISM that needs physics bodies per instance, and the pooled visual ISMs have no
// collision. Instead the ray goes straight into the mesh's Chaos triangle mesh (its complex collision data, also
// present in cooked builds), in the local space of each drawn instance. Only runs for shape hits under the cursor.
namespace PreciseHover
{
	enum class EResult : uint8 { Hit, Miss, NoData };

	const TArray<Chaos::FTriangleMeshImplicitObjectPtr>* GetTriMeshes(UStaticMesh* Mesh)
	{
		UBodySetup* BodySetup = Mesh ? Mesh->GetBodySetup() : nullptr;
		if (!BodySetup)
		{
			return nullptr;
		}
		if (BodySetup->TriMeshGeometries.Num() == 0)
		{
			// Physics meshes are only built when something creates a body; a mesh that is only drawn by a pooled ISM
			// never did. Build them once per body setup (cooked data is just loaded).
			static TSet<TWeakObjectPtr<UBodySetup>> Tried;
			if (!Tried.Contains(BodySetup))
			{
				Tried.Add(BodySetup);
				BodySetup->CreatePhysicsMeshes();
			}
		}
		return BodySetup->TriMeshGeometries.Num() > 0 ? &BodySetup->TriMeshGeometries : nullptr;
	}

	EResult TestInstance(UInstancedStaticMeshComponent* ISM, int32 InstanceIndex, const FVector& RayOrigin, const FVector& RayDirection,
		double RayLength, double& InOutBestDistance, bool& bOutHadData)
	{
		if (!ISM || InstanceIndex == INDEX_NONE)
		{
			return EResult::NoData;
		}
		const TArray<Chaos::FTriangleMeshImplicitObjectPtr>* TriMeshes = GetTriMeshes(ISM->GetStaticMesh());
		FTransform InstanceTM;
		if (!TriMeshes || !ISM->GetInstanceTransform(InstanceIndex, InstanceTM, /*bWorldSpace*/ true) || InstanceTM.GetScale3D().IsNearlyZero())
		{
			return EResult::NoData;
		}
		bOutHadData = true;

		// Ray into mesh space (handles non-uniform scale: transform both ends, not the direction).
		const FVector LocalStart = InstanceTM.InverseTransformPosition(RayOrigin);
		const FVector LocalEnd = InstanceTM.InverseTransformPosition(RayOrigin + RayDirection * RayLength);
		FVector LocalDir = LocalEnd - LocalStart;
		const double LocalLength = LocalDir.Size();
		if (LocalLength <= UE_KINDA_SMALL_NUMBER)
		{
			return EResult::Miss;
		}
		LocalDir /= LocalLength;

		bool bHit = false;
		for (const Chaos::FTriangleMeshImplicitObjectPtr& TriMesh : *TriMeshes)
		{
			if (!TriMesh)
			{
				continue;
			}
			Chaos::FReal Time = 0.0;
			Chaos::FVec3 Position, Normal;
			int32 FaceIndex = INDEX_NONE;
			if (TriMesh->Raycast(LocalStart, LocalDir, LocalLength, 0.0, Time, Position, Normal, FaceIndex))
			{
				const double Distance = FVector::Dist(RayOrigin, InstanceTM.TransformPosition(FVector(Position)));
				InOutBestDistance = FMath::Min(InOutBestDistance, Distance);
				bHit = true;
			}
		}
		return bHit ? EResult::Hit : EResult::Miss;
	}

	/** Tests every drawn instance of the unit (main + additional ISMs). Hit: OutDistance = nearest triangle along the ray. */
	EResult Test(const FMassUnitVisualFragment& Visual, const AActor* Actor, const FVector& RayOrigin, const FVector& RayDirection,
		double RayLength, double& OutDistance)
	{
		OutDistance = TNumericLimits<double>::Max();
		bool bHadData = false;
		bool bHit = false;
		for (const FMassUnitVisualInstance& Instance : Visual.VisualInstances)
		{
			bHit |= TestInstance(Instance.TargetISM.Get(), Instance.InstanceIndex, RayOrigin, RayDirection, RayLength, OutDistance, bHadData) == EResult::Hit;
		}
		if (Visual.VisualInstances.Num() == 0)
		{
			if (const AMassUnitBase* Unit = Cast<AMassUnitBase>(Actor))
			{
				bHit |= TestInstance(Unit->ISMComponent, Unit->InstanceIndex, RayOrigin, RayDirection, RayLength, OutDistance, bHadData) == EResult::Hit;
			}
		}
		return bHit ? EResult::Hit : (bHadData ? EResult::Miss : EResult::NoData);
	}
}

// Writes the hover value into custom data slot 0 of everything that draws the unit: every pooled ISM
// instance of the entity (body, weapons, extra parts), else the hovered instance, and the custom primitive
// data of its non-instanced meshes (skeletal units). Materials read it through MF_HoverOutline.
static void WriteHoverCustomData(FMassEntityManager& EntityManager, const FMassEntityHandle Entity, AMassUnitBase* Unit, const FMassHoverFragment& HoverFrag, const bool bHovered)
{
	const AUnitBase* UnitBase = Cast<AUnitBase>(Unit);
	const float Value = bHovered ? (UnitBase ? UnitBase->HoverCustomDataValue : 1.f) : 0.f;

	bool bWritten = false;
	if (const FMassUnitVisualFragment* Visual = EntityManager.GetFragmentDataPtr<FMassUnitVisualFragment>(Entity))
	{
		for (const FMassUnitVisualInstance& Instance : Visual->VisualInstances)
		{
			UInstancedStaticMeshComponent* ISM = Instance.TargetISM.Get();
			if (ISM && Instance.InstanceIndex != INDEX_NONE && ISM->NumCustomDataFloats > 0 && ISM->IsValidInstance(Instance.InstanceIndex))
			{
				ISM->SetCustomDataValue(Instance.InstanceIndex, 0, Value, true);
				bWritten = true;
			}
		}
	}
	if (!bWritten && HoverFrag.HoveredInstanceIndex != INDEX_NONE)
	{
		if (UInstancedStaticMeshComponent* TargetISM = HoverFrag.HoveredISM.Get())
		{
			TargetISM->SetCustomDataValue(HoverFrag.HoveredInstanceIndex, 0, Value, true);
		}
		else if (Unit->ISMComponent)
		{
			Unit->ISMComponent->SetCustomDataValue(HoverFrag.HoveredInstanceIndex, 0, Value, true);
		}
	}

	// Primitive custom data would light up every instance of a shared ISM, so only plain meshes get it.
	TInlineComponentArray<UMeshComponent*> Meshes(Unit);
	for (UMeshComponent* Mesh : Meshes)
	{
		if (Mesh && !Mesh->IsA<UInstancedStaticMeshComponent>())
		{
			Mesh->SetCustomPrimitiveDataFloat(0, Value);
		}
	}
}

UMassUnitHoverProcessor::UMassUnitHoverProcessor()
{
	bAutoRegisterWithProcessingPhases = true;
	ProcessingPhase = EMassProcessingPhase::PostPhysics;
	bRequiresGameThreadExecution = true; // Still required to access PlayerController and potentially Actor mesh bounds
	ExecutionFlags = (int32)EProcessorExecutionFlags::All;
}

void UMassUnitHoverProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.Initialize(EntityManager);
	EntityQuery.AddRequirement<FMassActorFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FMassUnitVisualFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FMassAgentCharacteristicsFragment>(EMassFragmentAccess::ReadOnly);
	EntityQuery.AddRequirement<FMassHoverFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddTagRequirement<FUnitMassTag>(EMassFragmentPresence::All); // All units and buildings

	// TOTE Entitaeten fallen raus.
	//
	// Bis zum 21.09.2026 lief der Hover ueber ALLE Einheiten, auch die gefallenen. Das kostete
	// nicht nur Rechenzeit in genau den Momenten, in denen am meisten los ist - eine Leiche
	// wurde dabei auch zum gueltigen Klickziel und konnte eine lebende Einheit verdecken.
	EntityQuery.AddTagRequirement<FMassStateDeadTag>(EMassFragmentPresence::None);
	EntityQuery.RegisterWithProcessor(*this);
}

void UMassUnitHoverProcessor::InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager)
{
	Super::InitializeInternal(Owner, EntityManager);
	
	if (UWorld* World = Owner.GetWorld())
	{
		SignalSubsystem = World->GetSubsystem<UMassSignalSubsystem>();
	}

	if (SignalSubsystem)
	{
		CustomOverlapStartDelegateHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::CustomOverlapStart)
				.AddUFunction(this, GET_FUNCTION_NAME_CHECKED(UMassUnitHoverProcessor, HandleCustomOverlapStart));

		CustomOverlapEndDelegateHandle = SignalSubsystem->GetSignalDelegateByName(UnitSignals::CustomOverlapEnd)
				.AddUFunction(this, GET_FUNCTION_NAME_CHECKED(UMassUnitHoverProcessor, HandleCustomOverlapEnd));
	}
}

void UMassUnitHoverProcessor::BeginDestroy()
{
	if (SignalSubsystem)
	{
		if (CustomOverlapStartDelegateHandle.IsValid())
		{
			auto& Delegate = SignalSubsystem->GetSignalDelegateByName(UnitSignals::CustomOverlapStart);
			Delegate.Remove(CustomOverlapStartDelegateHandle);
			CustomOverlapStartDelegateHandle.Reset();
		}

		if (CustomOverlapEndDelegateHandle.IsValid())
		{
			auto& Delegate = SignalSubsystem->GetSignalDelegateByName(UnitSignals::CustomOverlapEnd);
			Delegate.Remove(CustomOverlapEndDelegateHandle);
			CustomOverlapEndDelegateHandle.Reset();
		}
	}

	Super::BeginDestroy();
}

void UMassUnitHoverProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context)
{

	// Siehe mass_scopes: macht diesen Prozessor als Spalte Exclusive/UMassUnitHoverProcessor im CSV sichtbar.
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(UMassUnitHoverProcessor);

	UWorld* World = EntityManager.GetWorld();
	if (!World || !SignalSubsystem) return;

	// Siehe HoverUpdateInterval. Negativ in der Konsolenvariable heisst: Wert aus dem Prozessor.
	const float IntervalOverride = CVarHoverInterval.GetValueOnGameThread();
	const float UpdateInterval = IntervalOverride >= 0.f ? IntervalOverride : HoverUpdateInterval;

	AccumulatedTime += Context.GetDeltaTimeSeconds();
	if (AccumulatedTime < UpdateInterval)
	{
		return;
	}
	AccumulatedTime = 0.f;

	// DIAGNOSE (bleibt stehen bis abbestellt), schaltbar ueber rts.hover.diag 1.
	//
	// Misst, wie weit der gemerkte Bodenwert von der tatsaechlichen Pose abweicht. Genau diese
	// Abweichung verschob frueher die Trefferkapsel gegen das Bild - unsichtbar bei steiler
	// Kamera, spuerbar bei flacher. Laeuft VOR der Maus-Abfrage, damit sie auch kopflos misst.
	if (CVarHoverDiag.GetValueOnGameThread() != 0)
	{
		HoverDiagTime += 0.1f;
		if (HoverDiagTime >= 5.f)
		{
			HoverDiagTime = 0.f;

			int32 Gesamt = 0;
			int32 Abweichend = 0;
			float MaxAbweichung = 0.f;

			EntityQuery.ForEachEntityChunk(Context, ([&](FMassExecutionContext& ChunkContext)
			{
				const auto DiagTransforms = ChunkContext.GetFragmentView<FTransformFragment>();
				const auto DiagCharFrags = ChunkContext.GetFragmentView<FMassAgentCharacteristicsFragment>();

				for (int32 i = 0; i < ChunkContext.GetNumEntities(); ++i)
				{
					const FMassAgentCharacteristicsFragment& C = DiagCharFrags[i];
					const float PoseBasis = DiagTransforms[i].GetTransform().GetLocation().Z
						- (C.bIsFlying ? (C.bUseBoxComponent ? C.BoxExtent.Z : C.CapsuleHeight) : C.CapsuleHeight);
					const float AlteBasis = C.bIsFlying
						? C.LastGroundLocation + C.FlyHeight - (C.bUseBoxComponent ? C.BoxExtent.Z : C.CapsuleHeight)
						: C.LastGroundLocation;

					const float Delta = FMath::Abs(PoseBasis - AlteBasis);
					++Gesamt;
					if (Delta > 50.f) ++Abweichend;
					MaxAbweichung = FMath::Max(MaxAbweichung, Delta);
				}
			}));

			UE_LOG(LogTemp, Warning,
				TEXT("[Hover-Diag] %d von %d Einheiten mit Kapselversatz > 50 uu, groesster Versatz %.0f uu | Takt %.3f s | letzte Pruefung %d Entitaeten in %.3f ms"),
				Abweichend, Gesamt, MaxAbweichung, UpdateInterval, LastCheckedEntities, LastCheckMilliseconds);
		}
	}

	ACustomControllerBase* LocalPC = Cast<ACustomControllerBase>(World->GetFirstPlayerController());
	if (!LocalPC || !LocalPC->IsLocalController()) return;

	FVector RayOrigin, RayDirection;
	// No mouse (minimized window, gamepad): no hover - but the self test below still runs.
	const bool bHaveMouseRay = LocalPC->DeprojectMousePositionToWorld(RayOrigin, RayDirection);

	// Messung der eigentlichen Pruefung - ohne sie ist "zu rechenintensiv?" nicht zu beantworten.
	const double CheckStartSeconds = FPlatformTime::Seconds();
	int32 CheckedEntities = 0;

	const double RayLength = 100000.0;
	const int32 DebugDrawMode = CVarHoverDebugDraw.GetValueOnGameThread();
	const float DebugDrawLifeTime = UpdateInterval + 0.02f;

	// SCREEN TOLERANCE (29.11.2026). Infantry is a thin capsule: zoomed out it is a few pixels wide and the mouse
	// slipped past it (user: "Vector/Parallax hard to select, depends on zoom/camera"). A miss within
	// rts.hover.screentolerance PIXELS still counts - the same on screen at every zoom and camera angle, because
	// the world size of one pixel grows with the distance to the camera. Exact hits always come first; a near miss
	// only counts when the ray hits nothing exactly.
	float WorldPerPixelPerDistance = 0.f;
	{
		int32 ViewX = 0, ViewY = 0;
		LocalPC->GetViewportSize(ViewX, ViewY);
		const float Fov = LocalPC->PlayerCameraManager ? LocalPC->PlayerCameraManager->GetFOVAngle() : 90.f;
		if (ViewX > 0)
		{
			WorldPerPixelPerDistance = 2.f * FMath::Tan(FMath::DegreesToRadians(FMath::Clamp(Fov, 5.f, 170.f) * 0.5f)) / (float)ViewX;
		}
	}

	struct FPickResult
	{
		FMassEntityHandle Entity;
		double Distance = TNumericLimits<double>::Max();
		HoverShapes::FShapeSet Shapes;
		HoverShapes::EHitShape HitShape = HoverShapes::EHitShape::None;
		int32 InstanceIndex = INDEX_NONE;
		TWeakObjectPtr<UInstancedStaticMeshComponent> ISM = nullptr;
		TWeakObjectPtr<USkeletalMeshComponent> Mesh = nullptr;
		TWeakObjectPtr<AUnitBase> Unit = nullptr;
		bool bPrecise = false;
		float PixelGap = 0.f;
	};

	// One pick along a ray. bDraw: debug drawing (off for the self test).
	auto PickRay = [&](const FVector& Origin, const FVector& Direction, const float TolerancePixels, const bool bDraw, FPickResult& OutBest)
	{
		OutBest = FPickResult();
		FPickResult NearBest;
		NearBest.PixelGap = TNumericLimits<float>::Max();
		const FVector RayEnd = Origin + Direction * RayLength;

		EntityQuery.ForEachEntityChunk(Context, ([&](FMassExecutionContext& ChunkContext)
		{
			const auto Transforms = ChunkContext.GetFragmentView<FTransformFragment>();
			const auto VisualFrags = ChunkContext.GetFragmentView<FMassUnitVisualFragment>();
			const auto ActorFrags = ChunkContext.GetFragmentView<FMassActorFragment>();
			const auto CharFrags = ChunkContext.GetFragmentView<FMassAgentCharacteristicsFragment>();

			CheckedEntities += ChunkContext.GetNumEntities();

			for (int32 i = 0; i < ChunkContext.GetNumEntities(); ++i)
			{
				const FMassEntityHandle Entity = ChunkContext.GetEntity(i);
				const FTransform& EntityTransform = Transforms[i].GetTransform();
				const FMassAgentCharacteristicsFragment& CharFrag = CharFrags[i];

				// TREFFERPRUEFUNG (01.10.2026): Vorfilter, dann drei getrennte Formen (siehe HoverShapes).
				HoverShapes::FShapeSet Shapes;
				HoverShapes::Build(CharFrag, EntityTransform, Shapes);
				if (!Shapes.bValid)
				{
					continue;
				}

				FVector OutP1, OutP2;
				FMath::SegmentDistToSegmentSafe(Origin, RayEnd, Shapes.BroadStart, Shapes.BroadEnd, OutP1, OutP2);
				const float AlongRay = (float)FVector::Dist(Origin, OutP1);
				const float WorldTolerance = TolerancePixels * WorldPerPixelPerDistance * AlongRay;
				const float AxisDistance = (float)FVector::Dist(OutP1, OutP2);
				if (AxisDistance > Shapes.BroadRadius + WorldTolerance)
				{
					continue;
				}

				if (bDraw && DebugDrawMode >= 2)
				{
					HoverShapes::DrawBroad(World, Shapes, DebugDrawLifeTime);
				}

				const AUnitBase* Unit = Cast<AUnitBase>(ActorFrags[i].Get());
				const bool bPrecise = Unit && Unit->bPreciseHover;

				HoverShapes::EHitShape HitShape = HoverShapes::EHitShape::None;
				const double EntryDistance = AxisDistance <= Shapes.BroadRadius
					? HoverShapes::RayTrace(Shapes, Origin, Direction, RayLength, HitShape) : -1.0;

				double HitDistance = EntryDistance;
				bool bExact = EntryDistance >= 0.0;

				// Precise hover: only worth testing if this hit could become the best one (the shape entry is never
				// behind the triangle hit, so a shape entry beyond the current best cannot win).
				if (bExact && bPrecise && EntryDistance < OutBest.Distance)
				{
					double TriangleDistance = 0.0;
					const PreciseHover::EResult Precise = PreciseHover::Test(VisualFrags[i], Unit, Origin, Direction, RayLength, TriangleDistance);
					if (Precise == PreciseHover::EResult::Hit)
					{
						HitDistance = TriangleDistance;
						if (bDraw && DebugDrawMode >= 1)
						{
							DrawDebugPoint(World, Origin + Direction * TriangleDistance, 12.f, FColor::Magenta, false, DebugDrawLifeTime);
						}
					}
					else if (Precise == PreciseHover::EResult::Miss)
					{
						// Empty corner of the shapes: not this unit - whatever is behind may take the hover.
						if (bDraw && DebugDrawMode >= 1)
						{
							DrawDebugPoint(World, Origin + Direction * EntryDistance, 12.f, FColor::Red, false, DebugDrawLifeTime);
						}
						continue;
					}
				}

				float PixelGap = 0.f;
				if (!bExact)
				{
					// Near miss: buildings keep their exact outline (that is what bPreciseHover is for).
					if (bPrecise || WorldTolerance <= 0.f)
					{
						continue;
					}
					// Gap between the ray and the unit's body: the capsule if there is one, else the pre-filter cylinder.
					float Gap = AxisDistance - Shapes.BroadRadius;
					if (Shapes.bCapsule)
					{
						const float Half = FMath::Max(0.f, Shapes.CapsuleHalfHeight - Shapes.CapsuleRadius);
						const FVector Up = Shapes.CapsuleRotation.GetUpVector() * Half;
						FVector C1, C2;
						FMath::SegmentDistToSegmentSafe(Origin, RayEnd, Shapes.CapsuleCenter - Up, Shapes.CapsuleCenter + Up, C1, C2);
						Gap = FMath::Min(Gap, (float)FVector::Dist(C1, C2) - Shapes.CapsuleRadius);
					}
					if (Gap > WorldTolerance)
					{
						continue;
					}
					PixelGap = FMath::Max(0.f, Gap) / FMath::Max(KINDA_SMALL_NUMBER, WorldPerPixelPerDistance * AlongRay);
					HitDistance = AlongRay;
				}

				FPickResult Candidate;
				Candidate.Entity = Entity;
				Candidate.Distance = HitDistance;
				Candidate.Shapes = Shapes;
				Candidate.HitShape = HitShape;
				Candidate.bPrecise = bPrecise;
				Candidate.PixelGap = PixelGap;
				const FMassUnitVisualFragment& VisualFrag = VisualFrags[i];
				if (VisualFrag.VisualInstances.Num() > 0)
				{
					Candidate.InstanceIndex = VisualFrag.VisualInstances[0].InstanceIndex;
					Candidate.ISM = VisualFrag.VisualInstances[0].TargetISM.Get();
				}
				if (const AActor* Actor = ActorFrags[i].Get())
				{
					if (Candidate.InstanceIndex == INDEX_NONE)
					{
						if (const AMassUnitBase* MassUnit = Cast<AMassUnitBase>(Actor))
						{
							Candidate.InstanceIndex = MassUnit->InstanceIndex;
							Candidate.ISM = MassUnit->ISMComponent;
						}
					}
					if (const ACharacter* Char = Cast<ACharacter>(Actor))
					{
						Candidate.Mesh = Char->GetMesh();
					}
					Candidate.Unit = const_cast<AUnitBase*>(Cast<AUnitBase>(Actor));
				}

				if (bExact)
				{
					if (HitDistance < OutBest.Distance)
					{
						OutBest = Candidate;
					}
				}
				else if (PixelGap < NearBest.PixelGap - 0.5f
					|| (PixelGap < NearBest.PixelGap + 0.5f && HitDistance < NearBest.Distance))
				{
					NearBest = Candidate;
				}
			}
		}));

		if (NearBest.Entity.IsValid())
		{
			// Only when nothing was hit exactly (measured 29.11.: letting a near miss beat a building in front stole
			// half of the reactor hits from the workers around it).
			if (!OutBest.Entity.IsValid())
			{
				OutBest = NearBest;
			}
		}
	};

	const float TolerancePixels = FMath::Max(0.f, CVarHoverScreenTolerance.GetValueOnGameThread());

	// SELF TEST (rts.hover.selftest 1): for every unit on screen, aim at points of its DRAWN mesh (ISM instance or
	// skeletal mesh bounds) and check whether the hover picks that unit. Logs hit rates per class, once with and
	// once without the screen tolerance. Runs once, then resets the variable.
	if (CVarHoverSelfTest.GetValueOnGameThread() != 0)
	{
		CVarHoverSelfTest->Set(0, ECVF_SetByConsole);

		int32 ViewX = 0, ViewY = 0;
		LocalPC->GetViewportSize(ViewX, ViewY);

		struct FSample { FMassEntityHandle Entity; FVector2D Screen; FString ClassName; };
		TArray<FSample> Samples;
		EntityQuery.ForEachEntityChunk(Context, ([&](FMassExecutionContext& ChunkContext)
		{
			const auto VisualFrags = ChunkContext.GetFragmentView<FMassUnitVisualFragment>();
			const auto ActorFrags = ChunkContext.GetFragmentView<FMassActorFragment>();
			for (int32 i = 0; i < ChunkContext.GetNumEntities(); ++i)
			{
				const AActor* Actor = ActorFrags[i].Get();
				if (!Actor)
				{
					continue;
				}
				TArray<FBox> Boxes;
				for (const auto& Instance : VisualFrags[i].VisualInstances)
				{
					UInstancedStaticMeshComponent* ISM = Instance.TargetISM.Get();
					FTransform InstanceTM;
					if (ISM && ISM->GetStaticMesh() && ISM->GetInstanceTransform(Instance.InstanceIndex, InstanceTM, true)
						&& !InstanceTM.GetScale3D().IsNearlyZero())
					{
						Boxes.Add(ISM->GetStaticMesh()->GetBoundingBox().TransformBy(InstanceTM));
					}
				}
				if (Boxes.Num() == 0)
				{
					if (const ACharacter* Char = Cast<ACharacter>(Actor))
					{
						if (Char->GetMesh() && Char->GetMesh()->IsVisible())
						{
							Boxes.Add(Char->GetMesh()->Bounds.GetBox());
						}
					}
				}
				FString ClassName = Actor->GetClass()->GetName();
				ClassName.RemoveFromEnd(TEXT("_C"));
				for (const FBox& Box : Boxes)
				{
					const FVector C = Box.GetCenter();
					const FVector E = Box.GetExtent() * 0.4f;
					const FVector Points[] = { C, C + FVector(0, 0, E.Z), C - FVector(0, 0, E.Z), C + FVector(E.X, 0, 0), C - FVector(0, E.Y, 0) };
					for (const FVector& P : Points)
					{
						FVector2D Screen;
						if (LocalPC->ProjectWorldLocationToScreen(P, Screen, false)
							&& Screen.X >= 0 && Screen.Y >= 0 && Screen.X < ViewX && Screen.Y < ViewY)
						{
							Samples.Add({ ChunkContext.GetEntity(i), Screen, ClassName });
						}
					}
				}
			}
		}));

		const FRotator CamRot = LocalPC->PlayerCameraManager ? LocalPC->PlayerCameraManager->GetCameraRotation() : FRotator::ZeroRotator;
		const FVector CamLoc = LocalPC->PlayerCameraManager ? LocalPC->PlayerCameraManager->GetCameraLocation() : FVector::ZeroVector;
		for (const float Tol : { TolerancePixels, 0.f })
		{
			struct FTally { int32 N = 0, Self = 0, Other = 0, Miss = 0; };
			TMap<FString, FTally> PerClass;
			FTally Total;
			for (const FSample& S : Samples)
			{
				FVector O, D;
				if (!LocalPC->DeprojectScreenPositionToWorld(S.Screen.X, S.Screen.Y, O, D))
				{
					continue;
				}
				FPickResult R;
				PickRay(O, D, Tol, false, R);
				FTally& T = PerClass.FindOrAdd(S.ClassName);
				const int32 Kind = R.Entity == S.Entity ? 0 : (R.Entity.IsValid() ? 1 : 2);
				for (FTally* X : { &T, &Total })
				{
					++X->N;
					X->Self += Kind == 0;
					X->Other += Kind == 1;
					X->Miss += Kind == 2;
				}
			}
			UE_LOG(LogTemp, Warning, TEXT("[HoverTest] tolerance=%.0fpx camPitch=%.0f camZ=%.0f samples=%d self=%d other=%d miss=%d"),
				Tol, CamRot.Pitch, CamLoc.Z, Total.N, Total.Self, Total.Other, Total.Miss);
			for (const TPair<FString, FTally>& Pair : PerClass)
			{
				UE_LOG(LogTemp, Warning, TEXT("[HoverTest]   %s n=%d self=%d other=%d miss=%d"),
					*Pair.Key, Pair.Value.N, Pair.Value.Self, Pair.Value.Other, Pair.Value.Miss);
			}
		}
	}

	if (!bHaveMouseRay)
	{
		return;
	}

	FPickResult Best;
	PickRay(RayOrigin, RayDirection, TolerancePixels, true, Best);
	const FMassEntityHandle BestEntity = Best.Entity;
	const int32 BestInstanceIndex = Best.InstanceIndex;
	const TWeakObjectPtr<UInstancedStaticMeshComponent> BestISM = Best.ISM;
	const TWeakObjectPtr<USkeletalMeshComponent> BestMesh = Best.Mesh;
	const TWeakObjectPtr<AUnitBase> BestUnit = Best.Unit;
	const HoverShapes::FShapeSet& BestShapes = Best.Shapes;
	const HoverShapes::EHitShape BestHitShape = Best.HitShape;

	LastCheckedEntities = CheckedEntities;
	LastCheckMilliseconds = (float)((FPlatformTime::Seconds() - CheckStartSeconds) * 1000.0);

	// Jeden Durchlauf melden, nicht nur bei Wechsel: faehrt die Maus ins Leere, muss der Eintrag
	// geloescht werden, sonst bliebe die zuletzt ueberfahrene Einheit fuer immer bevorzugtes
	// Klickziel und man koennte nichts anderes mehr anklicken.
	LocalPC->SetHoveredUnit(BestUnit.Get());

	// Pruefzeichnung ueber rts.hover.debugdraw (01.10.2026): die drei Formen der ueberfahrenen
	// Einheit, die getroffene dick. Damit laesst sich im Spiel nachsehen, welche Form greift.
	if (DebugDrawMode >= 1 && BestEntity.IsValid())
	{
		HoverShapes::DrawShapes(World, BestShapes, BestHitShape, DebugDrawLifeTime);
	}

	// Detect if we changed entity OR instance index/mesh for the same entity
	bool bInstanceChanged = false;
	if (BestEntity.IsValid() && BestEntity == LastHoveredEntity)
	{
		if (FMassHoverFragment* HoverFrag = EntityManager.GetFragmentDataPtr<FMassHoverFragment>(BestEntity))
		{
			if (HoverFrag->HoveredInstanceIndex != BestInstanceIndex || HoverFrag->HoveredMesh != BestMesh || HoverFrag->HoveredISM != BestISM)
			{
				bInstanceChanged = true;
			}
		}
	}

	// Update hover states and signal changes
	if (BestEntity != LastHoveredEntity || bInstanceChanged)
	{
		// End hover for old entity (or old instance)
		if (EntityManager.IsEntityValid(LastHoveredEntity))
		{
			FMassHoverFragment* HoverFrag = EntityManager.GetFragmentDataPtr<FMassHoverFragment>(LastHoveredEntity);
			if (HoverFrag && HoverFrag->bIsHovered)
			{
				SignalSubsystem->SignalEntity(UnitSignals::CustomOverlapEnd, LastHoveredEntity);
				HoverFrag->bIsHovered = false;
			}
		}

		// Start hover for new entity
		if (EntityManager.IsEntityValid(BestEntity))
		{
			FMassHoverFragment* HoverFrag = EntityManager.GetFragmentDataPtr<FMassHoverFragment>(BestEntity);
			if (HoverFrag && !HoverFrag->bIsHovered)
			{
				HoverFrag->HoveredInstanceIndex = BestInstanceIndex;
				HoverFrag->HoveredISM = BestISM;
				HoverFrag->HoveredMesh = BestMesh;
				HoverFrag->bIsHovered = true;
				SignalSubsystem->SignalEntity(UnitSignals::CustomOverlapStart, BestEntity);
			}
		}

		LastHoveredEntity = BestEntity;
		
	}
}

void UMassUnitHoverProcessor::HandleCustomOverlapStart(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
	UWorld* World = GetWorld();
	if (!SignalSubsystem || !World) return;

	TArray<FMassEntityHandle> EntitiesCopy = Entities;

	AsyncTask(ENamedThreads::GameThread, [this, World, EntitiesCopy]()
	{
		UMassEntitySubsystem* EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>();
		if (!EntitySubsystem) return;
		FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

		for (FMassEntityHandle Entity : EntitiesCopy)
		{
			if (EntityManager.IsEntityValid(Entity))
			{
				FMassActorFragment* ActorFrag = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
				FMassHoverFragment* HoverFrag = EntityManager.GetFragmentDataPtr<FMassHoverFragment>(Entity);
				
				if (ActorFrag && HoverFrag)
				{
					if (HoverFrag->LastStartSignalFrame == GFrameCounter) continue;
					HoverFrag->LastStartSignalFrame = GFrameCounter;

					if (AMassUnitBase* Unit = const_cast<AMassUnitBase*>(Cast<AMassUnitBase>(ActorFrag->Get())))
					{
						Unit->CustomOverlapStart(HoverFrag->HoveredInstanceIndex, HoverFrag->HoveredMesh.Get());

						if (this->bSetCustomDataValue)
						{
							WriteHoverCustomData(EntityManager, Entity, Unit, *HoverFrag, /*bHovered=*/true);
						}
					}
				}
			}
		}
	});
}

void UMassUnitHoverProcessor::HandleCustomOverlapEnd(FName SignalName, TArray<FMassEntityHandle>& Entities)
{
	UWorld* World = GetWorld();
	if (!SignalSubsystem || !World) return;

	TArray<FMassEntityHandle> EntitiesCopy = Entities;

	AsyncTask(ENamedThreads::GameThread, [this, World, EntitiesCopy]()
	{
		UMassEntitySubsystem* EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>();
		if (!EntitySubsystem) return;
		FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

		for (FMassEntityHandle Entity : EntitiesCopy)
		{
			if (EntityManager.IsEntityValid(Entity))
			{
				FMassActorFragment* ActorFrag = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity);
				FMassHoverFragment* HoverFrag = EntityManager.GetFragmentDataPtr<FMassHoverFragment>(Entity);
				
				if (ActorFrag && HoverFrag)
				{
					if (HoverFrag->LastEndSignalFrame == GFrameCounter) continue;
					HoverFrag->LastEndSignalFrame = GFrameCounter;

					if (AMassUnitBase* Unit = const_cast<AMassUnitBase*>(Cast<AMassUnitBase>(ActorFrag->Get())))
					{
						Unit->CustomOverlapEnd(HoverFrag->HoveredInstanceIndex, HoverFrag->HoveredMesh.Get());

						if (this->bSetCustomDataValue)
						{
							WriteHoverCustomData(EntityManager, Entity, Unit, *HoverFrag, /*bHovered=*/false);
						}
					}
				}
			}
		}
	});
}
