#pragma once

#include "CoreMinimal.h"
#include "Templates/UniquePtr.h"
#include "UERLInferenceBackend.h"
#include "UERLPolicyArtifact.h"

class UNNEModelData;

/** Preferred CPU runtime: formal NNE ORT plugin (loads RSL-RL ONNX). */
inline constexpr TCHAR GUERLPolicyNneRuntimeName[] = TEXT("NNERuntimeORTCpu");

/**
 * Load an ONNX policy from a .uerlpol artifact and evaluate it through an
 * abstracted IUERLInferenceBackend (defaulting to NNERuntimeORTCpu).
 *
 * Input/output widths come from the model tensor descriptors — never from
 * config constants. Observation normalization lives inside the ONNX graph;
 * this type must not normalize again.
 */
class UERLPOLICY_API FUERLPolicyNetwork
{
public:
	FUERLPolicyNetwork();
	explicit FUERLPolicyNetwork(TUniquePtr<IUERLInferenceBackend> InBackend);
	~FUERLPolicyNetwork();

	FUERLPolicyNetwork(FUERLPolicyNetwork&&) noexcept;
	FUERLPolicyNetwork& operator=(FUERLPolicyNetwork&&) noexcept;
	FUERLPolicyNetwork(const FUERLPolicyNetwork&) = delete;
	FUERLPolicyNetwork& operator=(const FUERLPolicyNetwork&) = delete;

	/**
	 * Create a backend model instance using pre-cooked UNNEModelData when provided,
	 * falling back to the artifact's ONNX bytes in editor builds when null.
	 */
	bool Build(
		const FUERLPolicyArtifact& Artifact,
		FString& OutError,
		UNNEModelData* CookedModelData = nullptr);

	/** Single inference. Observation must already be the plan-produced vector. */
	bool Evaluate(TConstArrayView<float> Observation, TArray<float>& OutAction, FString& OutError) const;

	int32 InputWidth() const;
	int32 OutputWidth() const;
	bool IsBuilt() const;

	void Reset();

private:
	TUniquePtr<IUERLInferenceBackend> Backend;
};
