#pragma once

#include "CoreMinimal.h"
#include "UERLInterfaceTypes.h"

struct FUERLBatchFieldBinding
{
	FUERLFieldDescriptor Field;
	int32 Column = INDEX_NONE;
};

struct FUERLBatchSchema
{
	TArray<FUERLBatchFieldBinding> ActionFields;
	TArray<FUERLBatchFieldBinding> StateFields;
	int32 ActionWidth = 0;
	int32 StateWidth = 0;
	int32 ResetWidth = 0;

	UERLINTERFACE_API bool IsValid() const;
};

struct FUERLConstBatchView
{
	const float* Data = nullptr;
	int32 NumRows = 0;
	int32 NumColumns = 0;

	bool IsValid() const { return Data && NumRows > 0 && NumColumns > 0; }
	float At(int32 Row, int32 Column) const
	{
		return Data[static_cast<int64>(Row) * NumColumns + Column];
	}
};

struct FUERLMutableBatchView
{
	float* Data = nullptr;
	int32 NumRows = 0;
	int32 NumColumns = 0;

	bool IsValid() const { return Data && NumRows > 0 && NumColumns > 0; }
	float& At(int32 Row, int32 Column) const
	{
		return Data[static_cast<int64>(Row) * NumColumns + Column];
	}
};