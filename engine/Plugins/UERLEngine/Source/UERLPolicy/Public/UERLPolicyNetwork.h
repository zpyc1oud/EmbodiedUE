#pragma once

#include "CoreMinimal.h"
#include "Templates/UniquePtr.h"
#include "UERLInferenceBackend.h"
#include "UERLPolicyArtifact.h"

class UNNEModelData;

inline constexpr TCHAR GUERLPolicyNneRuntimeName[] = TEXT("NNERuntimeORTCpu");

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

	bool Build(
		const FUERLPolicyArtifact& Artifact,
		FString& OutError,
		UNNEModelData* CookedModelData = nullptr);

	bool Evaluate(
		TConstArrayView<float> Frame,
		TArray<float>& OutPolicyAction,
		TArray<float>& OutActuatorTargets,
		FString& OutError) const;
	int32 PolicyActionWidth() const;
	int32 ActuatorTargetsWidth() const;

	int32 InputWidth() const;
	int32 OutputWidth() const;
	bool IsBuilt() const;

	void Reset();

private:
	TUniquePtr<IUERLInferenceBackend> Backend;
};
