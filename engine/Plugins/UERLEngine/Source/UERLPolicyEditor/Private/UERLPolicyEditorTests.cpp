#include "Misc/AutomationTest.h"

#include "AssetDefinition.h"
#include "AssetDefinitionRegistry.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Engine/Engine.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Engine/SkeletalMesh.h"
#include "Factories/Factory.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "K2Node_CallFunction.h"
#include "Kismet2/CompilerResultsLog.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/App.h"
#include "Misc/DataValidation.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/Package.h"
#include "UERLPhysicalControlComponent.h"
#include "UERLPolicyArtifactFactory.h"
#include "UERLPolicyAsset.h"
#include "UERLPolicyBlueprintValidator.h"
#include "UERLPolicyEditorChecks.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
	bool ResolveEditorArtifact(FString& OutPath)
	{
		const TArray<FString> Candidates = {
			FPaths::ConvertRelativePathToFull(FPaths::Combine(
				FPaths::ProjectDir(), TEXT(".."), TEXT("tests"), TEXT("parity"), TEXT("cases"), TEXT("controller"),
				TEXT("cartpole_controller.uerlpol"))),
			FPaths::ConvertRelativePathToFull(FPaths::Combine(
				FPaths::ProjectDir(), TEXT("tests"), TEXT("parity"), TEXT("cases"), TEXT("controller"),
				TEXT("cartpole_controller.uerlpol"))),
		};
		for (const FString& Candidate : Candidates)
		{
			if (FPaths::FileExists(Candidate))
			{
				OutPath = Candidate;
				return true;
			}
		}
		return false;
	}

	bool ResolveParityArtifact(const TCHAR* SubDir, const TCHAR* FileName, FString& OutPath)
	{
		const TArray<FString> Candidates = {
			FPaths::ConvertRelativePathToFull(FPaths::Combine(
				FPaths::ProjectDir(), TEXT(".."), TEXT("tests"), TEXT("parity"), TEXT("cases"), SubDir, FileName)),
			FPaths::ConvertRelativePathToFull(FPaths::Combine(
				FPaths::ProjectDir(), TEXT("tests"), TEXT("parity"), TEXT("cases"), SubDir, FileName)),
		};
		for (const FString& Candidate : Candidates)
		{
			if (FPaths::FileExists(Candidate))
			{
				OutPath = Candidate;
				return true;
			}
		}
		return false;
	}

	bool RewriteArtifactControlInterfaceJson(
		const TArray<uint8>& Original,
		TFunctionRef<void(const TSharedRef<FJsonObject>& Root)> MutateRoot,
		TArray<uint8>& OutBytes)
	{
		if (Original.Num() < 16)
		{
			return false;
		}
		uint32 OriginalJsonLen = 0;
		FMemory::Memcpy(&OriginalJsonLen, Original.GetData() + 12, sizeof(OriginalJsonLen));
		const int64 OnnxOffset = 16ll + OriginalJsonLen;
		if (OnnxOffset + 8 > Original.Num())
		{
			return false;
		}
		const FUTF8ToTCHAR Converted(
			reinterpret_cast<const ANSICHAR*>(Original.GetData() + 16),
			static_cast<int32>(OriginalJsonLen));
		const FString JsonText(Converted.Length(), Converted.Get());
		TSharedPtr<FJsonObject> Root;
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonText);
		if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid())
		{
			return false;
		}
		MutateRoot(Root.ToSharedRef());

		FString RewrittenText;
		const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
			TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&RewrittenText);
		if (!FJsonSerializer::Serialize(Root.ToSharedRef(), Writer))
		{
			return false;
		}
		const FTCHARToUTF8 Utf8(*RewrittenText);
		const uint32 NewJsonLen = static_cast<uint32>(Utf8.Length());
		OutBytes.Reset(16 + static_cast<int32>(NewJsonLen) + (Original.Num() - static_cast<int32>(OnnxOffset)));
		OutBytes.Append(Original.GetData(), 12);
		OutBytes.Append(reinterpret_cast<const uint8*>(&NewJsonLen), sizeof(NewJsonLen));
		OutBytes.Append(reinterpret_cast<const uint8*>(Utf8.Get()), static_cast<int32>(NewJsonLen));
		OutBytes.Append(Original.GetData() + OnnxOffset, Original.Num() - static_cast<int32>(OnnxOffset));
		return true;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyEditorFactoryTest,
	"UERL.Unit.Policy.Editor.AC_UE_UNIT_COMPONENT_004.FactoryAndReimport",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyEditorFactoryTest::RunTest(const FString& Parameters)
{
	UUERLPolicyArtifactFactory* Factory = NewObject<UUERLPolicyArtifactFactory>(GetTransientPackageAsObject());
	TestTrue(TEXT("factory accepts .uerlpol"), Factory->FactoryCanImport(TEXT("policy.uerlpol")));
	TestFalse(TEXT("factory rejects unrelated files"), Factory->FactoryCanImport(TEXT("policy.json")));
	FString SourcePath;
	TestTrue(TEXT("resolve editor artifact source"), ResolveEditorArtifact(SourcePath));
	if (SourcePath.IsEmpty())
	{
		return false;
	}
	bool bCanceled = false;
	UObject* ImportedObject = Factory->FactoryCreateFile(
		UUERLPolicyArtifactAsset::StaticClass(),
		GetTransientPackageAsObject(),
		TEXT("TransientPolicyAsset"),
		RF_Transient,
		SourcePath,
		nullptr,
		GWarn,
		bCanceled);
	UUERLPolicyArtifactAsset* Asset = Cast<UUERLPolicyArtifactAsset>(ImportedObject);
	TestNotNull(TEXT("factory creates policy asset"), Asset);
	if (!Asset)
	{
		return false;
	}
	const TArray<uint8> Before = Asset->ArtifactBytes;
	TestTrue(TEXT("factory stores source bytes"), !Before.IsEmpty());
#if WITH_EDITORONLY_DATA
	TestEqual(TEXT("factory records source path"), Asset->SourceFilePath, SourcePath);
#endif
	FUERLPolicyArtifactReimportHandler Handler;
	TArray<FString> ReimportPaths;
	if (!TestTrue(TEXT("reimport handler recognizes imported asset"), Handler.CanReimport(Asset, ReimportPaths))
		|| !TestEqual(TEXT("reimport path count"), ReimportPaths.Num(), 1))
	{
		return false;
	}
	TestEqual(TEXT("reimport keeps source path"), ReimportPaths[0], SourcePath);
	TestEqual(TEXT("reimport succeeds"), Handler.Reimport(Asset), EReimportResult::Succeeded);
	TestTrue(TEXT("reimport keeps bytes bitwise"), Asset->ArtifactBytes == Before);
	AddInfo(TEXT("[VERIFY] AC_UE_UNIT_COMPONENT_004: Editor factory imports raw bytes and transactional reimport preserves the asset object"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyEditorPackagingReadinessTest,
	"UERL.Unit.Policy.Editor.AC_UE_EDITOR_CHECK_001.PackagingReadinessDecision",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyEditorPackagingReadinessTest::RunTest(const FString& Parameters)
{
	FString Message;
	TestTrue(TEXT("a project with a game module is packaging-ready"),
		UERLPolicyEditorChecks::EvaluatePackagingReadiness(true, false, Message));
	TestTrue(TEXT("prebuilt game binaries satisfy a Blueprint-only project"),
		UERLPolicyEditorChecks::EvaluatePackagingReadiness(false, true, Message));
	TestFalse(TEXT("Blueprint-only without binaries fails the check"),
		UERLPolicyEditorChecks::EvaluatePackagingReadiness(false, false, Message));
	TestTrue(TEXT("failure message offers the C++ class remedy"),
		Message.Contains(TEXT("New C++ Class")));
	TestTrue(TEXT("failure message offers the deploy command"),
		Message.Contains(TEXT("uerl deploy")));
	TestTrue(TEXT("failure message does not treat editor plugin binaries as a packaged game"),
		Message.Contains(TEXT("does not replace a C++ Game Target")));

	TestTrue(TEXT("the host project itself has a game module"),
		FModuleManager::Get().ModuleExists(FApp::GetProjectName()));
	FString FoundBinary;
	FString PackagingMessage;
	TestTrue(TEXT("the host project passes the packaging readiness wiring"),
		UERLPolicyEditorChecks::EvaluatePackagingReadiness(
			FModuleManager::Get().ModuleExists(FApp::GetProjectName()),
			UERLPolicyEditorChecks::HasPrebuiltGameBinaries(FoundBinary),
			PackagingMessage));
	TestNotNull(TEXT("UERL.CheckProject console command is registered"),
		IConsoleManager::Get().FindConsoleObject(TEXT("UERL.CheckProject")));
	AddInfo(TEXT("[VERIFY] AC_UE_EDITOR_CHECK_001/002: readiness decision and host wiring"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyEditorArtifactValidationTest,
	"UERL.Unit.Policy.Editor.AC_UE_EDITOR_CHECK_010.ArtifactDataValidation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyEditorArtifactValidationTest::RunTest(const FString& Parameters)
{
	UUERLPolicyArtifactAsset* EmptyAsset = NewObject<UUERLPolicyArtifactAsset>(GetTransientPackageAsObject());
	FDataValidationContext EmptyContext;
	TestEqual(TEXT("asset without bytes is invalid"),
		EmptyAsset->IsDataValid(EmptyContext), EDataValidationResult::Invalid);

	FString SourcePath;
	TestTrue(TEXT("resolve editor artifact source"), ResolveEditorArtifact(SourcePath));
	TArray<uint8> Bytes;
	TestTrue(TEXT("artifact source bytes load"), FFileHelper::LoadFileToArray(Bytes, *SourcePath));
	UUERLPolicyArtifactAsset* NoMeshAsset = NewObject<UUERLPolicyArtifactAsset>(GetTransientPackageAsObject());
	FString ImportError;
	TestTrue(TEXT("bytes import succeeds"), NoMeshAsset->SetImportedBytes(Bytes, ImportError));
	FDataValidationContext NoMeshContext;
	TestEqual(TEXT("asset with bytes but no mesh is invalid"),
		NoMeshAsset->IsDataValid(NoMeshContext), EDataValidationResult::Invalid);
	FString DeploymentError;
	TestFalse(TEXT("deployment validation reports the missing mesh"),
		NoMeshAsset->ValidateForDeployment(DeploymentError));
	TestTrue(TEXT("missing-mesh message offers the assignment remedy"),
		DeploymentError.Contains(TEXT("assign the deployment SkeletalMesh")));
	TestTrue(TEXT("missing-mesh message offers the migration remedy"),
		DeploymentError.Contains(TEXT("migrate the mesh assets")));

	UUERLPolicyArtifactAsset* DemoAsset = LoadObject<UUERLPolicyArtifactAsset>(
		nullptr,
		TEXT("/UERLEngine/Samples/PhantomX/DA_PhantomX_FlatWalk.DA_PhantomX_FlatWalk"));
	TestNotNull(TEXT("shipped self-contained PhantomX policy asset loads"), DemoAsset);
	if (DemoAsset)
	{
		FDataValidationContext DemoContext;
		TestEqual(TEXT("shipped artifact is valid in this project"),
			DemoAsset->IsDataValid(DemoContext), EDataValidationResult::Valid);
	}
	AddInfo(TEXT("[VERIFY] AC_UE_EDITOR_CHECK_010: IsDataValid catches missing bytes/mesh and accepts the shipped artifact"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyEditorArtifactIssueCollectionTest,
	"UERL.Unit.Policy.Editor.AC_UE_EDITOR_CHECK_011.ArtifactIssueCollection",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyEditorArtifactIssueCollectionTest::RunTest(const FString& Parameters)
{
	TArray<FUERLProjectCheckIssue> Issues;
	UERLPolicyEditorChecks::CollectArtifactIssues(Issues);
	TestEqual(TEXT("all shipped artifacts in this project pass the integrity check"), Issues.Num(), 0);
	AddInfo(TEXT("[VERIFY] AC_UE_EDITOR_CHECK_011: shipped artifacts report no integrity issues here"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyEditorDeployPhysicsCheckTest,
	"UERL.Unit.Policy.Editor.AC_UE_EDITOR_CHECK_020.DeployPhysicsGateCatchesBrokenSettings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyEditorDeployPhysicsCheckTest::RunTest(const FString& Parameters)
{
	UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
	TestNotNull(TEXT("editor world available"), World);
	if (!World)
	{
		return false;
	}
	UPhysicsSettings* Settings = GetMutableDefault<UPhysicsSettings>();
	TestNotNull(TEXT("physics settings available"), Settings);
	if (!Settings)
	{
		return false;
	}
	// Pin the deploy baseline for the duration of this test; other suites may
	// leave Worker lockstep values behind, so ambient state is not trusted.
	struct FPhysicsRestoreGuard
	{
		UPhysicsSettings* S = GetMutableDefault<UPhysicsSettings>();
		bool A = S->bTickPhysicsAsync, B = S->bSubstepping, C = S->bSubsteppingAsync;
		float AsyncDt = S->AsyncFixedTimeStepSize;
		float H = S->MaxSubstepDeltaTime;
		int32 N = S->MaxSubsteps;
		~FPhysicsRestoreGuard()
		{
			S->bTickPhysicsAsync = A; S->bSubstepping = B; S->bSubsteppingAsync = C;
			S->AsyncFixedTimeStepSize = AsyncDt;
			S->MaxSubstepDeltaTime = H; S->MaxSubsteps = N;
		}
	} Restore;
	Settings->bTickPhysicsAsync = false;
	Settings->bSubstepping = true;
	Settings->bSubsteppingAsync = false;
	Settings->MaxSubstepDeltaTime = 0.005f;
	Settings->MaxSubsteps = 7;

	TArray<FUERLProjectCheckIssue> Issues;
	UERLPolicyEditorChecks::CollectDeployPhysicsIssues(*World, Issues);
	TestEqual(TEXT("deploy baseline settings satisfy the shipped artifact"), Issues.Num(), 0);

	// Async Physics with matching fixed dt is also Ready with zero issues.
	Settings->bTickPhysicsAsync = true;
	Settings->AsyncFixedTimeStepSize = 0.005f;
	Settings->bSubstepping = false;
	Issues.Reset();
	UERLPolicyEditorChecks::CollectDeployPhysicsIssues(*World, Issues);
	TestEqual(TEXT("async physics with matching fixed dt reports zero issues"), Issues.Num(), 0);

	// Sync without substepping reports InstabilityRisk/TimingWarning with ini remedies.
	Settings->bTickPhysicsAsync = false;
	Settings->bSubstepping = false;
	Issues.Reset();
	UERLPolicyEditorChecks::CollectDeployPhysicsIssues(*World, Issues);
	TestTrue(TEXT("breaking synchronous substepping is reported"), Issues.Num() > 0);
	if (Issues.Num() > 0)
	{
		TestTrue(TEXT("the issue carries a non-Ready PhysicsTier"),
			Issues[0].PhysicsTier != EUERLPhysicsCompatibilityTier::Ready);
		TestTrue(TEXT("the failure names the ini section"),
			Issues[0].Message.Contains(TEXT("[/Script/Engine.PhysicsSettings]")));
		TestTrue(TEXT("the failure offers the substepping ini key"),
			Issues[0].Message.Contains(TEXT("bSubstepping")));
		TestTrue(TEXT("the failure offers the substep delta ini key"),
			Issues[0].Message.Contains(TEXT("MaxSubstepDeltaTime")));
		TestTrue(TEXT("the failure offers the substeps ini key"),
			Issues[0].Message.Contains(TEXT("MaxSubsteps")));
	}
	AddInfo(TEXT("[VERIFY] AC_UE_EDITOR_CHECK_020/021: deploy physics check passes here and catches broken settings with ini remedies"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyEditorBlueprintValidatorTest,
	"UERL.Unit.Policy.Editor.BlueprintValidatorCatchesChannelAndWidthMismatch",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyEditorBlueprintValidatorTest::RunTest(const FString& Parameters)
{
	FString SourcePath;
	if (!TestTrue(TEXT("resolve editor artifact source"), ResolveEditorArtifact(SourcePath)))
	{
		return false;
	}
	TArray<uint8> Bytes;
	if (!TestTrue(TEXT("load artifact source"), FFileHelper::LoadFileToArray(Bytes, *SourcePath)))
	{
		return false;
	}
	UUERLPolicyArtifactAsset* Asset = NewObject<UUERLPolicyArtifactAsset>(GetTransientPackageAsObject());
	FString Error;
	if (!TestTrue(TEXT("import bytes"), Asset->SetImportedBytes(Bytes, Error)))
	{
		return false;
	}
	Asset->RobotMesh = LoadObject<USkeletalMesh>(nullptr, TEXT("/Game/Robots/CartPole/SKM_CartPole.SKM_CartPole"));
	if (!TestNotNull(TEXT("CartPole mesh loads"), Asset->RobotMesh.Get()))
	{
		return false;
	}
	// CartPole artifact requires channel "velocity" with width 1.
	TestTrue(TEXT("CartPole mesh matches CartPole artifact topology"), Asset->ValidateRobotMesh(Error));

	// Mismatched mesh must be rejected by ValidateCandidateMesh.
	if (USkeletalMesh* PhantomMesh = LoadObject<USkeletalMesh>(nullptr, TEXT("/Game/Robots/PhantomX/SK_PhantomX.SK_PhantomX")))
	{
		FUERLPolicyArtifact Parsed;
		TestTrue(TEXT("parse artifact"), Asset->LoadArtifact(Parsed, Error));
		TestFalse(TEXT("mismatched mesh fails ValidateCandidateMesh"),
			UUERLPolicyArtifactAsset::ValidateCandidateMesh(Parsed, PhantomMesh, Error));
	}

	// Build a transient Actor Blueprint containing a UUERLPhysicalControlComponent with invalid SetChannelVector2D & unknown channel calls.
	UUERLPolicyAsset* PolicyAsset = NewObject<UUERLPolicyAsset>(GetTransientPackageAsObject());
	if (!TestTrue(TEXT("import CartPole bytes into UUERLPolicyAsset"), PolicyAsset->SetImportedBytes(Bytes, Error)))
	{
		AddError(Error);
		return false;
	}
	PolicyAsset->TargetMesh = Asset->RobotMesh;
	UBlueprint* TestBP = FKismetEditorUtilities::CreateBlueprint(
		AActor::StaticClass(),
		GetTransientPackage(),
		MakeUniqueObjectName(GetTransientPackage(), UBlueprint::StaticClass(), TEXT("BP_UERLValidatorTest")),
		BPTYPE_Normal,
		UBlueprint::StaticClass(),
		UBlueprintGeneratedClass::StaticClass());
	if (!TestNotNull(TEXT("transient Blueprint created"), TestBP) || !TestBP->SimpleConstructionScript)
	{
		return false;
	}
	USCS_Node* CompNode = TestBP->SimpleConstructionScript->CreateNode(UUERLPhysicalControlComponent::StaticClass(), TEXT("ControlComp"));
	TestBP->SimpleConstructionScript->AddNode(CompNode);
	UUERLPhysicalControlComponent* TemplateComp = Cast<UUERLPhysicalControlComponent>(CompNode->ComponentTemplate);
	TemplateComp->PolicyAsset = PolicyAsset;

	UEdGraph* Graph = TestBP->UbergraphPages.IsEmpty() ? nullptr : TestBP->UbergraphPages[0];
	if (!TestNotNull(TEXT("Blueprint has ubergraph"), Graph))
	{
		return false;
	}

	// Node 1: width mismatch — SetChannelVector2D (width 2) on CartPole velocity (width 1).
	UK2Node_CallFunction* WrongWidthNode = NewObject<UK2Node_CallFunction>(Graph);
	WrongWidthNode->SetFromFunction(UUERLPhysicalControlComponent::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UUERLPhysicalControlComponent, SetChannelVector2D)));
	Graph->AddNode(WrongWidthNode, false, false);
	WrongWidthNode->AllocateDefaultPins();
	if (UEdGraphPin* ChannelPin = WrongWidthNode->FindPin(TEXT("ChannelName"), EGPD_Input))
	{
		ChannelPin->DefaultValue = TEXT("velocity");
	}

	// Node 2: unknown channel name — SetChannelScalar("bogus_channel").
	UK2Node_CallFunction* UnknownChannelNode = NewObject<UK2Node_CallFunction>(Graph);
	UnknownChannelNode->SetFromFunction(UUERLPhysicalControlComponent::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UUERLPhysicalControlComponent, SetChannelScalar)));
	Graph->AddNode(UnknownChannelNode, false, false);
	UnknownChannelNode->AllocateDefaultPins();
	if (UEdGraphPin* ChannelPin = UnknownChannelNode->FindPin(TEXT("ChannelName"), EGPD_Input))
	{
		ChannelPin->DefaultValue = TEXT("bogus_channel");
	}

	FCompilerResultsLog Results;
	Results.bSilentMode = true;
	FUERLPolicyBlueprintValidator::ValidateBlueprint(TestBP, Results);
	TestEqual(TEXT("validator reports 2 compile errors (width mismatch + unknown channel)"), Results.NumErrors, 2);

	// AutoMatchRobotMesh should succeed and bind SKM_CartPole on a meshless transient asset.
	UUERLPolicyArtifactAsset* UnboundAsset = NewObject<UUERLPolicyArtifactAsset>(GetTransientPackageAsObject());
	TestTrue(TEXT("import bytes for auto-match"), UnboundAsset->SetImportedBytes(Bytes, Error));
	FString MatchStatus;
	TestTrue(TEXT("AutoMatchRobotMesh binds matching SkeletalMesh"),
		UUERLPolicyArtifactFactory::AutoMatchRobotMesh(UnboundAsset, MatchStatus));
	TestEqual(TEXT("AutoMatchRobotMesh picked CartPole mesh"), UnboundAsset->RobotMesh.Get(), Asset->RobotMesh.Get());

	// Check runtime helper checks.
	TestTrue(TEXT("host project reports C++ Game Target"), UERLPolicyEditorChecks::HasProjectCppGameTarget());
	FString OrtMsg;
	TestTrue(TEXT("NNERuntimeORT check passes"), UERLPolicyEditorChecks::CheckNNEOrtRuntime(OrtMsg));

	AddInfo(TEXT("[VERIFY] BlueprintValidator catches invalid channels/widths, ValidateCandidateMesh rejects wrong mesh, and AutoMatchRobotMesh binds exact match"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyAssetUnitConversionAndValidationTest,
	"UERL.Unit.Policy.Editor.PolicyAssetUnitConversionAndValidation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyAssetUnitConversionAndValidationTest::RunTest(const FString& Parameters)
{
	// 1. Planar locomotion policy (PhantomX variable-dt): SI -> UE unit conversion, derived overview, validation, AssetDefinition.
	FString PhantomPath;
	if (!TestTrue(TEXT("resolve phantomx_variable_dt.uerlpol"),
		ResolveParityArtifact(TEXT("deploy_variable_dt"), TEXT("phantomx_variable_dt.uerlpol"), PhantomPath)))
	{
		return false;
	}
	TArray<uint8> PhantomBytes;
	if (!TestTrue(TEXT("load phantomx_variable_dt bytes"), FFileHelper::LoadFileToArray(PhantomBytes, *PhantomPath)))
	{
		return false;
	}

	UUERLPolicyAsset* PlanarAsset = NewObject<UUERLPolicyAsset>(GetTransientPackageAsObject());
	FString Error;
	if (!TestTrue(TEXT("SetImportedBytes succeeds for planar locomotion artifact"),
		PlanarAsset->SetImportedBytes(PhantomBytes, Error)))
	{
		AddError(Error);
		return false;
	}

	TestEqual(TEXT("Overview.ControlKind is PlanarLocomotion"),
		PlanarAsset->Overview.ControlKind, EUERLControlInterfaceKind::PlanarLocomotion);
	TestEqual(TEXT("Overview.JointCount matches 18 PhantomX actuators"),
		PlanarAsset->Overview.JointCount, 18);
	TestTrue(TEXT("Overview.bFloatingBase is true"), PlanarAsset->Overview.bFloatingBase);
	TestTrue(TEXT("Overview.bUsesTerrainScan is true"), PlanarAsset->Overview.bUsesTerrainScan);
	TestTrue(TEXT("Overview.bUsesFootContact is true"), PlanarAsset->Overview.bUsesFootContact);
	TestTrue(TEXT("Overview.bSupportsStrafe is true"), PlanarAsset->Overview.bSupportsStrafe);
	TestTrue(TEXT("3-DOF HasPlanarLocomotion is true"), PlanarAsset->HasPlanarLocomotion());
	TestTrue(TEXT("3-DOF HasStrafeLocomotion is true"), PlanarAsset->HasStrafeLocomotion());

	const FProperty* ForwardProp = UUERLPolicyAsset::StaticClass()->FindPropertyByName(
		GET_MEMBER_NAME_CHECKED(UUERLPolicyAsset, DefaultMaxForwardSpeed));
	const FProperty* StrafeProp = UUERLPolicyAsset::StaticClass()->FindPropertyByName(
		GET_MEMBER_NAME_CHECKED(UUERLPolicyAsset, DefaultMaxStrafeSpeed));
	const FProperty* TurnProp = UUERLPolicyAsset::StaticClass()->FindPropertyByName(
		GET_MEMBER_NAME_CHECKED(UUERLPolicyAsset, DefaultMaxTurnRate));
	if (TestNotNull(TEXT("DefaultMaxForwardSpeed property exists"), ForwardProp))
	{
		TestEqual(TEXT("DefaultMaxForwardSpeed EditCondition"),
			ForwardProp->GetMetaData(TEXT("EditCondition")), FString(TEXT("HasPlanarLocomotion")));
	}
	if (TestNotNull(TEXT("DefaultMaxStrafeSpeed property exists"), StrafeProp))
	{
		TestEqual(TEXT("DefaultMaxStrafeSpeed EditCondition"),
			StrafeProp->GetMetaData(TEXT("EditCondition")), FString(TEXT("HasStrafeLocomotion")));
	}
	if (TestNotNull(TEXT("DefaultMaxTurnRate property exists"), TurnProp))
	{
		TestEqual(TEXT("DefaultMaxTurnRate EditCondition"),
			TurnProp->GetMetaData(TEXT("EditCondition")), FString(TEXT("HasPlanarLocomotion")));
	}
	TestTrue(TEXT("DefaultMaxForwardSpeed converted from 0.5 m/s to 50.0 cm/s"),
		FMath::IsNearlyEqual(PlanarAsset->DefaultMaxForwardSpeed, 50.0f, 1e-3f));
	TestTrue(TEXT("DefaultMaxStrafeSpeed converted from 0.0 m/s to 0.0 cm/s"),
		FMath::IsNearlyEqual(PlanarAsset->DefaultMaxStrafeSpeed, 0.0f, 1e-3f));
	TestTrue(TEXT("DefaultMaxTurnRate converted from 1.0 rad/s to deg/s"),
		FMath::IsNearlyEqual(PlanarAsset->DefaultMaxTurnRate, FMath::RadiansToDegrees(1.0f), 1e-3f));
	TestTrue(TEXT("Overview.TrainingPhysicsStepMs is 5.0 ms"),
		FMath::IsNearlyEqual(PlanarAsset->Overview.TrainingPhysicsStepMs, 5.0f, 1e-3f));
	TestTrue(TEXT("Overview.ControlWindowMinMs is 5.0 ms"),
		FMath::IsNearlyEqual(PlanarAsset->Overview.ControlWindowMinMs, 5.0f, 1e-3f));
	TestTrue(TEXT("Overview.ControlWindowMaxMs is 35.0 ms"),
		FMath::IsNearlyEqual(PlanarAsset->Overview.ControlWindowMaxMs, 35.0f, 1e-3f));
	TestTrue(TEXT("Locomotion channel is not duplicated in CustomChannelDefaults"),
		PlanarAsset->CustomChannelDefaults.IsEmpty());

	FDataValidationContext MissingMeshContext;
	TestEqual(TEXT("IsDataValid fails when TargetMesh is nullptr"),
		PlanarAsset->IsDataValid(MissingMeshContext), EDataValidationResult::Invalid);

	USkeletalMesh* PhantomMesh = LoadObject<USkeletalMesh>(
		nullptr, TEXT("/UERLEngine/Samples/PhantomX/SK_PhantomX.SK_PhantomX"));
	if (!TestNotNull(TEXT("load /UERLEngine/Samples/PhantomX/SK_PhantomX.SK_PhantomX"), PhantomMesh))
	{
		return false;
	}
	PlanarAsset->TargetMesh = PhantomMesh;
	FDataValidationContext ValidMeshContext;
	TestEqual(TEXT("IsDataValid passes with SK_PhantomX"),
		PlanarAsset->IsDataValid(ValidMeshContext), EDataValidationResult::Valid);

	USkeletalMesh* CartPoleMesh = LoadObject<USkeletalMesh>(
		nullptr, TEXT("/Game/Robots/CartPole/SKM_CartPole.SKM_CartPole"));
	if (TestNotNull(TEXT("CartPole mesh loads"), CartPoleMesh))
	{
		FUERLPolicyArtifact ParsedPhantom;
		TestTrue(TEXT("LoadArtifact succeeds"), PlanarAsset->LoadArtifact(ParsedPhantom, Error));
		TestFalse(TEXT("ValidateCandidateMesh rejects CartPole mesh for PhantomX policy"),
			UUERLPolicyAsset::ValidateCandidateMesh(ParsedPhantom, CartPoleMesh, Error));
	}

	const UAssetDefinition* AssetDef =
		UAssetDefinitionRegistry::Get()->GetAssetDefinitionForClass(UUERLPolicyAsset::StaticClass());
	TestNotNull(TEXT("UAssetDefinitionRegistry resolves UUERLPolicyAsset definition"), AssetDef);
	if (AssetDef)
	{
		TestFalse(TEXT("UAssetDefinition_UERLPolicyAsset CanImport is false"), AssetDef->CanImport());
	}

	// 2. Non-holonomic 2-DOF planar locomotion (lateral_index == null -> bSupportsStrafe == false).
	TArray<uint8> NonHolonomicBytes;
	TestTrue(TEXT("rewrite phantomx artifact into 2-DOF non-holonomic policy"),
		RewriteArtifactControlInterfaceJson(
			PhantomBytes,
			[](const TSharedRef<FJsonObject>& Root)
			{
				const TSharedPtr<FJsonObject> Control = Root->GetObjectField(TEXT("control_interface"));
				TArray<TSharedPtr<FJsonValue>> Channels = Control->GetArrayField(TEXT("channels"));
				const TSharedPtr<FJsonObject> Vel = Channels[0]->AsObject();
				Vel->SetNumberField(TEXT("width"), 2);
				Vel->SetArrayField(TEXT("default_values"), {
					MakeShared<FJsonValueNumber>(0.0),
					MakeShared<FJsonValueNumber>(0.0)
				});
				Vel->SetArrayField(TEXT("recommended_min"), {
					MakeShared<FJsonValueNumber>(-0.4),
					MakeShared<FJsonValueNumber>(-1.5)
				});
				Vel->SetArrayField(TEXT("recommended_max"), {
					MakeShared<FJsonValueNumber>(0.8),
					MakeShared<FJsonValueNumber>(1.5)
				});
				Vel->SetArrayField(TEXT("units"), {
					MakeShared<FJsonValueString>(TEXT("m/s")),
					MakeShared<FJsonValueString>(TEXT("rad/s"))
				});
				const TSharedPtr<FJsonObject> Loco = Control->GetObjectField(TEXT("locomotion"));
				Loco->SetField(TEXT("lateral_index"), MakeShared<FJsonValueNull>());
				Loco->SetNumberField(TEXT("yaw_rate_index"), 1);

				const TSharedPtr<FJsonObject> ObsPlan = Root->GetObjectField(TEXT("observation_plan"));
				const TArray<TSharedPtr<FJsonValue>>& Ops = ObsPlan->GetArrayField(TEXT("ops"));
				for (const TSharedPtr<FJsonValue>& OpVal : Ops)
				{
					const TSharedPtr<FJsonObject> OpObj = OpVal->AsObject();
					if (OpObj->GetStringField(TEXT("op")) == TEXT("command"))
					{
						OpObj->SetNumberField(TEXT("width"), 2);
						if (const TSharedPtr<FJsonObject> Params = OpObj->GetObjectField(TEXT("params")))
						{
							Params->SetNumberField(TEXT("width"), 2);
						}
					}
				}
				if (const TSharedPtr<FJsonObject> GroupWidths = ObsPlan->GetObjectField(TEXT("group_widths")))
				{
					GroupWidths->SetNumberField(TEXT("policy"), 115);
				}
			},
			NonHolonomicBytes));
	UUERLPolicyAsset* NonHolonomicAsset = NewObject<UUERLPolicyAsset>(GetTransientPackageAsObject());
	if (!TestTrue(TEXT("SetImportedBytes accepts 2-DOF non-holonomic planar_locomotion"),
		NonHolonomicAsset->SetImportedBytes(NonHolonomicBytes, Error)))
	{
		AddError(Error);
	}
	TestEqual(TEXT("2-DOF ControlKind is PlanarLocomotion"),
		NonHolonomicAsset->Overview.ControlKind, EUERLControlInterfaceKind::PlanarLocomotion);
	TestFalse(TEXT("2-DOF bSupportsStrafe is false"), NonHolonomicAsset->Overview.bSupportsStrafe);
	TestTrue(TEXT("2-DOF HasPlanarLocomotion is true"), NonHolonomicAsset->HasPlanarLocomotion());
	TestFalse(TEXT("2-DOF HasStrafeLocomotion is false"), NonHolonomicAsset->HasStrafeLocomotion());
	TestTrue(TEXT("2-DOF DefaultMaxForwardSpeed == 80.0 cm/s"),
		FMath::IsNearlyEqual(NonHolonomicAsset->DefaultMaxForwardSpeed, 80.0f, 1e-3f));
	TestTrue(TEXT("2-DOF DefaultMaxStrafeSpeed == 0.0 cm/s"),
		FMath::IsNearlyEqual(NonHolonomicAsset->DefaultMaxStrafeSpeed, 0.0f, 1e-3f));
	TestTrue(TEXT("2-DOF DefaultMaxTurnRate == deg(1.5)"),
		FMath::IsNearlyEqual(NonHolonomicAsset->DefaultMaxTurnRate, FMath::RadiansToDegrees(1.5f), 1e-3f));

	// 3. Zero-channel custom policy (cartpole_no_commands.uerlpol).
	FString CartPoleNoCmdPath;
	if (!TestTrue(TEXT("resolve cartpole_no_commands.uerlpol"),
		ResolveParityArtifact(TEXT("controller"), TEXT("cartpole_no_commands.uerlpol"), CartPoleNoCmdPath)))
	{
		return false;
	}
	TArray<uint8> CartPoleNoCmdBytes;
	if (!TestTrue(TEXT("load cartpole_no_commands bytes"),
		FFileHelper::LoadFileToArray(CartPoleNoCmdBytes, *CartPoleNoCmdPath)))
	{
		return false;
	}
	UUERLPolicyAsset* CustomEmptyAsset = NewObject<UUERLPolicyAsset>(GetTransientPackageAsObject());
	TestTrue(TEXT("SetImportedBytes succeeds for 0-channel custom policy"),
		CustomEmptyAsset->SetImportedBytes(CartPoleNoCmdBytes, Error));
	TestEqual(TEXT("0-channel ControlKind is Custom"),
		CustomEmptyAsset->Overview.ControlKind, EUERLControlInterfaceKind::Custom);
	TestFalse(TEXT("0-channel HasPlanarLocomotion is false"), CustomEmptyAsset->HasPlanarLocomotion());
	TestFalse(TEXT("0-channel HasStrafeLocomotion is false"), CustomEmptyAsset->HasStrafeLocomotion());
	TestTrue(TEXT("0-channel CustomChannelDefaults is empty"),
		CustomEmptyAsset->CustomChannelDefaults.IsEmpty());
	TestFalse(TEXT("0-channel cartpole bFloatingBase is false"),
		CustomEmptyAsset->Overview.bFloatingBase);
	TestFalse(TEXT("0-channel cartpole bUsesTerrainScan is false"),
		CustomEmptyAsset->Overview.bUsesTerrainScan);
	TestFalse(TEXT("0-channel cartpole bUsesFootContact is false"),
		CustomEmptyAsset->Overview.bUsesFootContact);

	// 4. Custom policy with mixed units (m, rad, m/s, rad/s, scalar) -> CustomChannelDefaults conversion.
	FString CartPoleCmdPath;
	if (!TestTrue(TEXT("resolve cartpole_controller.uerlpol"),
		ResolveEditorArtifact(CartPoleCmdPath)))
	{
		return false;
	}
	TArray<uint8> CartPoleCmdBytes;
	if (!TestTrue(TEXT("load cartpole_controller bytes"),
		FFileHelper::LoadFileToArray(CartPoleCmdBytes, *CartPoleCmdPath)))
	{
		return false;
	}
	TArray<uint8> MixedUnitsBytes;
	TestTrue(TEXT("rewrite cartpole artifact with mixed-unit custom channels"),
		RewriteArtifactControlInterfaceJson(
			CartPoleCmdBytes,
			[](const TSharedRef<FJsonObject>& Root)
			{
				const TSharedPtr<FJsonObject> Control = Root->GetObjectField(TEXT("control_interface"));
				const TSharedPtr<FJsonObject> Extra = MakeShared<FJsonObject>();
				Extra->SetStringField(TEXT("name"), TEXT("arm_target"));
				Extra->SetNumberField(TEXT("width"), 5);
				Extra->SetArrayField(TEXT("default_values"), {
					MakeShared<FJsonValueNumber>(0.25),
					MakeShared<FJsonValueNumber>(0.5),
					MakeShared<FJsonValueNumber>(0.1),
					MakeShared<FJsonValueNumber>(0.2),
					MakeShared<FJsonValueNumber>(1.0)
				});
				Extra->SetArrayField(TEXT("recommended_min"), {
					MakeShared<FJsonValueNumber>(0.0),
					MakeShared<FJsonValueNumber>(-1.0),
					MakeShared<FJsonValueNumber>(-0.5),
					MakeShared<FJsonValueNumber>(-2.0),
					MakeShared<FJsonValueNumber>(0.0)
				});
				Extra->SetArrayField(TEXT("recommended_max"), {
					MakeShared<FJsonValueNumber>(1.5),
					MakeShared<FJsonValueNumber>(1.0),
					MakeShared<FJsonValueNumber>(2.0),
					MakeShared<FJsonValueNumber>(2.0),
					MakeShared<FJsonValueNumber>(3.0)
				});
				Extra->SetArrayField(TEXT("units"), {
					MakeShared<FJsonValueString>(TEXT("m")),
					MakeShared<FJsonValueString>(TEXT("rad")),
					MakeShared<FJsonValueString>(TEXT("m/s")),
					MakeShared<FJsonValueString>(TEXT("rad/s")),
					MakeShared<FJsonValueString>(TEXT("scalar"))
				});
				TArray<TSharedPtr<FJsonValue>> Channels = Control->GetArrayField(TEXT("channels"));
				Channels.Add(MakeShared<FJsonValueObject>(Extra));
				Control->SetArrayField(TEXT("channels"), Channels);
			},
			MixedUnitsBytes));
	UUERLPolicyAsset* MixedUnitsAsset = NewObject<UUERLPolicyAsset>(GetTransientPackageAsObject());
	TestTrue(TEXT("SetImportedBytes succeeds for mixed-unit custom policy"),
		MixedUnitsAsset->SetImportedBytes(MixedUnitsBytes, Error));
	if (TestEqual(TEXT("CustomChannelDefaults has 2 channels"), MixedUnitsAsset->CustomChannelDefaults.Num(), 2))
	{
		const FUERLPolicyChannelDefault& Arm = MixedUnitsAsset->CustomChannelDefaults[1];
		TestEqual(TEXT("second channel name is arm_target"), Arm.Name, FName(TEXT("arm_target")));
		TestEqual(TEXT("converted unit[0] is cm"), Arm.Units[0], FName(TEXT("cm")));
		TestEqual(TEXT("converted unit[1] is deg"), Arm.Units[1], FName(TEXT("deg")));
		TestEqual(TEXT("converted unit[2] is cm/s"), Arm.Units[2], FName(TEXT("cm/s")));
		TestEqual(TEXT("converted unit[3] is deg/s"), Arm.Units[3], FName(TEXT("deg/s")));
		TestEqual(TEXT("unit[4] remains scalar"), Arm.Units[4], FName(TEXT("scalar")));
		TestTrue(TEXT("default m -> cm"), FMath::IsNearlyEqual(Arm.DefaultValues[0], 25.0f, 1e-3f));
		TestTrue(TEXT("default rad -> deg"), FMath::IsNearlyEqual(Arm.DefaultValues[1], FMath::RadiansToDegrees(0.5f), 1e-3f));
		TestTrue(TEXT("default m/s -> cm/s"), FMath::IsNearlyEqual(Arm.DefaultValues[2], 10.0f, 1e-3f));
		TestTrue(TEXT("default rad/s -> deg/s"), FMath::IsNearlyEqual(Arm.DefaultValues[3], FMath::RadiansToDegrees(0.2f), 1e-3f));
		TestTrue(TEXT("default scalar unchanged"), FMath::IsNearlyEqual(Arm.DefaultValues[4], 1.0f, 1e-3f));
		TestTrue(TEXT("max m -> cm"), FMath::IsNearlyEqual(Arm.RecommendedMax[0], 150.0f, 1e-3f));
		TestTrue(TEXT("min rad -> deg"), FMath::IsNearlyEqual(Arm.RecommendedMin[1], FMath::RadiansToDegrees(-1.0f), 1e-3f));
	}

	AddInfo(TEXT("[VERIFY] UUERLPolicyAsset unit conversion, overview derivation, validation, and UAssetDefinition registry lookup"));
	return true;
}

#endif
