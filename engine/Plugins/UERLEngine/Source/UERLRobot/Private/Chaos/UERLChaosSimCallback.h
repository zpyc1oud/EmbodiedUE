#pragma once

#include "CoreMinimal.h"
#include "Templates/UniquePtr.h"
#include "UERLPhysicsSnapshot.h"
#include "UERLPhysicsTypes.h"

class UWorld;
struct FUERLChaosSlotCache;

/**
 * Game-thread host for the single solver-wide Chaos simulation callback.
 *
 * Owns one Chaos::TSimCallbackObject per bound UWorld solver:
 * - OnPreSimulate_Internal: applies all slots' revolute angular drives and
 *   explicit effort/prismatic actuators on the physics thread before every substep.
 * - OnPostSolve_Internal: samples real Chaos contact impulses on the final
 *   completed solver step and publishes the aligned solver clock through FSimCallbackOutput.
 */
class FUERLChaosSimCallbackHost final
{
public:
	FUERLChaosSimCallbackHost();
	~FUERLChaosSimCallbackHost();

	FUERLChaosSimCallbackHost(const FUERLChaosSimCallbackHost&) = delete;
	FUERLChaosSimCallbackHost& operator=(const FUERLChaosSimCallbackHost&) = delete;

	bool Register(
		UWorld& World,
		const FUERLPhysicsModel& Model,
		TConstArrayView<FUERLChaosSlotCache> Slots,
		FString& OutError);

	bool UpdateTopology(
		UWorld& World,
		const FUERLPhysicsModel& Model,
		TConstArrayView<FUERLChaosSlotCache> Slots,
		FString& OutError);

	void Unregister();
	bool IsRegistered() const;

	void PublishControl(
		TConstArrayView<FUERLChaosSlotCache> Slots,
		int32 TargetsPerSlot,
		bool bTorqueScalesChanged);

	void MarkSlotsReset(
		TConstArrayView<int32> ResetSlotIndices,
		TConstArrayView<FUERLChaosSlotCache> Slots);

	void InvalidateSlots(TConstArrayView<int32> InvalidatedSlotIndices);

	bool ReadCompletedClock(FUERLSolverClockSnapshot& OutClock) const;

	void ReadLatestJointTorques(
		TConstArrayView<int32> SlotIndices,
		TArray<float>& OutJointAppliedTorque) const;

	bool ConsumeContacts(
		TConstArrayView<int32> SlotIndices,
		double FallbackStepSeconds,
		TArray<FUERLChaosSlotCache>& Slots,
		FUERLPhysicsContacts& OutContacts,
		FString& OutError);

private:
	class FImpl;
	TUniquePtr<FImpl> Impl;
};
