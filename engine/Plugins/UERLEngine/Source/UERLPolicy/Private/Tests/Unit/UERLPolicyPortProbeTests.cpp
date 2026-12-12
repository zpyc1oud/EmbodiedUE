#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "HAL/PlatformProcess.h"
#include "HAL/PlatformProperties.h"
#include "HAL/PlatformTime.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "NNE.h"
#include "NNEModelData.h"
#include "NNERuntimeCPU.h"
#include "NNETypes.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ProfilingDebugging/MiscTrace.h"
#include "UERLPolicyAsset.h"
#include "UERLPolicyCore.h"
#include "UERLPolicyTestHelpers.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#if WITH_EDITOR
#include "Misc/FeedbackContext.h"
#include "Misc/PackageName.h"
#include "UObject/SavePackage.h"
#endif

// PR01 Gate A is a synthetic, in-memory ruler, not a deployable ABI or a physics test.
// scripts/run_all_tests.py owns this registration through UERL.Unit. Only the explicit
// scripts/probes/run_uerl_port_probe.ps1 invocation writes or consumes staged assets.
namespace UERLPolicyPortProbe
{
	using namespace UE::NNE;
	using namespace UERLPolicyTestHelpers;

	constexpr int32 FrameCount = 64;
	constexpr int32 RawWidth = 13;
	constexpr double Tolerance = 1.e-4;

	struct FProbeFrame
	{
		bool bReset = false;
		TArray<float> Raw;
		// Goldens are the double-precision oracle. Round only actual NNE inputs.
		TArray<double> Previous, Action, Targets, StatelessAction, StatelessTargets;
	};

	bool ReadFrames(const FString& File, TArray<FProbeFrame>& Frames, FString& Error)
	{
		TSharedPtr<FJsonObject> Root;
		if (!LoadJsonObject(File, Root, Error))
		{
			return false;
		}
		const TArray<TSharedPtr<FJsonValue>>* Steps = nullptr;
		if (!Root->TryGetArrayField(TEXT("steps"), Steps) || Steps->Num() != FrameCount)
		{
			Error = TEXT("expected 64 probe steps");
			return false;
		}

		for (int32 Index = 0; Index < FrameCount; ++Index)
		{
			const TSharedPtr<FJsonObject>* Row = nullptr;
			FProbeFrame& Frame = Frames.AddDefaulted_GetRef();
			const TArray<TSharedPtr<FJsonValue>>* Raw = nullptr;
			auto Read = [&](const TCHAR* Key, TArray<double>& Values)
			{
				const TArray<TSharedPtr<FJsonValue>>* Array = nullptr;
				if (!(*Row)->TryGetArrayField(Key, Array) || Array->Num() != 2) { return false; }
				for (const TSharedPtr<FJsonValue>& Entry : *Array)
				{
					if (!Entry.IsValid() || Entry->Type != EJson::Number) { return false; }
					const double Value = Entry->AsNumber();
					if (!FMath::IsFinite(Value) || FMath::Abs(Value) > TNumericLimits<float>::Max()) { return false; }
					Values.Add(Value);
				}
				return true;
			};
			if (!(*Steps)[Index].IsValid() || !(*Steps)[Index]->TryGetObject(Row) || !Row || !Row->IsValid()
				|| !(*Row)->HasTypedField<EJson::Boolean>(TEXT("reset"))
				|| !(*Row)->TryGetBoolField(TEXT("reset"), Frame.bReset)
				|| Frame.bReset != (Index == 0 || Index == FrameCount / 2)
				|| !(*Row)->TryGetArrayField(TEXT("raw_frame"), Raw)
				|| !ParseFloatArray(Raw, Frame.Raw, Error) || Frame.Raw.Num() != RawWidth
				|| !ValidateUERLFiniteValues(Frame.Raw, TEXT("raw_frame"), Error)
				|| !Read(TEXT("prev_action"), Frame.Previous)
				|| !Read(TEXT("policy_action"), Frame.Action)
				|| !Read(TEXT("actuator_targets"), Frame.Targets)
				|| !Read(TEXT("stateless_policy_action"), Frame.StatelessAction)
				|| !Read(TEXT("stateless_actuator_targets"), Frame.StatelessTargets)
				|| (Frame.bReset && (Frame.Previous[0] != 0.f || Frame.Previous[1] != 0.f)))
			{
				Error = FString::Printf(TEXT("malformed probe step %d: %s"), Index, *Error);
				return false;
			}
		}
		return true;
	}

#if WITH_EDITOR
	FString FixtureDir()
	{
		return FPaths::ConvertRelativePathToFull(FPaths::ProjectDir() / TEXT("../tests/parity/cases/uerl"));
	}

	bool Import(UUERLPolicyAsset* Asset, const TArray<uint8>& Bytes, FString& Error)
	{
		return Asset->SetImportedBytes(Bytes, Error);
	}

	bool Import(UNNEModelData* Data, const TArray<uint8>& Bytes, FString&)
	{
		Data->Init(TEXT("onnx"), TConstArrayView64<uint8>(Bytes.GetData(), Bytes.Num()));
		const FString Runtime(GUERLPolicyNneRuntimeName);
		Data->SetTargetRuntimes(MakeArrayView(&Runtime, 1));
		return true;
	}
#endif

	template <typename T>
	bool Acquire(const FString& Id, const FString& Stem, TStrongObjectPtr<T>& Out, FString& Error)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(UERLPortProbe_Acquire);
		const FString PackageName = TEXT("/Game/UERLPortProbe_") + Id + TEXT("/") + Stem;
#if WITH_EDITOR
		const FString Source = FixtureDir() / (Stem + (Stem == TEXT("legacy") ? TEXT(".uerlpol") : TEXT(".onnx")));
		TArray<uint8> Bytes;
		if (!FFileHelper::LoadFileToArray(Bytes, *Source) || Bytes.IsEmpty())
		{
			Error = TEXT("missing source fixture: ") + Source;
			return false;
		}
		if (Id.IsEmpty())
		{
			Out.Reset(NewObject<T>(GetTransientPackage()));
			return Import(Out.Get(), Bytes, Error);
		}

		const FString File = FPackageName::LongPackageNameToFilename(
			PackageName, FPackageName::GetAssetPackageExtension());
		if (FPaths::FileExists(File))
		{
			Error = TEXT("refusing to replace an existing probe package: ") + File;
			return false;
		}
		UPackage* Package = CreatePackage(*PackageName);
		if (!Package)
		{
			Error = TEXT("CreatePackage failed: ") + PackageName;
			return false;
		}
		Out.Reset(NewObject<T>(Package, *Stem, RF_Public | RF_Standalone));
		if (!Import(Out.Get(), Bytes, Error))
		{
			return false;
		}
		FSavePackageArgs Args;
		Args.TopLevelFlags = RF_Public | RF_Standalone;
		Args.Error = GWarn;
		if (!UPackage::SavePackage(Package, Out.Get(), *File, Args))
		{
			Error = TEXT("SavePackage failed: ") + File;
			return false;
		}
#else
		// No raw model files, transient UNNEModelData or fallback in the Game binary.
		const FString Path = PackageName + TEXT(".") + Stem;
		Out.Reset(LoadObject<T>(nullptr, *Path));
		if (!Out.IsValid())
		{
			Error = TEXT("missing cooked probe asset: ") + Path;
			return false;
		}
#endif
		return true;
	}

	struct FPort
	{
		const TCHAR* Name;
		float* Data;
		int32 Width;
	};

	// Runtime order determines binding order, never semantics. Consume each role once.
	bool Bind(
		TConstArrayView<FTensorDesc> Descs, TArray<FPort> Expected,
		TArray<FTensorBindingCPU>& Bindings, FString& Error)
	{
		if (Descs.Num() != Expected.Num())
		{
			Error = FString::Printf(TEXT("expected %d ports, got %d"), Expected.Num(), Descs.Num());
			return false;
		}
		for (const FTensorDesc& Desc : Descs)
		{
			const int32 Index = Expected.IndexOfByPredicate([&](const FPort& Port)
			{
				return Desc.GetName().Equals(Port.Name, ESearchCase::CaseSensitive);
			});
			if (Index == INDEX_NONE)
			{
				Error = TEXT("unexpected or duplicate port: ") + Desc.GetName();
				return false;
			}
			const FPort& Port = Expected[Index];
			const TConstArrayView<int32> Shape = Desc.GetShape().GetData();
			if (Desc.GetDataType() != ENNETensorDataType::Float
				|| Shape.Num() != 2 || Shape[0] != 1 || Shape[1] != Port.Width)
			{
				Error = FString::Printf(TEXT("%s must be static float32[1,%d]"), Port.Name, Port.Width);
				return false;
			}
			Bindings.Add({Port.Data, static_cast<uint64>(Port.Width) * sizeof(float)});
			Expected.RemoveAtSwap(Index);
		}
		return true;
	}

	bool CheckBadDescriptors(FAutomationTestBase& Test)
	{
		float Scratch[2] = {};
		auto Reject = [&](const TCHAR* Label, const FTensorDesc& Desc)
		{
			FString Error;
			TArray<FTensorBindingCPU> Bindings;
			const TArray<FTensorDesc> Descs = {
				FTensorDesc::Make(TEXT("raw_frame"), FSymbolicTensorShape::Make({1, 1}), ENNETensorDataType::Float),
				Desc,
			};
			return Test.TestFalse(Label, Bind(Descs,
				{{TEXT("raw_frame"), Scratch, 1}, {TEXT("prev_action"), Scratch + 1, 1}}, Bindings, Error));
		};
		const FSymbolicTensorShape Fixed = FSymbolicTensorShape::Make({1, 1});
		return Reject(TEXT("duplicate"), FTensorDesc::Make(TEXT("raw_frame"), Fixed, ENNETensorDataType::Float))
			&& Reject(TEXT("case mismatch"), FTensorDesc::Make(TEXT("Prev_action"), Fixed, ENNETensorDataType::Float))
			&& Reject(TEXT("wrong dtype"), FTensorDesc::Make(TEXT("prev_action"), Fixed, ENNETensorDataType::Int32))
			&& Reject(TEXT("wrong width"), FTensorDesc::Make(
				TEXT("prev_action"), FSymbolicTensorShape::Make({1, 2}), ENNETensorDataType::Float))
			&& Reject(TEXT("symbolic batch"), FTensorDesc::Make(
				TEXT("prev_action"), FSymbolicTensorShape::Make({-1, 1}), ENNETensorDataType::Float));
	}

	enum class EProbeLayout { Legacy, Packed, Stateless, Split };

	struct FMetric
	{
		double First = 0.;
		TArray<double> Steady;

		FMetric() { Steady.Reserve(FrameCount); }

		void Record(int32 Pass, int32 Step, double Duration)
		{
			if (Pass == 1) { Steady.Add(Duration * 1.e6); }
			else if (Step == 0) { First = Duration * 1.e6; }
		}

		FString Summary()
		{
			Steady.Sort();
			// Nearest ranks for the 64-step feedback pass.
			return FString::Printf(TEXT("%.3f/%.3f/%.3f"), First, Steady[31], Steady[60]);
		}
	};

	// Stack-stable for an entire layout; all B/C bindings refer to fixed storage.
	struct FProbe
	{
		TStrongObjectPtr<UUERLPolicyAsset> Legacy;
		TStrongObjectPtr<UNNEModelData> ModelData;
		FUERLPolicyCore Core;
		TSharedPtr<IModelInstanceCPU> Instance;
		TArray<FTensorBindingCPU> Inputs, Outputs;
		float Raw[RawWidth] = {};
		float Previous[2] = {};
		float Accepted[2] = {};
		TArray<float> Action = {0.f, 0.f};
		TArray<float> Targets = {0.f, 0.f};

		bool Build(EProbeLayout Layout, FString& Error)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(UERLPortProbe_Build);
			if (Layout == EProbeLayout::Legacy)
			{
				// Use the real #214 asset -> VM / single-IO backend / VM path.
				if (!IsValid(Legacy->CookedModelData.Get()))
				{
					Error = TEXT("legacy CookedModelData missing");
					return false;
				}
				const TArray<FUERLFieldDescriptor> Fields = {
					MakeLayoutField(TEXT("robot.body.base_link.body_quat"), 4),
					MakeLayoutField(TEXT("robot.body.base_link.body_linear_velocity"), 3),
					MakeLayoutField(TEXT("robot.joint.right.joint_position"), 1),
					MakeLayoutField(TEXT("robot.joint.left.joint_position"), 1),
				};
				if (!Legacy->LoadArtifact(Core.Artifact, Error)
					|| !Core.Compile(Fields, 2, Error, Legacy->CookedModelData.Get()))
				{
					return false;
				}
				if (Core.Network.InputWidth() != 12 || Core.Network.OutputWidth() != 2
					|| Core.ObservationRuntime.OutputWidth() != 12)
				{
					Error = TEXT("invalid legacy actor widths");
					return false;
				}
				return true;
			}

			const TWeakInterfacePtr<INNERuntimeCPU> Runtime = GetRuntime<INNERuntimeCPU>(GUERLPolicyNneRuntimeName);
			if (!Runtime.IsValid())
			{
				Error = TEXT("NNERuntimeORTCpu is unavailable");
				return false;
			}
			const TSharedPtr<IModelCPU> Model = Runtime->CreateModelCPU(ModelData.Get());
			if (!Model.IsValid())
			{
				Error = TEXT("CreateModelCPU failed");
				return false;
			}
			Instance = Model->CreateModelInstanceCPU();
			if (!Instance.IsValid())
			{
				Error = TEXT("CreateModelInstanceCPU failed");
				return false;
			}

			TArray<FPort> Ports = {{TEXT("raw_frame"), Raw, RawWidth}};
			if (Layout == EProbeLayout::Split)
			{
				Ports = {
					{TEXT("quat"), Raw, 4}, {TEXT("linear_velocity"), Raw + 4, 3},
					{TEXT("right"), Raw + 7, 1}, {TEXT("left"), Raw + 8, 1},
					{TEXT("velocity"), Raw + 9, 3}, {TEXT("elapsed"), Raw + 12, 1},
				};
			}
			if (Layout != EProbeLayout::Stateless)
			{
				Ports.Add({TEXT("prev_action"), Previous, 2});
			}
			const TArray<FPort> Results = {
				{TEXT("actuator_targets"), Targets.GetData(), 2},
				{TEXT("policy_action"), Action.GetData(), 2},
			};
			const TConstArrayView<FTensorDesc> Descs = Instance->GetInputTensorDescs();
			if (!Bind(Descs, Ports, Inputs, Error)
				|| !Bind(Instance->GetOutputTensorDescs(), Results, Outputs, Error))
			{
				return false;
			}
			TArray<FTensorShape> Shapes;
			for (const FTensorDesc& Desc : Descs)
			{
				const uint32 Width = static_cast<uint32>(Desc.GetShape().GetData()[1]);
				Shapes.Add(FTensorShape::Make({1u, Width}));
			}
			if (Instance->SetInputTensorShapes(Shapes) != IModelInstanceCPU::ESetInputTensorShapesStatus::Ok)
			{
				Error = TEXT("SetInputTensorShapes failed");
				return false;
			}
			return true;
		}

		bool Pack(EProbeLayout Layout, const FProbeFrame& Frame, bool bReplay, FString& Error)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(UERLPortProbe_Pack);
			if (Frame.bReset) { FMemory::Memzero(Previous, sizeof(Previous)); }
			else if (bReplay && Layout != EProbeLayout::Stateless)
			{
				Previous[0] = static_cast<float>(Frame.Previous[0]);
				Previous[1] = static_cast<float>(Frame.Previous[1]);
			}
			if (Layout == EProbeLayout::Legacy)
			{
				FUERLPlanInputs Plan;
				Plan.RawState = MakeArrayView(Frame.Raw.GetData(), 9);
				Plan.Commands.Add(TEXT("velocity"), TArray<float>{Frame.Raw[9], Frame.Raw[10], Frame.Raw[11]});
				Plan.EpisodeElapsedSeconds = Frame.Raw[12];
				Plan.ControlFrameDtSeconds = 0.02f;
				Plan.PreviousAction = MakeArrayView(Previous, 2);
				return Core.ObservationRuntime.Execute(Plan, Core.Observation, Error);
			}
			FMemory::Memcpy(Raw, Frame.Raw.GetData(), sizeof(Raw));
			return true;
		}

		bool Infer(EProbeLayout Layout, FString& Error)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(UERLPortProbe_Infer);
			if (Layout == EProbeLayout::Legacy)
			{
				return Core.Network.Evaluate(Core.Observation, Action, Error);
			}
			if (Instance->RunSync(Inputs, Outputs) != IModelInstanceCPU::ERunSyncStatus::Ok)
			{
				Error = TEXT("RunSync failed");
				return false;
			}
			return true;
		}

		bool Apply(EProbeLayout Layout, FString& Error)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(UERLPortProbe_Apply);
			if (Layout == EProbeLayout::Legacy)
			{
				FUERLPlanInputs Plan;
				Plan.PolicyAction = Action;
				Plan.PreviousAction = MakeArrayView(Previous, 2);
				if (!Core.ActionRuntime.Execute(Plan, Targets, Error)) { return false; }
			}
			if (!ValidateUERLFiniteValues(Action, TEXT("policy_action"), Error)
				|| !ValidateUERLFiniteValues(Targets, TEXT("actuator_targets"), Error))
			{
				return false;
			}
			// In-memory sink only: accept targets before committing the *unclipped* action.
			FMemory::Memcpy(Accepted, Targets.GetData(), sizeof(Accepted));
			if (Layout != EProbeLayout::Stateless)
			{
				FMemory::Memcpy(Previous, Action.GetData(), sizeof(Previous));
			}
			return true;
		}
	};

	bool Compare(const TCHAR* Port, const float* Actual, const TArray<double>& Expected, double& Max, FString& Error)
	{
		for (int32 I = 0; I < 2; ++I)
		{
			const double Delta = FMath::Abs(static_cast<double>(Actual[I]) - Expected[I]);
			if (!FMath::IsFinite(Delta) || Delta >= Tolerance)
			{
				Error = FString::Printf(TEXT("%s[%d] got %.9g, expected %.17g"), Port, I, Actual[I], Expected[I]);
				return false;
			}
			Max = FMath::Max(Max, Delta);
		}
		return true;
	}

	bool RunLayout(EProbeLayout Layout, const FString& Stem, const FString& Id, const TArray<FProbeFrame>& Frames, FString& Error)
	{
		FProbe Probe;
		TRACE_BOOKMARK(TEXT("UERLPortProbe %s acquire"), *Stem);
		const double AcquireStart = FPlatformTime::Seconds();
		const bool bLoaded = Layout == EProbeLayout::Legacy
			? Acquire(Id, Stem, Probe.Legacy, Error)
			: Acquire(Id, Stem, Probe.ModelData, Error);
		const double AcquireMs = (FPlatformTime::Seconds() - AcquireStart) * 1000.;
		if (!bLoaded)
		{
			return false;
		}
		TRACE_BOOKMARK(TEXT("UERLPortProbe %s build"), *Stem);
		const double ColdStart = FPlatformTime::Seconds();
		if (!Probe.Build(Layout, Error)) { return false; }
		const double ColdMs = (FPlatformTime::Seconds() - ColdStart) * 1000.;
		FMetric Pack, Infer, Apply;
		const bool bStateless = Layout == EProbeLayout::Stateless;
		for (int32 Pass = 0; Pass < 2; ++Pass)
		{
			const TCHAR* Mode = Pass == 0 ? TEXT("replay") : TEXT("feedback");
			double ActionMax = 0., TargetMax = 0., StateMax = 0.;
			TRACE_BOOKMARK(TEXT("UERLPortProbe %s %s start"), *Stem, Mode);
			for (int32 Index = 0; Index < Frames.Num(); ++Index)
			{
				const FProbeFrame& Frame = Frames[Index];
				const double Start = FPlatformTime::Seconds();
				const bool bPacked = Probe.Pack(Layout, Frame, Pass == 0, Error);
				const double Packed = FPlatformTime::Seconds();
				const bool bInferred = bPacked && Probe.Infer(Layout, Error);
				const double Inferred = FPlatformTime::Seconds();
				const bool bApplied = bInferred && Probe.Apply(Layout, Error);
				const double Applied = FPlatformTime::Seconds();
				Pack.Record(Pass, Index, Packed - Start);
				Infer.Record(Pass, Index, Inferred - Packed);
				Apply.Record(Pass, Index, Applied - Inferred);
				const bool bCheckState = !bStateless && Index + 1 < Frames.Num() && !Frames[Index + 1].bReset;
				if (!bApplied
					|| !Compare(TEXT("policy_action"), Probe.Action.GetData(),
						bStateless ? Frame.StatelessAction : Frame.Action, ActionMax, Error)
					|| !Compare(TEXT("actuator_targets"), Probe.Accepted,
						bStateless ? Frame.StatelessTargets : Frame.Targets, TargetMax, Error)
					|| (bCheckState && !Compare(TEXT("prev_action"), Probe.Previous,
						Frames[Index + 1].Previous, StateMax, Error)))
				{
					Error = FString::Printf(TEXT("%s step %d: %s"), Mode, Index, *Error);
					return false;
				}
			}
			TRACE_BOOKMARK(TEXT("UERLPortProbe %s %s end"), *Stem, Mode);
			UE_LOG(LogTemp, Display, TEXT("UERLPortProbe %s %s n=%d max_abs action=%.17g targets=%.17g state=%.17g"),
				*Stem, Mode, Frames.Num(), ActionMax, TargetMax, StateMax);
		}
		UE_LOG(LogTemp, Display,
			TEXT("UERLPortProbe %s build_ms=%.3f acquire_ms=%.3f first/p50/p95_us pack=%s infer=%s apply_sink=%s"),
			*Stem, ColdMs, AcquireMs, *Pack.Summary(), *Infer.Summary(), *Apply.Summary());
		return true;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyPortProbeTest,
	"UERL.Unit.Policy.PortProbe",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyPortProbeTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyPortProbe;
	FString Id;
	FGuid Guid;
	if (FParse::Value(FCommandLine::Get(), TEXT("UERLPortProbeId="), Id)
		&& !FGuid::ParseExact(Id, EGuidFormats::Digits, Guid))
	{
		AddError(TEXT("invalid UERLPortProbeId"));
		return false;
	}
#if WITH_EDITOR
	const TCHAR* Context = TEXT("Editor");
	const FString Folder = FixtureDir();
#else
	if (Id.IsEmpty() || !FPlatformProperties::RequiresCookedData())
	{
		AddError(TEXT("packaged probe requires cooked data and UERLPortProbeId"));
		return false;
	}
	const TCHAR* ForbiddenModules[] = {
		TEXT("UERLWorker"), TEXT("UERLTransport"), TEXT("UERLTerrain"),
		TEXT("UERLPolicyEditor"), TEXT("UnrealEd"), TEXT("PythonScriptPlugin"),
	};
	for (const TCHAR* Module : ForbiddenModules)
	{
		if (FModuleManager::Get().IsModuleLoaded(FName(Module)))
		{
			AddError(FString::Printf(TEXT("unexpected module in the cooked consumer: %s"), Module));
			return false;
		}
	}
	const TCHAR* Context = TEXT("CookedGame");
	const FString Folder = FPlatformProcess::BaseDir();
#endif

	FString Error;
	TArray<FProbeFrame> Frames;
	if (!CheckBadDescriptors(*this)) { return false; }
	// Rounding both sides to FP32 shrinks this error from 0.000100001 to 0.000099987.
	const float Perturbed[] = {0.f, 0.2677616477012634f};
	double Max = 0.;
	if (!TestFalse(TEXT("do not round the oracle at the strict tolerance boundary"),
		Compare(TEXT("policy_action"), Perturbed, {0., 0.26786164875475366}, Max, Error)))
	{
		return false;
	}
	Error.Reset();
	if (!ReadFrames(Folder / TEXT("probe.expected.json"), Frames, Error))
	{
		AddError(Error);
		return false;
	}
	bool bOk = true;
	auto Run = [&](EProbeLayout Layout, const TCHAR* Stem)
	{
		Error.Reset();
		if (!RunLayout(Layout, Stem, Id, Frames, Error))
		{
			AddError(FString::Printf(TEXT("%s: %s"), Stem, *Error));
			bOk = false;
		}
	};
	Run(EProbeLayout::Legacy, TEXT("legacy"));
	Run(EProbeLayout::Packed, TEXT("packed"));
	Run(EProbeLayout::Stateless, TEXT("stateless"));
	Run(EProbeLayout::Split, TEXT("split"));
	if (bOk)
	{
		UE_LOG(LogTemp, Display, TEXT("UERLPortProbe PASS context=%s id=%s runtime=%s"),
			Context, *Id, GUERLPolicyNneRuntimeName);
	}
	return bOk;
}

#endif // WITH_DEV_AUTOMATION_TESTS
