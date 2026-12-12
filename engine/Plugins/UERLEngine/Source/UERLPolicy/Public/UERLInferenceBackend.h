#pragma once

#include "CoreMinimal.h"

class FUERLPolicyArtifact;
class UNNEModelData;

/**
 * Backend-agnostic inference interface isolating UERLPolicy from concrete runtimes
 * (such as NNERuntimeORT CPU/GPU, TensorRT, or in-memory test mocks).
 */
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
