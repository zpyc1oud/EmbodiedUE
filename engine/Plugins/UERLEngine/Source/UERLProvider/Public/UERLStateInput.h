#pragma once

#include "UERLInputProvider.h"

class UERLPROVIDER_API FUERLStateInputFactory final : public IUERLInputFactory
{
public:
	explicit FUERLStateInputFactory(TArray<FUERLFieldDescriptor> InFields);
	FString GetId() const override { return TEXT("uerl.state"); }
	int32 GetVersion() const override { return 1; }
	bool Validate(const FUERLInputSpec& Spec, FUERLInputSpec& OutEffectiveSpec,
		TArray<FUERLFieldDescriptor>& OutFields, FString& OutError) const override;
	TUniquePtr<IUERLInputProvider> Create(const FUERLInputSpec& EffectiveSpec) const override;
private:
	TArray<FUERLFieldDescriptor> Fields;
};
