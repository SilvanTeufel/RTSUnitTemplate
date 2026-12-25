// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.
#pragma once
#include "CoreMinimal.h"
#include "MassReplicationTypes.h"
#include "Net/Serialization/FastArraySerializer.h"
#include "Engine/NetSerialization.h"
#include "Net/UnrealNetwork.h"
#include "UnitReplicationPayload.generated.h"

struct FUnitReplicationArray;

namespace UnitReplicationBits
{
	// Replication Bits (Used in UpdateReplicationBits)
	static constexpr uint32 CS_IsInitialized = 1u << 0;
	static constexpr uint32 CS_bUseProjectile = 1u << 1;
	static constexpr uint32 CS_bCanMoveWhileAttacking = 1u << 2;
	static constexpr uint32 CS_bRotatesToMovementIfMoveWhileAttacking = 1u << 3;
    
	static constexpr uint32 AC_bIsFlying = 1u << 4;
	static constexpr uint32 AC_bIsInvisible = 1u << 5;
	static constexpr uint32 AC_bCanOnlyAttackFlying = 1u << 6;
	static constexpr uint32 AC_bCanOnlyAttackGround = 1u << 7;
	static constexpr uint32 AC_bCanBeInvisible = 1u << 8;
	static constexpr uint32 AC_bCanDetectInvisible = 1u << 9;
	static constexpr uint32 AC_RotatesToMovement = 1u << 10;
	static constexpr uint32 AC_RotatesToEnemy = 1u << 11;
    
	static constexpr uint32 AIS_CanAttack = 1u << 12;
	static constexpr uint32 AIS_CanMove = 1u << 13;
	static constexpr uint32 AIS_HoldPosition = 1u << 14;
	static constexpr uint32 AIS_HasAttacked = 1u << 15;
	static constexpr uint32 AIS_SwitchingState = 1u << 16;
	static constexpr uint32 AIS_IsInitialized = 1u << 17;
	static constexpr uint32 AIS_bFollowTarget = 1u << 18;
    
	static constexpr uint32 Move_bHasTarget = 1u << 19;
	static constexpr uint32 VE_bForceHidden = 1u << 20;
    
	static constexpr uint32 EA_bImpactVFXTriggered = 1u << 21;
	static constexpr uint32 EA_bIsScalingAfterImpact = 1u << 22;
	static constexpr uint32 EA_bImpactScaleTriggered = 1u << 23;
	static constexpr uint32 EA_bPendingDestruction = 1u << 24;

	static constexpr uint32 AIS_StyleIndexShift = 25;
	static constexpr uint32 AIS_StyleIndexMask = 0xFE000000; // Bits 25-31 (7 bits)

	// PackedEnums Bits (16-bit)
	static constexpr uint16 Packed_HasValidTarget = 1u << 0;
	static constexpr uint16 Packed_IsFocusedOnTarget = 1u << 1;
    
	static constexpr uint16 Packed_AnimStateShift = 2; // 4 bits (2-5)
	static constexpr uint16 Packed_AnimStateMask = 0x003C;
    
	static constexpr uint16 Packed_MoveIntentShift = 6; // 4 bits (6-9)
	static constexpr uint16 Packed_MoveIntentMask = 0x03C0;
    
	static constexpr uint16 Packed_ActiveEffectsShift = 10; // 3 bits (10-12)
	static constexpr uint16 Packed_ActiveEffectsMask = 0x1C00;

	// Slot Indicators in TagBits (Starting from Bit 28)
	static constexpr uint32 Slot_TargetIsMove = 1u << 28;
	static constexpr uint32 Slot_ActionIsProjectile = 1u << 29;
	static constexpr uint32 Slot_ActionIsFriendly = 1u << 30;
	static constexpr uint32 Slot_ActionIsAbility = 1u << 31;
}

USTRUCT()
struct FUnitReplicationItem : public FFastArraySerializerItem
{
	GENERATED_BODY()

	UPROPERTY() FMassNetworkID NetID;                // Prop 1
	UPROPERTY() FVector_NetQuantize Location;        // Prop 2
	
	// Bits 0-15: Yaw (quantized), Bits 16-31: PackedEnums
	UPROPERTY() uint32 PackedBits = 0u;              // Prop 3
	UPROPERTY() uint32 TagBits = 0u;                 // Prop 4
	UPROPERTY() uint32 ReplicationBits = 0u;         // Prop 5
	
	// Shared slot 1: Target (move target OR AI target)
	UPROPERTY() uint32 TargetID = 0u;                // Prop 6
	UPROPERTY() FVector_NetQuantize TargetLoc;       // Prop 7
	
	// Shared slot 2: Action (projectile, ability OR friendly target)
	UPROPERTY() uint32 ActionID = 0u;                // Prop 8
	UPROPERTY() FVector_NetQuantize ActionLoc;       // Prop 9
	
	// Bits 0-7: Slack(quant), Bits 8-19: Speed(quant), Bits 20-31: ActionID(12 bit)
	UPROPERTY() uint32 MoveData = 0u;                // Prop 10
	UPROPERTY() float Move_ServerStartTime = 0.f;    // Prop 11

	// Bits 0-15: RunAnimDuration (quant 0.01s), Bits 16-23: ProjectileFireCounter, Bits 24-31: AIS_LastTargetNetID (partial or other)
	UPROPERTY() uint32 AuxData = 0u;                 // Prop 12

	// Client-side prediction state (not replicated)
	uint8 LastServerProjectileFireCounter = 0;
	uint8 PredictedPendingShots = 0;
	float PredictionTimer = 0.f;
	bool bPredictedLatch = false;

	// Client only (not replicated): world time when a CHANGED Location arrived. Lets the client know how
	// old the server position really is, independent of the 10 Hz reconcile tick that reads it later.
	double ClientArrivalTime = -1.0;
	FVector ClientArrivalLocation = FVector::ZeroVector;

	/** Stamps ClientArrivalTime when Location actually changed. Called from the replication callbacks. */
	void StampClientArrival(const UWorld* World);

	FUnitReplicationItem() {}
	void PostReplicatedAdd(const FUnitReplicationArray& InArraySerializer);
	void PostReplicatedChange(const FUnitReplicationArray& InArraySerializer);
	void PreReplicatedRemove(const FUnitReplicationArray& InArraySerializer);
};

USTRUCT()
struct FUnitReplicationArray : public FFastArraySerializer
{
	GENERATED_BODY()
	UPROPERTY() TArray<FUnitReplicationItem> Items;
	class AUnitClientBubbleInfo* OwnerBubble = nullptr;

	// Local only, not replicated: NetID -> index in Items. Items is modified directly in many places
	// (Add, RemoveAll, receiving on the client), so every hit is cross-checked and the index is
	// rebuilt on mismatch. Measured 07.10.2026: the linear search cost on average 500 comparisons per
	// call with 1000 units - per unit and pass, on server AND client.
	mutable TMap<uint32, int32> IndexByNetID;

	int32 FindIndexByNetID(const FMassNetworkID& NetID) const
	{
		if (const int32* Cached = IndexByNetID.Find(NetID.GetValue()))
		{
			if (Items.IsValidIndex(*Cached) && Items[*Cached].NetID == NetID)
			{
				return *Cached;
			}
		}
		for (int32 Index = 0; Index < Items.Num(); ++Index)
		{
			if (Items[Index].NetID == NetID)
			{
				RebuildIndexByNetID();
				return Index;
			}
		}
		return INDEX_NONE;
	}

	void RebuildIndexByNetID() const
	{
		IndexByNetID.Reset();
		IndexByNetID.Reserve(Items.Num());
		for (int32 Index = 0; Index < Items.Num(); ++Index)
		{
			// FindOrAdd keeps the first entry - like the former linear search for duplicate NetIDs.
			IndexByNetID.FindOrAdd(Items[Index].NetID.GetValue(), Index);
		}
	}

	FUnitReplicationItem* FindItemByNetID(const FMassNetworkID& NetID)
	{
		const int32 Index = FindIndexByNetID(NetID);
		return Index != INDEX_NONE ? &Items[Index] : nullptr;
	}

	const FUnitReplicationItem* FindItemByNetID(const FMassNetworkID& NetID) const
	{
		const int32 Index = FindIndexByNetID(NetID);
		return Index != INDEX_NONE ? &Items[Index] : nullptr;
	}

	bool RemoveItemByNetID(const FMassNetworkID& NetID)
	{
		const int32 Removed = Items.RemoveAll([&NetID](const FUnitReplicationItem& Item) { return Item.NetID == NetID; });
		return Removed > 0;
	}

	bool NetDeltaSerialize(FNetDeltaSerializeInfo& DeltaParms)
	{
		return FFastArraySerializer::FastArrayDeltaSerialize<FUnitReplicationItem, FUnitReplicationArray>(Items, DeltaParms, *this);
	}
};

template<>
struct TStructOpsTypeTraits<FUnitReplicationArray> : public TStructOpsTypeTraitsBase2<FUnitReplicationArray>
{
	enum { WithNetDeltaSerializer = true };
};
