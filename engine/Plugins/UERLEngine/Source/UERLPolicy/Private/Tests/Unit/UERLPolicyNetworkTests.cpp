#include "Misc/AutomationTest.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "NNEModelData.h"
#include "UERLPolicyArtifact.h"
#include "UERLPolicyAsset.h"
#include "UERLPolicyNetwork.h"
#include "UERLPolicyTestHelpers.h"
#if WITH_EDITOR
#include "UObject/ObjectSaveContext.h"
#endif
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UERLPolicyNetworkTestsPrivate
{
	using namespace UERLPolicyTestHelpers;

	bool ResolvePolicyNetCorpusDir(FString& OutDir, FString& OutError)
	{
		TArray<FString> Candidates;
		Candidates.Add(FPaths::ConvertRelativePathToFull(FPaths::Combine(
			FPaths::ProjectDir(), TEXT(".."), TEXT("tests"), TEXT("parity"), TEXT("cases"), TEXT("policynet"))));
		Candidates.Add(FPaths::ConvertRelativePathToFull(FPaths::Combine(
			FPaths::ProjectDir(), TEXT("tests"), TEXT("parity"), TEXT("cases"), TEXT("policynet"))));

		for (const FString& Candidate : Candidates)
		{
			if (FPaths::DirectoryExists(Candidate))
			{
				OutDir = Candidate;
				return true;
			}
		}

		OutError = TEXT("policynet corpus directory not found; tried:");
		for (const FString& Candidate : Candidates)
		{
			OutError += FString::Printf(TEXT("\n  %s"), *Candidate);
		}
		return false;
	}

	bool LoadArtifactAndBuild(
		const FString& ArtifactPath,
		FUERLPolicyArtifact& OutArtifact,
		FUERLPolicyNetwork& OutNetwork,
		FString& OutError)
	{
		if (!OutArtifact.Load(ArtifactPath, OutError))
		{
			return false;
		}
		return OutNetwork.Build(OutArtifact, OutError);
	}

	bool AssertFloatClose(
		FAutomationTestBase& Test,
		const FString& Label,
		TConstArrayView<float> Actual,
		TConstArrayView<float> Expected,
		float Tolerance)
	{
		Test.TestEqual(*(Label + TEXT(" width")), Actual.Num(), Expected.Num());
		const int32 Count = FMath::Min(Actual.Num(), Expected.Num());
		bool bOk = Actual.Num() == Expected.Num();
		for (int32 Index = 0; Index < Count; ++Index)
		{
			const float Delta = FMath::Abs(Actual[Index] - Expected[Index]);
			const bool bClose = Delta <= Tolerance;
			Test.TestTrue(
				*FString::Printf(
					TEXT("%s[%d] |%g - %g| <= %g"),
					*Label,
					Index,
					Actual[Index],
					Expected[Index],
					Tolerance),
				bClose);
			bOk = bOk && bClose;
		}
		return bOk;
	}

	bool EvaluateReviewedCase(
		FAutomationTestBase& Test,
		FUERLPolicyNetwork& Network,
		const FString& CorpusDir,
		const FString& Stem)
	{
		FString Error;
		TSharedPtr<FJsonObject> ExpectedObject;
		const FString ExpectedPath = FPaths::Combine(CorpusDir, Stem + TEXT(".expected.json"));
		if (!LoadJsonObject(ExpectedPath, ExpectedObject, Error))
		{
			Test.AddError(Error);
			return false;
		}

		TArray<float> Input;
		TArray<float> Expected;
		const TArray<TSharedPtr<FJsonValue>>* InputValues = nullptr;
		const TArray<TSharedPtr<FJsonValue>>* ExpectedValues = nullptr;
		if (!ExpectedObject->TryGetArrayField(TEXT("input"), InputValues)
			|| !ExpectedObject->TryGetArrayField(TEXT("expected"), ExpectedValues)
			|| !ParseFloatArray(InputValues, Input, Error)
			|| !ParseFloatArray(ExpectedValues, Expected, Error))
		{
			Test.AddError(FString::Printf(TEXT("%s expected json: %s"), *Stem, *Error));
			return false;
		}

		double Tolerance = 2.0e-5;
		ExpectedObject->TryGetNumberField(TEXT("tolerance"), Tolerance);

		TArray<float> Actual;
		if (!Network.Evaluate(Input, Actual, Error))
		{
			Test.AddError(FString::Printf(TEXT("%s evaluate: %s"), *Stem, *Error));
			return false;
		}
		return AssertFloatClose(Test, Stem, Actual, Expected, static_cast<float>(Tolerance));
	}

	bool RunEvaluateCase(
		FAutomationTestBase& Test,
		const FString& CorpusDir,
		const FString& Stem)
	{
		FString Error;
		FUERLPolicyArtifact Artifact;
		FUERLPolicyNetwork Network;
		const FString ArtifactPath = FPaths::Combine(CorpusDir, Stem + TEXT(".uerlpol"));
		if (!LoadArtifactAndBuild(ArtifactPath, Artifact, Network, Error))
		{
			Test.AddError(FString::Printf(TEXT("%s build: %s"), *Stem, *Error));
			return false;
		}

		return EvaluateReviewedCase(Test, Network, CorpusDir, Stem);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyNetworkBuildWidthsTest,
	"UERL.Unit.Policy.Network.AC_UE_UNIT_POLICYNET_001.BuildWidthsFromDescriptors",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyNetworkBuildWidthsTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyNetworkTestsPrivate;
	FString CorpusDir;
	FString Error;
	TestTrue(TEXT("resolve policynet corpus"), ResolvePolicyNetCorpusDir(CorpusDir, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		return false;
	}

	FUERLPolicyArtifact Artifact;
	FUERLPolicyNetwork Network;
	const FString ArtifactPath = FPaths::Combine(CorpusDir, TEXT("mlp_2x64.uerlpol"));
	TestTrue(TEXT("build mlp_2x64"), LoadArtifactAndBuild(ArtifactPath, Artifact, Network, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		return false;
	}

	// Widths must come from model descriptors, not from plan/config constants.
	// Plan group width happens to match, but the network reports descriptor widths.
	TestEqual(TEXT("input width from descriptor"), Network.InputWidth(), 8);
	TestEqual(TEXT("output width from descriptor"), Network.OutputWidth(), 4);
	TestTrue(TEXT("network is built"), Network.IsBuilt());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyNetworkTwoShapesTest,
	"UERL.Unit.Policy.Network.AC_UE_UNIT_POLICYNET_002.TwoDifferentOnnxShapes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyNetworkTwoShapesTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyNetworkTestsPrivate;
	FString CorpusDir;
	FString Error;
	TestTrue(TEXT("resolve policynet corpus"), ResolvePolicyNetCorpusDir(CorpusDir, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		return false;
	}

	bool bOk = true;
	{
		FUERLPolicyArtifact Artifact;
		FUERLPolicyNetwork Network;
		const FString Path = FPaths::Combine(CorpusDir, TEXT("mlp_2x64.uerlpol"));
		if (!LoadArtifactAndBuild(Path, Artifact, Network, Error))
		{
			AddError(FString::Printf(TEXT("mlp_2x64: %s"), *Error));
			bOk = false;
		}
		else
		{
			TestEqual(TEXT("2x64 input"), Network.InputWidth(), 8);
			TestEqual(TEXT("2x64 output"), Network.OutputWidth(), 4);
			bOk = EvaluateReviewedCase(*this, Network, CorpusDir, TEXT("mlp_2x64")) && bOk;
		}
	}
	{
		FUERLPolicyArtifact Artifact;
		FUERLPolicyNetwork Network;
		const FString Path = FPaths::Combine(CorpusDir, TEXT("mlp_5x256.uerlpol"));
		if (!LoadArtifactAndBuild(Path, Artifact, Network, Error))
		{
			AddError(FString::Printf(TEXT("mlp_5x256: %s"), *Error));
			bOk = false;
		}
		else
		{
			TestEqual(TEXT("5x256 input"), Network.InputWidth(), 16);
			TestEqual(TEXT("5x256 output"), Network.OutputWidth(), 6);
			bOk = EvaluateReviewedCase(*this, Network, CorpusDir, TEXT("mlp_5x256")) && bOk;
		}
	}
	return bOk;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyNetworkNoDoubleNormTest,
	"UERL.Unit.Policy.Network.AC_UE_UNIT_POLICYNET_003.NoDoubleNormalization",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyNetworkNoDoubleNormTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyNetworkTestsPrivate;
	// Critical: mean≠0 / std≠1 fixture. Double-normalization in C++ would miss expected.
	FString CorpusDir;
	FString Error;
	TestTrue(TEXT("resolve policynet corpus"), ResolvePolicyNetCorpusDir(CorpusDir, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		return false;
	}
	return RunEvaluateCase(*this, CorpusDir, TEXT("mlp_norm_nontrivial"));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyNetworkWrongInputWidthTest,
	"UERL.Unit.Policy.Network.AC_UE_UNIT_POLICYNET_004.WrongInputWidthError",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyNetworkWrongInputWidthTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyNetworkTestsPrivate;
	FString CorpusDir;
	FString Error;
	TestTrue(TEXT("resolve policynet corpus"), ResolvePolicyNetCorpusDir(CorpusDir, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		return false;
	}

	FUERLPolicyArtifact Artifact;
	FUERLPolicyNetwork Network;
	const FString ArtifactPath = FPaths::Combine(CorpusDir, TEXT("mlp_2x64.uerlpol"));
	TestTrue(TEXT("build mlp_2x64"), LoadArtifactAndBuild(ArtifactPath, Artifact, Network, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		return false;
	}

	TArray<float> Wrong;
	Wrong.SetNumZeroed(Network.InputWidth() + 3);
	TArray<float> Action;
	TestFalse(TEXT("wrong width evaluate fails"), Network.Evaluate(Wrong, Action, Error));
	TestTrue(
		TEXT("error mentions observation width"),
		Error.Contains(FString::Printf(TEXT("%d"), Wrong.Num())));
	TestTrue(
		TEXT("error mentions model input width"),
		Error.Contains(FString::Printf(TEXT("%d"), Network.InputWidth())));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyNetworkPhantomXParityTest,
	"UERL.Unit.Policy.Network.PhantomXParity.ZeroObservation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyNetworkPhantomXParityTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyNetworkTestsPrivate;
	// Same 18 expected floats as the NNE parity fixture, tolerance 2e-5.
	FString CorpusDir;
	FString Error;
	TestTrue(TEXT("resolve policynet corpus"), ResolvePolicyNetCorpusDir(CorpusDir, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		return false;
	}

	const double StartSeconds = FPlatformTime::Seconds();
	const bool bOk = RunEvaluateCase(*this, CorpusDir, TEXT("phantomx_115"));
	const double ElapsedMs = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
	AddInfo(FString::Printf(
		TEXT("[VERIFY] phantomx_115 Build+Evaluate wall time %.3f ms (50 Hz budget 20 ms; not a gate)"),
		ElapsedMs));
	return bOk;
}

#if WITH_EDITOR
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyNetworkCookedModelPathTest,
	"UERL.Unit.Policy.Network.AC_UE_UNIT_POLICYNET_005.CookedModelDataPath",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyNetworkCookedModelPathTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyNetworkTestsPrivate;
	FString CorpusDir;
	FString Error;
	if (!TestTrue(TEXT("resolve policynet corpus"), ResolvePolicyNetCorpusDir(CorpusDir, Error)))
	{
		AddError(Error);
		return false;
	}

	TArray<uint8> Bytes;
	const FString ArtifactPath = FPaths::Combine(CorpusDir, TEXT("mlp_2x64.uerlpol"));
	if (!TestTrue(TEXT("read mlp_2x64.uerlpol"), FFileHelper::LoadFileToArray(Bytes, *ArtifactPath)))
	{
		return false;
	}

	const TStrongObjectPtr<UUERLPolicyAsset> Asset(
		NewObject<UUERLPolicyAsset>(GetTransientPackage()));
	if (!TestTrue(TEXT("import bytes into UUERLPolicyAsset"), Asset->SetImportedBytes(Bytes, Error)))
	{
		AddError(Error);
		return false;
	}

	UNNEModelData* CookedData = Asset->CookedModelData.Get();
	if (!TestNotNull(TEXT("CookedModelData populated on import"), CookedData))
	{
		return false;
	}
	TestEqual(TEXT("CookedModelData outer is PolicyAsset"), CookedData->GetOuter(), static_cast<UObject*>(Asset.Get()));

	// Passing an unloaded artifact proves Build uses CookedModelData directly without reading Artifact ONNX bytes.
	FUERLPolicyArtifact UnloadedArtifact;
	FUERLPolicyNetwork Network;
	if (!TestTrue(TEXT("build directly from CookedModelData"), Network.Build(UnloadedArtifact, Error, CookedData)))
	{
		AddError(Error);
		return false;
	}
	TestEqual(TEXT("cooked model input width"), Network.InputWidth(), 8);
	TestEqual(TEXT("cooked model output width"), Network.OutputWidth(), 4);
	const bool bParityOk = EvaluateReviewedCase(*this, Network, CorpusDir, TEXT("mlp_2x64"));

	// PreSave must refresh missing CookedModelData and survive empty or invalid bytes without crashing.
	Asset->CookedModelData = nullptr;
	{
		FObjectSaveContextData SaveData;
		Asset->PreSave(FObjectPreSaveContext(SaveData));
	}
	TestNotNull(TEXT("PreSave repopulates missing CookedModelData"), Asset->CookedModelData.Get());

	Asset->ArtifactBytes = {0x00, 0x01, 0x02, 0x03};
	{
		FObjectSaveContextData SaveData;
		Asset->PreSave(FObjectPreSaveContext(SaveData));
	}
	TestNull(TEXT("PreSave clears CookedModelData on invalid bytes"), Asset->CookedModelData.Get());

	Asset->ArtifactBytes.Reset();
	{
		FObjectSaveContextData SaveData;
		Asset->PreSave(FObjectPreSaveContext(SaveData));
	}
	TestNull(TEXT("PreSave clears CookedModelData on empty bytes"), Asset->CookedModelData.Get());

	return bParityOk;
}
#endif // WITH_EDITOR

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyNetworkTransientLifecycleTest,
	"UERL.Unit.Policy.Network.AC_UE_UNIT_POLICYNET_006.TransientModelDataLifecycle",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyNetworkTransientLifecycleTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyNetworkTestsPrivate;
	FString CorpusDir;
	FString Error;
	if (!TestTrue(TEXT("resolve policynet corpus"), ResolvePolicyNetCorpusDir(CorpusDir, Error)))
	{
		AddError(Error);
		return false;
	}

	TArray<uint8> Bytes;
	const FString ArtifactPath = FPaths::Combine(CorpusDir, TEXT("mlp_2x64.uerlpol"));
	if (!TestTrue(TEXT("read mlp_2x64.uerlpol"), FFileHelper::LoadFileToArray(Bytes, *ArtifactPath)))
	{
		return false;
	}

	FUERLPolicyArtifact Artifact;
	if (!TestTrue(TEXT("load mlp_2x64 artifact"), Artifact.LoadFromBytes(Bytes, Error)))
	{
		AddError(Error);
		return false;
	}

	const int32 OnnxByteCount = Artifact.OnnxBytes().Num();
	if (!TestTrue(TEXT("artifact has non-empty ONNX payload"), OnnxByteCount > 0 && Bytes.Num() >= OnnxByteCount))
	{
		return false;
	}
	FMemory::Memset(
		Bytes.GetData() + (Bytes.Num() - OnnxByteCount),
		0xFF,
		static_cast<SIZE_T>(OnnxByteCount));

	FUERLPolicyArtifact CorruptArtifact;
	if (!TestTrue(TEXT("load artifact with corrupt ONNX payload"), CorruptArtifact.LoadFromBytes(Bytes, Error)))
	{
		AddError(Error);
		return false;
	}

	FUERLPolicyNetwork Network;
#if WITH_EDITOR
	AddExpectedError(TEXT("Failed to load model because protobuf parsing failed"), EAutomationExpectedErrorFlags::Contains, 1);
	AddExpectedError(TEXT("Session creation failed"), EAutomationExpectedErrorFlags::Contains, 1);
#endif
	TestFalse(TEXT("corrupt ONNX artifact build fails"), Network.Build(CorruptArtifact, Error));
	TestFalse(TEXT("corrupt ONNX failure reports an error message"), Error.IsEmpty());
	TestFalse(TEXT("failed build leaves network unbuilt"), Network.IsBuilt());

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
