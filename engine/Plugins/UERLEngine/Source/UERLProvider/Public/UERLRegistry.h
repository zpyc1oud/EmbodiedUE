#pragma once

#include "CoreMinimal.h"
#include "HAL/CriticalSection.h"
#include "UERLProvider.h"

class UERLPROVIDER_API FUERLEnvironmentRegistry
{
public:
	static FUERLEnvironmentRegistry& Get();

	bool RegisterFactory(const TSharedRef<IUERLEnvironmentFactory>& Factory, FString& OutError);
	void UnregisterFactory(FName Id);
	TSharedPtr<IUERLEnvironmentFactory> Resolve(FName Id, FString& OutError) const;
	TArray<FUERLEnvironmentDescriptor> ListDescriptors() const;

private:
	mutable FRWLock Lock;
	TMap<FName, TSharedPtr<IUERLEnvironmentFactory>> Factories;
};

class UERLPROVIDER_API FUERLRobotRegistry
{
public:
	static FUERLRobotRegistry& Get();

	bool RegisterFactory(const TSharedRef<IUERLRobotFactory>& Factory, FString& OutError);
	void UnregisterFactory(FName Id);
	TSharedPtr<IUERLRobotFactory> Resolve(FName Id, FString& OutError) const;
	TArray<FUERLRobotDescriptor> ListDescriptors() const;

private:
	mutable FRWLock Lock;
	TMap<FName, TSharedPtr<IUERLRobotFactory>> Factories;
};
