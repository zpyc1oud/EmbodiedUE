#pragma once

#include "CoreMinimal.h"
#include "UERLPlan.h"

struct FUERLPlanOpContext
{
	TArray<TConstArrayView<float>> Inputs;
	TArrayView<float> Output;
	const FUERLPlanParams* Params = nullptr;
};

struct FUERLPlanOperator
{
	FName Name;
	int32 Arity = 0;
	int32 (*OutputWidth)(TConstArrayView<int32> InputWidths, const FUERLPlanParams& Params) = nullptr;
	void (*Evaluate)(const FUERLPlanOpContext& Context) = nullptr;
};

UERLPOLICY_API void RegisterPlanOperator(const FUERLPlanOperator& Operator);
UERLPOLICY_API const FUERLPlanOperator* FindPlanOperator(FName Name);

UERLPOLICY_API void RegisterBuiltinPlanOperators();
