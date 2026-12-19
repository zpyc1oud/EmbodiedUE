#pragma once

#include "CoreMinimal.h"
#include "UERLPhysicsTypes.h"
#include "UERLRobotObservationPlan.h"
#include "UERLProvider.h"

class AActor;
class FUERLNamedStateWriter;
class USkeletalMeshComponent;
struct FUERLBatchFieldBinding;

struct FUERLRobotObservationSlotView
{
	USkeletalMeshComponent* Component = nullptr;
	FVector Origin = FVector::ZeroVector;
	FQuat GroundRotation = FQuat::Identity;
	FQuat ObservationRotation = FQuat::Identity;
	EUERLTerrainQueryPurpose TerrainQueryPurpose = EUERLTerrainQueryPurpose::TrainingOwned;
	bool bAtlas = false;
	TArray<float>* TerrainHeightValues = nullptr;
	TArray<FVector>* TerrainHeightWorldHits = nullptr;
	TArray<uint8>* TerrainHeightHitValid = nullptr;
	TArray<FVector>* GroundClearanceWorldHits = nullptr;
	TArray<uint8>* GroundClearanceHitValid = nullptr;
	int32 SlotIndex = INDEX_NONE;
	const FUERLPhysicsState* PhysicsState = nullptr;
	const FUERLPhysicsContacts* PhysicsContacts = nullptr;
};

struct FUERLSlotTerrainRaySlice
{
	int32 SlotId = INDEX_NONE;
	int32 RayStart = 0;
	int32 RayCount = 0;
};

UERLROBOT_API FTransform ObserveGenericRobotBodyWorldTransform(
	const FUERLRobotObservationSlotView& Slot,
	const FUERLRobotTopology& Topology,
	int32 BodyIndex);

UERLROBOT_API bool BuildGenericRobotTerrainQueryBatch(
	TConstArrayView<int32> SlotIds,
	TConstArrayView<FUERLRobotObservationSlotView> SlotViews,
	const FUERLRobotTopology& Topology,
	TConstArrayView<FUERLRobotObservationPlanEntry> Plan,
	FUERLTerrainQueryBatchRequest& OutRequest,
	TArray<FUERLSlotTerrainRaySlice>& OutSlices);

UERLROBOT_API void ApplyGenericRobotTerrainQueryBatchResult(
	TConstArrayView<FUERLRobotObservationSlotView> SlotViews,
	const FUERLRobotTopology& Topology,
	TConstArrayView<FUERLRobotObservationPlanEntry> Plan,
	TConstArrayView<FUERLSlotTerrainRaySlice> Slices,
	const FUERLTerrainQueryBatchResult& Result);

UERLROBOT_API bool WriteGenericRobotObservationFields(
	int32 SlotId,
	const FUERLRobotObservationSlotView& Slot,
	const FUERLRobotTopology& Topology,
	TConstArrayView<FUERLRobotObservationPlanEntry> Plan,
	FUERLNamedStateWriter& Writer,
	FString& OutError,
	TConstArrayView<const FUERLBatchFieldBinding*> PlanBindings = {});

UERLROBOT_API bool WriteGenericRobotObservationBatch(
	TConstArrayView<int32> SlotIds,
	TConstArrayView<FUERLRobotObservationSlotView> SlotViews,
	const FUERLRobotTopology& Topology,
	TConstArrayView<FUERLRobotObservationPlanEntry> Plan,
	FUERLNamedStateWriter& Writer,
	FString& OutError,
	TConstArrayView<const FUERLBatchFieldBinding*> PlanBindings = {});
