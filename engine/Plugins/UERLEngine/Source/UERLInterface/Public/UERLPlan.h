#pragma once

#include "CoreMinimal.h"

class FJsonObject;

struct FUERLPlanParams
{
	TMap<FName, double> Scalars;
	TMap<FName, TArray<double>> Vectors;
	TMap<FName, FString> Strings;

	void Reset()
	{
		Scalars.Reset();
		Vectors.Reset();
		Strings.Reset();
	}
};

struct FUERLPlanOp
{
	FName Op;
	TArray<FName> InputNames;
	FName OutputName;
	int32 Width = 0;
	FUERLPlanParams Params;
};

struct FUERLObservationPlan
{
	int32 PlanVersion = 1;
	TArray<FName> StateRequirements;
	TArray<FUERLPlanOp> Ops;
	TMap<FName, TArray<FName>> Groups;
	TMap<FName, int32> GroupWidths;

	UERLINTERFACE_API void Reset();
	UERLINTERFACE_API bool ParseJson(const TSharedRef<FJsonObject>& Json, FString& OutError);
	UERLINTERFACE_API bool Validate(FString& OutError) const;
};

struct FUERLActionPlan
{
	int32 PlanVersion = 1;
	TArray<FUERLPlanOp> Ops;
	TArray<FName> CommandFields;
	int32 PolicyWidth = 0;

	UERLINTERFACE_API void Reset();
	UERLINTERFACE_API bool ParseJson(const TSharedRef<FJsonObject>& Json, FString& OutError);
	UERLINTERFACE_API bool Validate(FString& OutError) const;
};
