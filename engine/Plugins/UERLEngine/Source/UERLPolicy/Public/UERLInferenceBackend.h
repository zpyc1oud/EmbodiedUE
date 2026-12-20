#pragma once

#include "CoreMinimal.h"

class FUERLPolicyArtifact;
class UNNEModelData;

class UERLPOLICY_API IUERLInferenceBackend
{
public:
	virtual ~IUERLInferenceBackend() = default;

	virtual bool Build(
		const FUERLPolicyArtifact& Artifact,
		FString& OutError,
		UNNEModelData* CookedModelData = nullptr) = 0;
	virtual bool Evaluate(TConstArrayView<float> Observation, TArray<float>& OutAction, FString& OutError) const = 0;
	virtual int32 InputWidth() const = 0;
	virtual int32 OutputWidth() const = 0;
	virtual bool IsBuilt() const = 0;
	virtual void Reset() = 0;
};
