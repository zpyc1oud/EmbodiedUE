#pragma once

#include "CoreMinimal.h"
#include "Templates/UniquePtr.h"
#include "UERLPhysicsSnapshot.h"
#include "UERLPhysicsTypes.h"

class UWorld;
struct FUERLChaosSlotCache;

class FUERLChaosSimCallbackHost final
{
public:
	FUERLChaosSimCallbackHost();
	~FUERLChaosSimCallbackHost();

	FUERLChaosSimCallbackHost(const FUERLChaosSimCallbackHost&) = delete;
	FUERLChaosSimCallbackHost& operator=(const FUERLChaosSimCallbackHost&) = delete;

	bool Register(
		UWorld& World,
		const FUERLCompiledRobotModel& Model,
		TConstArrayView<FUERLChaosSlotCache> Slots,
		TConstArrayView<float> FlatTargets,
		TConstArrayView<float> FlatTorqueScales,
		FString& OutError);

	bool UpdateTopology(
		UWorld& World,
		const FUERLCompiledRobotModel& Model,
		TConstArrayView<FUERLChaosSlotCache> Slots,
		TConstArrayView<float> FlatTargets,
		TConstArrayView<float> FlatTorqueScales,
		FString& OutError);

	void Unregister();
	bool IsRegistered() const;

	void PublishTargets(TConstArrayView<float> FlatTargets);
	void PublishTorqueScales(TConstArrayView<float> SlotTorqueScales);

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
		TConstArrayView<FUERLChaosSlotCache> Slots,
		FUERLPhysicsContacts& OutContacts,
		FString& OutError);

private:
	class FImpl;
	TUniquePtr<FImpl> Impl;
};
