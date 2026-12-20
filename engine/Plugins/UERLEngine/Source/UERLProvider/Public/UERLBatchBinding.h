#pragma once

#include "CoreMinimal.h"
#include "UERLBatchStaging.h"

class UERLPROVIDER_API FUERLBatchBinding
{
public:
	bool Compile(
		const FUERLBatchSchema& Schema,
		const TArray<FUERLFieldDescriptor>& AvailableActions,
		const TArray<FUERLFieldDescriptor>& AvailableStates,
		FString& OutError);
	void Reset();

	const FUERLBatchFieldBinding* FindAction(FName Name) const { return Actions.Find(Name); }
	const FUERLBatchFieldBinding* FindState(FName Name) const { return States.Find(Name); }
	int32 ActionWidth() const { return CompiledActionWidth; }
	int32 StateWidth() const { return CompiledStateWidth; }
	bool IsCompiled() const { return bCompiled; }

private:
	TMap<FName, FUERLBatchFieldBinding> Actions;
	TMap<FName, FUERLBatchFieldBinding> States;
	int32 CompiledActionWidth = 0;
	int32 CompiledStateWidth = 0;
	bool bCompiled = false;
};

class UERLPROVIDER_API FUERLNamedActionReader
{
public:
	FUERLNamedActionReader(const FUERLBatchBinding& InBinding, FUERLConstBatchView InView)
		: Binding(InBinding), View(InView) {}

	int32 NumRows() const { return View.NumRows; }
	const FUERLBatchFieldBinding* ResolveAction(FName Field) const { return Binding.FindAction(Field); }
	bool ReadVector(int32 Row, const FUERLBatchFieldBinding& FieldBinding, TArrayView<float> OutValues) const;
	bool ReadScalar(int32 Row, const FUERLBatchFieldBinding& FieldBinding, float& OutValue) const;
	bool ReadVector(int32 Row, FName Field, TArrayView<float> OutValues) const;
	bool ReadScalar(int32 Row, FName Field, float& OutValue) const;

private:
	const FUERLBatchBinding& Binding;
	FUERLConstBatchView View;
};

class UERLPROVIDER_API FUERLNamedStateWriter
{
public:
	FUERLNamedStateWriter(const FUERLBatchBinding& InBinding, FUERLMutableBatchView InView)
		: Binding(InBinding), View(InView) {}

	int32 NumRows() const { return View.NumRows; }
	int32 NumColumns() const { return View.NumColumns; }
	const FUERLBatchFieldBinding* ResolveState(FName Field) const { return Binding.FindState(Field); }
	bool WriteVector(int32 Row, const FUERLBatchFieldBinding& FieldBinding, TConstArrayView<float> Values);
	bool WriteScalar(int32 Row, const FUERLBatchFieldBinding& FieldBinding, float Value);
	bool WriteVector(int32 Row, FName Field, TConstArrayView<float> Values);
	bool WriteScalar(int32 Row, FName Field, float Value);
	void FillRows(const TArray<int32>& Rows, float Value);
	void FillAll(float Value);

private:
	const FUERLBatchBinding& Binding;
	FUERLMutableBatchView View;
};
