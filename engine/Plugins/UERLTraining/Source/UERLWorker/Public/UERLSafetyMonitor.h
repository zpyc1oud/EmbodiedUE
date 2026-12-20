#pragma once

#include "CoreMinimal.h"
#include "UERLBridgeTypes.h"
#include "UERLProvider.h"

class UERLWORKER_API FUERLSafetyMonitor
{
public:
	void Initialize(int32 NumSlots, int32 StateWidth);
	void Reset();

	bool AcceptInitial(
		FUERLMutableBatchView States,
		const TArray<EUERLSlotFaultCode>& ProviderFaults,
		FUERLFaultBatchView Faults,
		FString& OutError);

	bool SanitizeTransition(
		FUERLMutableBatchView States,
		const TArray<EUERLSlotFaultCode>& ProviderFaults,
		FUERLFaultBatchView Faults,
		FString& OutError);

	bool AcceptReset(
		FUERLMutableBatchView States,
		const TArray<int32>& ResetSlots,
		const TArray<EUERLSlotFaultCode>& ProviderFaults,
		FUERLFaultBatchView Faults,
		FString& OutError);

private:
	bool IsFiniteRow(FUERLMutableBatchView States, int32 Row) const;
	void SaveRow(FUERLMutableBatchView States, int32 Row);
	void RestoreRow(FUERLMutableBatchView States, int32 Row) const;

	int32 NumSlots = 0;
	int32 StateWidth = 0;
	TArray<float> LastValidStates;
	TArray<uint8> HasLastValid;
};
