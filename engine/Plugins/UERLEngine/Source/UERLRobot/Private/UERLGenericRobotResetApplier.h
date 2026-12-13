#pragma once

#include "CoreMinimal.h"
#include "UERLGenericRobotAssetLoader.h"
#include "UERLInterfaceTypes.h"
#include "UERLPhysicsTypes.h"

class AActor;
class USkeletalMeshComponent;

/**
 * Mutable Slot handles for one reset pass. The provider owns Slot storage; the
 * reset planner computes pure kinematic body targets without mutating Chaos.
 */
struct FUERLRobotResetSlotRef
{
	AActor* Owner = nullptr;
	USkeletalMeshComponent* Component = nullptr;
	const TArray<int32>* ConstraintIndices = nullptr;
	FVector* Origin = nullptr;
	FQuat* GroundRotation = nullptr;
	const TArray<FUERLGenericRobotCanonicalBody>* CanonicalBodies = nullptr;
	TArray<float>* Targets = nullptr;
	bool* bTerrainBoundary = nullptr;
	bool bPreserveOwnerTransform = false;
};

struct FUERLStagedSlotResetCommit
{
	int32 SlotId = INDEX_NONE;
	FVector NewOrigin = FVector::ZeroVector;
	FQuat NewGroundRotation = FQuat::Identity;
	TArray<float> NewTargets;
};

/**
 * Validate a Reset batch and compute per-slot kinematic body targets into OutBatch
 * and staged provider metadata into OutStagedCommits without mutating Slot state
 * before IUERLPhysicsBackend::ResetSlots() succeeds.
 */
UERLROBOT_API bool BuildGenericRobotResetBatch(
	TArrayView<FUERLRobotResetSlotRef> Slots,
	const FUERLRobotTopology& Topology,
	TConstArrayView<int32> ParentBodyIndices,
	TConstArrayView<FUERLActuatorConfig> Actuators,
	TConstArrayView<FUERLResetBinding> ResetBindings,
	const FUERLResetBatch& Reset,
	FUERLSlotResetBatch& OutBatch,
	TArray<FUERLStagedSlotResetCommit>& OutStagedCommits,
	FString& OutError);
