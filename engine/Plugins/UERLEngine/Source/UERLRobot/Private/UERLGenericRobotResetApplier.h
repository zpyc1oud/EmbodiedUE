#pragma once

#include "CoreMinimal.h"
#include "UERLGenericRobotAssetLoader.h"
#include "UERLInterfaceTypes.h"
#include "UERLPhysicsTypes.h"

class AActor;
class USkeletalMeshComponent;

struct FUERLRobotResetSlotRef
{
	AActor* Owner = nullptr;
	USkeletalMeshComponent* Component = nullptr;
	const TArray<int32>* ConstraintIndices = nullptr;
	const TArray<FUERLGenericRobotCanonicalBody>* CanonicalBodies = nullptr;
	bool bPreserveOwnerTransform = false;
};

struct FUERLStagedSlotResetCommit
{
	int32 SlotId = INDEX_NONE;
	FVector NewOrigin = FVector::ZeroVector;
	FQuat NewGroundRotation = FQuat::Identity;
	TArray<float> NewTargets;
};

UERLROBOT_API bool BuildGenericRobotResetBatch(
	TConstArrayView<FUERLRobotResetSlotRef> Slots,
	const FUERLRobotTopology& Topology,
	TConstArrayView<int32> ParentBodyIndices,
	TConstArrayView<FUERLActuatorConfig> Actuators,
	TConstArrayView<FUERLResetBinding> ResetBindings,
	const FUERLResetBatch& Reset,
	FUERLSlotResetBatch& OutBatch,
	TArray<FUERLStagedSlotResetCommit>& OutStagedCommits,
	FString& OutError);
