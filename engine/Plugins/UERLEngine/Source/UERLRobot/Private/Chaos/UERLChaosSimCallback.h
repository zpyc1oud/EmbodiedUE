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
