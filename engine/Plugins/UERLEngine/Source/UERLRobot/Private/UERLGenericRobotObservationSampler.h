#pragma once

#include "CoreMinimal.h"
#include "UERLPhysicsTypes.h"
#include "UERLRobotObservationPlan.h"
#include "UERLProvider.h"

class AActor;
class FUERLNamedStateWriter;
class USkeletalMeshComponent;
struct FBodyInstance;
struct FUERLBatchFieldBinding;

/**
 * Slot-local read-only inputs for one observation sample.
 * All physics state, contacts, and terrain hits are pre-populated on the game
 * thread before WriteGenericRobotObservationBatch runs in ParallelFor.
 */
struct FUERLRobotObservationSlotView
{
	USkeletalMeshComponent* Component = nullptr;
	AActor* Owner = nullptr;
	const TArray<FBodyInstance*>* BodyInstances = nullptr;
	FVector Origin = FVector::ZeroVector;
	FQuat GroundRotation = FQuat::Identity;
	/** Observation reference rotation; direct deployment uses world Up (identity). */
	FQuat ObservationRotation = FQuat::Identity;
	EUERLTerrainQueryPurpose TerrainQueryPurpose = EUERLTerrainQueryPurpose::TrainingOwned;
	/** Canonical root body transform in Slot space (for fallback root pose recovery). */
	FTransform RootCanonicalSlotTransform = FTransform::Identity;
	TArray<float>* TerrainHeightValues = nullptr;
	TArray<FVector>* TerrainHeightWorldHits = nullptr;
	TArray<uint8>* TerrainHeightHitValid = nullptr;
	TArray<FVector>* GroundClearanceWorldHits = nullptr;
	TArray<uint8>* GroundClearanceHitValid = nullptr;
	int32 SlotIndex = INDEX_NONE;
	const FUERLPhysicsState* PhysicsState = nullptr;
	const FUERLPhysicsContacts* PhysicsContacts = nullptr;
};

/** Metadata mapping a batched terrain ray slice back into a slot's observation caches. */
struct FUERLSlotTerrainRaySlice
{
	int32 SlotId = INDEX_NONE;
	int32 RayStart = 0;
	int32 RayCount = 0;
};

/** Recover the observed world transform (UE cm) for one body from FUERLPhysicsState. */
UERLROBOT_API FTransform ObserveGenericRobotBodyWorldTransform(
	const FUERLRobotObservationSlotView& Slot,
	const FUERLRobotTopology& Topology,
	int32 BodyIndex);

/**
 * Build one batched SI terrain raycast request on the game thread covering every
 * GroundClearance and TerrainHeight entry in Plan across SlotIds.
 */
UERLROBOT_API bool BuildGenericRobotTerrainQueryBatch(
	TConstArrayView<int32> SlotIds,
	TConstArrayView<FUERLRobotObservationSlotView> SlotViews,
	const FUERLRobotTopology& Topology,
	TConstArrayView<FUERLRobotObservationPlanEntry> Plan,
	FUERLTerrainQueryBatchRequest& OutRequest,
	TArray<FUERLSlotTerrainRaySlice>& OutSlices);

/**
 * Apply batched SI terrain raycast results back into each slot's cm hit caches
 * on the game thread before ParallelFor observation writing.
 */
UERLROBOT_API void ApplyGenericRobotTerrainQueryBatchResult(
	TConstArrayView<FUERLRobotObservationSlotView> SlotViews,
	const FUERLRobotTopology& Topology,
	TConstArrayView<FUERLRobotObservationPlanEntry> Plan,
	TConstArrayView<FUERLSlotTerrainRaySlice> Slices,
	const FUERLTerrainQueryBatchResult& Result);

/**
 * Write every planned observation for one Slot purely from pre-read backend
 * state, contacts, and terrain caches (thread-safe, zero UWorld/Chaos calls).
 */
UERLROBOT_API bool WriteGenericRobotObservationFields(
	int32 SlotId,
	const FUERLRobotObservationSlotView& Slot,
	const FUERLRobotTopology& Topology,
	TConstArrayView<FUERLRobotObservationPlanEntry> Plan,
	FUERLNamedStateWriter& Writer,
	FString& OutError,
	TConstArrayView<const FUERLBatchFieldBinding*> PlanBindings = {});

/** Batch-write observations for a contiguous slice of unique Slots purely from memory. */
UERLROBOT_API bool WriteGenericRobotObservationBatch(
	TConstArrayView<int32> SlotIds,
	TConstArrayView<FUERLRobotObservationSlotView> SlotViews,
	const FUERLRobotTopology& Topology,
	TConstArrayView<FUERLRobotObservationPlanEntry> Plan,
	FUERLNamedStateWriter& Writer,
	FString& OutError,
	TConstArrayView<const FUERLBatchFieldBinding*> PlanBindings = {});
