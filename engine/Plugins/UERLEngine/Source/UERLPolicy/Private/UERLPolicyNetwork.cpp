#include "UERLPolicyNetwork.h"

#include "NNE.h"
#include "NNEModelData.h"
#include "NNERuntimeCPU.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace
{
	bool PolicyNetworkFail(FString& OutError, const FString& Message)
	{
		OutError = Message;
		return false;
	}

	class FUERLNNEOrtInferenceBackend final : public IUERLInferenceBackend
	{
	public:
		bool Build(
			const FUERLPolicyArtifact& Artifact,
			FString& OutError,
			UNNEModelData* CookedModelData = nullptr) override
		{
			Reset();
			OutError.Reset();

			if (!IsValid(CookedModelData))
			{
				if (!Artifact.IsLoaded())
				{
					return PolicyNetworkFail(OutError, TEXT("policy artifact is not loaded"));
				}
				if (Artifact.OnnxBytes().Num() == 0)
				{
					return PolicyNetworkFail(OutError, TEXT("policy artifact ONNX segment is empty"));
				}
			}

			const TWeakInterfacePtr<INNERuntimeCPU> Runtime =
				UE::NNE::GetRuntime<INNERuntimeCPU>(GUERLPolicyNneRuntimeName);
			if (!Runtime.IsValid())
			{
				return PolicyNetworkFail(
					OutError,
					FString::Printf(
						TEXT("NNE CPU runtime '%s' is not registered; enable the NNERuntimeORT plugin"),
						GUERLPolicyNneRuntimeName));
			}

			TSharedPtr<UE::NNE::IModelCPU> Model;
			if (IsValid(CookedModelData))
			{
				Model = Runtime->CreateModelCPU(CookedModelData);
				if (!Model.IsValid())
				{
					return PolicyNetworkFail(
						OutError,
						FString::Printf(
							TEXT("NNE runtime '%s' failed to create a CPU model from cooked UNNEModelData '%s'"),
							GUERLPolicyNneRuntimeName,
							*CookedModelData->GetName()));
				}
			}
			else
			{
#if WITH_EDITOR
				const TConstArrayView<uint8> OnnxBytes = Artifact.OnnxBytes();
				const TStrongObjectPtr<UNNEModelData> TransientModelData(
					NewObject<UNNEModelData>(GetTransientPackageAsObject()));
				if (!TransientModelData.IsValid())
				{
					return PolicyNetworkFail(OutError, TEXT("failed to allocate UNNEModelData"));
				}

				TransientModelData->Init(
					TEXT("onnx"),
					TConstArrayView64<uint8>(OnnxBytes.GetData(), static_cast<int64>(OnnxBytes.Num())));

				const FString TargetRuntime(GUERLPolicyNneRuntimeName);
				TransientModelData->SetTargetRuntimes(MakeArrayView(&TargetRuntime, 1));

				Model = Runtime->CreateModelCPU(TransientModelData.Get());
				if (!Model.IsValid())
				{
					return PolicyNetworkFail(
						OutError,
						FString::Printf(
							TEXT("NNE runtime '%s' failed to create a CPU model from ONNX (%d bytes)"),
							GUERLPolicyNneRuntimeName,
							OnnxBytes.Num()));
				}
#else
				return PolicyNetworkFail(
					OutError,
					TEXT("cooked builds require pre-cooked UNNEModelData; raw ONNX runtime initialization is editor-only"));
#endif
			}

			ModelInstance = Model->CreateModelInstanceCPU();
			if (!ModelInstance.IsValid())
			{
				Reset();
				return PolicyNetworkFail(OutError, TEXT("NNE failed to create a CPU model instance"));
			}

			const TConstArrayView<UE::NNE::FTensorDesc> InputDescs = ModelInstance->GetInputTensorDescs();
			const TConstArrayView<UE::NNE::FTensorDesc> OutputDescs = ModelInstance->GetOutputTensorDescs();
			FString WidthError;
			if (InputDescs.Num() != 1 || !InputDescs[0].GetName().Equals(TEXT("frame"), ESearchCase::CaseSensitive) || OutputDescs.Num() != 2)
			{
				Reset();
				return PolicyNetworkFail(
					OutError,
					FString::Printf(
						TEXT("policy ONNX must have input 'frame' and 2 named outputs (got %d / %d)"),
						InputDescs.Num(),
						OutputDescs.Num()));
			}
			const int32 InWidth = FeatureWidthFromDesc(InputDescs[0], WidthError);
			if (InWidth <= 0)
			{
				Reset();
				return PolicyNetworkFail(OutError, WidthError.IsEmpty() ? TEXT("could not read frame width") : WidthError);
			}
			int32 ActionIdx = INDEX_NONE;
			int32 TargetsIdx = INDEX_NONE;
			int32 OutWidths[2] = {0, 0};
			for (int32 OutIdx = 0; OutIdx < 2; ++OutIdx)
			{
				OutWidths[OutIdx] = FeatureWidthFromDesc(OutputDescs[OutIdx], WidthError);
				if (OutWidths[OutIdx] <= 0)
				{
					Reset();
					return PolicyNetworkFail(OutError, WidthError.IsEmpty() ? TEXT("could not read output width") : WidthError);
				}
				const FString Name = OutputDescs[OutIdx].GetName();
				if (Name.Equals(TEXT("policy_action"), ESearchCase::CaseSensitive))
				{
					ActionIdx = OutIdx;
				}
				else if (Name.Equals(TEXT("actuator_targets"), ESearchCase::CaseSensitive))
				{
					TargetsIdx = OutIdx;
				}
			}
			if (ActionIdx == INDEX_NONE || TargetsIdx == INDEX_NONE)
			{
				Reset();
				return PolicyNetworkFail(OutError, TEXT("policy ONNX must name outputs 'policy_action' and 'actuator_targets'"));
			}
			TArray<UE::NNE::FTensorShape> InputShapes;
			InputShapes.Add(UE::NNE::FTensorShape::Make({1u, static_cast<uint32>(InWidth)}));
			if (ModelInstance->SetInputTensorShapes(InputShapes) != UE::NNE::IModelInstanceCPU::ESetInputTensorShapesStatus::Ok)
			{
				Reset();
				return PolicyNetworkFail(
					OutError,
					FString::Printf(TEXT("SetInputTensorShapes failed for frame width %d"), InWidth));
			}
			const TConstArrayView<UE::NNE::FTensorShape> ResolvedOutputs = ModelInstance->GetOutputTensorShapes();
			if (ResolvedOutputs.Num() != 2)
			{
				Reset();
				return PolicyNetworkFail(
					OutError,
					FString::Printf(TEXT("resolved output tensor count %d != 2"), ResolvedOutputs.Num()));
			}
			for (int32 OutIdx = 0; OutIdx < 2; ++OutIdx)
			{
				const UE::NNE::FTensorShape& ResolvedShape = ResolvedOutputs[OutIdx];
				const TConstArrayView<uint32> ResolvedDims = ResolvedShape.GetData();
				if (ResolvedDims.Num() != 2
					|| ResolvedDims[0] != 1u
					|| ResolvedDims[1] != static_cast<uint32>(OutWidths[OutIdx])
					|| ResolvedShape.Volume() != static_cast<uint64>(OutWidths[OutIdx]))
				{
					const FString ShapeError = FString::Printf(
						TEXT("resolved output tensor '%s' shape disagrees with expected [1, %d] float32 buffer"),
						*OutputDescs[OutIdx].GetName(),
						OutWidths[OutIdx]);
					Reset();
					return PolicyNetworkFail(OutError, ShapeError);
				}
			}
			PolicyActionOutIdx = ActionIdx;
			ActuatorTargetsOutIdx = TargetsIdx;
			CachedInputWidth = InWidth;
			CachedOutputWidth = OutWidths[ActionIdx];
			CachedTargetsWidth = OutWidths[TargetsIdx];
			InputScratch.SetNumUninitialized(InWidth);
			OutputScratch.SetNumUninitialized(OutWidths[0]);
			SecondaryOutputScratch.SetNumUninitialized(OutWidths[1]);
			return true;
		}

		bool Evaluate(
			TConstArrayView<float> Frame,
			TArray<float>& OutPolicyAction,
			TArray<float>& OutActuatorTargets,
			FString& OutError) const override
		{
			OutError.Reset();
			OutPolicyAction.Reset();
			OutActuatorTargets.Reset();
			if (!IsBuilt())
			{
				return PolicyNetworkFail(OutError, TEXT("policy network is not built"));
			}
			if (Frame.Num() != CachedInputWidth)
			{
				return PolicyNetworkFail(
					OutError,
					FString::Printf(TEXT("frame width %d does not match model input width %d"), Frame.Num(), CachedInputWidth));
			}
			FMemory::Memcpy(InputScratch.GetData(), Frame.GetData(), CachedInputWidth * sizeof(float));
			UE::NNE::FTensorBindingCPU Inputs[1] = {{InputScratch.GetData(), static_cast<uint64>(CachedInputWidth * sizeof(float))}};
			UE::NNE::FTensorBindingCPU Outputs[2] = {
				{OutputScratch.GetData(), static_cast<uint64>(OutputScratch.Num() * sizeof(float))},
				{SecondaryOutputScratch.GetData(), static_cast<uint64>(SecondaryOutputScratch.Num() * sizeof(float))},
			};
			if (ModelInstance->RunSync(Inputs, Outputs) != UE::NNE::IModelInstanceCPU::ERunSyncStatus::Ok)
			{
				return PolicyNetworkFail(OutError, TEXT("NNE RunSync failed"));
			}
			OutPolicyAction = (PolicyActionOutIdx == 0) ? OutputScratch : SecondaryOutputScratch;
			OutActuatorTargets = (ActuatorTargetsOutIdx == 0) ? OutputScratch : SecondaryOutputScratch;
			return true;
		}

		int32 InputWidth() const override { return CachedInputWidth; }
		int32 PolicyActionWidth() const override { return CachedOutputWidth; }
		int32 ActuatorTargetsWidth() const override { return CachedTargetsWidth; }
		bool IsBuilt() const override
		{
			return ModelInstance.IsValid() && CachedInputWidth > 0 && CachedOutputWidth > 0 && CachedTargetsWidth > 0;
		}

		void Reset() override
		{
			ModelInstance.Reset();
			InputScratch.Reset();
			OutputScratch.Reset();
			SecondaryOutputScratch.Reset();
			PolicyActionOutIdx = INDEX_NONE;
			ActuatorTargetsOutIdx = INDEX_NONE;
			CachedInputWidth = 0;
			CachedOutputWidth = 0;
			CachedTargetsWidth = 0;
		}

	private:
		static int32 FeatureWidthFromDesc(const UE::NNE::FTensorDesc& Desc, FString& OutError)
		{
			if (Desc.GetDataType() != ENNETensorDataType::Float)
			{
				OutError = FString::Printf(
					TEXT("model tensor '%s' must have float32 element type"),
					*Desc.GetName());
				return 0;
			}
			const TConstArrayView<int32> Dims = Desc.GetShape().GetData();
			if (Dims.Num() != 2 || Dims[0] != 1 || Dims[1] <= 0)
			{
				OutError = FString::Printf(
					TEXT("model tensor '%s' must have concrete shape [1, width] with width > 0"),
					*Desc.GetName());
				return 0;
			}
			return Dims[1];
		}

		TSharedPtr<UE::NNE::IModelInstanceCPU> ModelInstance;
		mutable TArray<float> InputScratch;
		mutable TArray<float> OutputScratch;
		mutable TArray<float> SecondaryOutputScratch;
		int32 PolicyActionOutIdx = INDEX_NONE;
		int32 ActuatorTargetsOutIdx = INDEX_NONE;
		int32 CachedInputWidth = 0;
		int32 CachedOutputWidth = 0;
		int32 CachedTargetsWidth = 0;
	};
}

FUERLPolicyNetwork::FUERLPolicyNetwork()
	: Backend(MakeUnique<FUERLNNEOrtInferenceBackend>())
{
}

FUERLPolicyNetwork::FUERLPolicyNetwork(TUniquePtr<IUERLInferenceBackend> InBackend)
	: Backend(InBackend.IsValid() ? MoveTemp(InBackend) : MakeUnique<FUERLNNEOrtInferenceBackend>())
{
}

FUERLPolicyNetwork::~FUERLPolicyNetwork() = default;
FUERLPolicyNetwork::FUERLPolicyNetwork(FUERLPolicyNetwork&&) noexcept = default;
FUERLPolicyNetwork& FUERLPolicyNetwork::operator=(FUERLPolicyNetwork&&) noexcept = default;

bool FUERLPolicyNetwork::Build(
	const FUERLPolicyArtifact& Artifact,
	FString& OutError,
	UNNEModelData* CookedModelData)
{
	return Backend.IsValid()
		? Backend->Build(Artifact, OutError, CookedModelData)
		: PolicyNetworkFail(OutError, TEXT("missing inference backend"));
}

bool FUERLPolicyNetwork::Evaluate(
	TConstArrayView<float> Frame,
	TArray<float>& OutPolicyAction,
	TArray<float>& OutActuatorTargets,
	FString& OutError) const
{
	return Backend.IsValid()
		? Backend->Evaluate(Frame, OutPolicyAction, OutActuatorTargets, OutError)
		: PolicyNetworkFail(OutError, TEXT("missing inference backend"));
}

int32 FUERLPolicyNetwork::InputWidth() const
{
	return Backend.IsValid() ? Backend->InputWidth() : 0;
}

int32 FUERLPolicyNetwork::OutputWidth() const
{
	return PolicyActionWidth();
}

int32 FUERLPolicyNetwork::PolicyActionWidth() const
{
	return Backend.IsValid() ? Backend->PolicyActionWidth() : 0;
}

int32 FUERLPolicyNetwork::ActuatorTargetsWidth() const
{
	return Backend.IsValid() ? Backend->ActuatorTargetsWidth() : 0;
}

bool FUERLPolicyNetwork::IsBuilt() const
{
	return Backend.IsValid() && Backend->IsBuilt();
}

void FUERLPolicyNetwork::Reset()
{
	if (Backend.IsValid())
	{
		Backend->Reset();
	}
}
