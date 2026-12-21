#include "Misc/AutomationTest.h"

#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "UERLPolicyArtifact.h"
#include "UERLPolicyArtifactFixture.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UERLPolicyArtifactTestsPrivate
{
	bool ResolveArtifactCorpusDir(FString& OutDir, FString& OutError)
	{
		TArray<FString> Candidates;
		Candidates.Add(FPaths::ConvertRelativePathToFull(FPaths::Combine(
			FPaths::ProjectDir(), TEXT(".."), TEXT("tests"), TEXT("parity"), TEXT("cases"), TEXT("artifact"))));
		Candidates.Add(FPaths::ConvertRelativePathToFull(FPaths::Combine(
			FPaths::ProjectDir(), TEXT("tests"), TEXT("parity"), TEXT("cases"), TEXT("artifact"))));

		for (const FString& Candidate : Candidates)
		{
			if (FPaths::DirectoryExists(Candidate))
			{
				OutDir = Candidate;
				return true;
			}
		}

		OutError = TEXT("artifact corpus directory not found; tried:");
		for (const FString& Candidate : Candidates)
		{
			OutError += FString::Printf(TEXT("\n  %s"), *Candidate);
		}
		return false;
	}

	bool ListArtifactCases(const FString& CorpusDir, TArray<FString>& OutArtifactPaths, FString& OutError)
	{
		TArray<FString> Names;
		IFileManager::Get().FindFiles(Names, *FPaths::Combine(CorpusDir, TEXT("*.onnx")), true, false);
		Names.Sort();
		OutArtifactPaths.Reset();
		for (const FString& Name : Names)
		{
			OutArtifactPaths.Add(FPaths::Combine(CorpusDir, Name));
		}
		if (OutArtifactPaths.Num() == 0)
		{
			OutError = FString::Printf(TEXT("no *.onnx cases under '%s'"), *CorpusDir);
			return false;
		}
		return true;
	}

	bool LoadExpected(const FString& Path, TSharedPtr<FJsonObject>& OutObject, FString& OutError)
	{
		FString Text;
		if (!FFileHelper::LoadFileToString(Text, *Path))
		{
			OutError = FString::Printf(TEXT("could not read expected json '%s'"), *Path);
			return false;
		}
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Text);
		if (!FJsonSerializer::Deserialize(Reader, OutObject) || !OutObject.IsValid())
		{
			OutError = TEXT("expected json failed to deserialize");
			return false;
		}
		return true;
	}

	void ExpectStringArrayField(
		FAutomationTestBase& Test,
		const TSharedPtr<FJsonObject>& Object,
		const TCHAR* Field,
		const TArray<FName>& Actual,
		const FString& Label)
	{
		const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
		Test.TestTrue(*(Label + TEXT(" array present")), Object->TryGetArrayField(Field, Values) && Values != nullptr);
		if (Values == nullptr)
		{
			return;
		}
		Test.TestEqual(*(Label + TEXT(" count")), Actual.Num(), Values->Num());
		for (int32 Index = 0; Index < Values->Num() && Index < Actual.Num(); ++Index)
		{
			FString Expected;
			(*Values)[Index]->TryGetString(Expected);
			Test.TestEqual(
				*FString::Printf(TEXT("%s[%d]"), *Label, Index),
				Actual[Index],
				FName(*Expected));
		}
	}

	void ExpectIntArrayField(
		FAutomationTestBase& Test,
		const TSharedPtr<FJsonObject>& Object,
		const TCHAR* Field,
		const TArray<int32>& Actual,
		const FString& Label)
	{
		const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
		Test.TestTrue(*(Label + TEXT(" array present")), Object->TryGetArrayField(Field, Values) && Values != nullptr);
		if (Values == nullptr)
		{
			return;
		}
		Test.TestEqual(*(Label + TEXT(" count")), Actual.Num(), Values->Num());
		for (int32 Index = 0; Index < Values->Num() && Index < Actual.Num(); ++Index)
		{
			const int32 Expected = static_cast<int32>((*Values)[Index]->AsNumber());
			Test.TestEqual(*FString::Printf(TEXT("%s[%d]"), *Label, Index), Actual[Index], Expected);
		}
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyArtifactLoadCorpusTest,
	"UERL.Unit.Policy.Artifact.AC_UE_UNIT_ARTIFACT_001.LoadPythonCorpus",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyArtifactLoadCorpusTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyArtifactTestsPrivate;
	FString CorpusDir;
	FString Error;
	TestTrue(TEXT("resolve artifact corpus directory"), ResolveArtifactCorpusDir(CorpusDir, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		return false;
	}

	TArray<FString> ArtifactPaths;
	TestTrue(TEXT("traverse *.onnx cases"), ListArtifactCases(CorpusDir, ArtifactPaths, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		return false;
	}

	for (const FString& ArtifactPath : ArtifactPaths)
	{
		const FString Stem = FPaths::GetBaseFilename(ArtifactPath);
		const FString ExpectedPath = FPaths::Combine(CorpusDir, Stem + TEXT(".expected.json"));
		TestTrue(*FString::Printf(TEXT("expected json beside %s"), *Stem), FPaths::FileExists(ExpectedPath));

		TSharedPtr<FJsonObject> Expected;
		TestTrue(*FString::Printf(TEXT("load expected json for %s"), *Stem), LoadExpected(ExpectedPath, Expected, Error));
		if (!Expected.IsValid())
		{
			AddError(Error);
			return false;
		}

		FUERLPolicyArtifact Artifact;
		TestTrue(*FString::Printf(TEXT("Load accepts Python-written corpus %s"), *Stem), Artifact.Load(ArtifactPath, Error));
		if (!Error.IsEmpty())
		{
			AddError(Error);
			return false;
		}

		FString ExpectedTask;
		FString ExpectedRobot;
		Expected->TryGetStringField(TEXT("task_id"), ExpectedTask);
		Expected->TryGetStringField(TEXT("robot_id"), ExpectedRobot);
		TestEqual(*FString::Printf(TEXT("%s task_id"), *Stem), Artifact.TaskId(), FName(*ExpectedTask));
		TestEqual(*FString::Printf(TEXT("%s robot_id"), *Stem), Artifact.RobotId(), FName(*ExpectedRobot));

		const TSharedPtr<FJsonObject>* ObservationExpected = nullptr;
		Expected->TryGetObjectField(TEXT("observation"), ObservationExpected);
		TestTrue(*FString::Printf(TEXT("%s observation object"), *Stem), ObservationExpected && ObservationExpected->IsValid());
		if (ObservationExpected && ObservationExpected->IsValid())
		{
			TArray<FName> OpNames;
			TArray<int32> Widths;
			for (const FUERLPlanOp& Op : Artifact.ObservationPlan().Ops)
			{
				OpNames.Add(Op.Op);
				Widths.Add(Op.Width);
			}
			ExpectStringArrayField(*this, *ObservationExpected, TEXT("ops"), OpNames, Stem + TEXT(" obs.ops"));
			ExpectIntArrayField(*this, *ObservationExpected, TEXT("widths"), Widths, Stem + TEXT(" obs.widths"));

			const TSharedPtr<FJsonObject>* GroupsExpected = nullptr;
			(*ObservationExpected)->TryGetObjectField(TEXT("groups"), GroupsExpected);
			TestTrue(*FString::Printf(TEXT("%s obs.groups object"), *Stem), GroupsExpected && GroupsExpected->IsValid());
			if (GroupsExpected && GroupsExpected->IsValid())
			{
				TestEqual(
					*FString::Printf(TEXT("%s obs.groups count"), *Stem),
					Artifact.ObservationPlan().Groups.Num(),
					(*GroupsExpected)->Values.Num());
				for (const TPair<FName, TArray<FName>>& Pair : Artifact.ObservationPlan().Groups)
				{
					const TArray<TSharedPtr<FJsonValue>>* Members = nullptr;
					(*GroupsExpected)->TryGetArrayField(Pair.Key.ToString(), Members);
					TestTrue(*FString::Printf(TEXT("%s group %s present"), *Stem, *Pair.Key.ToString()), Members != nullptr);
					if (Members)
					{
						TestEqual(
							*FString::Printf(TEXT("%s group %s size"), *Stem, *Pair.Key.ToString()),
							Pair.Value.Num(),
							Members->Num());
						for (int32 Index = 0; Index < Members->Num() && Index < Pair.Value.Num(); ++Index)
						{
							FString ExpectedMember;
							(*Members)[Index]->TryGetString(ExpectedMember);
							TestEqual(
								*FString::Printf(TEXT("%s group %s[%d]"), *Stem, *Pair.Key.ToString(), Index),
								Pair.Value[Index],
								FName(*ExpectedMember));
						}
					}
				}
			}

			const TSharedPtr<FJsonObject>* GroupWidthsExpected = nullptr;
			(*ObservationExpected)->TryGetObjectField(TEXT("group_widths"), GroupWidthsExpected);
			TestTrue(
				*FString::Printf(TEXT("%s obs.group_widths object"), *Stem),
				GroupWidthsExpected && GroupWidthsExpected->IsValid());
			if (GroupWidthsExpected && GroupWidthsExpected->IsValid())
			{
				TestEqual(
					*FString::Printf(TEXT("%s obs.group_widths count"), *Stem),
					Artifact.ObservationPlan().GroupWidths.Num(),
					(*GroupWidthsExpected)->Values.Num());
				for (const TPair<FName, int32>& Pair : Artifact.ObservationPlan().GroupWidths)
				{
					double ExpectedWidth = 0.0;
					TestTrue(
						*FString::Printf(TEXT("%s group_width %s present"), *Stem, *Pair.Key.ToString()),
						(*GroupWidthsExpected)->TryGetNumberField(Pair.Key.ToString(), ExpectedWidth));
					TestEqual(
						*FString::Printf(TEXT("%s group_width %s"), *Stem, *Pair.Key.ToString()),
						Pair.Value,
						static_cast<int32>(ExpectedWidth));
				}
			}
		}

		const TSharedPtr<FJsonObject>* ActionExpected = nullptr;
		Expected->TryGetObjectField(TEXT("action"), ActionExpected);
		TestTrue(*FString::Printf(TEXT("%s action object"), *Stem), ActionExpected && ActionExpected->IsValid());
		if (ActionExpected && ActionExpected->IsValid())
		{
			TArray<FName> OpNames;
			TArray<int32> Widths;
			for (const FUERLPlanOp& Op : Artifact.ActionPlan().Ops)
			{
				OpNames.Add(Op.Op);
				Widths.Add(Op.Width);
			}
			ExpectStringArrayField(*this, *ActionExpected, TEXT("ops"), OpNames, Stem + TEXT(" action.ops"));
			ExpectIntArrayField(*this, *ActionExpected, TEXT("widths"), Widths, Stem + TEXT(" action.widths"));
			ExpectStringArrayField(
				*this,
				*ActionExpected,
				TEXT("command_fields"),
				Artifact.ActionPlan().CommandFields,
				Stem + TEXT(" action.command_fields"));
			double ExpectedPolicyWidth = 0.0;
			TestTrue(
				*FString::Printf(TEXT("%s action.policy_width present"), *Stem),
				(*ActionExpected)->TryGetNumberField(TEXT("policy_width"), ExpectedPolicyWidth));
			TestEqual(
				*FString::Printf(TEXT("%s action.policy_width"), *Stem),
				Artifact.ActionPlan().PolicyWidth,
				static_cast<int32>(ExpectedPolicyWidth));
		}

		const TSharedPtr<FJsonObject>* RobotRuntimeExpected = nullptr;
		Expected->TryGetObjectField(TEXT("robot_runtime"), RobotRuntimeExpected);
		TestTrue(
			*FString::Printf(TEXT("%s robot_runtime object"), *Stem),
			RobotRuntimeExpected && RobotRuntimeExpected->IsValid());
		if (RobotRuntimeExpected && RobotRuntimeExpected->IsValid())
		{
			const TArray<TSharedPtr<FJsonValue>>* ExpectedActuators = nullptr;
			TestTrue(
				*FString::Printf(TEXT("%s robot_runtime.actuators present"), *Stem),
				(*RobotRuntimeExpected)->TryGetArrayField(TEXT("actuators"), ExpectedActuators)
					&& ExpectedActuators != nullptr);
			if (ExpectedActuators != nullptr)
			{
				TestEqual(
					*FString::Printf(TEXT("%s robot_runtime.actuators count"), *Stem),
					Artifact.RobotRuntime().Actuators.Num(),
					ExpectedActuators->Num());
				for (int32 Index = 0;
					Index < ExpectedActuators->Num() && Index < Artifact.RobotRuntime().Actuators.Num();
					++Index)
				{
					const TSharedPtr<FJsonObject>* ActuatorObject = nullptr;
					TestTrue(
						*FString::Printf(TEXT("%s actuator[%d] object"), *Stem, Index),
						(*ExpectedActuators)[Index].IsValid()
							&& (*ExpectedActuators)[Index]->TryGetObject(ActuatorObject)
							&& ActuatorObject
							&& ActuatorObject->IsValid());
					if (!ActuatorObject || !ActuatorObject->IsValid())
					{
						continue;
					}
					FString ExpectedJoint;
					double ExpectedStiffness = 0.0;
					double ExpectedDamping = 0.0;
					double ExpectedEffort = 0.0;
					double ExpectedDefault = 0.0;
					(*ActuatorObject)->TryGetStringField(TEXT("joint"), ExpectedJoint);
					(*ActuatorObject)->TryGetNumberField(TEXT("stiffness"), ExpectedStiffness);
					(*ActuatorObject)->TryGetNumberField(TEXT("damping"), ExpectedDamping);
					(*ActuatorObject)->TryGetNumberField(TEXT("effort_limit"), ExpectedEffort);
					(*ActuatorObject)->TryGetNumberField(TEXT("default_position"), ExpectedDefault);
					const FUERLPolicyRobotRuntimeActuator& Actual = Artifact.RobotRuntime().Actuators[Index];
					TestEqual(
						*FString::Printf(TEXT("%s actuator[%d].joint"), *Stem, Index),
						Actual.JointName,
						FName(*ExpectedJoint));
					TestEqual(
						*FString::Printf(TEXT("%s actuator[%d].stiffness"), *Stem, Index),
						Actual.Stiffness,
						ExpectedStiffness);
					TestEqual(
						*FString::Printf(TEXT("%s actuator[%d].damping"), *Stem, Index),
						Actual.Damping,
						ExpectedDamping);
					TestEqual(
						*FString::Printf(TEXT("%s actuator[%d].effort_limit"), *Stem, Index),
						Actual.EffortLimit,
						ExpectedEffort);
					TestEqual(
						*FString::Printf(TEXT("%s actuator[%d].default_position"), *Stem, Index),
						Actual.DefaultPosition,
						ExpectedDefault);
				}
			}
		}

		double ExpectedNBytes = 0.0;
		TestTrue(
			*FString::Printf(TEXT("%s onnx_nbytes present"), *Stem),
			Expected->TryGetNumberField(TEXT("onnx_nbytes"), ExpectedNBytes));
		TArray<uint8> FileBytes;
		TestTrue(
			*FString::Printf(TEXT("%s read raw onnx file"), *Stem),
			FFileHelper::LoadFileToArray(FileBytes, *ArtifactPath));
		TestTrue(
			*FString::Printf(TEXT("%s onnx byte count includes embedded metadata"), *Stem),
			Artifact.OnnxBytes().Num() >= static_cast<int32>(ExpectedNBytes));
		TestEqual(
			*FString::Printf(TEXT("%s onnx matches complete annotated file"), *Stem),
			Artifact.OnnxBytes().Num(),
			FileBytes.Num());
		TestTrue(
			*FString::Printf(TEXT("%s onnx bytes bitwise match file"), *Stem),
			Artifact.OnnxBytes().Num() == FileBytes.Num()
				&& FMemory::Memcmp(
					   Artifact.OnnxBytes().GetData(),
					   FileBytes.GetData(),
					   FileBytes.Num())
					== 0);

		FUERLPolicyArtifact Reloaded;
		TestTrue(*FString::Printf(TEXT("%s reload"), *Stem), Reloaded.Load(ArtifactPath, Error));
		TestEqual(
			*FString::Printf(TEXT("%s reload onnx count"), *Stem),
			Reloaded.OnnxBytes().Num(),
			Artifact.OnnxBytes().Num());
		TestTrue(
			*FString::Printf(TEXT("%s reload onnx bitwise"), *Stem),
			Reloaded.OnnxBytes().Num() == Artifact.OnnxBytes().Num()
				&& FMemory::Memcmp(
					   Reloaded.OnnxBytes().GetData(),
					   Artifact.OnnxBytes().GetData(),
					   Artifact.OnnxBytes().Num())
					== 0);
	}

	AddInfo(TEXT("[VERIFY] AC_UE_UNIT_ARTIFACT_001: traverse corpus; Load plans + ONNX match expected"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyArtifactCorruptionsTest,
	"UERL.Unit.Policy.Artifact.AC_UE_UNIT_ARTIFACT_002.CorruptContainers",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyArtifactCorruptionsTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyArtifactTestsPrivate;
	FString CorpusDir;
	FString Error;
	TestTrue(TEXT("resolve artifact corpus directory"), ResolveArtifactCorpusDir(CorpusDir, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		return false;
	}

	TArray<FString> ArtifactPaths;
	TestTrue(TEXT("traverse *.onnx cases"), ListArtifactCases(CorpusDir, ArtifactPaths, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		return false;
	}

	TArray<uint8> Good;
	if (!TestTrue(TEXT("read first corpus as corruption baseline"),
		FFileHelper::LoadFileToArray(Good, *ArtifactPaths[0])))
	{
		return false;
	}
	FUERLPolicyArtifact Baseline;
	if (!TestTrue(TEXT("corruption baseline is a valid artifact"), Baseline.LoadFromBytes(Good, Error)))
	{
		AddError(Error);
		return false;
	}

	auto ExpectLoadFails = [this](const TArray<uint8>& Bytes, const TCHAR* Label, const TCHAR* ExpectedToken)
	{
		FUERLPolicyArtifact Artifact;
		FString LoadError;
		const bool bOk = Artifact.LoadFromBytes(Bytes, LoadError);
		TestFalse(*FString::Printf(TEXT("%s must fail Load"), Label), bOk);
		TestFalse(*FString::Printf(TEXT("%s must not mark loaded"), Label), Artifact.IsLoaded());
		TestFalse(*FString::Printf(TEXT("%s must report error"), Label), LoadError.IsEmpty());
		TestTrue(
			*FString::Printf(TEXT("%s error mentions %s"), Label, ExpectedToken),
			LoadError.Contains(ExpectedToken, ESearchCase::IgnoreCase));
	};

	{
		TArray<uint8> Bytes;
		if (!TestTrue(TEXT("read FlatWalk sample"), FFileHelper::LoadFileToArray(Bytes, *FPaths::Combine(
			FPaths::ProjectDir(), TEXT("Plugins/UERLEngine/Content/Samples/PhantomX/DA_PhantomX_FlatWalk.onnx"))))) { return false; }
		FUERLPolicyArtifact Sample;
		if (!TestTrue(TEXT("sample accepts actuator order distinct from topology"), Sample.LoadFromBytes(Bytes, Error)))
		{
			AddError(Error);
			return false;
		}
		for (const FString Field : { TEXT("joint"), TEXT("command_fields"), TEXT("slice") })
		{
			TSharedPtr<FJsonObject> Json;
			if (!ReadArtifactJson(Bytes, Json, Error)) { AddError(Error); return false; }
			const auto& Plan = Json->GetObjectField(TEXT("action_plan"));
			if (Field == TEXT("joint"))
			{
				const auto& Rows = Json->GetObjectField(TEXT("robot_runtime"))->GetArrayField(TEXT("actuators"));
				const FString First = Rows[0]->AsObject()->GetStringField(Field);
				Rows[0]->AsObject()->SetStringField(Field, Rows[1]->AsObject()->GetStringField(Field));
				Rows[1]->AsObject()->SetStringField(Field, First);
			}
			else if (Field == TEXT("command_fields"))
			{
				auto Fields = Plan->GetArrayField(Field);
				Fields.Swap(0, 1);
				Plan->SetArrayField(Field, Fields);
			}
			else
			{
				TArray<TSharedPtr<FJsonObject>> Slices;
				for (const auto& Value : Plan->GetArrayField(TEXT("ops")))
				{
					const auto& Op = Value->AsObject();
					if (Op->GetStringField(TEXT("op")) == Field) { Slices.Add(Op->GetObjectField(TEXT("params"))); }
				}
				if (!TestTrue(TEXT("sample has multiple slices"), Slices.Num() >= 2)) { return false; }
				const double First = Slices[0]->GetNumberField(TEXT("start"));
				Slices[0]->SetNumberField(TEXT("start"), Slices[1]->GetNumberField(TEXT("start")));
				Slices[1]->SetNumberField(TEXT("start"), First);
			}
			TArray<uint8> Invalid;
			if (!RewriteArtifactJson(Bytes, Json.ToSharedRef(), Invalid, Error)) { AddError(Error); return false; }
			ExpectLoadFails(Invalid, *Field, *Field);
		}
	}

	{
		TArray<uint8> InputBytes;
		if (!TestTrue(TEXT("read declared-input artifact"), FFileHelper::LoadFileToArray(InputBytes,
			*FPaths::Combine(FPaths::ProjectDir(), TEXT("../tests/parity/cases/inputs/controller_inputs.onnx"))))) { return false; }
		FUERLPolicyArtifact InputBaseline;
		if (!TestTrue(TEXT("valid v2 declared-input baseline"), InputBaseline.LoadFromBytes(InputBytes, Error))) { return false; }
		TSharedPtr<FJsonObject> Root;
		if (!TestTrue(TEXT("read v2 JSON"), ReadArtifactJson(InputBytes, Root, Error))) { return false; }
		Root->RemoveField(TEXT("input_contract"));
		TArray<uint8> Missing;
		if (!TestTrue(TEXT("rewrite missing contract"), RewriteArtifactJson(InputBytes, Root.ToSharedRef(), Missing, Error))) { return false; }
		ExpectLoadFails(Missing, TEXT("missing_contract"), TEXT("input_contract"));
	}

	{
		for (const TCHAR* Field : { TEXT("axis"), TEXT("coordinate"), TEXT("unit"), TEXT("target_mode"), TEXT("index") })
		{
			TSharedPtr<FJsonObject> Json;
			if (!ReadArtifactJson(Good, Json, Error)) { AddError(Error); return false; }
			const auto& Runtime = Json->GetObjectField(TEXT("robot_runtime"));
			TArray<TSharedPtr<FJsonValue>> Rows = Runtime->GetArrayField(TEXT("actuators"));
			if (FCString::Strcmp(Field, TEXT("index")) == 0)
			{
				Rows.Swap(0, 1);
				Runtime->SetArrayField(TEXT("actuators"), Rows);
			}
			else
			{
				Rows[0]->AsObject()->SetStringField(Field, TEXT("z"));
			}
			TArray<uint8> Invalid;
			if (!RewriteArtifactJson(Good, Json.ToSharedRef(), Invalid, Error)) { AddError(Error); return false; }
			ExpectLoadFails(Invalid, Field, Field);
		}
	}
	{
		TSharedPtr<FJsonObject> Json;
		TArray<uint8> MissingLayout;
		if (!ReadArtifactJson(Good, Json, Error)) { AddError(Error); return false; }
		Json->RemoveField(TEXT("frame_layout"));
		if (!RewriteArtifactJson(Good, Json.ToSharedRef(), MissingLayout, Error)) { AddError(Error); return false; }
		ExpectLoadFails(MissingLayout, TEXT("missing frame_layout"), TEXT("frame_layout"));
	}
	{
		TArray<uint8> Truncated = Good;
		Truncated.Pop();
		ExpectLoadFails(Truncated, TEXT("truncated protobuf"), TEXT("ONNX"));
	}
	{
		const ANSICHAR Key[] = "kinegen.policy";
		TArray<uint8> Missing = Good;
		for (int32 Index = 0; Index + 14 <= Missing.Num(); ++Index)
		{
			if (!FMemory::Memcmp(Missing.GetData() + Index, Key, 14))
			{
				Missing[Index] = 'x';
			}
		}
		ExpectLoadFails(Missing, TEXT("missing contract"), TEXT("missing"));
		TArray<uint8> Duplicate = Good;
		Duplicate.Append({114, 20, 10, 14});
		Duplicate.Append(reinterpret_cast<const uint8*>(Key), 14);
		Duplicate.Append({18, 2, 123, 125});
		ExpectLoadFails(Duplicate, TEXT("duplicate contract"), TEXT("duplicate"));
		TArray<uint8> Repeated = Missing;
		const ANSICHAR Json[] = R"({"x":1,"x":2})";
		Repeated.Append({114, 31, 10, 14});
		Repeated.Append(reinterpret_cast<const uint8*>(Key), 14);
		Repeated.Append({18, 13});
		Repeated.Append(reinterpret_cast<const uint8*>(Json), sizeof(Json) - 1);
		ExpectLoadFails(Repeated, TEXT("duplicate JSON key"), TEXT("duplicate"));
		Missing.Append({114, 19, 10, 14});
		Missing.Append(reinterpret_cast<const uint8*>(Key), 14);
		Missing.Append({18, 1, 123});
		ExpectLoadFails(Missing, TEXT("malformed contract"), TEXT("JSON"));
	}

	AddInfo(TEXT("[VERIFY] AC_UE_UNIT_ARTIFACT_002: corrupt ONNX metadata rejected"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyArtifactTimingTest,
	"UERL.Unit.Policy.Artifact.AC_UE_UNIT_TIMING_001.TimingAndDerivedBounds",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyArtifactTimingTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyArtifactTestsPrivate;
	FString CorpusDir;
	FString Error;
	TestTrue(TEXT("resolve artifact corpus directory"), ResolveArtifactCorpusDir(CorpusDir, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		return false;
	}

	TArray<FString> ArtifactPaths;
	TestTrue(TEXT("traverse *.onnx cases"), ListArtifactCases(CorpusDir, ArtifactPaths, Error));
	if (!Error.IsEmpty() || ArtifactPaths.Num() == 0)
	{
		AddError(Error.IsEmpty() ? TEXT("artifact corpus is empty") : Error);
		return false;
	}

	TArray<uint8> Good;
	TestTrue(TEXT("read timing corpus"), FFileHelper::LoadFileToArray(Good, *ArtifactPaths[0]));
	TSharedPtr<FJsonObject> Root;
	TestTrue(TEXT("parse timing corpus JSON"), ReadArtifactJson(Good, Root, Error));
	if (!Root.IsValid())
	{
		AddError(Error);
		return false;
	}

	FUERLPolicyArtifact Artifact;
	TestTrue(TEXT("timing corpus loads"), Artifact.LoadFromBytes(Good, Error));
	if (!Artifact.IsLoaded())
	{
		AddError(Error);
		return false;
	}
	const TSharedPtr<FJsonObject>* TimingObject = nullptr;
	TestTrue(TEXT("timing object is present"), Root->TryGetObjectField(TEXT("timing"), TimingObject));
	if (TimingObject == nullptr || !TimingObject->IsValid())
	{
		AddError(TEXT("timing object was not present in the corpus JSON"));
		return false;
	}
	double ExpectedPhysicsDt = 0.0;
	double ExpectedMin = 0.0;
	double ExpectedMax = 0.0;
	TestTrue(TEXT("timing physics_dt is present"), (*TimingObject)->TryGetNumberField(TEXT("physics_dt"), ExpectedPhysicsDt));
	TestTrue(TEXT("timing decimation_min is present"), (*TimingObject)->TryGetNumberField(TEXT("decimation_min"), ExpectedMin));
	TestTrue(TEXT("timing decimation_max is present"), (*TimingObject)->TryGetNumberField(TEXT("decimation_max"), ExpectedMax));
	TestTrue(TEXT("physics_dt round-trips"), FMath::IsNearlyEqual(Artifact.Timing().PhysicsDt, ExpectedPhysicsDt, 1.0e-12));
	TestEqual(TEXT("decimation_min round-trips"), Artifact.Timing().DecimationMin, static_cast<int32>(ExpectedMin));
	TestEqual(TEXT("decimation_max round-trips"), Artifact.Timing().DecimationMax, static_cast<int32>(ExpectedMax));
	TestTrue(
		TEXT("DtMin is derived from physics_dt and decimation_min"),
		FMath::IsNearlyEqual(Artifact.Timing().DtMin(), ExpectedPhysicsDt * ExpectedMin, 1.0e-12));
	TestTrue(
		TEXT("DtMax is derived from physics_dt and decimation_max"),
		FMath::IsNearlyEqual(Artifact.Timing().DtMax(), ExpectedPhysicsDt * ExpectedMax, 1.0e-12));

	auto ExpectTimingFailure = [this, &Good](const TSharedRef<FJsonObject>& MutatedRoot, const TCHAR* Label)
	{
		TArray<uint8> Mutated;
		FString RewriteError;
		TestTrue(*FString::Printf(TEXT("%s JSON rewrite"), Label), RewriteArtifactJson(Good, MutatedRoot, Mutated, RewriteError));
		if (!RewriteError.IsEmpty())
		{
			AddError(RewriteError);
			return;
		}
		FUERLPolicyArtifact MutatedArtifact;
		FString LoadError;
		TestFalse(*FString::Printf(TEXT("%s timing must be rejected"), Label), MutatedArtifact.LoadFromBytes(Mutated, LoadError));
		if (!LoadError.Contains(TEXT("timing"), ESearchCase::IgnoreCase))
		{
			AddError(FString::Printf(TEXT("%s load error did not mention timing: %s"), Label, *LoadError));
		}
	};

	TSharedPtr<FJsonObject> MissingTiming;
	TestTrue(TEXT("parse missing-timing baseline"), ReadArtifactJson(Good, MissingTiming, Error));
	if (MissingTiming.IsValid())
	{
		MissingTiming->RemoveField(TEXT("timing"));
		ExpectTimingFailure(MissingTiming.ToSharedRef(), TEXT("missing_timing"));
	}
	TSharedPtr<FJsonObject> NonFiniteTiming;
	TestTrue(TEXT("parse non-finite baseline"), ReadArtifactJson(Good, NonFiniteTiming, Error));
	if (NonFiniteTiming.IsValid())
	{
		TSharedRef<FJsonObject> BadTiming = MakeShared<FJsonObject>();
		BadTiming->SetStringField(TEXT("physics_dt"), TEXT("nan"));
		BadTiming->SetNumberField(TEXT("decimation_min"), ExpectedMin);
		BadTiming->SetNumberField(TEXT("decimation_max"), ExpectedMax);
		NonFiniteTiming->SetObjectField(TEXT("timing"), BadTiming);
		ExpectTimingFailure(NonFiniteTiming.ToSharedRef(), TEXT("non_finite_dt"));
	}
	TSharedPtr<FJsonObject> ReversedTiming;
	TestTrue(TEXT("parse reversed-range baseline"), ReadArtifactJson(Good, ReversedTiming, Error));
	if (ReversedTiming.IsValid())
	{
		TSharedRef<FJsonObject> BadTiming = MakeShared<FJsonObject>();
		BadTiming->SetNumberField(TEXT("physics_dt"), ExpectedPhysicsDt);
		BadTiming->SetNumberField(TEXT("decimation_min"), 2.0);
		BadTiming->SetNumberField(TEXT("decimation_max"), 1.0);
		ReversedTiming->SetObjectField(TEXT("timing"), BadTiming);
		ExpectTimingFailure(ReversedTiming.ToSharedRef(), TEXT("reversed_range"));
	}

	AddInfo(TEXT("[VERIFY] AC_UE_UNIT_TIMING_001: timing and DtMin/DtMax round-trip; missing/non-finite/reversed values reject"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyArtifactPreservesOnnxTest,
	"UERL.Unit.Policy.Artifact.AC_UE_UNIT_ARTIFACT_003.PreservesOnnx",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyArtifactPreservesOnnxTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyArtifactTestsPrivate;
	FString CorpusDir;
	FString Error;
	TestTrue(TEXT("resolve artifact corpus directory"), ResolveArtifactCorpusDir(CorpusDir, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		return false;
	}

	TArray<FString> ArtifactPaths;
	TestTrue(TEXT("traverse *.onnx cases"), ListArtifactCases(CorpusDir, ArtifactPaths, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		return false;
	}

	TArray<uint8> Good;
	if (!TestTrue(TEXT("read first corpus"), FFileHelper::LoadFileToArray(Good, *ArtifactPaths[0])))
	{
		return false;
	}
	FUERLPolicyArtifact Baseline;
	if (!TestTrue(TEXT("ONNX replacement baseline is a valid artifact"), Baseline.LoadFromBytes(Good, Error)))
	{
		AddError(Error);
		return false;
	}
	TestTrue(TEXT("NNE receives the complete annotated ONNX model"),
		Baseline.OnnxBytes().Num() == Good.Num()
		&& FMemory::Memcmp(Baseline.OnnxBytes().GetData(), Good.GetData(), Good.Num()) == 0);
	AddInfo(TEXT("[VERIFY] AC_UE_UNIT_ARTIFACT_003: ONNX bytes retained"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyArtifactControlInterfaceValidationTest,
	"UERL.Unit.Policy.Artifact.ControlInterfaceValidation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyArtifactControlInterfaceValidationTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyArtifactTestsPrivate;

	FString CorpusDir;
	FString Error;
	TestTrue(TEXT("resolve artifact corpus directory"), ResolveArtifactCorpusDir(CorpusDir, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		return false;
	}

	TArray<FString> ArtifactPaths;
	TestTrue(TEXT("traverse *.onnx cases"), ListArtifactCases(CorpusDir, ArtifactPaths, Error));
	if (!Error.IsEmpty() || ArtifactPaths.Num() == 0)
	{
		AddError(Error.IsEmpty() ? TEXT("artifact corpus is empty") : Error);
		return false;
	}

	TArray<uint8> Good;
	if (!TestTrue(TEXT("read tiny_mlp corpus"), FFileHelper::LoadFileToArray(Good, *ArtifactPaths[0])))
	{
		return false;
	}
	FUERLPolicyArtifact TinyArtifact;
	if (!TestTrue(TEXT("tiny_mlp corpus loads"), TinyArtifact.LoadFromBytes(Good, Error)))
	{
		AddError(Error);
		return false;
	}
	const FString ExpectedPath = FPaths::Combine(CorpusDir, FPaths::GetBaseFilename(ArtifactPaths[0]) + TEXT(".expected.json"));
	TSharedPtr<FJsonObject> ExpectedRoot;
	TestTrue(TEXT("load tiny_mlp expected json"), LoadExpected(ExpectedPath, ExpectedRoot, Error));
	if (!ExpectedRoot.IsValid())
	{
		AddError(Error);
		return false;
	}
	const TSharedPtr<FJsonObject>* ExpectedCI = nullptr;
	TestTrue(TEXT("expected json has control_interface"), ExpectedRoot->TryGetObjectField(TEXT("control_interface"), ExpectedCI) && ExpectedCI && ExpectedCI->IsValid());
	if (ExpectedCI && ExpectedCI->IsValid())
	{
		FString ExpectedKind;
		FString ExpectedFrame;
		(*ExpectedCI)->TryGetStringField(TEXT("kind"), ExpectedKind);
		(*ExpectedCI)->TryGetStringField(TEXT("coordinate_frame"), ExpectedFrame);
		const EUERLControlInterfaceKind ExpectedEnum = ExpectedKind == TEXT("planar_locomotion")
			? EUERLControlInterfaceKind::PlanarLocomotion
			: EUERLControlInterfaceKind::Custom;
		TestEqual(TEXT("tiny_mlp kind"), TinyArtifact.ControlInterface().Kind, ExpectedEnum);
		TestEqual(TEXT("tiny_mlp coordinate_frame"), TinyArtifact.ControlInterface().CoordinateFrame, FName(*ExpectedFrame));
		TestEqual(TEXT("tiny_mlp coordinate_frame fixed"), TinyArtifact.ControlInterface().CoordinateFrame, FName(TEXT("ue_left_handed_z_up")));
		TestFalse(TEXT("tiny_mlp is not planar locomotion"), TinyArtifact.ControlInterface().IsPlanarLocomotion());
		TestEqual(TEXT("tiny_mlp zero channels"), TinyArtifact.ControlInterface().Channels.Num(), 0);
		TestNull(TEXT("tiny_mlp FindChannel missing"), TinyArtifact.ControlInterface().FindChannel(TEXT("velocity")));
	}

	{
		const FString PlanarCorpusPath = FPaths::ConvertRelativePathToFull(FPaths::Combine(
			FPaths::ProjectDir(), TEXT(".."), TEXT("tests"), TEXT("parity"), TEXT("cases"), TEXT("deploy_variable_dt"), TEXT("phantomx_variable_dt.onnx")));
		FUERLPolicyArtifact PlanarArtifact;
		if (TestTrue(TEXT("load 3-DOF planar corpus"), PlanarArtifact.Load(PlanarCorpusPath, Error)))
		{
			const FUERLControlInterface& CI = PlanarArtifact.ControlInterface();
			TestEqual(TEXT("planar corpus kind"), CI.Kind, EUERLControlInterfaceKind::PlanarLocomotion);
			TestTrue(TEXT("planar corpus IsPlanarLocomotion"), CI.IsPlanarLocomotion());
			TestEqual(TEXT("planar corpus frame"), CI.CoordinateFrame, FName(TEXT("ue_left_handed_z_up")));
			TestEqual(TEXT("planar corpus channels count"), CI.Channels.Num(), 1);
			const FUERLControlChannelSpec* Vel = CI.FindChannel(TEXT("velocity"));
			TestNotNull(TEXT("planar corpus velocity channel"), Vel);
			if (Vel != nullptr)
			{
				TestEqual(TEXT("velocity width"), Vel->Width, 3);
				TestEqual(TEXT("velocity defaults count"), Vel->DefaultValues.Num(), 3);
				TestEqual(TEXT("velocity min count"), Vel->RecommendedMin.Num(), 3);
				TestEqual(TEXT("velocity max count"), Vel->RecommendedMax.Num(), 3);
				TestEqual(TEXT("velocity units count"), Vel->Units.Num(), 3);
				if (Vel->DefaultValues.Num() == 3 && Vel->RecommendedMin.Num() == 3 && Vel->RecommendedMax.Num() == 3 && Vel->Units.Num() == 3)
				{
					TestTrue(TEXT("velocity default[0]"), FMath::IsNearlyEqual(Vel->DefaultValues[0], 0.0f));
					TestTrue(TEXT("velocity min[0]"), FMath::IsNearlyEqual(Vel->RecommendedMin[0], -0.5f));
					TestTrue(TEXT("velocity max[0]"), FMath::IsNearlyEqual(Vel->RecommendedMax[0], 0.5f));
					TestTrue(TEXT("velocity min[2]"), FMath::IsNearlyEqual(Vel->RecommendedMin[2], -1.0f));
					TestTrue(TEXT("velocity max[2]"), FMath::IsNearlyEqual(Vel->RecommendedMax[2], 1.0f));
					TestEqual(TEXT("velocity unit[0]"), Vel->Units[0], FName(TEXT("m/s")));
					TestEqual(TEXT("velocity unit[1]"), Vel->Units[1], FName(TEXT("m/s")));
					TestEqual(TEXT("velocity unit[2]"), Vel->Units[2], FName(TEXT("rad/s")));
				}
			}
			TestEqual(TEXT("locomotion channel"), CI.Locomotion.Channel, FName(TEXT("velocity")));
			TestEqual(TEXT("locomotion forward_index"), CI.Locomotion.ForwardIndex, 0);
			TestTrue(TEXT("locomotion bHasLateral"), CI.Locomotion.bHasLateral);
			TestEqual(TEXT("locomotion lateral_index"), CI.Locomotion.LateralIndex, 1);
			TestEqual(TEXT("locomotion yaw_rate_index"), CI.Locomotion.YawRateIndex, 2);
		}
		else
		{
			AddError(Error);
		}
	}

	auto MakeChannelObj = [](
		const TCHAR* Name,
		int32 Width,
		const TArray<double>& Defaults,
		const TArray<double>& MinVals,
		const TArray<double>& MaxVals,
		const TArray<const TCHAR*>& Units) -> TSharedRef<FJsonObject>
	{
		TSharedRef<FJsonObject> Obj = MakeShared<FJsonObject>();
		Obj->SetStringField(TEXT("name"), Name);
		Obj->SetNumberField(TEXT("width"), Width);
		auto ToNumArray = [](const TArray<double>& Src)
		{
			TArray<TSharedPtr<FJsonValue>> Arr;
			for (double V : Src) { Arr.Add(MakeShared<FJsonValueNumber>(V)); }
			return Arr;
		};
		TArray<TSharedPtr<FJsonValue>> UnitArr;
		for (const TCHAR* U : Units) { UnitArr.Add(MakeShared<FJsonValueString>(U)); }
		Obj->SetArrayField(TEXT("default_values"), ToNumArray(Defaults));
		Obj->SetArrayField(TEXT("recommended_min"), ToNumArray(MinVals));
		Obj->SetArrayField(TEXT("recommended_max"), ToNumArray(MaxVals));
		Obj->SetArrayField(TEXT("units"), UnitArr);
		return Obj;
	};

	auto MakeLocomotionObj = [](const TCHAR* Channel, int32 ForwardIdx, const int32* LateralIdx, int32 YawIdx) -> TSharedRef<FJsonObject>
	{
		TSharedRef<FJsonObject> Obj = MakeShared<FJsonObject>();
		Obj->SetStringField(TEXT("channel"), Channel);
		Obj->SetNumberField(TEXT("forward_index"), ForwardIdx);
		if (LateralIdx != nullptr)
		{
			Obj->SetNumberField(TEXT("lateral_index"), *LateralIdx);
		}
		else
		{
			Obj->SetField(TEXT("lateral_index"), MakeShared<FJsonValueNull>());
		}
		Obj->SetNumberField(TEXT("yaw_rate_index"), YawIdx);
		return Obj;
	};

	auto MakeControlInterfaceObj = [](
		const TCHAR* Kind,
		const TCHAR* Frame,
		const TArray<TSharedRef<FJsonObject>>& Channels,
		const TSharedPtr<FJsonObject>& Locomotion) -> TSharedRef<FJsonObject>
	{
		TSharedRef<FJsonObject> Obj = MakeShared<FJsonObject>();
		Obj->SetStringField(TEXT("kind"), Kind);
		Obj->SetStringField(TEXT("coordinate_frame"), Frame);
		TArray<TSharedPtr<FJsonValue>> ChannelArr;
		for (const TSharedRef<FJsonObject>& Ch : Channels)
		{
			ChannelArr.Add(MakeShared<FJsonValueObject>(Ch));
		}
		Obj->SetArrayField(TEXT("channels"), ChannelArr);
		if (Locomotion.IsValid())
		{
			Obj->SetObjectField(TEXT("locomotion"), Locomotion.ToSharedRef());
		}
		else
		{
			Obj->SetField(TEXT("locomotion"), MakeShared<FJsonValueNull>());
		}
		return Obj;
	};

	auto ExpectRejected = [this, &Good](const TSharedRef<FJsonObject>& MutatedRoot, const TCHAR* Label, const TCHAR* ExpectedToken)
	{
		TArray<uint8> MutatedBytes;
		FString RewriteError;
		if (!TestTrue(*FString::Printf(TEXT("%s JSON rewrite"), Label), RewriteArtifactJson(Good, MutatedRoot, MutatedBytes, RewriteError)))
		{
			AddError(RewriteError);
			return;
		}
		FUERLPolicyArtifact MutatedArtifact;
		FString LoadError;
		const bool bLoaded = MutatedArtifact.LoadFromBytes(MutatedBytes, LoadError);
		TestFalse(*FString::Printf(TEXT("%s must be rejected"), Label), bLoaded);
		TestFalse(*FString::Printf(TEXT("%s must not mark loaded"), Label), MutatedArtifact.IsLoaded());
		TestFalse(*FString::Printf(TEXT("%s error must be non-empty"), Label), LoadError.IsEmpty());
		if (ExpectedToken != nullptr && *ExpectedToken != TEXT('\0'))
		{
			TestTrue(
				*FString::Printf(TEXT("%s error mentions '%s' (got: %s)"), Label, ExpectedToken, *LoadError),
				LoadError.Contains(ExpectedToken, ESearchCase::IgnoreCase));
		}
	};

	{
		TSharedPtr<FJsonObject> Root;
		TestTrue(TEXT("parse baseline for missing_control_interface"), ReadArtifactJson(Good, Root, Error));
		if (Root.IsValid())
		{
			Root->RemoveField(TEXT("control_interface"));
			ExpectRejected(Root.ToSharedRef(), TEXT("missing_control_interface"), TEXT("control_interface"));
		}
	}
	{
		TSharedPtr<FJsonObject> Root;
		TestTrue(TEXT("parse baseline for bad_coordinate_frame"), ReadArtifactJson(Good, Root, Error));
		if (Root.IsValid())
		{
			Root->SetObjectField(TEXT("control_interface"),
				MakeControlInterfaceObj(TEXT("custom"), TEXT("ros_right_handed"), {}, nullptr));
			ExpectRejected(Root.ToSharedRef(), TEXT("bad_coordinate_frame"), TEXT("coordinate_frame"));
		}
	}
	{
		TSharedPtr<FJsonObject> Root;
		TestTrue(TEXT("parse baseline for unknown_unit"), ReadArtifactJson(Good, Root, Error));
		if (Root.IsValid())
		{
			const auto Ch = MakeChannelObj(TEXT("velocity"), 1, {0.0}, {-1.0}, {1.0}, {TEXT("km/h")});
			Root->SetObjectField(TEXT("control_interface"),
				MakeControlInterfaceObj(TEXT("custom"), TEXT("ue_left_handed_z_up"), {Ch}, nullptr));
			ExpectRejected(Root.ToSharedRef(), TEXT("unknown_unit"), TEXT("unit"));
		}
	}
	{
		TSharedPtr<FJsonObject> Root;
		TestTrue(TEXT("parse baseline for min_gt_default"), ReadArtifactJson(Good, Root, Error));
		if (Root.IsValid())
		{
			const auto Ch = MakeChannelObj(TEXT("velocity"), 1, {0.0}, {0.5}, {1.0}, {TEXT("m/s")});
			Root->SetObjectField(TEXT("control_interface"),
				MakeControlInterfaceObj(TEXT("custom"), TEXT("ue_left_handed_z_up"), {Ch}, nullptr));
			ExpectRejected(Root.ToSharedRef(), TEXT("min_gt_default"), TEXT("recommended_min"));
		}
	}
	{
		TSharedPtr<FJsonObject> Root;
		TestTrue(TEXT("parse baseline for default_gt_max"), ReadArtifactJson(Good, Root, Error));
		if (Root.IsValid())
		{
			const auto Ch = MakeChannelObj(TEXT("velocity"), 1, {1.5}, {0.0}, {1.0}, {TEXT("m/s")});
			Root->SetObjectField(TEXT("control_interface"),
				MakeControlInterfaceObj(TEXT("custom"), TEXT("ue_left_handed_z_up"), {Ch}, nullptr));
			ExpectRejected(Root.ToSharedRef(), TEXT("default_gt_max"), TEXT("recommended_max"));
		}
	}
	{
		TSharedPtr<FJsonObject> Root;
		TestTrue(TEXT("parse baseline for non_finite_bound"), ReadArtifactJson(Good, Root, Error));
		if (Root.IsValid())
		{
			const auto Ch = MakeChannelObj(TEXT("velocity"), 1, {0.0}, {-1.0}, {1.0}, {TEXT("m/s")});
			TArray<TSharedPtr<FJsonValue>> BadMax;
			BadMax.Add(MakeShared<FJsonValueString>(TEXT("nan")));
			Ch->SetArrayField(TEXT("recommended_max"), BadMax);
			Root->SetObjectField(TEXT("control_interface"),
				MakeControlInterfaceObj(TEXT("custom"), TEXT("ue_left_handed_z_up"), {Ch}, nullptr));
			ExpectRejected(Root.ToSharedRef(), TEXT("non_finite_bound"), TEXT("recommended_max"));
		}
	}
	{
		TSharedPtr<FJsonObject> Root;
		TestTrue(TEXT("parse baseline for planar_missing_locomotion"), ReadArtifactJson(Good, Root, Error));
		if (Root.IsValid())
		{
			const auto Ch = MakeChannelObj(TEXT("velocity"), 2, {0.0, 0.0}, {-0.5, -1.0}, {0.5, 1.0}, {TEXT("m/s"), TEXT("rad/s")});
			Root->SetObjectField(TEXT("control_interface"),
				MakeControlInterfaceObj(TEXT("planar_locomotion"), TEXT("ue_left_handed_z_up"), {Ch}, nullptr));
			ExpectRejected(Root.ToSharedRef(), TEXT("planar_missing_locomotion"), TEXT("locomotion"));
		}
	}
	{
		TSharedPtr<FJsonObject> Root;
		TestTrue(TEXT("parse baseline for custom_with_locomotion"), ReadArtifactJson(Good, Root, Error));
		if (Root.IsValid())
		{
			const auto Ch = MakeChannelObj(TEXT("velocity"), 2, {0.0, 0.0}, {-0.5, -1.0}, {0.5, 1.0}, {TEXT("m/s"), TEXT("rad/s")});
			const auto Loco = MakeLocomotionObj(TEXT("velocity"), 0, nullptr, 1);
			Root->SetObjectField(TEXT("control_interface"),
				MakeControlInterfaceObj(TEXT("custom"), TEXT("ue_left_handed_z_up"), {Ch}, Loco));
			ExpectRejected(Root.ToSharedRef(), TEXT("custom_with_locomotion"), TEXT("locomotion"));
		}
	}
	{
		TSharedPtr<FJsonObject> Root;
		TestTrue(TEXT("parse baseline for missing_command_channel"), ReadArtifactJson(Good, Root, Error));
		if (Root.IsValid())
		{
			const TSharedPtr<FJsonObject>* ObsObj = nullptr;
			if (Root->TryGetObjectField(TEXT("observation_plan"), ObsObj) && ObsObj && ObsObj->IsValid())
			{
				const TArray<TSharedPtr<FJsonValue>>* ExistingOps = nullptr;
				(*ObsObj)->TryGetArrayField(TEXT("ops"), ExistingOps);
				TArray<TSharedPtr<FJsonValue>> Ops;
				if (ExistingOps != nullptr) { Ops = *ExistingOps; }
				TSharedRef<FJsonObject> CmdOp = MakeShared<FJsonObject>();
				CmdOp->SetStringField(TEXT("op"), TEXT("command"));
				CmdOp->SetArrayField(TEXT("inputs"), {});
				CmdOp->SetStringField(TEXT("output"), TEXT("cmd"));
				CmdOp->SetNumberField(TEXT("width"), 2);
				TSharedRef<FJsonObject> CmdParams = MakeShared<FJsonObject>();
				CmdParams->SetStringField(TEXT("channel"), TEXT("velocity"));
				CmdOp->SetObjectField(TEXT("params"), CmdParams);
				Ops.Add(MakeShared<FJsonValueObject>(CmdOp));
				(*ObsObj)->SetArrayField(TEXT("ops"), Ops);
			}
			ExpectRejected(Root.ToSharedRef(), TEXT("missing_command_channel"), TEXT("velocity"));
		}
	}
	{
		TSharedPtr<FJsonObject> Root;
		TestTrue(TEXT("parse baseline for command_width_mismatch"), ReadArtifactJson(Good, Root, Error));
		if (Root.IsValid())
		{
			const auto Ch = MakeChannelObj(TEXT("velocity"), 2, {0.0, 0.0}, {-0.5, -1.0}, {0.5, 1.0}, {TEXT("m/s"), TEXT("rad/s")});
			const auto Loco = MakeLocomotionObj(TEXT("velocity"), 0, nullptr, 1);
			Root->SetObjectField(TEXT("control_interface"),
				MakeControlInterfaceObj(TEXT("planar_locomotion"), TEXT("ue_left_handed_z_up"), {Ch}, Loco));
			const TSharedPtr<FJsonObject>* ObsObj = nullptr;
			if (Root->TryGetObjectField(TEXT("observation_plan"), ObsObj) && ObsObj && ObsObj->IsValid())
			{
				const TArray<TSharedPtr<FJsonValue>>* ExistingOps = nullptr;
				(*ObsObj)->TryGetArrayField(TEXT("ops"), ExistingOps);
				TArray<TSharedPtr<FJsonValue>> Ops;
				if (ExistingOps != nullptr) { Ops = *ExistingOps; }
				TSharedRef<FJsonObject> CmdOp = MakeShared<FJsonObject>();
				CmdOp->SetStringField(TEXT("op"), TEXT("command"));
				CmdOp->SetArrayField(TEXT("inputs"), {});
				CmdOp->SetStringField(TEXT("output"), TEXT("cmd"));
				CmdOp->SetNumberField(TEXT("width"), 3);
				TSharedRef<FJsonObject> CmdParams = MakeShared<FJsonObject>();
				CmdParams->SetStringField(TEXT("channel"), TEXT("velocity"));
				CmdOp->SetObjectField(TEXT("params"), CmdParams);
				Ops.Add(MakeShared<FJsonValueObject>(CmdOp));
				(*ObsObj)->SetArrayField(TEXT("ops"), Ops);
			}
			ExpectRejected(Root.ToSharedRef(), TEXT("command_width_mismatch"), TEXT("width"));
		}
	}
	{
		TSharedPtr<FJsonObject> Root;
		TestTrue(TEXT("parse baseline for unknown_control_interface_key"), ReadArtifactJson(Good, Root, Error));
		if (Root.IsValid())
		{
			const auto CI = MakeControlInterfaceObj(TEXT("custom"), TEXT("ue_left_handed_z_up"), {}, nullptr);
			CI->SetNumberField(TEXT("unexpected"), 1);
			Root->SetObjectField(TEXT("control_interface"), CI);
			ExpectRejected(Root.ToSharedRef(), TEXT("unknown_control_interface_key"), TEXT("unexpected"));
		}
	}
	{
		TSharedPtr<FJsonObject> Root;
		TestTrue(TEXT("parse baseline for wrong_planar_unit"), ReadArtifactJson(Good, Root, Error));
		if (Root.IsValid())
		{
			const auto Ch = MakeChannelObj(TEXT("velocity"), 2, {0.0, 0.0}, {-0.5, -1.0}, {0.5, 1.0}, {TEXT("scalar"), TEXT("rad/s")});
			const auto Loco = MakeLocomotionObj(TEXT("velocity"), 0, nullptr, 1);
			Root->SetObjectField(TEXT("control_interface"),
				MakeControlInterfaceObj(TEXT("planar_locomotion"), TEXT("ue_left_handed_z_up"), {Ch}, Loco));
			ExpectRejected(Root.ToSharedRef(), TEXT("wrong_planar_unit"), TEXT("m/s"));
		}
	}

	{
		TSharedPtr<FJsonObject> Root;
		TestTrue(TEXT("parse baseline for 2dof_planar"), ReadArtifactJson(Good, Root, Error));
		if (Root.IsValid())
		{
			const auto Ch = MakeChannelObj(TEXT("velocity"), 2, {0.0, 0.0}, {-0.5, -1.0}, {0.5, 1.0}, {TEXT("m/s"), TEXT("rad/s")});
			const auto Loco = MakeLocomotionObj(TEXT("velocity"), 0, nullptr, 1);
			Root->SetObjectField(TEXT("control_interface"),
				MakeControlInterfaceObj(TEXT("planar_locomotion"), TEXT("ue_left_handed_z_up"), {Ch}, Loco));
			const TSharedPtr<FJsonObject>* ObsObj = nullptr;
			if (Root->TryGetObjectField(TEXT("observation_plan"), ObsObj) && ObsObj && ObsObj->IsValid())
			{
				const TArray<TSharedPtr<FJsonValue>>* ExistingOps = nullptr;
				(*ObsObj)->TryGetArrayField(TEXT("ops"), ExistingOps);
				TArray<TSharedPtr<FJsonValue>> Ops;
				if (ExistingOps != nullptr) { Ops = *ExistingOps; }
				TSharedRef<FJsonObject> CmdOp = MakeShared<FJsonObject>();
				CmdOp->SetStringField(TEXT("op"), TEXT("command"));
				CmdOp->SetArrayField(TEXT("inputs"), {});
				CmdOp->SetStringField(TEXT("output"), TEXT("cmd"));
				CmdOp->SetNumberField(TEXT("width"), 2);
				TSharedRef<FJsonObject> CmdParams = MakeShared<FJsonObject>();
				CmdParams->SetStringField(TEXT("channel"), TEXT("velocity"));
				CmdOp->SetObjectField(TEXT("params"), CmdParams);
				Ops.Add(MakeShared<FJsonValueObject>(CmdOp));
				(*ObsObj)->SetArrayField(TEXT("ops"), Ops);
			}
			const TArray<TSharedPtr<FJsonValue>>* ExistingLayout = nullptr;
			if (Root->TryGetArrayField(TEXT("frame_layout"), ExistingLayout) && ExistingLayout != nullptr)
			{
				TArray<TSharedPtr<FJsonValue>> Layout = *ExistingLayout;
				int32 NextOffset = 0;
				for (const TSharedPtr<FJsonValue>& Entry : Layout)
				{
					const TSharedPtr<FJsonObject>* SlotObj = nullptr;
					double SlotWidth = 0.0;
					if (Entry.IsValid() && Entry->TryGetObject(SlotObj) && SlotObj && SlotObj->IsValid()
						&& (*SlotObj)->TryGetNumberField(TEXT("width"), SlotWidth))
					{
						NextOffset += static_cast<int32>(SlotWidth);
					}
				}
				TSharedRef<FJsonObject> CmdSlot = MakeShared<FJsonObject>();
				CmdSlot->SetStringField(TEXT("name"), TEXT("command:velocity"));
				CmdSlot->SetStringField(TEXT("kind"), TEXT("command"));
				CmdSlot->SetNumberField(TEXT("offset"), NextOffset);
				CmdSlot->SetNumberField(TEXT("width"), 2);
				CmdSlot->SetStringField(TEXT("source"), TEXT("velocity"));
				CmdSlot->SetStringField(TEXT("unit"), TEXT("m/s,rad/s"));
				Layout.Add(MakeShared<FJsonValueObject>(CmdSlot));
				Root->SetArrayField(TEXT("frame_layout"), Layout);
			}
			TArray<uint8> Bytes2Dof;
			TestTrue(TEXT("2dof_planar JSON rewrite"), RewriteArtifactJson(Good, Root.ToSharedRef(), Bytes2Dof, Error));
			FUERLPolicyArtifact Artifact2Dof;
			TestTrue(TEXT("2dof_planar loads"), Artifact2Dof.LoadFromBytes(Bytes2Dof, Error));
			if (!Error.IsEmpty())
			{
				AddError(Error);
			}
			const FUERLControlInterface& CI = Artifact2Dof.ControlInterface();
			TestEqual(TEXT("2dof kind"), CI.Kind, EUERLControlInterfaceKind::PlanarLocomotion);
			TestTrue(TEXT("2dof IsPlanarLocomotion"), CI.IsPlanarLocomotion());
			TestEqual(TEXT("2dof forward_index"), CI.Locomotion.ForwardIndex, 0);
			TestFalse(TEXT("2dof bHasLateral false"), CI.Locomotion.bHasLateral);
			TestEqual(TEXT("2dof lateral_index INDEX_NONE"), CI.Locomotion.LateralIndex, INDEX_NONE);
			TestEqual(TEXT("2dof yaw_rate_index"), CI.Locomotion.YawRateIndex, 1);
			const FUERLControlChannelSpec* Vel = CI.FindChannel(TEXT("velocity"));
			TestNotNull(TEXT("2dof velocity channel"), Vel);
			if (Vel != nullptr)
			{
				TestEqual(TEXT("2dof velocity width"), Vel->Width, 2);
				TestEqual(TEXT("2dof unit[0]"), Vel->Units[0], FName(TEXT("m/s")));
				TestEqual(TEXT("2dof unit[1]"), Vel->Units[1], FName(TEXT("rad/s")));
			}
		}
	}

	AddInfo(TEXT("[VERIFY] ControlInterfaceValidation: round-trip, rejection cases, and 2-DOF lateral_index: null"));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyArtifactFrameLayoutTest,
	"UERL.Unit.Policy.ArtifactFrameLayoutConsistency",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyArtifactFrameLayoutTest::RunTest(const FString&)
{
	using UERLPolicyArtifactTestsPrivate::ReadArtifactJson;
	using UERLPolicyArtifactTestsPrivate::RewriteArtifactJson;

	const FString RepoRoot = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectDir(), TEXT("..")));
	const FString FlatWalkPath = FPaths::Combine(
		RepoRoot,
		TEXT("engine/Plugins/UERLEngine/Content/Samples/PhantomX/DA_PhantomX_FlatWalk.onnx"));
	const FString SmoothPath = FPaths::Combine(
		RepoRoot,
		TEXT("engine/Content/UERLHost/Policies/PhantomXContinuousSmooth.onnx"));

	TArray<uint8> FlatWalkBytes;
	if (!TestTrue(TEXT("read FlatWalk ONNX"), FFileHelper::LoadFileToArray(FlatWalkBytes, *FlatWalkPath)))
	{
		return false;
	}
	FString Error;
	FUERLPolicyArtifact FlatWalkArtifact;
	TestTrue(TEXT("original FlatWalk loads cleanly"), FlatWalkArtifact.LoadFromBytes(FlatWalkBytes, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
	}

	{
		TSharedPtr<FJsonObject> Root;
		TestTrue(TEXT("parse FlatWalk JSON for freq drift"), ReadArtifactJson(FlatWalkBytes, Root, Error));
		if (Root.IsValid())
		{
			const TArray<TSharedPtr<FJsonValue>>* Layout = nullptr;
			bool bMutated = false;
			if (Root->TryGetArrayField(TEXT("frame_layout"), Layout) && Layout != nullptr)
			{
				for (const TSharedPtr<FJsonValue>& Entry : *Layout)
				{
					const TSharedPtr<FJsonObject>* SlotObj = nullptr;
					FString KindStr;
					if (Entry.IsValid() && Entry->TryGetObject(SlotObj) && SlotObj && SlotObj->IsValid()
						&& (*SlotObj)->TryGetStringField(TEXT("kind"), KindStr) && KindStr == TEXT("phase_clock"))
					{
						(*SlotObj)->SetNumberField(TEXT("frequency_hz"), 3.0);
						bMutated = true;
					}
				}
			}
			TestTrue(TEXT("mutated FlatWalk phase_clock frequency_hz 2->3 Hz"), bMutated);
			TArray<uint8> MutatedBytes;
			TestTrue(TEXT("rewrite FlatWalk JSON"), RewriteArtifactJson(FlatWalkBytes, Root.ToSharedRef(), MutatedBytes, Error));
			FUERLPolicyArtifact Rejected;
			FString RejectErr;
			TestFalse(TEXT("FlatWalk 2->3 Hz phase_clock drift rejected"), Rejected.LoadFromBytes(MutatedBytes, RejectErr));
			TestTrue(TEXT("drift error mentions frame_layout"), RejectErr.Contains(TEXT("frame_layout")));
		}
	}

	TArray<uint8> SmoothBytes;
	if (!TestTrue(TEXT("read Smooth ONNX"), FFileHelper::LoadFileToArray(SmoothBytes, *SmoothPath)))
	{
		return false;
	}
	{
		TSharedPtr<FJsonObject> Root;
		TestTrue(TEXT("parse Smooth JSON for slot swap"), ReadArtifactJson(SmoothBytes, Root, Error));
		if (Root.IsValid())
		{
			const TArray<TSharedPtr<FJsonValue>>* ExistingLayout = nullptr;
			if (Root->TryGetArrayField(TEXT("frame_layout"), ExistingLayout) && ExistingLayout != nullptr)
			{
				TArray<TSharedPtr<FJsonValue>> Layout = *ExistingLayout;
				int32 CmdIdx = INDEX_NONE;
				int32 PrevIdx = INDEX_NONE;
				for (int32 Idx = 0; Idx < Layout.Num(); ++Idx)
				{
					const TSharedPtr<FJsonObject>* SlotObj = nullptr;
					FString KindStr;
					if (Layout[Idx].IsValid() && Layout[Idx]->TryGetObject(SlotObj) && SlotObj && SlotObj->IsValid()
						&& (*SlotObj)->TryGetStringField(TEXT("kind"), KindStr))
					{
						if (KindStr == TEXT("command")) { CmdIdx = Idx; }
						else if (KindStr == TEXT("previous_action")) { PrevIdx = Idx; }
					}
				}
				TestTrue(TEXT("found Smooth command and previous_action slots"), CmdIdx != INDEX_NONE && PrevIdx != INDEX_NONE);
				if (CmdIdx != INDEX_NONE && PrevIdx != INDEX_NONE)
				{
					Swap(Layout[CmdIdx], Layout[PrevIdx]);
					int32 Offset = 0;
					for (const TSharedPtr<FJsonValue>& Entry : Layout)
					{
						const TSharedPtr<FJsonObject>* SlotObj = nullptr;
						double Width = 0.0;
						if (Entry.IsValid() && Entry->TryGetObject(SlotObj) && SlotObj && SlotObj->IsValid()
							&& (*SlotObj)->TryGetNumberField(TEXT("width"), Width))
						{
							(*SlotObj)->SetNumberField(TEXT("offset"), Offset);
							Offset += static_cast<int32>(Width);
						}
					}
					Root->SetArrayField(TEXT("frame_layout"), Layout);
					TArray<uint8> SwappedBytes;
					TestTrue(TEXT("rewrite Smooth swapped JSON"), RewriteArtifactJson(SmoothBytes, Root.ToSharedRef(), SwappedBytes, Error));
					FUERLPolicyArtifact Rejected;
					FString RejectErr;
					TestFalse(TEXT("Smooth swapped command/previous_action rejected"), Rejected.LoadFromBytes(SwappedBytes, RejectErr));
					TestTrue(TEXT("swap error mentions frame_layout"), RejectErr.Contains(TEXT("frame_layout")));
				}
			}
		}
	}

	return true;
}

#endif
