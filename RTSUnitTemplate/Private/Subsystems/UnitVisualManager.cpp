// Copyright 2025 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#include "Subsystems/UnitVisualManager.h"
#include "MassEntityManager.h"
#include "MassEntitySubsystem.h"
#include "Mass/MassUnitVisualFragments.h"
#include "Engine/World.h"
#include "Engine/StaticMesh.h"
#include "UObject/UObjectIterator.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Characters/Unit/BuildingBase.h"
#include "MassActorSubsystem.h"
#include "Mass/UnitMassTag.h"
#include "TimerManager.h"
#include "GameStates/ResourceGameState.h"
#include "HAL/IConsoleManager.h"

static FAutoConsoleCommandWithWorldAndArgs GRTSTeamColorCmd(
	TEXT("rts.TeamColor"),
	TEXT("rts.TeamColor <TeamId> <R> <G> <B> | rts.TeamColor <TeamId> <PaletteIndex> - player colour of a team (server). 0 0 0 / index 0 = none."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		AResourceGameState* GS = World ? World->GetGameState<AResourceGameState>() : nullptr;
		if (!GS || Args.Num() < 2)
		{
			return;
		}
		const int32 Team = FCString::Atoi(*Args[0]);
		FLinearColor Colour(0.f, 0.f, 0.f, 0.f);
		if (Args.Num() >= 4)
		{
			Colour = FLinearColor(FCString::Atof(*Args[1]), FCString::Atof(*Args[2]), FCString::Atof(*Args[3]), 1.f);
			if (Colour.R + Colour.G + Colour.B <= 0.f) Colour.A = 0.f;
		}
		else
		{
			const TArray<FLinearColor>& Palette = AResourceGameState::GetPlayerColorPalette();
			Colour = Palette[FMath::Clamp(FCString::Atoi(*Args[1]), 0, Palette.Num() - 1)];
		}
		// Keep the team's pattern and crest (alpha = style code).
		const FLinearColor Old = GS->GetTeamColor(Team);
		if (Colour.A > 0.f)
		{
			Colour.A = Old.A > 0.f ? Old.A : AResourceGameState::EncodeColorStyle(AResourceGameState::DefaultPlayerColorPattern, 0);
		}
		GS->SetTeamColor(Team, Colour);
	}));

static FAutoConsoleCommandWithWorldAndArgs GRTSTeamColorPatternCmd(
	TEXT("rts.TeamColorPattern"),
	TEXT("rts.TeamColorPattern <TeamId> <0-7> - pattern of the player colour: 0 paint, 1 camo, 2 stripes, 3 digital, 4 top surfaces, 5 small patches, 6 circuit board, 7 none (crest only)."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		AResourceGameState* GS = World ? World->GetGameState<AResourceGameState>() : nullptr;
		if (GS && Args.Num() >= 2)
		{
			GS->ApplyPlayerColorChoice(FCString::Atoi(*Args[0]), AResourceGameState::PlayerColorPatternBase + FCString::Atoi(*Args[1]));
		}
	}));

static FAutoConsoleCommandWithWorldAndArgs GRTSTeamColorCrestCmd(
	TEXT("rts.TeamColorCrest"),
	TEXT("rts.TeamColorCrest <TeamId> <0-7> - crest of the player colour, 0 = none."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		AResourceGameState* GS = World ? World->GetGameState<AResourceGameState>() : nullptr;
		if (GS && Args.Num() >= 2)
		{
			GS->ApplyPlayerColorChoice(FCString::Atoi(*Args[0]), AResourceGameState::PlayerCrestBase + FCString::Atoi(*Args[1]));
		}
	}));

static FAutoConsoleCommandWithWorldAndArgs GRTSTeamEmissiveCmd(
	TEXT("rts.TeamEmissive"),
	TEXT("rts.TeamEmissive <TeamId> <0-9> - glow colour of a team: 0 the material's own, 1 cyan, 2 blue, 3 green, 4 yellow, 5 orange, 6 red, 7 magenta, 8 violet, 9 white."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		AResourceGameState* GS = World ? World->GetGameState<AResourceGameState>() : nullptr;
		if (GS && Args.Num() >= 2)
		{
			GS->ApplyPlayerColorChoice(FCString::Atoi(*Args[0]), AResourceGameState::PlayerEmissiveBase + FCString::Atoi(*Args[1]));
		}
	}));

static FAutoConsoleCommandWithWorldAndArgs GRTSTeamColorVividnessCmd(
	TEXT("rts.TeamColorVividness"),
	TEXT("rts.TeamColorVividness <TeamId> <0-100> - player colour from muted pastel (0) to fully saturated (100)."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		AResourceGameState* GS = World ? World->GetGameState<AResourceGameState>() : nullptr;
		if (GS && Args.Num() >= 2)
		{
			GS->ApplyPlayerColorChoice(FCString::Atoi(*Args[0]), AResourceGameState::PlayerColorVividnessBase + FCString::Atoi(*Args[1]));
		}
	}));

static constexpr int32 GDissolveCustomDataIndex = 13;

void UUnitVisualManager::Initialize(FSubsystemCollectionBase& Collection) {
	Super::Initialize(Collection);
}

void UUnitVisualManager::OnWorldBeginPlay(UWorld& InWorld) {
	Super::OnWorldBeginPlay(InWorld);
	// Low-frequency safety net: reclaim any pooled instance whose owning actor died without freeing it
	// (any teardown path). Complements the actor-cache release in AMassUnitBase::EndPlay.
	InWorld.GetTimerManager().SetTimer(SweepTimerHandle, this, &UUnitVisualManager::SweepStaleInstances, 7.0f, true);
}

void UUnitVisualManager::AssignUnitVisual(FMassEntityHandle Entity, UInstancedStaticMeshComponent* TemplateISM, AMassUnitBase* Unit) {
	if (!TemplateISM || !TemplateISM->GetStaticMesh()) {
		return;
	}

	UMassEntitySubsystem* EntitySubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>();
	if (!EntitySubsystem) {
		return;
	}

	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
	if (!EntityManager.IsEntityActive(Entity)) return;
	FMassUnitVisualFragment* VisualFrag = EntityManager.GetFragmentDataPtr<FMassUnitVisualFragment>(Entity);

	if (!VisualFrag) {
		return;
	}

	UStaticMesh* Mesh = TemplateISM->GetStaticMesh();
	UMaterialInterface* Material = TemplateISM->GetMaterial(0);
	bool bCastShadow = TemplateISM->CastShadow;
	// Carried over like the shadow flag: a template with "Receives Decals" off (e.g. a gun barrel that the
	// build grid or area decals must not paint) gets its own pool ISM with decals off.
	const bool bReceivesDecals = TemplateISM->bReceivesDecals;

	// Check for reuse and cleanup stale instances
	for (int32 i = VisualFrag->VisualInstances.Num() - 1; i >= 0; --i) {
		FMassUnitVisualInstance& Existing = VisualFrag->VisualInstances[i];
		
		// Reuse if same template pointer OR if stale instance matches the new mesh/material/shadow settings
		bool bIsSameTemplate = (Existing.TemplateISM == TemplateISM);
		bool bIsStaleMatch = (!Existing.TemplateISM.IsValid() && Existing.TargetISM.IsValid() && 
							 Existing.TargetISM->GetStaticMesh() == Mesh && 
							 Existing.TargetISM->GetMaterial(0) == Material &&
							 Existing.TargetISM->CastShadow == bCastShadow &&
							 Existing.TargetISM->bReceivesDecals == bReceivesDecals);

		if (bIsSameTemplate || bIsStaleMatch) {
			Existing.TemplateISM = TemplateISM;
			Existing.BaseOffset = TemplateISM->GetRelativeTransform();
			Existing.CurrentRelativeTransform = Existing.BaseOffset;

			// Suche nach ProjectileSpawn Child unter dem TemplateISM
			const FName ProjectileSpawnTag = TEXT("ProjectileSpawn");
			TArray<USceneComponent*> Children;
			TemplateISM->GetChildrenComponents(true, Children);
			Existing.bHasMuzzle = false;
			for (USceneComponent* Child : Children) {
				if (Child->ComponentHasTag(ProjectileSpawnTag)) {
					Existing.MuzzleOffset = Child->GetRelativeTransform();
					Existing.bHasMuzzle = true;
					break;
				}
			}
			
			// Re-map the unit in the manager
			TArray<TWeakObjectPtr<AMassUnitBase>>& UnitArray = ISMToUnitMap.FindOrAdd(Existing.TargetISM.Get());
			if (UnitArray.IsValidIndex(Existing.InstanceIndex)) {
				UnitArray[Existing.InstanceIndex] = Unit;
			}
			if (Unit) Unit->CachePooledVisual(Existing.TargetISM.Get(), Existing.InstanceIndex);
				return; // Successfully reused/updated
		}
	}

	UInstancedStaticMeshComponent* ISM = GetOrCreateISM(Mesh, Material, bCastShadow, bReceivesDecals);
	if (!ISM) {
		return;
	}

	// Der Pool schluesselt nur ueber Material 0. Bei einem Mesh mit MEHREREN Materialslots behielten
	// alle weiteren Slots bisher das Material des Mesh-Assets - bei Vertex-Animation heisst das: dieser
	// Teil traegt kein World Position Offset und steht bewegungslos, waehrend der Rest sich bewegt.
	// Beim DuneTyrant (zwei Slots) trug ausgerechnet der zweite die Koerpertextur, deshalb sah die
	// ganze Einheit unanimiert aus. Also alle Slots der Vorlage uebernehmen.
	// Ein Konflikt ist ausgeschlossen: der Pool teilt sich nur bei GLEICHEM Mesh, und gleiches Mesh
	// heisst gleicher Einheitentyp und damit dieselbe Materialbelegung.
	{
		const int32 SlotAnzahl = TemplateISM->GetNumMaterials();
		for (int32 Slot = 1; Slot < SlotAnzahl; ++Slot)
		{
			UMaterialInterface* SlotMaterial = TemplateISM->GetMaterial(Slot);
			if (SlotMaterial && ISM->GetMaterial(Slot) != SlotMaterial)
			{
				ISM->SetMaterial(Slot, SlotMaterial);
			}
		}
	}

	FMeshMaterialKey Key;
	Key.Mesh = Mesh;
	Key.Material = Material;
	Key.bCastShadow = bCastShadow;
	Key.bReceivesDecals = bReceivesDecals;

	int32 NewIndex = INDEX_NONE;
	if (FreeIndexPool.Contains(Key) && FreeIndexPool[Key].Num() > 0)
	{
		NewIndex = FreeIndexPool[Key].Pop();
		ISM->UpdateInstanceTransform(NewIndex, FTransform(FRotator::ZeroRotator, FVector::ZeroVector, FVector::ZeroVector), true, true, true);
	}
	else
	{
		// Create a new instance with zero scale to avoid flicker
		NewIndex = ISM->AddInstance(FTransform::Identity);
		ISM->UpdateInstanceTransform(NewIndex, FTransform(FRotator::ZeroRotator, FVector::ZeroVector, FVector::ZeroVector), true, true, true);
	}

	// Aufloesewert der VORIGEN Belegung loeschen.
	//
	// Eine freigegebene Instanz behaelt ihre Custom Data. Seit die Aufloesung nicht mehr ueber
	// einen zweiten Materialpool laeuft, sondern ueber Index 13 DERSELBEN Instanz, erbt die
	// naechste Einheit den Wert 1.0 - und ist damit vollstaendig aufgeloest, also unsichtbar.
	// Im Spiel gemessen: eine laufende Einheit (Clipwert 1, Laufframes) mit Dissolve 1.0.
	// Die Indizes 1..12 schreibt der UnitAnimationProcessor beim ersten Zustand ohnehin neu,
	// nur die 13 hat bisher niemand zurueckgesetzt.
	if (ISM->NumCustomDataFloats > GDissolveCustomDataIndex)
	{
		ISM->SetCustomDataValue(NewIndex, GDissolveCustomDataIndex, 0.0f, true);
	}
	// Same for the cast of the previous owner (18 / 19, AMassUnitBase::bCastProgressToMaterial): a stale one
	// would let the material swell the new unit as if it were about to hatch.
	if (ISM->NumCustomDataFloats > 19)
	{
		ISM->SetCustomDataValue(NewIndex, 18, 0.0f, false);
		ISM->SetCustomDataValue(NewIndex, 19, 0.0f, true);
	}
	// And the last resource arrival (20, ABuildingBase::bPulseOnResourceArrival).
	if (ISM->NumCustomDataFloats > 20)
	{
		ISM->SetCustomDataValue(NewIndex, 20, 0.0f, true);
	}
	// And the death of the previous owner (21, AUnitBase::bDeathTimeToMaterial) - it would swell up at once.
	if (ISM->NumCustomDataFloats > 21)
	{
		ISM->SetCustomDataValue(NewIndex, 21, 0.0f, true);
	}
	// And a spawn materialize the previous owner did not finish (22) - the new unit would start half invisible.
	if (ISM->NumCustomDataFloats > 22)
	{
		ISM->SetCustomDataValue(NewIndex, 22, 0.0f, true);
	}
	// And the turret angle / drive pulse of the previous owner (25 = vertex turret angle, UMassActorBindingComponent::VertexTurret; 26 = drive pulse).
	if (ISM->NumCustomDataFloats > 26)
	{
		ISM->SetCustomDataValue(NewIndex, 25, 0.0f, false);
		ISM->SetCustomDataValue(NewIndex, 26, 0.0f, true);
	}
	// And the hideable part of the previous owner (27, AMassUnitBase::bVertexPartVisible) - hidden until the new owner says otherwise.
	if (ISM->NumCustomDataFloats > 27)
	{
		ISM->SetCustomDataValue(NewIndex, 27, 0.0f, true);
	}
	// And the ball turret angles of the previous owner (28..35, UMassActorBindingComponent::VertexTurrets3D).
	for (int32 TurretData = 28; TurretData < FMath::Min(36, ISM->NumCustomDataFloats); ++TurretData)
	{
		ISM->SetCustomDataValue(NewIndex, TurretData, 0.0f, true);
	}
	// And the arm / weapon pitch of the previous owner (36, UMassActorBindingComponent::VertexAim).
	if (ISM->NumCustomDataFloats > 36)
	{
		ISM->SetCustomDataValue(NewIndex, 36, 0.0f, true);
	}
	// And the part motion of the previous owner (37..39, FCastOscillationSettings::bVertexInMainMesh).
	// 40..42: body sway (FMassBodySwaySettings) of the previous owner.
	// 43: burn end time (UFlamethrowerSubsystem::BurnCustomDataIndex) - the new unit would start out burning.
	for (int32 PartData = 37; PartData < FMath::Min(44, ISM->NumCustomDataFloats); ++PartData)
	{
		ISM->SetCustomDataValue(NewIndex, PartData, 0.0f, true);
	}

	// Copy collision settings from template to the pooled ISM
	// Note: Since ISMs are pooled by mesh/material, the last one assigned will dictate collision for all instances.
	ISM->SetCollisionEnabled(TemplateISM->GetCollisionEnabled());
	ISM->SetCollisionResponseToChannels(TemplateISM->GetCollisionResponseToChannels());
	ISM->SetCollisionObjectType(TemplateISM->GetCollisionObjectType());
	if (ISM->GetCollisionObjectType() == ECC_WorldStatic) { ISM->SetCollisionObjectType(ECC_WorldDynamic); }
	ISM->SetReceivesDecals(TemplateISM->bReceivesDecals);
	ISM->SetGenerateOverlapEvents(TemplateISM->GetGenerateOverlapEvents());
	ISM->SetRenderCustomDepth(TemplateISM->bRenderCustomDepth);
	ISM->SetCustomDepthStencilValue(TemplateISM->CustomDepthStencilValue);
	// Never inherit a too-small value from the editor template. The animation processor needs 13
	// custom-data floats (indices 1..12) and the corpse-dissolve adds index 13, so 14 total; clamp up so
	// a misconfigured template can't undersize the pooled ISM and force a destructive runtime resize later
	// (which would zero all instances).
	// +1: index 14 = emissive blink while working (AMassUnitBase::bBlinkEmissiveWhileWorking).
	// 15..17 = Converter colours, 18 / 19 = cast start / cast time (AMassUnitBase::bCastProgressToMaterial),
	// 20 = last resource arrival (ABuildingBase::bPulseOnResourceArrival),
	// 21 = time of death (AUnitBase::bDeathTimeToMaterial),
	// 22 = spawn materialize, 1 -> 0, 23 / 24 = mesh bottom / height for it (AMassUnitBase::bMaterializeOnSpawn).
	// 25 = vertex turret angle (UMassActorBindingComponent::VertexTurret), 26 = drive pulse.
	// 28..35 = ball turrets (VertexTurrets3D), 36 = arm / weapon pitch (VertexAim) - only if the template has them.
	// 43 = burn end time (flamethrowers, UFlamethrowerSubsystem::BurnCustomDataIndex): every unit can catch fire, so
	// every pooled ISM has it.
	// 44..46 = player colour of the unit's team (TeamColorCustomDataIndex, AResourceGameState::TeamColors),
	// 47 = its style code (pattern + 1, crest, building - see TeamColorCustomDataIndex), 48 = the unit's visual radius
	// in cm (pattern size), 49..68 = crest placement (FRTSCrestPlacement, WriteCrestPlacement), 69..71 = glow colour
	// of the team (AResourceGameState::TeamEmissiveColors, black = the material's own).
	ISM->SetNumCustomDataFloats(FMath::Max(TeamColorCustomDataIndex + TeamColorCustomDataNum, TemplateISM->NumCustomDataFloats));

	// Map ISM instance to MassUnitBase
	TArray<TWeakObjectPtr<AMassUnitBase>>& UnitArray = ISMToUnitMap.FindOrAdd(ISM);
	if (UnitArray.Num() <= NewIndex) {
		UnitArray.SetNum(NewIndex + 1);
	}
	UnitArray[NewIndex] = Unit;

	FMassUnitVisualInstance NewInstance;
	NewInstance.TemplateISM = TemplateISM;
	NewInstance.TargetISM = ISM;
	NewInstance.InstanceIndex = NewIndex;
	NewInstance.BaseOffset = TemplateISM->GetRelativeTransform();
	NewInstance.CurrentRelativeTransform = NewInstance.BaseOffset;
	NewInstance.bWasVisible = false;

	// Suche nach ProjectileSpawn Child unter dem TemplateISM
	const FName ProjectileSpawnTag = TEXT("ProjectileSpawn");
	TArray<USceneComponent*> Children;
	TemplateISM->GetChildrenComponents(true, Children);
	for (USceneComponent* Child : Children) {
		if (Child->ComponentHasTag(ProjectileSpawnTag)) {
			NewInstance.MuzzleOffset = Child->GetRelativeTransform();
			NewInstance.bHasMuzzle = true;
			break;
		}
	}

	VisualFrag->VisualInstances.Add(NewInstance);
	PoolTemplateScale.Add(ISM, TemplateISM->GetComponentScale());
	WriteTeamColor(ISM, NewIndex, Unit);
	// Size of the unit for the colour pattern: the patterns scale with it (small flyers get finer ones).
	if (ISM->NumCustomDataFloats > TeamColorCustomDataIndex + 4)
	{
		const UStaticMesh* SizeMesh = TemplateISM->GetStaticMesh();
		const float Radius = SizeMesh ? SizeMesh->GetBounds().SphereRadius * TemplateISM->GetComponentScale().GetAbsMax() : 0.f;
		ISM->SetCustomDataValue(NewIndex, TeamColorCustomDataIndex + 4, Radius, true);
	}

	// Cache on the actor for entity-independent release in EndPlay.
	if (Unit) Unit->CachePooledVisual(ISM, NewIndex);

	StartMaterialize(ISM, NewIndex, Unit);
}

void UUnitVisualManager::WriteTeamColor(UInstancedStaticMeshComponent* ISM, int32 InstanceIndex, const AMassUnitBase* Unit) const
{
	if (!Unit)
	{
		return;
	}
	WriteTeamColorValues(ISM, InstanceIndex, Unit->TeamId, Unit->IsA<ABuildingBase>());
}

void UUnitVisualManager::WriteTeamColorValues(UInstancedStaticMeshComponent* ISM, int32 InstanceIndex, int32 TeamId, bool bBuilding,
	const FVector* CrestScaleOverride) const
{
	if (!ISM || InstanceIndex == INDEX_NONE || ISM->NumCustomDataFloats < TeamColorCustomDataIndex + 3)
	{
		return;
	}
	FLinearColor Colour(0.f, 0.f, 0.f, 0.f);
	FLinearColor Glow(0.f, 0.f, 0.f, 0.f);
	if (const AResourceGameState* GS = GetWorld() ? GetWorld()->GetGameState<AResourceGameState>() : nullptr)
	{
		Colour = GS->GetTeamColorVivid(TeamId);	// pastel -> strong by the team's vividness slider
		Glow = GS->GetTeamEmissive(TeamId);
	}
	// 69..71 = glow colour (hue for the material's emissive), black = the material's own.
	if (ISM->NumCustomDataFloats >= TeamColorCustomDataIndex + 28)
	{
		const bool bGlow = FMath::IsFinite(Glow.R) && FMath::IsFinite(Glow.G) && FMath::IsFinite(Glow.B);
		ISM->SetCustomDataValue(InstanceIndex, TeamColorCustomDataIndex + 25, bGlow ? FMath::Clamp(Glow.R, 0.f, 1.f) : 0.f, false);
		ISM->SetCustomDataValue(InstanceIndex, TeamColorCustomDataIndex + 26, bGlow ? FMath::Clamp(Glow.G, 0.f, 1.f) : 0.f, false);
		ISM->SetCustomDataValue(InstanceIndex, TeamColorCustomDataIndex + 27, bGlow ? FMath::Clamp(Glow.B, 0.f, 1.f) : 0.f, false);
	}
	// Only a sane colour paints: finite, 0..1, a valid style code (pattern + crest). Anything else = none.
	int32 Pattern = 0;
	int32 Crest = 0;
	const bool bValid = FMath::IsFinite(Colour.R) && FMath::IsFinite(Colour.G) && FMath::IsFinite(Colour.B)
		&& AResourceGameState::DecodeColorStyle(Colour.A, Pattern, Crest);
	const float A = bValid ? 1.f : 0.f;
	Colour.R = FMath::Clamp(Colour.R, 0.f, 1.f);
	Colour.G = FMath::Clamp(Colour.G, 0.f, 1.f);
	Colour.B = FMath::Clamp(Colour.B, 0.f, 1.f);
	// +256 buildings, +512 the crest placement of the mesh is known (custom data 49..68).
	Colour.A = bValid ? AResourceGameState::EncodeColorStyle(Pattern, Crest) + (bBuilding ? 256.f : 0.f)
		+ (FindCrestPlacement(ISM->GetStaticMesh()) ? 512.f : 0.f) : 0.f;
	ISM->SetCustomDataValue(InstanceIndex, TeamColorCustomDataIndex, Colour.R * A, false);
	ISM->SetCustomDataValue(InstanceIndex, TeamColorCustomDataIndex + 1, Colour.G * A, false);
	ISM->SetCustomDataValue(InstanceIndex, TeamColorCustomDataIndex + 2, Colour.B * A, ISM->NumCustomDataFloats < TeamColorCustomDataIndex + 4);
	if (ISM->NumCustomDataFloats >= TeamColorCustomDataIndex + 4)
	{
		ISM->SetCustomDataValue(InstanceIndex, TeamColorCustomDataIndex + 3, Colour.A, true);
	}
	WriteCrestPlacement(ISM, InstanceIndex, CrestScaleOverride);
}

const FRTSCrestPlacement* UUnitVisualManager::FindCrestPlacement(const UStaticMesh* Mesh) const
{
	// Resolved once the game state exists (units placed in the level can come before it).
	if (!bCrestTableResolved)
	{
		if (const AResourceGameState* GS = GetWorld() ? GetWorld()->GetGameState<AResourceGameState>() : nullptr)
		{
			bCrestTableResolved = true;
			CrestPlacementTable = GS->CrestPlacementTable.LoadSynchronous();
		}
	}
	if (!Mesh || !CrestPlacementTable)
	{
		return nullptr;
	}
	return CrestPlacementTable->FindRow<FRTSCrestPlacement>(Mesh->GetFName(), TEXT("CrestPlacement"), false);
}

void UUnitVisualManager::WriteCrestPlacement(UInstancedStaticMeshComponent* ISM, int32 InstanceIndex, const FVector* ScaleOverride) const
{
	if (!ISM || ISM->NumCustomDataFloats < TeamColorCustomDataIndex + TeamColorCustomDataNum)
	{
		return;
	}
	const FRTSCrestPlacement* P = FindCrestPlacement(ISM->GetStaticMesh());
	float V[20] = {};
	if (P)
	{
		// Mesh space -> instance space (cm): the material measures along the mesh axes with the template scale.
		const FVector* Found = ScaleOverride ? ScaleOverride : PoolTemplateScale.Find(ISM);
		const FVector S = Found ? Found->GetAbs() : FVector::OneVector;
		V[0] = P->Top.X * S.X; V[1] = P->Top.Y * S.Y; V[2] = P->Top.Z * S.Z; V[3] = P->Top.W * 0.5f * (S.X + S.Y);
		const FVector4* Walls[4] = { &P->WallPosX, &P->WallPosY, &P->WallNegX, &P->WallNegY };
		for (int32 k = 0; k < 4; ++k)
		{
			const float Along = (k % 2 == 0) ? S.Y : S.X;	// +-X walls run along Y, +-Y walls along X
			const float Depth = (k % 2 == 0) ? S.X : S.Y;
			const FVector4& W = *Walls[k];
			V[4 + 4 * k] = W.X * Along; V[5 + 4 * k] = W.Y * S.Z; V[6 + 4 * k] = W.Z * 0.5f * (Along + S.Z); V[7 + 4 * k] = W.W * Depth;
		}
	}
	for (int32 i = 0; i < 20; ++i)
	{
		ISM->SetCustomDataValue(InstanceIndex, TeamColorCustomDataIndex + 5 + i, V[i], i == 19);
	}
}

void UUnitVisualManager::RefreshTeamColors()
{
	for (TPair<TWeakObjectPtr<UInstancedStaticMeshComponent>, TArray<TWeakObjectPtr<AMassUnitBase>>>& Pair : ISMToUnitMap)
	{
		UInstancedStaticMeshComponent* ISM = Pair.Key.Get();
		if (!ISM)
		{
			continue;
		}
		for (int32 Index = 0; Index < Pair.Value.Num(); ++Index)
		{
			if (const AMassUnitBase* Unit = Pair.Value[Index].Get())
			{
				WriteTeamColor(ISM, Index, Unit);
			}
		}
	}
}

void UUnitVisualManager::StartMaterialize(UInstancedStaticMeshComponent* ISM, int32 InstanceIndex, AMassUnitBase* Unit)
{
	UWorld* World = GetWorld();
	// Only units that appear during the match: level-placed units (loaded with the map) are there from the start.
	// Not IsNetStartupActor(): that is also true for a freshly spawned actor before the level flagged its network
	// actors (standalone), so nothing ever materialized.
	if (!World || !Unit || !Unit->bMaterializeOnSpawn || Unit->HasAnyFlags(RF_WasLoaded) || !ISM || ISM->NumCustomDataFloats <= 24)
	{
		return;
	}
	const float Now = World->GetTimeSeconds();
	if (Unit->MaterializeStartTime < 0.f)
	{
		Unit->MaterializeStartTime = Now;
	}
	if (Now - Unit->MaterializeStartTime >= Unit->MaterializeOnSpawnDuration)
	{
		return; // a later re-assignment of an already finished unit
	}
	// The material sweeps its front from the bottom to the top of THIS mesh (local space, like LocalPosition).
	if (const UStaticMesh* Mesh = ISM->GetStaticMesh())
	{
		const FBoxSphereBounds MeshBounds = Mesh->GetBounds();
		ISM->SetCustomDataValue(InstanceIndex, 23, MeshBounds.Origin.Z - MeshBounds.BoxExtent.Z, false);
		ISM->SetCustomDataValue(InstanceIndex, 24, FMath::Max(1.f, 2.f * MeshBounds.BoxExtent.Z), false);
	}
	ISM->SetCustomDataValue(InstanceIndex, 22, 1.0f, true);
	FMaterializeEntry& Entry = MaterializeEntries.AddDefaulted_GetRef();
	Entry.ISM = ISM;
	Entry.InstanceIndex = InstanceIndex;
	Entry.Unit = Unit;
	if (!World->GetTimerManager().IsTimerActive(MaterializeTimerHandle))
	{
		// Only runs while something materializes.
		World->GetTimerManager().SetTimer(MaterializeTimerHandle, this, &UUnitVisualManager::TickMaterialize, 1.f / 60.f, true);
	}
}

void UUnitVisualManager::TickMaterialize()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	const float Now = World->GetTimeSeconds();
	for (int32 i = MaterializeEntries.Num() - 1; i >= 0; --i)
	{
		const FMaterializeEntry& Entry = MaterializeEntries[i];
		UInstancedStaticMeshComponent* ISM = Entry.ISM.Get();
		AMassUnitBase* Unit = Entry.Unit.Get();
		// The slot may have been freed and handed to another unit meanwhile - never write into that one.
		const TArray<TWeakObjectPtr<AMassUnitBase>>* Owners = ISM ? ISMToUnitMap.Find(ISM) : nullptr;
		const bool bStillOurs = Unit && Owners && Owners->IsValidIndex(Entry.InstanceIndex) && (*Owners)[Entry.InstanceIndex].Get() == Unit
			&& ISM->IsValidInstance(Entry.InstanceIndex);
		if (!bStillOurs)
		{
			MaterializeEntries.RemoveAtSwap(i);
			continue;
		}
		const float Alpha = FMath::Clamp((Now - Unit->MaterializeStartTime) / FMath::Max(0.05f, Unit->MaterializeOnSpawnDuration), 0.f, 1.f);
		// Same curve as the work area's build materialize (AWorkArea::MaterializePower).
		const float Amount = FMath::Pow(Alpha, FMath::Max(0.1f, Unit->MaterializeOnSpawnPower));
		ISM->SetCustomDataValue(Entry.InstanceIndex, 22, 1.f - Amount, true);
		if (Alpha >= 1.f)
		{
			MaterializeEntries.RemoveAtSwap(i);
		}
	}
	if (MaterializeEntries.Num() == 0)
	{
		World->GetTimerManager().ClearTimer(MaterializeTimerHandle);
	}
}

void UUnitVisualManager::RefreshUnitVisualMaterial(FMassEntityHandle Entity, UInstancedStaticMeshComponent* TemplateISM, AMassUnitBase* Unit) {
	UMassEntitySubsystem* EntitySubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>();
	if (!TemplateISM || !EntitySubsystem) return;

	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
	if (!EntityManager.IsEntityActive(Entity)) return;
	FMassUnitVisualFragment* VisualFrag = EntityManager.GetFragmentDataPtr<FMassUnitVisualFragment>(Entity);
	if (!VisualFrag) return;

	for (int32 i = VisualFrag->VisualInstances.Num() - 1; i >= 0; --i) {
		const FMassUnitVisualInstance& Existing = VisualFrag->VisualInstances[i];
		if (Existing.TemplateISM != TemplateISM) continue;
		if (Existing.TargetISM.IsValid() && Existing.TargetISM->GetMaterial(0) == TemplateISM->GetMaterial(0)) return; // already right
		// AssignUnitVisual would reuse this entry (same template) and keep the old pool - free it first.
		ReleasePooledInstanceInternal(Existing.TargetISM.Get(), Existing.InstanceIndex, Unit);
		VisualFrag->VisualInstances.RemoveAt(i);
		AssignUnitVisual(Entity, TemplateISM, Unit);
		return;
	}
}

void UUnitVisualManager::RemoveUnitVisual(FMassEntityHandle Entity) {
	UMassEntitySubsystem* EntitySubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>();
	if (!EntitySubsystem) return;

	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
	if (!EntityManager.IsEntityActive(Entity)) return;
	FMassUnitVisualFragment* VisualFrag = EntityManager.GetFragmentDataPtr<FMassUnitVisualFragment>(Entity);

	// The actor that owns this entity, used as the reuse-guard identity in the shared free primitive.
	AMassUnitBase* OwnerActor = nullptr;
	if (FMassActorFragment* ActorFrag = EntityManager.GetFragmentDataPtr<FMassActorFragment>(Entity)) {
		OwnerActor = Cast<AMassUnitBase>(ActorFrag->GetMutable());
	}

	if (VisualFrag) {
		for (const FMassUnitVisualInstance& Instance : VisualFrag->VisualInstances) {
			ReleasePooledInstanceInternal(Instance.TargetISM.Get(), Instance.InstanceIndex, OwnerActor);
		}
		VisualFrag->VisualInstances.Empty();
	}
}

void UUnitVisualManager::ReleasePooledInstanceInternal(UInstancedStaticMeshComponent* ISM, int32 InstanceIndex, AMassUnitBase* ExpectedOwner) {
	if (!ISM || InstanceIndex == INDEX_NONE) return;

	// Reuse guard: if the slot currently belongs to a DIFFERENT live unit, pooling already reassigned this
	// index (indices are popped from FreeIndexPool and remapped on reuse). Freeing it would blank a live
	// unit's instance AND double-hand the index. Only proceed when the slot is our own, stale, or null.
	if (TArray<TWeakObjectPtr<AMassUnitBase>>* UnitArray = ISMToUnitMap.Find(ISM)) {
		if (UnitArray->IsValidIndex(InstanceIndex)) {
			AMassUnitBase* Cur = (*UnitArray)[InstanceIndex].Get();
			if (Cur != nullptr && Cur != ExpectedOwner) return;
			(*UnitArray)[InstanceIndex] = nullptr;
		}
	}

	// Hide (origin + zero scale) and return the index to the pool. AddUnique = idempotent double-free guard.
	const FTransform HiddenTransform(FRotator::ZeroRotator, FVector::ZeroVector, FVector::ZeroVector);
	ISM->UpdateInstanceTransform(InstanceIndex, HiddenTransform, true, true, true);

	FMeshMaterialKey Key;
	Key.Mesh = ISM->GetStaticMesh();
	Key.Material = ISM->GetMaterial(0);
	Key.bCastShadow = ISM->CastShadow;
	Key.bReceivesDecals = ISM->bReceivesDecals;
	FreeIndexPool.FindOrAdd(Key).AddUnique(InstanceIndex);
}

void UUnitVisualManager::ReleaseInstanceDirect(UInstancedStaticMeshComponent* ISM, int32 InstanceIndex, AMassUnitBase* Owner) {
	ReleasePooledInstanceInternal(ISM, InstanceIndex, Owner);
}

void UUnitVisualManager::SweepStaleInstances() {
	// Reclaim any pooled instance whose owning actor was destroyed without a prior successful free.
	for (TPair<TWeakObjectPtr<UInstancedStaticMeshComponent>, TArray<TWeakObjectPtr<AMassUnitBase>>>& Pair : ISMToUnitMap) {
		UInstancedStaticMeshComponent* ISM = Pair.Key.Get();
		if (!ISM) continue;
		TArray<TWeakObjectPtr<AMassUnitBase>>& UnitArray = Pair.Value;
		for (int32 Index = 0; Index < UnitArray.Num(); ++Index) {
			// IsStale(true) is true ONLY for a slot that pointed at a now-destroyed actor — false for a
			// live unit (IsValid) and false for an explicitly-nulled/freed slot (plain null). So this only
			// ever reclaims genuine orphans and is fully idempotent.
			if (UnitArray[Index].IsStale(true)) {
				ReleasePooledInstanceInternal(ISM, Index, nullptr);
			}
		}
	}
}

void UUnitVisualManager::SetUnitVisualVisible(FMassEntityHandle Entity, bool bVisible) {
	UMassEntitySubsystem* EntitySubsystem = GetWorld()->GetSubsystem<UMassEntitySubsystem>();
	if (!EntitySubsystem) return;

	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
	if (!EntityManager.IsEntityActive(Entity)) return;
	FMassUnitVisualFragment* VisualFrag = EntityManager.GetFragmentDataPtr<FMassUnitVisualFragment>(Entity);
	FMassVisualEffectFragment* EffectFrag = EntityManager.GetFragmentDataPtr<FMassVisualEffectFragment>(Entity);

	if (EffectFrag) {
		EffectFrag->bForceHidden = !bVisible;
	}

	if (VisualFrag) {
		if (!bVisible) {
			for (const FMassUnitVisualInstance& Instance : VisualFrag->VisualInstances) {
				if (Instance.TargetISM.IsValid() && Instance.InstanceIndex != INDEX_NONE) {
					// Move to origin and zero scale to "hide" it while staying in the pool
					FTransform HiddenTransform(FRotator::ZeroRotator, FVector::ZeroVector, FVector::ZeroVector);
					Instance.TargetISM->UpdateInstanceTransform(Instance.InstanceIndex, HiddenTransform, true, true, true);
				}
			}
		}
	}
}

// Custom-data index used by the corpse-dissolve. Animation owns 0..12 (see UnitAnimationProcessor); this is
// the next free slot. Pooled ISMs are sized to 14 at creation so this index is always valid.

void UUnitVisualManager::SetUnitDissolve(FMassEntityHandle Entity, float Alpha)
{
	UMassEntitySubsystem* EntitySubsystem = GetWorld() ? GetWorld()->GetSubsystem<UMassEntitySubsystem>() : nullptr;
	if (!EntitySubsystem) return;

	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
	if (!EntityManager.IsEntityActive(Entity)) return;

	FMassUnitVisualFragment* VisualFrag = EntityManager.GetFragmentDataPtr<FMassUnitVisualFragment>(Entity);
	if (!VisualFrag) return;

	for (const FMassUnitVisualInstance& Instance : VisualFrag->VisualInstances)
	{
		UInstancedStaticMeshComponent* ISM = Instance.TargetISM.Get();
		if (ISM && Instance.InstanceIndex != INDEX_NONE && ISM->NumCustomDataFloats > GDissolveCustomDataIndex)
		{
			ISM->SetCustomDataValue(Instance.InstanceIndex, GDissolveCustomDataIndex, Alpha, true);
		}
	}
}

void UUnitVisualManager::SwapUnitVisualToRuin(FMassEntityHandle Entity, AMassUnitBase* Unit, UStaticMesh* RuinMesh,
	UMaterialInterface* RuinMaterial, bool bCastShadow, const FVector& StretchFactor, float YawDegrees)
{
	if (!RuinMesh || !Unit) return;

	UMassEntitySubsystem* EntitySubsystem = GetWorld() ? GetWorld()->GetSubsystem<UMassEntitySubsystem>() : nullptr;
	if (!EntitySubsystem) return;

	FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();
	if (!EntityManager.IsEntityActive(Entity)) return;

	FMassUnitVisualFragment* VisualFrag = EntityManager.GetFragmentDataPtr<FMassUnitVisualFragment>(Entity);
	FMassAgentCharacteristicsFragment* CharFrag = EntityManager.GetFragmentDataPtr<FMassAgentCharacteristicsFragment>(Entity);
	if (!VisualFrag || !CharFrag) return;

	// --- 1. Size the ruin to the building's ACTUAL on-screen footprint, then StretchFactor on top. ---
	// Measure from the visual instance(s) the building is CURRENTLY using (the "previous ISM including
	// scaling"): mesh bounds * the instance's relative scale * the actor scale. Buildings scale via
	// SetActorScale3D, so the actor scale (PositionedTransform scale) carries the runtime size. This is
	// robust when the template ISMComponent is empty and honours multi-part buildings.
	const FVector ActorScale = CharFrag->PositionedTransform.GetScale3D();
	FVector BuildingWorldSize(0.f);
	for (const FMassUnitVisualInstance& Inst : VisualFrag->VisualInstances)
	{
		const UInstancedStaticMeshComponent* SrcISM = Inst.TargetISM.Get();
		if (!SrcISM || !SrcISM->GetStaticMesh()) continue;
		const FVector InstWorldSize = SrcISM->GetStaticMesh()->GetBoundingBox().GetSize()
			* (Inst.BaseOffset.GetScale3D() * ActorScale).GetAbs();
		BuildingWorldSize = BuildingWorldSize.ComponentMax(InstWorldSize);
	}
	if (BuildingWorldSize.IsNearlyZero())
	{
		BuildingWorldSize = (Unit->ISMComponent && Unit->ISMComponent->GetStaticMesh())
			? Unit->ISMComponent->GetStaticMesh()->GetBoundingBox().GetSize() * Unit->ISMComponent->GetRelativeScale3D().GetAbs() * ActorScale.GetAbs()
			: FVector(100.f);
	}

	const FBox RuinBox = RuinMesh->GetBoundingBox();
	const FVector RuinLocalSize = RuinBox.GetSize();

	auto SafeDiv = [](float A, float B) { return (FMath::Abs(B) > KINDA_SMALL_NUMBER) ? (A / B) : 1.f; };
	// UNIFORM fit from the X/Y footprint so the ruin keeps its natural proportions and Z scales ALONG WITH
	// X/Y (no pancaking). Per-axis Z-fitting made ruins flat whenever the ruin mesh was taller in local
	// bounds than the building (and the 0.01 clamp could floor it). StretchFactor is applied per-axis on
	// top for mesh-specific tuning (incl. deliberate Z squash/stretch).
	const float FitXY = 0.5f * (SafeDiv(BuildingWorldSize.X, RuinLocalSize.X) + SafeDiv(BuildingWorldSize.Y, RuinLocalSize.Y));
	FVector FinalScale = FVector(FitXY) * StretchFactor;
	FinalScale.X = FMath::Clamp(FinalScale.X, 0.01f, 100.f);
	FinalScale.Y = FMath::Clamp(FinalScale.Y, 0.01f, 100.f);
	FinalScale.Z = FMath::Clamp(FinalScale.Z, 0.01f, 100.f);

	// --- 2. Desired WORLD transform: building footprint X/Y, base seated on the ground, world yaw. ---
	const FTransform& BaseTransform = CharFrag->PositionedTransform;
	const FVector RuinCenter = RuinBox.GetCenter();
	const FVector RuinExtent = RuinBox.GetExtent();
	const float GroundZ = CharFrag->LastGroundLocation;
	// Seat the ruin's scaled mesh bottom (Center.Z - Extent.Z) exactly on GroundZ.
	const float SeatZ = GroundZ + (RuinExtent.Z - RuinCenter.Z) * FinalScale.Z;

	const FVector RuinWorldLoc(BaseTransform.GetLocation().X, BaseTransform.GetLocation().Y, SeatZ);
	const FQuat RuinWorldRot = FRotator(0.f, YawDegrees, 0.f).Quaternion();
	const FTransform RuinWorld(RuinWorldRot, RuinWorldLoc, FinalScale);

	// The placement processor renders each instance as CurrentRelativeTransform * BaseTransform, but for a
	// dead non-flying unit it first flattens BaseTransform's rotation to yaw-only. Convert the desired world
	// transform against the SAME yaw-only base, otherwise a ground-aligned (slope-pitched) building would
	// tilt the ruin and lift its base off the ground.
	FTransform SeatBase = BaseTransform;
	SeatBase.SetRotation(FRotator(0.f, BaseTransform.GetRotation().Rotator().Yaw, 0.f).Quaternion());
	const FTransform RuinRelative = RuinWorld.GetRelativeTransform(SeatBase);

	// --- 3. Release the current (building) visual instances and drop the ruin in their place. ---
	for (const FMassUnitVisualInstance& Instance : VisualFrag->VisualInstances)
	{
		ReleasePooledInstanceInternal(Instance.TargetISM.Get(), Instance.InstanceIndex, Unit);
	}
	VisualFrag->VisualInstances.Empty();

	UInstancedStaticMeshComponent* RuinISM = GetOrCreateISM(RuinMesh, RuinMaterial, bCastShadow);
	if (!RuinISM) return;

	// Wie in AssignUnitVisual: der Pool schluesselt nur ueber Material 0. Bei einem Mesh mit MEHREREN
	// Materialslots (DuneTyrant, SiegeColossus, Needle-Wing) behielten die weiteren Slots das Material des
	// Mesh-Assets - die Leiche loeste sich dann nur teilweise auf, der Rest blieb als solides, unbewegtes
	// Stueck stehen. Ein Ruin-Mesh ohne eigenes Material (RuinMaterial == null) bleibt unberuehrt.
	if (RuinMaterial)
	{
		const int32 SlotAnzahl = RuinISM->GetNumMaterials();
		for (int32 Slot = 1; Slot < SlotAnzahl; ++Slot)
		{
			if (RuinISM->GetMaterial(Slot) != RuinMaterial)
			{
				RuinISM->SetMaterial(Slot, RuinMaterial);
			}
		}
	}

	// Key off the ACTUAL pooled ISM (not the requested material), so the pop bucket here matches the push
	// bucket in ReleasePooledInstanceInternal — otherwise a null RuinMaterial (ISM keeps the mesh's default
	// material, so GetMaterial(0) != null) would leak indices into a different bucket than we pop from.
	FMeshMaterialKey Key;
	Key.Mesh = RuinISM->GetStaticMesh();
	Key.Material = RuinISM->GetMaterial(0);
	Key.bCastShadow = RuinISM->CastShadow;
	Key.bReceivesDecals = RuinISM->bReceivesDecals;

	int32 NewIndex = INDEX_NONE;
	if (FreeIndexPool.Contains(Key) && FreeIndexPool[Key].Num() > 0)
	{
		NewIndex = FreeIndexPool[Key].Pop();
	}
	else
	{
		NewIndex = RuinISM->AddInstance(FTransform::Identity);
	}

	// Wie oben: die geerbte Aufloesung der Vorbelegung wuerde die Ruine unsichtbar machen.
	if (RuinISM->NumCustomDataFloats > GDissolveCustomDataIndex)
	{
		RuinISM->SetCustomDataValue(NewIndex, GDissolveCustomDataIndex, 0.0f, true);
	}
	// A ruin is dead already - it must not swell like the building that just died (21, bDeathTimeToMaterial).
	if (RuinISM->NumCustomDataFloats > 21)
	{
		RuinISM->SetCustomDataValue(NewIndex, 21, 0.0f, true);
	}
	// Start hidden (zero scale); the placement processor reveals it next tick from RuinRelative.
	RuinISM->UpdateInstanceTransform(NewIndex, FTransform(FRotator::ZeroRotator, FVector::ZeroVector, FVector::ZeroVector), true, true, true);

	// Ruins are pure decoration — never collide or affect navigation.
	RuinISM->SetCanEverAffectNavigation(false);
	RuinISM->SetCollisionEnabled(ECollisionEnabled::NoCollision);

	TArray<TWeakObjectPtr<AMassUnitBase>>& UnitArray = ISMToUnitMap.FindOrAdd(RuinISM);
	if (UnitArray.Num() <= NewIndex) { UnitArray.SetNum(NewIndex + 1); }
	UnitArray[NewIndex] = Unit;

	FMassUnitVisualInstance RuinInstance;
	RuinInstance.TemplateISM = RuinISM; // must be valid or the tween/placement loops skip the instance
	RuinInstance.TargetISM = RuinISM;
	RuinInstance.InstanceIndex = NewIndex;
	RuinInstance.BaseOffset = RuinRelative;
	RuinInstance.CurrentRelativeTransform = RuinRelative;
	RuinInstance.bWasVisible = false;
	VisualFrag->VisualInstances.Add(RuinInstance);

	// Free the ruin instance on actor teardown (ruin despawns with the unit).
	Unit->CachePooledVisual(RuinISM, NewIndex);

	// --- 4. Un-hide (HideActorTime set bForceHidden) and force one placement pass to reveal the ruin. ---
	if (FMassVisualEffectFragment* EffectFrag = EntityManager.GetFragmentDataPtr<FMassVisualEffectFragment>(Entity))
	{
		EffectFrag->bForceHidden = false;
	}
	// The visibility processor excludes dead entities, so FMassVisibilityFragment.bIsOnViewport is frozen at
	// whatever it was at death — a building that died while off-screen would keep the ruin hidden even after
	// the camera pans back. Force it on; the placement gate also needs bIsVisibleEnemy (already true for own
	// buildings / enemies seen at death) and the ISM renderer still frustum-culls the instance per frame.
	if (FMassVisibilityFragment* VisFrag = EntityManager.GetFragmentDataPtr<FMassVisibilityFragment>(Entity))
	{
		VisFrag->bIsOnViewport = true;
	}
	CharFrag->bTransformDirty = true;
}

UInstancedStaticMeshComponent* UUnitVisualManager::GetOrCreateISM(UStaticMesh* Mesh, UMaterialInterface* Material, bool bCastShadow, bool bReceivesDecals) {
    FMeshMaterialKey Key;
    Key.Mesh = Mesh;
    Key.Material = Material;
    Key.bCastShadow = bCastShadow;
    Key.bReceivesDecals = bReceivesDecals;

    if (ISMPool.Contains(Key)) {
        return ISMPool[Key];
    }

    AActor* ManagerActor = nullptr;
    for (TObjectIterator<AActor> It; It; ++It) {
        if (It->GetWorld() == GetWorld() && (It->ActorHasTag(TEXT("UnitVisualISMManager")) || It->GetName().Contains(TEXT("UnitVisualISMManagerActor")))) {
            ManagerActor = *It;
            break;
        }
    }

    if (!ManagerActor) {
        ManagerActor = GetWorld()->SpawnActor<AActor>();
        ManagerActor->Tags.Add(TEXT("UnitVisualISMManager"));
        ManagerActor->SetFlags(RF_Transient);
        USceneComponent* Root = NewObject<USceneComponent>(ManagerActor, TEXT("Root"));
        ManagerActor->SetRootComponent(Root);
        Root->RegisterComponent();
#if WITH_EDITOR
        ManagerActor->SetActorLabel(TEXT("UnitVisualISMManagerActor"));
#endif
    }

    UInstancedStaticMeshComponent* NewISM = NewObject<UInstancedStaticMeshComponent>(ManagerActor);
    NewISM->SetStaticMesh(Mesh);
    // Pre-size custom data ONCE, before any instance is added (so nothing is wiped). The animation
    // processor writes custom-data indices 1..12 (13 floats) and the corpse-dissolve writes index 13,
    // so 14 total, +1 for the emissive blink (index 14). Doing this here means it never has to resize a
    // live, shared ISM at runtime (which would zero EVERY instance's data).
    // 15..19: Converter colours and cast, 20: last resource arrival - see AssignUnitVisual.
    // 21: time of death, 22..24: spawn materialize - see AssignUnitVisual.
    // 25 = vertex turret angle (UMassActorBindingComponent::VertexTurret), 26 = drive pulse.
    NewISM->SetNumCustomDataFloats(27);
    if (Material) {
        NewISM->SetMaterial(0, Material);
    }
    
    NewISM->SetMobility(EComponentMobility::Movable);
    NewISM->SetCastShadow(bCastShadow);
    NewISM->SetReceivesDecals(bReceivesDecals);
    // Collision will be set in AssignUnitVisual from Template
    NewISM->SetCanEverAffectNavigation(false);

    NewISM->AttachToComponent(ManagerActor->GetRootComponent(), FAttachmentTransformRules::KeepRelativeTransform);
    NewISM->RegisterComponent();
    
	ISMPool.Add(Key, NewISM);

	return NewISM;
}

AMassUnitBase* UUnitVisualManager::GetUnitFromInstance(UInstancedStaticMeshComponent* ISM, int32 InstanceIndex) {
	if (!ISM) return nullptr;
	if (TArray<TWeakObjectPtr<AMassUnitBase>>* UnitArray = ISMToUnitMap.Find(ISM)) {
		if (UnitArray->IsValidIndex(InstanceIndex)) {
			return (*UnitArray)[InstanceIndex].Get();
		}
	}
	return nullptr;
}
