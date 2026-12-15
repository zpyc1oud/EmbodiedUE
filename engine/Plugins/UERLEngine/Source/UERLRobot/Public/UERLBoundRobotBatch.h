#pragma once

#include "CoreMinimal.h"
#include "Templates/UniquePtr.h"
#include "UERLPhysicsSnapshot.h"
#include "UERLPhysicsTypes.h"

class UWorld;

/**
 * Concrete bound Chaos batch for synchronized robot slots.
 * Owns slot leases, sim callback lifetime, direct target buffers,
 * and the latest published SI physics frame.
 */
class UERLROBOT_API FUERLBoundRobotBatch final
{
public:
	explicit FUERLBoundRobotBatch(UWorld* InWorld = nullptr);
	~FUERLBoundRobotBatch();

	FUERLBoundRobotBatch(const FUERLBoundRobotBatch&) = delete;
	FUERLBoundRobotBatch& operator=(const FUERLBoundRobotBatch&) = delete;
	FUERLBoundRobotBatch(FUERLBoundRobotBatch&&) noexcept;
	FUERLBoundRobotBatch& operator=(FUERLBoundRobotBatch&&) noexcept;

	bool Bind(
		UWorld& World,
		const FUERLCompiledRobotModel& Model,
		TConstArrayView<FUERLSlotRuntimeBinding> Bindings,
		FString& OutError);
	void Unbind();

	bool IsBound() const;
	bool IsLiveBindingValid() const;

	bool UpdateModel(
		EUERLPhysicsModelFlags Flags,
		const FUERLCompiledRobotModel& Model,
		FString& OutError);

	bool WriteTargets(
		TConstArrayView<float> FlatTargets,
		TConstArrayView<int32> DirtySlotIndices,
		FString& OutError);

	bool SetTorqueScales(
		TConstArrayView<float> SlotTorqueScales,
		TConstArrayView<int32> DirtySlotIndices,
		FString& OutError);

	bool ApplyRootDeltaVelocity(
		TConstArrayView<int32> SlotIndices,
		TConstArrayView<FVector> WorldVelocityDeltasMetersPerSec,
		FString& OutError);

	bool SetSlotFriction(
		TConstArrayView<int32> SlotIndices,
		TConstArrayView<float> StaticFrictions,
		TConstArrayView<float> DynamicFrictions,
		FString& OutError,
		TConstArrayView<float> Restitutions = {});

	bool ResetSlots(
		const FUERLSlotResetBatch& Batch,
		FString& OutError);

	bool CaptureState(
		TConstArrayView<int32> SlotIndices,
		FString& OutError);

	bool SampleContacts(
		TConstArrayView<int32> SlotIndices,
		double SolverStepSeconds,
		FString& OutError);

	void ClearContacts();

	const FUERLPhysicsFrame& LatestFrame() const;

	bool QueryBatchTerrain(
		const FUERLTerrainQueryBatchRequest& Request,
		FUERLTerrainQueryBatchResult& OutResult,
		FString& OutError) const;

	bool ReadStepClock(
		FUERLSolverClockSnapshot& OutClock,
		FString& OutError) const;

private:
	class FImpl;
	TUniquePtr<FImpl> Impl;
};
