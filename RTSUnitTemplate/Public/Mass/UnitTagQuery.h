// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

// Part 6/10 of UnitMassTag.h (split 22.12.2026, content unchanged): chunk tag lookup and fragment access helpers.
// Include "Mass/UnitMassTag.h" to get everything; the parts include each other in their original order.

#include "Mass/UnitMovementHelpers.h"

/**
 * Tag query for a whole chunk, once instead of once per unit.
 *
 * WHAT FOR: DoesEntityHaveTag does a validity check, an archetype lookup and
 * a composition query PER CALL. In UActorTransformSyncProcessor it appeared 27 times, executed per
 * unit - with 510 units over 5000 lookups per frame. Measured on 17.09.2026 on LevelSix:
 * this processor cost 4.25 ms of 16.57 ms game thread and was the largest single item.
 *
 * WHY THIS IS PERMISSIBLE: in Mass, tags are part of the archetype. Adding or removing a tag
 * moves the entity to a DIFFERENT archetype. Within a chunk
 * all entities therefore share the same tags - determining once is enough.
 *
 * The composition is held as a copy because GetArchetypeComposition returns it by value.
 * One copy per chunk instead of one lookup per unit and tag.
 */
struct FChunkTagLookup
{
	FChunkTagLookup(const FMassEntityManager& EntityManager, const FMassExecutionContext& Context)
	{
		if (Context.GetNumEntities() <= 0)
		{
			return;
		}
		const FMassArchetypeHandle ArchetypeHandle = EntityManager.GetArchetypeForEntity(Context.GetEntity(0));
		if (!ArchetypeHandle.IsValid())
		{
			return;
		}
		Composition = EntityManager.GetArchetypeComposition(ArchetypeHandle);
		bValid = true;
	}

	bool Has(const UScriptStruct* TagType) const
	{
		return bValid && Composition.Contains(TagType);
	}

private:
	FMassArchetypeCompositionDescriptor Composition;
	bool bValid = false;
};

inline bool DoesEntityHaveTag(const FMassEntityManager& EntityManager, FMassEntityHandle Entity, const UScriptStruct* TagType);

/**
 * Checks the chunk assumption against the truth per entity and reports every deviation.
 *
 * WHAT FOR: FChunkTagLookup relies on all entities of a chunk carrying the same archetype
 * and thus the same tags. That is the Mass textbook situation - but tags in this
 * project are assigned INDIVIDUALLY in over 100 places (EM.Defer().AddTag<T>(Entity)), and the archetype
 * is built per unit in UMassActorBindingComponent::BuildArchetypeAndSharedValues. An
 * assumption that could break in so many places should be proven, not believed.
 *
 * A wrong answer would be expensive here: the checked tags control rotation, handling of the dead
 * and target orientation. So check instead of trusting.
 */
inline void VerifyChunkTags(const FMassEntityManager& EntityManager, const FMassExecutionContext& Context,
	const struct FChunkTagLookup& Lookup, std::initializer_list<const UScriptStruct*> TagTypes);

inline bool DoesEntityHaveTag(const FMassEntityManager& EntityManager, FMassEntityHandle Entity, const UScriptStruct* TagType)
{
	if (!EntityManager.IsEntityValid(Entity)) // Optional: Check entity validity first
	{
		return false;
	}

	// 1. Get the entity's archetype handle
	const FMassArchetypeHandle ArchetypeHandle = EntityManager.GetArchetypeForEntity(Entity);

	if (!ArchetypeHandle.IsValid())
	{
		return false; // Should not happen for a valid, built entity, but good practice
	}

	// 2. Get the composition descriptor for the archetype
	const FMassArchetypeCompositionDescriptor& Composition = EntityManager.GetArchetypeComposition(ArchetypeHandle);

	// 3. Check if the tag is present in the composition
	return Composition.Contains(TagType);
}


template<typename FragmentType>
bool DoesEntityHaveFragment(
   const FMassEntityManager& EntityManager,
   FMassEntityHandle         Entity)
{
	if (!EntityManager.IsEntityValid(Entity))
	{
		return false;
	}

	const FMassArchetypeHandle ArchetypeHandle =
	   EntityManager.GetArchetypeForEntity(Entity); // Note: Consider if GetArchetypeForEntity (safer) is more appropriate if Entity might not be fully initialized.
	if (!ArchetypeHandle.IsValid())
	{
		return false;
	}

	const FMassArchetypeCompositionDescriptor& Composition =
	   EntityManager.GetArchetypeComposition(ArchetypeHandle);

	// Get the UScriptStruct pointer for the FragmentType
	const UScriptStruct* FragmentStruct = FragmentType::StaticStruct();

	// Ensure the struct pointer is valid before dereferencing
	if (FragmentStruct)
	{
		return Composition.Contains(FragmentStruct);
	}

	// If StaticStruct() somehow returned nullptr, the fragment isn't valid or found.
	return false;
}

template<typename FragmentType>
const FragmentType* TryGetFragmentDataPtr(const FMassEntityManager& EntityManager, FMassEntityHandle Entity)
{
	if (!EntityManager.IsEntityValid(Entity))
	{
		return nullptr;
	}

	const FMassArchetypeHandle ArchetypeHandle = EntityManager.GetArchetypeForEntity(Entity);
	if (!ArchetypeHandle.IsValid())
	{
		return nullptr;
	}

	const FMassArchetypeCompositionDescriptor& Composition = EntityManager.GetArchetypeComposition(ArchetypeHandle);
	const UScriptStruct* FragmentStruct = FragmentType::StaticStruct();

	if (!FragmentStruct || !Composition.Contains(FragmentStruct))
	{
		return nullptr;
	}

	return EntityManager.GetFragmentDataPtr<FragmentType>(Entity);
}

template<typename FragmentType>
FragmentType* TryGetFragmentDataPtrMutable(FMassEntityManager& EntityManager, FMassEntityHandle Entity)
{
	if (!EntityManager.IsEntityValid(Entity))
	{
		return nullptr;
	}

	const FMassArchetypeHandle ArchetypeHandle = EntityManager.GetArchetypeForEntity(Entity);
	if (!ArchetypeHandle.IsValid())
	{
		return nullptr;
	}

	const FMassArchetypeCompositionDescriptor& Composition = EntityManager.GetArchetypeComposition(ArchetypeHandle);
	const UScriptStruct* FragmentStruct = FragmentType::StaticStruct();

	if (!FragmentStruct || !Composition.Contains(FragmentStruct))
	{
		return nullptr;
	}

	return EntityManager.GetFragmentDataPtr<FragmentType>(Entity);
}
