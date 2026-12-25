// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

// Data validation tests (24.12.2026): they load the project's unit Blueprints and data tables and check rules
// that broke in real content before (abilities lost to a rename, VAT rows running past the baked frames,
// spawn rows without a class, projectiles that die before they reach the shooter's range). They read only
// /Game content, so they work in every project that uses the plugin. No assets found = nothing to check.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Engine/DataTable.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Materials/MaterialInterface.h"
#include "GameplayEffect.h"
#include "Abilities/GameplayAbility.h"
#include "Characters/Unit/GASUnit.h"
#include "Characters/Unit/MassUnitBase.h"
#include "Characters/Unit/UnitBase.h"
#include "Animations/UnitAnimationProcessor.h"
#include "Actors/Projectile.h"
#include "Core/UnitData.h"
#include "GAS/AttributeSetBase.h"

namespace RTSDataValidation
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	// Folders whose content is scratch work or archived, not shipped data.
	bool IsIgnoredPackage(const FString& PackageName)
	{
		return !PackageName.StartsWith(TEXT("/Game/"))
			|| PackageName.StartsWith(TEXT("/Game/Developers/"))
			|| PackageName.Contains(TEXT("/__"))
			|| PackageName.Contains(TEXT("/Archiv/"));
	}

	IAssetRegistry& GetAssetRegistry()
	{
		IAssetRegistry& AssetRegistry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		AssetRegistry.WaitForCompletion();
		return AssetRegistry;
	}

	// All loadable Blueprint classes under /Game that derive from BaseClass.
	TArray<UClass*> LoadGameClassesDerivedFrom(UClass* BaseClass)
	{
		TArray<UClass*> Result;
		TSet<FTopLevelAssetPath> DerivedNames;
		GetAssetRegistry().GetDerivedClassNames({ BaseClass->GetClassPathName() }, {}, DerivedNames);

		TArray<FTopLevelAssetPath> SortedNames = DerivedNames.Array();
		SortedNames.Sort([](const FTopLevelAssetPath& A, const FTopLevelAssetPath& B) { return A.ToString() < B.ToString(); });

		for (const FTopLevelAssetPath& ClassPath : SortedNames)
		{
			if (IsIgnoredPackage(ClassPath.GetPackageName().ToString()))
			{
				continue;
			}
			const FString AssetName = ClassPath.GetAssetName().ToString();
			if (AssetName.StartsWith(TEXT("SKEL_")) || AssetName.StartsWith(TEXT("REINST_")))
			{
				continue;
			}
			UClass* LoadedClass = LoadObject<UClass>(nullptr, *ClassPath.ToString());
			if (LoadedClass && LoadedClass->IsChildOf(BaseClass)
				&& !LoadedClass->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists))
			{
				Result.Add(LoadedClass);
			}
		}
		return Result;
	}

	// All data tables under /Game whose row struct is RowStruct.
	TArray<UDataTable*> LoadGameDataTables(const UScriptStruct* RowStruct)
	{
		TArray<UDataTable*> Result;
		TArray<FAssetData> Assets;
		GetAssetRegistry().GetAssetsByClass(UDataTable::StaticClass()->GetClassPathName(), Assets, true);
		Assets.Sort([](const FAssetData& A, const FAssetData& B) { return A.PackageName.LexicalLess(B.PackageName); });

		for (const FAssetData& Asset : Assets)
		{
			if (IsIgnoredPackage(Asset.PackageName.ToString()))
			{
				continue;
			}
			// Filter by the registry tag first so we only load matching tables.
			FString RowStructTag;
			if (Asset.GetTagValue(TEXT("RowStructure"), RowStructTag)
				&& !RowStructTag.EndsWith(RowStruct->GetName()))
			{
				continue;
			}
			UDataTable* Table = Cast<UDataTable>(Asset.GetAsset());
			if (Table && Table->GetRowStruct() == RowStruct)
			{
				Result.Add(Table);
			}
		}
		return Result;
	}

	FString ShortName(const UObject* Object)
	{
		return Object ? Object->GetPathName() : TEXT("None");
	}

	// Static magnitude of the last modifier of Attribute in Effect (the attribute's start value). False if none.
	bool GetStaticAttributeValue(const TSubclassOf<UGameplayEffect>& EffectClass, const FGameplayAttribute& Attribute, float& OutValue)
	{
		const UGameplayEffect* Effect = EffectClass ? EffectClass->GetDefaultObject<UGameplayEffect>() : nullptr;
		if (!Effect)
		{
			return false;
		}
		bool bFound = false;
		for (const FGameplayModifierInfo& Modifier : Effect->Modifiers)
		{
			float Magnitude = 0.f;
			if (Modifier.Attribute == Attribute
				&& (Modifier.ModifierOp == EGameplayModOp::Override || Modifier.ModifierOp == EGameplayModOp::Additive)
				&& Modifier.ModifierMagnitude.GetStaticMagnitudeIfPossible(1.f, Magnitude))
			{
				OutValue = Magnitude;
				bFound = true;
			}
		}
		return bFound;
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Unit Blueprints: no None entries in ability arrays, skeletal units have an anim class.
// (08.12.2026: a rename left the ScytheWarden boss with AnimClass None and ability arrays [None].)
// ---------------------------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRTSUnitBlueprintReferencesTest, "RTSUnitTemplate.Data.UnitBlueprintReferences", RTSDataValidation::TestFlags)

bool FRTSUnitBlueprintReferencesTest::RunTest(const FString& Parameters)
{
	const TArray<UClass*> UnitClasses = RTSDataValidation::LoadGameClassesDerivedFrom(AGASUnit::StaticClass());
	AddInfo(FString::Printf(TEXT("Checked unit classes: %d"), UnitClasses.Num()));

	for (UClass* UnitClass : UnitClasses)
	{
		const UObject* DefaultObject = UnitClass->GetDefaultObject();

		// Every TArray<TSubclassOf<UGameplayAbility...>> property: no empty slot.
		for (TFieldIterator<FArrayProperty> It(UnitClass); It; ++It)
		{
			const FArrayProperty* ArrayProperty = *It;
			const FClassProperty* InnerClassProperty = CastField<FClassProperty>(ArrayProperty->Inner);
			if (!InnerClassProperty || !InnerClassProperty->MetaClass
				|| !InnerClassProperty->MetaClass->IsChildOf(UGameplayAbility::StaticClass()))
			{
				continue;
			}
			FScriptArrayHelper ArrayHelper(ArrayProperty, ArrayProperty->ContainerPtrToValuePtr<void>(DefaultObject));
			for (int32 Index = 0; Index < ArrayHelper.Num(); ++Index)
			{
				if (!InnerClassProperty->GetObjectPropertyValue(ArrayHelper.GetRawPtr(Index)))
				{
					AddError(FString::Printf(TEXT("%s: %s[%d] is None"),
						*RTSDataValidation::ShortName(UnitClass), *ArrayProperty->GetName(), Index));
				}
			}
		}

		// Skeletal units without an anim class stand in the reference pose. Only a warning: rigid models (Progenitor
		// drones and ships) are meant to, but after a rename it was the boss that lost its AnimBP.
		const AMassUnitBase* MassUnit = Cast<AMassUnitBase>(DefaultObject);
		const USkeletalMeshComponent* MeshComponent = MassUnit ? MassUnit->GetMesh() : nullptr;
		if (MassUnit && MassUnit->bUseSkeletalMovement && MeshComponent && MeshComponent->GetSkeletalMeshAsset()
			&& MeshComponent->GetAnimationMode() == EAnimationMode::AnimationBlueprint && !MeshComponent->AnimClass)
		{
			AddWarning(FString::Printf(TEXT("%s: skeletal unit without AnimClass (reference pose)"), *RTSDataValidation::ShortName(UnitClass)));
		}
	}
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Vertex animation tables: frame ranges inside the bake, death rows play once and hold.
// (23.12.2026: the ZeroFrame death row ran past the death clip into the standing pose.)
// ---------------------------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRTSVertexAnimationTablesTest, "RTSUnitTemplate.Data.VertexAnimationTables", RTSDataValidation::TestFlags)

bool FRTSVertexAnimationTablesTest::RunTest(const FString& Parameters)
{
	const TArray<UClass*> UnitClasses = RTSDataValidation::LoadGameClassesDerivedFrom(AMassUnitBase::StaticClass());
	int32 CheckedTables = 0;

	for (UClass* UnitClass : UnitClasses)
	{
		const AMassUnitBase* MassUnit = Cast<AMassUnitBase>(UnitClass->GetDefaultObject());
		if (!MassUnit || MassUnit->bUseSkeletalMovement || !MassUnit->ISMAnimationDataTable)
		{
			continue;
		}
		const UDataTable* Table = MassUnit->ISMAnimationDataTable;
		const FString UnitName = RTSDataValidation::ShortName(UnitClass);
		if (Table->GetRowStruct() != FISMAnimationData::StaticStruct())
		{
			AddError(FString::Printf(TEXT("%s: ISMAnimationDataTable %s has row struct %s, expected FISMAnimationData"),
				*UnitName, *Table->GetName(), *RTSDataValidation::ShortName(Table->GetRowStruct())));
			continue;
		}
		++CheckedTables;

		// Last baked frame comes from the VAT material (MaxFrames = last frame + 1).
		float MaxFrames = 0.f;
		const UMaterialInterface* Material = MassUnit->ISMComponent ? MassUnit->ISMComponent->GetMaterial(0) : nullptr;
		const bool bHasMaxFrames = Material
			&& Material->GetScalarParameterValue(FHashedMaterialParameterInfo(TEXT("MaxFrames")), MaxFrames)
			&& MaxFrames > 0.f;

		Table->ForeachRow<FISMAnimationData>(TEXT("VertexAnimationTablesTest"),
			[&](const FName& RowName, const FISMAnimationData& Row)
			{
				const FString Where = FString::Printf(TEXT("%s (%s, row %s)"), *UnitName, *Table->GetName(), *RowName.ToString());
				if (Row.StartFrame < 0.f || Row.EndFrame < Row.StartFrame)
				{
					AddError(FString::Printf(TEXT("%s: frames %.0f-%.0f are not a valid range"), *Where, Row.StartFrame, Row.EndFrame));
				}
				if (bHasMaxFrames && Row.EndFrame > MaxFrames - 1.f + KINDA_SMALL_NUMBER)
				{
					AddError(FString::Printf(TEXT("%s: EndFrame %.0f is past the last baked frame %.0f (%s MaxFrames %.0f)"),
						*Where, Row.EndFrame, MaxFrames - 1.f, *Material->GetName(), MaxFrames));
				}
				if (Row.PlayRate < 0.f || Row.NoSlideSpeed < 0.f)
				{
					AddError(FString::Printf(TEXT("%s: negative PlayRate/NoSlideSpeed"), *Where));
				}
				// A real death clip must play once and hold its last frame (custom data mode 2 or 5).
				// Rows of one or two frames are placeholders of units without a death clip (ResonanceCannon 0-1).
				const bool bRealClip = Row.EndFrame - Row.StartFrame > 1.f;
				const bool bPlaysOnce = FMath::IsNearlyEqual(Row.StateCustomDataValue, 2.f) || FMath::IsNearlyEqual(Row.StateCustomDataValue, 5.f);
				if (Row.AnimState == UnitData::Dead && bRealClip && !bPlaysOnce)
				{
					AddError(FString::Printf(TEXT("%s: Dead row loops (StateCustomDataValue %.0f, expected 2 or 5)"),
						*Where, Row.StateCustomDataValue));
				}
			});
	}
	AddInfo(FString::Printf(TEXT("Checked VAT unit tables: %d"), CheckedTables));
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Spawn tables: every row spawns a class, counts are consistent.
// ---------------------------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRTSUnitSpawnTablesTest, "RTSUnitTemplate.Data.UnitSpawnTables", RTSDataValidation::TestFlags)

bool FRTSUnitSpawnTablesTest::RunTest(const FString& Parameters)
{
	const TArray<UDataTable*> Tables = RTSDataValidation::LoadGameDataTables(FUnitSpawnParameter::StaticStruct());
	AddInfo(FString::Printf(TEXT("Checked spawn tables: %d"), Tables.Num()));

	for (const UDataTable* Table : Tables)
	{
		Table->ForeachRow<FUnitSpawnParameter>(TEXT("UnitSpawnTablesTest"),
			[&](const FName& RowName, const FUnitSpawnParameter& Row)
			{
				const FString Where = FString::Printf(TEXT("%s row %s"), *Table->GetPathName(), *RowName.ToString());
				if (!Row.UnitBaseClass)
				{
					AddError(FString::Printf(TEXT("%s: UnitBaseClass is None"), *Where));
				}
				if (Row.UnitCount < 0 || Row.MaxUnitSpawnCount < 0)
				{
					AddError(FString::Printf(TEXT("%s: negative UnitCount/MaxUnitSpawnCount"), *Where));
				}
				if (Row.MinRandomCount > Row.MaxRandomCount)
				{
					AddError(FString::Printf(TEXT("%s: MinRandomCount %d > MaxRandomCount %d"), *Where, Row.MinRandomCount, Row.MaxRandomCount));
				}
				if (Row.ShouldLoop && Row.LoopTime <= 0.f)
				{
					AddError(FString::Printf(TEXT("%s: ShouldLoop with LoopTime %.2f"), *Where, Row.LoopTime));
				}
			});
	}
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Auto-attack projectiles reach the shooter's range: Speed x 10 x MaxLifeTime >= Range.
// Speed is the shooter's ProjectileSpeed attribute; the projectile's MovementSpeed only counts when that is 0.
// Units with CanAttack off (transports, logistics) never fire their auto-attack and are skipped.
// (17.11.2026: shared projectile classes flew 400 uu while the shooter attacked from 1800.)
// ---------------------------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRTSProjectileReachTest, "RTSUnitTemplate.Data.ProjectileReach", RTSDataValidation::TestFlags)

bool FRTSProjectileReachTest::RunTest(const FString& Parameters)
{
	const TArray<UClass*> UnitClasses = RTSDataValidation::LoadGameClassesDerivedFrom(AUnitBase::StaticClass());
	int32 CheckedShooters = 0;

	for (UClass* UnitClass : UnitClasses)
	{
		const AUnitBase* Unit = Cast<AUnitBase>(UnitClass->GetDefaultObject());
		if (!Unit || !Unit->UseProjectile || !Unit->CanAttack)
		{
			continue;
		}
		float Range = 0.f;
		if (!RTSDataValidation::GetStaticAttributeValue(Unit->DefaultAttributeEffect, UAttributeSetBase::GetRangeAttribute(), Range) || Range <= 0.f)
		{
			continue;
		}
		float ShooterSpeed = 0.f;
		RTSDataValidation::GetStaticAttributeValue(Unit->DefaultAttributeEffect, UAttributeSetBase::GetProjectileSpeedAttribute(), ShooterSpeed);

		for (const TSubclassOf<AProjectile>& ProjectileClass : { Unit->ProjectileBaseClass, Unit->AirProjectileClass })
		{
			const AProjectile* Projectile = ProjectileClass ? ProjectileClass->GetDefaultObject<AProjectile>() : nullptr;
			if (!Projectile)
			{
				continue;
			}
			++CheckedShooters;
			const float Speed = ShooterSpeed > 0.f ? ShooterSpeed : Projectile->MovementSpeed;
			const float Reach = Speed * 10.f * Projectile->MaxLifeTime;
			if (Reach < Range)
			{
				AddError(FString::Printf(TEXT("%s: %s reaches %.0f uu (speed %.0f x 10 x lifetime %.2f) but Range is %.0f"),
					*RTSDataValidation::ShortName(UnitClass), *ProjectileClass->GetName(), Reach, Speed, Projectile->MaxLifeTime, Range));
			}
		}
	}
	AddInfo(FString::Printf(TEXT("Checked shooter/projectile pairs: %d"), CheckedShooters));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
