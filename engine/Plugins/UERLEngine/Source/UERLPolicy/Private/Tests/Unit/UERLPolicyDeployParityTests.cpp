#include "Misc/AutomationTest.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"
#include "UERLInterfaceTypes.h"
#include "UERLPolicyArtifact.h"
#include "UERLPolicyNetwork.h"
#include "UERLPolicyCore.h"
#include "UERLPolicyTestHelpers.h"

#if WITH_DEV_AUTOMATION_TESTS


namespace UERLPolicyDeployParityTestsPrivate
{
	using namespace UERLPolicyTestHelpers;

	bool ResolveDeployCorpusRoot(FString& OutDir, FString& OutError)
	{
		TArray<FString> Candidates;
		Candidates.Add(FPaths::ConvertRelativePathToFull(FPaths::Combine(
			FPaths::ProjectDir(), TEXT(".."), TEXT("tests"), TEXT("parity"), TEXT("cases"), TEXT("deploy"))));
		Candidates.Add(FPaths::ConvertRelativePathToFull(FPaths::Combine(
			FPaths::ProjectDir(), TEXT("tests"), TEXT("parity"), TEXT("cases"), TEXT("deploy"))));

		for (const FString& Candidate : Candidates)
		{
			if (FPaths::DirectoryExists(Candidate))
			{
				OutDir = Candidate;
				return true;
			}
		}

		OutError = TEXT("deploy parity corpus root not found; tried:");
		for (const FString& Candidate : Candidates)
		{
			OutError += FString::Printf(TEXT("\n  %s"), *Candidate);
		}
		return false;
	}

	bool CollectDeployCasePaths(const FString& CorpusRoot, TArray<FString>& OutPaths, FString& OutError)
	{
		TArray<FString> TaskDirs;
		IFileManager::Get().FindFiles(TaskDirs, *FPaths::Combine(CorpusRoot, TEXT("*")), false, true);
		TaskDirs.Sort();

		OutPaths.Reset();
		for (const FString& Task : TaskDirs)
		{
			const FString TaskPath = FPaths::Combine(CorpusRoot, Task);
			TArray<FString> Names;
			IFileManager::Get().FindFiles(Names, *FPaths::Combine(TaskPath, TEXT("*.json")), true, false);
			Names.Sort();
			for (const FString& Name : Names)
			{
				OutPaths.Add(FPaths::Combine(TaskPath, Name));
			}
		}

		if (OutPaths.Num() == 0)
		{
			OutError = FString::Printf(
				TEXT("no deploy parity cases under '%s' (zero cases must fail)"),
				*CorpusRoot);
			return false;
		}
		return true;
	}

	bool RunDeployCase(FAutomationTestBase& Test, const FString& CasePath)
	{
		FString Error;
		TSharedPtr<FJsonObject> Root;
		if (!LoadJsonObject(CasePath, Root, Error))
		{
			Test.AddError(Error);
			return false;
		}

		FString ArtifactRelative;
		if (!Root->TryGetStringField(TEXT("artifact"), ArtifactRelative) || ArtifactRelative.IsEmpty())
		{
			Test.AddError(FString::Printf(TEXT("%s missing artifact"), *CasePath));
			return false;
		}

		const TArray<TSharedPtr<FJsonValue>>* StepsValues = nullptr;
		if (!Root->TryGetArrayField(TEXT("steps"), StepsValues) || StepsValues == nullptr)
		{
			Test.AddError(FString::Printf(TEXT("%s missing steps"), *CasePath));
			return false;
		}
		Test.TestTrue(
			*FString::Printf(TEXT("%s has >= 3 steps"), *CasePath),
			StepsValues->Num() >= 3);
		if (StepsValues->Num() < 3)
		{
			return false;
		}

		double Tolerance = 2.0e-5;
		Root->TryGetNumberField(TEXT("tolerance"), Tolerance);

		FString ArtifactPath;
		if (!ResolveArtifactPath(ArtifactRelative, ArtifactPath, Error))
		{
			Test.AddError(Error);
			return false;
		}

		FUERLPolicyCore Core;
		if (!Core.Artifact.Load(ArtifactPath, Error))
		{
			Test.AddError(FString::Printf(TEXT("%s load artifact: %s"), *CasePath, *Error));
			return false;
		}

		const TSharedPtr<FJsonObject> FirstStep = (*StepsValues)[0]->AsObject();
		if (!FirstStep.IsValid())
		{
			Test.AddError(FString::Printf(TEXT("%s step 0 not an object"), *CasePath));
			return false;
		}
		const TSharedPtr<FJsonObject>* FirstRaw = nullptr;
		if (!FirstStep->TryGetObjectField(TEXT("raw_state"), FirstRaw) || !FirstRaw || !FirstRaw->IsValid())
		{
			Test.AddError(FString::Printf(TEXT("%s step 0 missing raw_state"), *CasePath));
			return false;
		}

		TArray<FUERLFieldDescriptor> StateFields;
		TArray<float> ScratchFlat;
		if (!PackRawStateFromNamed(Core.Artifact.ObservationPlan(), *FirstRaw, StateFields, ScratchFlat, Error))
		{
			Test.AddError(FString::Printf(TEXT("%s layout: %s"), *CasePath, *Error));
			return false;
		}
		if (!Core.Compile(StateFields, Core.Artifact.RobotRuntime().Actuators.Num(), Error))
		{
			Test.AddError(FString::Printf(TEXT("%s compile core: %s"), *CasePath, *Error));
			return false;
		}

		bool bAllOk = true;
		for (int32 StepIndex = 0; StepIndex < StepsValues->Num(); ++StepIndex)
		{
			const TSharedPtr<FJsonObject> Step = (*StepsValues)[StepIndex]->AsObject();
			if (!Step.IsValid())
			{
				Test.AddError(FString::Printf(TEXT("%s step %d not an object"), *CasePath, StepIndex));
				return false;
			}
			const TSharedPtr<FJsonObject>* RawObject = nullptr;
			if (!Step->TryGetObjectField(TEXT("raw_state"), RawObject) || !RawObject || !RawObject->IsValid())
			{
				Test.AddError(FString::Printf(TEXT("%s step %d missing raw_state"), *CasePath, StepIndex));
				return false;
			}
			TArray<FUERLFieldDescriptor> StepFields;
			TArray<float> RawFlat;
			if (!PackRawStateFromNamed(Core.Artifact.ObservationPlan(), *RawObject, StepFields, RawFlat, Error))
			{
				Test.AddError(FString::Printf(TEXT("%s step %d pack: %s"), *CasePath, StepIndex, *Error));
				return false;
			}
			const TSharedPtr<FJsonObject>* CommandsObject = nullptr;
			if (!Step->TryGetObjectField(TEXT("commands"), CommandsObject) || !CommandsObject || !CommandsObject->IsValid())
			{
				Test.AddError(FString::Printf(TEXT("%s step %d missing commands"), *CasePath, StepIndex));
				return false;
			}
			FUERLPolicyCommands Commands;
			for (const FUERLPolicyCommandChannel& Channel : Core.RequiredCommandChannels)
			{
				const TArray<TSharedPtr<FJsonValue>>* ChannelValues = nullptr;
				if (!(*CommandsObject)->TryGetArrayField(Channel.Name.ToString(), ChannelValues))
				{
					Test.AddError(FString::Printf(TEXT("%s step %d missing command '%s'"), *CasePath, StepIndex, *Channel.Name.ToString()));
					return false;
				}
				TArray<float> ChannelFloats;
				if (!ParseFloatArray(ChannelValues, ChannelFloats, Error))
				{
					Test.AddError(Error);
					return false;
				}
				Commands.Set(Channel.Name, ChannelFloats);
			}
			if (!Core.Step(RawFlat, Commands, Core.Artifact.Timing().DtMin(), 0.0, Error))
			{
				Test.AddError(FString::Printf(TEXT("%s step %d core: %s"), *CasePath, StepIndex, *Error));
				return false;
			}
			TArray<float> ExpectedAction;
			TArray<float> ExpectedTargets;
			const TArray<TSharedPtr<FJsonValue>>* ExpectedActionValues = nullptr;
			const TArray<TSharedPtr<FJsonValue>>* ExpectedTargetsValues = nullptr;
			if (!Step->TryGetArrayField(TEXT("expected_action"), ExpectedActionValues)
				|| !Step->TryGetArrayField(TEXT("expected_targets"), ExpectedTargetsValues)
				|| !ParseFloatArray(ExpectedActionValues, ExpectedAction, Error)
				|| !ParseFloatArray(ExpectedTargetsValues, ExpectedTargets, Error))
			{
				Test.AddError(FString::Printf(TEXT("%s step %d expected_action/targets: %s"), *CasePath, StepIndex, *Error));
				return false;
			}
			const FString ActionLabel = FString::Printf(TEXT("%s step %d action"), *CasePath, StepIndex);
			const FString TargetsLabel = FString::Printf(TEXT("%s step %d targets"), *CasePath, StepIndex);
			bAllOk = AssertFloatCloseAtolRtol(Test, ActionLabel, Core.Action, ExpectedAction, static_cast<float>(Tolerance)) && bAllOk;
			bAllOk = AssertFloatCloseAtolRtol(Test, TargetsLabel, Core.Targets, ExpectedTargets, static_cast<float>(Tolerance)) && bAllOk;
			Core.CommitActionHistory();
		}

		return bAllOk;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyDeployParityCorpusTest,
	"UERL.Unit.Policy.DeployParity.AC_PARITY_DEPLOY.Corpus",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyDeployParityCorpusTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyDeployParityTestsPrivate;
	FString CorpusRoot;
	FString Error;
	TestTrue(TEXT("resolve deploy corpus root"), ResolveDeployCorpusRoot(CorpusRoot, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		return false;
	}

	TArray<FString> CasePaths;
	TestTrue(TEXT("collect deploy cases"), CollectDeployCasePaths(CorpusRoot, CasePaths, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		return false;
	}

	bool bAllOk = true;
	for (const FString& CasePath : CasePaths)
	{
		bAllOk = RunDeployCase(*this, CasePath) && bAllOk;
	}
	return bAllOk;
}

#endif
