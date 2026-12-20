#pragma once

#include "CoreMinimal.h"
#include "UERLInterfaceTypes.h"
#include "UERLPlan.h"
#include "UERLPolicyOperators.h"

struct FUERLPlanInputs
{
	TConstArrayView<float> RawState;
	TMap<FName, TArray<float>> Commands;
	TConstArrayView<float> PreviousAction;
	TConstArrayView<float> PolicyAction;
	float ControlFrameDtSeconds = 0.0f;
	double EpisodeElapsedSeconds = -1.0;
};

class UERLPOLICY_API FUERLPlanRuntime
{
public:
	bool Compile(
		const FUERLObservationPlan& Plan,
		const TArray<FUERLFieldDescriptor>& AvailableState,
		FString& OutError);

	bool Compile(
		const FUERLObservationPlan& Plan,
		const TArray<FUERLFieldDescriptor>& AvailableState,
		const TMap<FName, int32>& AvailableCommands,
		FString& OutError);

	bool Compile(
		const FUERLActionPlan& Plan,
		const TMap<FName, int32>& AvailableCommands,
		FString& OutError);

	bool Execute(const FUERLPlanInputs& Inputs, TArray<float>& OutValues, FString& OutError);
	int32 OutputWidth() const;

	bool IsCompiled() const { return bCompiled; }
	void Reset();

private:
	enum class ESourceKind : uint8
	{
		None = 0,
		Select,
		Command,
		ControlFrameDt,
		PhaseClock,
		PreviousAction,
		PolicyAction,
	};

	struct FCompiledOp
	{
		const FUERLPlanOperator* Operator = nullptr;
		TArray<int32> InputSlots;
		int32 OutputSlot = INDEX_NONE;
		int32 Width = 0;
		FUERLPlanParams Params;
		int32 StateOffset = INDEX_NONE;
		bool bIsSource = false;
		ESourceKind SourceKind = ESourceKind::None;
		FName CommandChannel;
	};

	bool CompileOps(
		const TArray<FUERLPlanOp>& PlanOps,
		const TArray<FUERLFieldDescriptor>* AvailableState,
		const TMap<FName, int32>* AvailableCommandsForCommandOps,
		TMap<FName, int32>& OutSlotByName,
		FString& OutError);

	bool bCompiled = false;
	TArray<FCompiledOp> Ops;
	TArray<float> SlotBuffer;
	TArray<int32> SlotOffsets;
	TArray<int32> SlotWidths;
	TArray<int32> OutputSlots;
	int32 CachedOutputWidth = 0;
	int32 ExpectedRawStateWidth = 0;
};
