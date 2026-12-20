#pragma once

#include "CoreMinimal.h"
#include "HAL/CriticalSection.h"
#include "UERLProvider.h"
#include "UERLInputContract.h"

class USkeletalMeshComponent;

struct FUERLInputSampleStamp
{
	int64 Sequence = 0;
	int64 ResetGeneration = 0;
	double SolverTimeSeconds = 0.0;
};

struct FUERLInputStateReader
{
	FUERLFieldDescriptor Field;
	TFunction<bool(FUERLInputSampleStamp&, TConstArrayView<float>&, FString&)> Read;
};

struct FUERLInputSlotBinding
{
	FUERLSlotContext Slot;
	TWeakObjectPtr<UWorld> World;
	TWeakObjectPtr<USkeletalMeshComponent> Robot;
	TMap<FString, TFunction<bool(FTransform&, FString&)>> TransformReaders;
	TMap<FString, TArray<TWeakObjectPtr<AActor>>> SceneBindings;
	TMap<FName, FUERLInputStateReader> StateReaders;
};

class UERLPROVIDER_API IUERLInputProvider
{
public:
	virtual ~IUERLInputProvider() = default;
	virtual bool Bind(TConstArrayView<FUERLInputSlotBinding> Slots, FString& OutError) = 0;
	virtual bool Sample(int32 SlotId, const FUERLInputSampleStamp& Stamp,
		TArrayView<float> OutValues, FString& OutError) = 0;
	virtual bool Reset(TConstArrayView<int32> SlotIds, FString& OutError) = 0;
	virtual void Release() = 0;
};

class UERLPROVIDER_API IUERLInputFactory
{
public:
	virtual ~IUERLInputFactory() = default;
	virtual FString GetId() const = 0;
	virtual int32 GetVersion() const = 0;
	virtual bool Validate(const FUERLInputSpec& Spec, FUERLInputSpec& OutEffectiveSpec,
		TArray<FUERLFieldDescriptor>& OutFields, FString& OutError) const = 0;
	virtual TUniquePtr<IUERLInputProvider> Create(const FUERLInputSpec& EffectiveSpec) const = 0;
};

class UERLPROVIDER_API FUERLInputRegistry
{
public:
	static FUERLInputRegistry& Get();
	bool RegisterFactory(const TSharedRef<IUERLInputFactory>& Factory, FString& OutError);
	void UnregisterFactory(const FString& Id, int32 Version);
	TSharedPtr<IUERLInputFactory> Resolve(const FString& Id, int32 Version, FString& OutError) const;
private:
	mutable FRWLock Lock;
	TMap<FString, TMap<int32, TSharedPtr<IUERLInputFactory>>> Factories;
};

class UERLPROVIDER_API FUERLCompiledInputSet
{
public:
	FUERLCompiledInputSet() = default;
	FUERLCompiledInputSet(const FUERLCompiledInputSet&) = delete;
	FUERLCompiledInputSet& operator=(const FUERLCompiledInputSet&) = delete;
	~FUERLCompiledInputSet();
	bool Bind(const FUERLInputRegistry& Registry, TConstArrayView<FUERLInputSpec> Specs,
		TConstArrayView<FUERLInputSlotBinding> Slots, FString& OutError);
	bool Sample(int32 SlotId, const FUERLInputSampleStamp& Stamp,
		TConstArrayView<float>& OutValues, FString& OutError);
	bool Reset(TConstArrayView<int32> SlotIds, FString& OutError);
	int64 GetResetGeneration(int32 SlotId) const;
	const TArray<FUERLFieldDescriptor>& GetFields() const { return Fields; }
	TArray<FUERLInputSpec> GetEffectiveSpecs() const;
	void Release();
private:
	struct FCompiledProvider
	{
		FUERLInputSpec Spec;
		TSharedPtr<IUERLInputFactory> Factory;
		TUniquePtr<IUERLInputProvider> Instance;
		int32 Offset = 0;
		int32 Width = 0;
	};
	struct FSlotCache
	{
		TArray<float> Values;
		FUERLInputSampleStamp Stamp;
		int64 Generation = 0;
		bool bPublished = false;
		bool bFaulted = false;
	};
	TArray<FCompiledProvider> Providers;
	TArray<FUERLFieldDescriptor> Fields;
	TMap<int32, FSlotCache> Slots;
	bool bBound = false;
};
