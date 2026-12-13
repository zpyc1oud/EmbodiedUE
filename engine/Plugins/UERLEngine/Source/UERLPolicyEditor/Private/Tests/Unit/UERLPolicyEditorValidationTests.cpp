#include "UERLPolicyEditorTestHelpers.h"
#include "PhysicsEngine/PhysicsConstraintTemplate.h"
#include "UERLPolicyAssetValidator.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyEditorPackagingReadinessTest,
	"UERL.Unit.Policy.Editor.AC_UE_EDITOR_CHECK_001.PackagingReadinessDecision",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyEditorPackagingReadinessTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyEditorTest;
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
	using namespace UERLPolicyEditorTest;
	UUERLPolicyAsset* EmptyAsset = NewObject<UUERLPolicyAsset>(GetTransientPackageAsObject());
	FDataValidationContext EmptyContext;
	TestEqual(TEXT("asset without bytes is invalid"),
		EmptyAsset->IsDataValid(EmptyContext), EDataValidationResult::Invalid);

	FString SourcePath;
	TestTrue(TEXT("resolve editor artifact source"), ResolveEditorArtifact(SourcePath));
	TArray<uint8> Bytes;
	TestTrue(TEXT("artifact source bytes load"), FFileHelper::LoadFileToArray(Bytes, *SourcePath));
	UUERLPolicyAsset* NoMeshAsset = NewObject<UUERLPolicyAsset>(GetTransientPackageAsObject());
	FString ImportError;
	TestTrue(TEXT("bytes import succeeds"), NoMeshAsset->SetImportedBytes(Bytes, ImportError));
	FDataValidationContext NoMeshContext;
	TestEqual(TEXT("asset with bytes but no TargetMesh is invalid"),
		NoMeshAsset->IsDataValid(NoMeshContext), EDataValidationResult::Invalid);
	FString DeploymentError;
	TestFalse(TEXT("deployment validation reports the missing TargetMesh"),
		NoMeshAsset->ValidateForDeployment(DeploymentError));
	TestTrue(TEXT("missing-mesh message mentions TargetMesh"),
		DeploymentError.Contains(TEXT("TargetMesh")));
	TestTrue(TEXT("missing-mesh message offers the SkeletalMesh remedy"),
		DeploymentError.Contains(TEXT("SkeletalMesh")));

	UUERLPolicyAsset* DemoAsset = LoadShippedPolicyForDetails();
	TestNotNull(TEXT("shipped self-contained PhantomX UUERLPolicyAsset loads"), DemoAsset);
	if (DemoAsset)
	{
		FDataValidationContext DemoContext;
		TestEqual(TEXT("shipped policy asset is valid in this project"),
			DemoAsset->IsDataValid(DemoContext), EDataValidationResult::Valid);
	}
	AddInfo(TEXT("[VERIFY] AC_UE_EDITOR_CHECK_010: IsDataValid catches missing bytes/TargetMesh and accepts the shipped UUERLPolicyAsset"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyEditorArtifactIssueCollectionTest,
	"UERL.Unit.Policy.Editor.AC_UE_EDITOR_CHECK_011.ArtifactIssueCollection",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyEditorArtifactIssueCollectionTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyEditorTest;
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
	using namespace UERLPolicyEditorTest;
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

	// Async Physics is rejected as Unsupported even when AsyncFixedTimeStepSize matches physics_dt.
	Settings->bTickPhysicsAsync = true;
	Settings->AsyncFixedTimeStepSize = 0.005f;
	Settings->bSubstepping = false;
	Issues.Reset();
	UERLPolicyEditorChecks::CollectDeployPhysicsIssues(*World, Issues);
	TestTrue(TEXT("async physics reports Unsupported issue"), Issues.Num() > 0);
	if (Issues.Num() > 0)
	{
		TestEqual(TEXT("async physics tier is Unsupported"),
			Issues[0].PhysicsTier, EUERLPhysicsCompatibilityTier::Unsupported);
		TestTrue(TEXT("async physics issue names bTickPhysicsAsync"),
			Issues[0].Message.Contains(TEXT("bTickPhysicsAsync")));
	}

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
	using namespace UERLPolicyEditorTest;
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
	UUERLPolicyAsset* PolicyAsset = NewObject<UUERLPolicyAsset>(GetTransientPackageAsObject());
	FString Error;
	if (!TestTrue(TEXT("import CartPole bytes into UUERLPolicyAsset"), PolicyAsset->SetImportedBytes(Bytes, Error)))
	{
		AddError(Error);
		return false;
	}
	PolicyAsset->TargetMesh = LoadObject<USkeletalMesh>(nullptr, TEXT("/Game/Robots/CartPole/SKM_CartPole.SKM_CartPole"));
	if (!TestNotNull(TEXT("CartPole mesh loads"), PolicyAsset->TargetMesh.Get()))
	{
		return false;
	}
	// CartPole artifact requires channel "velocity" with width 1.
	TestTrue(TEXT("CartPole mesh matches CartPole policy topology"), PolicyAsset->ValidateTargetMesh(Error));

	// Mismatched mesh must be rejected by ValidateCandidateMesh.
	if (USkeletalMesh* PhantomMesh = LoadObject<USkeletalMesh>(nullptr, TEXT("/Game/Robots/PhantomX/SK_PhantomX.SK_PhantomX")))
	{
		FUERLPolicyArtifact Parsed;
		TestTrue(TEXT("parse artifact"), PolicyAsset->LoadArtifact(Parsed, Error));
		TestFalse(TEXT("mismatched mesh fails ValidateCandidateMesh"),
			UUERLPolicyAsset::ValidateCandidateMesh(Parsed, PhantomMesh, Error));
	}

	// Build a transient Actor Blueprint containing a UUERLPhysicalControlComponent with invalid SetChannelVector2D & unknown channel calls.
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

	// Also validate UUERLRobotMovementComponent::SetCustomChannelScalar & SetCustomChannelValues (MakeArray width mismatch).
	UBlueprint* MoveBP = FKismetEditorUtilities::CreateBlueprint(
		APawn::StaticClass(),
		GetTransientPackage(),
		MakeUniqueObjectName(GetTransientPackage(), UBlueprint::StaticClass(), TEXT("BP_UERLMovementValidatorTest")),
		BPTYPE_Normal,
		UBlueprint::StaticClass(),
		UBlueprintGeneratedClass::StaticClass());
	if (TestNotNull(TEXT("movement validator Blueprint created"), MoveBP) && MoveBP->SimpleConstructionScript)
	{
		USCS_Node* RootMeshNode = MoveBP->SimpleConstructionScript->CreateNode(
			USkeletalMeshComponent::StaticClass(), TEXT("RootMesh"));
		MoveBP->SimpleConstructionScript->AddNode(RootMeshNode);
		if (USkeletalMeshComponent* TemplateMesh = Cast<USkeletalMeshComponent>(RootMeshNode->ComponentTemplate))
		{
			TemplateMesh->SetSkeletalMesh(PolicyAsset->TargetMesh);
		}
		USCS_Node* MoveNode = MoveBP->SimpleConstructionScript->CreateNode(
			UUERLRobotMovementComponent::StaticClass(), TEXT("MovementComp"));
		MoveBP->SimpleConstructionScript->AddNode(MoveNode);
		if (UUERLRobotMovementComponent* TemplateMove = Cast<UUERLRobotMovementComponent>(MoveNode->ComponentTemplate))
		{
			TemplateMove->DefaultBehavior = PolicyAsset;
		}
		UEdGraph* MoveGraph = MoveBP->UbergraphPages.IsEmpty() ? nullptr : MoveBP->UbergraphPages[0];
		if (TestNotNull(TEXT("movement Blueprint has ubergraph"), MoveGraph))
		{
			UK2Node_CallFunction* UnknownMoveChannel = NewObject<UK2Node_CallFunction>(MoveGraph);
			UnknownMoveChannel->SetFromFunction(UUERLRobotMovementComponent::StaticClass()->FindFunctionByName(
				GET_FUNCTION_NAME_CHECKED(UUERLRobotMovementComponent, SetCustomChannelScalar)));
			MoveGraph->AddNode(UnknownMoveChannel, false, false);
			UnknownMoveChannel->AllocateDefaultPins();
			if (UEdGraphPin* ChannelPin = UnknownMoveChannel->FindPin(TEXT("ChannelName"), EGPD_Input))
			{
				ChannelPin->DefaultValue = TEXT("bogus_channel");
			}

			UK2Node_MakeArray* MakeArrayNode = NewObject<UK2Node_MakeArray>(MoveGraph);
			MoveGraph->AddNode(MakeArrayNode, false, false);
			MakeArrayNode->NumInputs = 2;
			MakeArrayNode->AllocateDefaultPins();

			UK2Node_CallFunction* WrongMoveWidth = NewObject<UK2Node_CallFunction>(MoveGraph);
			WrongMoveWidth->SetFromFunction(UUERLRobotMovementComponent::StaticClass()->FindFunctionByName(
				GET_FUNCTION_NAME_CHECKED(UUERLRobotMovementComponent, SetCustomChannelValues)));
			MoveGraph->AddNode(WrongMoveWidth, false, false);
			WrongMoveWidth->AllocateDefaultPins();
			if (UEdGraphPin* ChannelPin = WrongMoveWidth->FindPin(TEXT("ChannelName"), EGPD_Input))
			{
				ChannelPin->DefaultValue = TEXT("velocity");
			}
			if (UEdGraphPin* ValuesPin = WrongMoveWidth->FindPin(TEXT("Values"), EGPD_Input))
			{
				if (UEdGraphPin* ArrayOutPin = MakeArrayNode->GetOutputPin())
				{
					ArrayOutPin->MakeLinkTo(ValuesPin);
				}
			}

			FCompilerResultsLog MoveResults;
			MoveResults.bSilentMode = true;
			FUERLPolicyBlueprintValidator::ValidateBlueprint(MoveBP, MoveResults);
			TestEqual(TEXT("movement validator reports 2 compile errors (unknown channel + MakeArray width mismatch)"),
				MoveResults.NumErrors, 2);
		}
	}

	// AutoMatchTargetMesh should succeed and bind SKM_CartPole on a meshless transient UUERLPolicyAsset.
	UUERLPolicyAsset* UnboundAsset = NewObject<UUERLPolicyAsset>(GetTransientPackageAsObject());
	TestTrue(TEXT("import bytes for auto-match"), UnboundAsset->SetImportedBytes(Bytes, Error));
	FString MatchStatus;
	TestTrue(TEXT("AutoMatchTargetMesh binds matching SkeletalMesh"),
		UUERLPolicyArtifactFactory::AutoMatchTargetMesh(UnboundAsset, MatchStatus));
	TestEqual(TEXT("AutoMatchTargetMesh picked CartPole mesh"), UnboundAsset->TargetMesh.Get(), PolicyAsset->TargetMesh.Get());

	// Check runtime helper checks.
	TestTrue(TEXT("host project reports C++ Game Target"), UERLPolicyEditorChecks::HasProjectCppGameTarget());
	FString OrtMsg;
	TestTrue(TEXT("NNERuntimeORT check passes"), UERLPolicyEditorChecks::CheckNNEOrtRuntime(OrtMsg));

	AddInfo(TEXT("[VERIFY] BlueprintValidator catches invalid channels/widths, ValidateCandidateMesh rejects wrong mesh, and AutoMatchTargetMesh binds exact match"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyAssetUnitConversionAndValidationTest,
	"UERL.Unit.Policy.Editor.PolicyAssetUnitConversionAndValidation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyAssetUnitConversionAndValidationTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyEditorTest;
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

	FPropertyEditorModule& PropertyEditor = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
	const TSharedRef<IPropertyRowGenerator> NonHolonomicRows = PropertyEditor.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
	NonHolonomicRows->SetObjects({ NonHolonomicAsset });
	const TSharedPtr<IPropertyHandle> NonHolonomicForward = FindDetailsProperty(
		NonHolonomicRows->GetRootTreeNodes(),
		GET_MEMBER_NAME_CHECKED(UUERLPolicyAsset, DefaultMaxForwardSpeed));
	const TSharedPtr<IPropertyHandle> NonHolonomicStrafe = FindDetailsProperty(
		NonHolonomicRows->GetRootTreeNodes(),
		GET_MEMBER_NAME_CHECKED(UUERLPolicyAsset, DefaultMaxStrafeSpeed));
	if (TestNotNull(TEXT("2-DOF forward speed property handle"), NonHolonomicForward.Get())
		&& TestNotNull(TEXT("2-DOF strafe speed property handle"), NonHolonomicStrafe.Get()))
	{
		TestTrue(TEXT("2-DOF planar policy keeps DefaultMaxForwardSpeed editable"), NonHolonomicForward->IsEditable());
		TestFalse(TEXT("2-DOF non-holonomic policy disables DefaultMaxStrafeSpeed EditCondition"), NonHolonomicStrafe->IsEditable());
	}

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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLHostConflictDiagnosticsTest,
	"UERL.Unit.Policy.Editor.HostConflictDiagnosticsCatchCharacterAndNonMeshRoot",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLHostConflictDiagnosticsTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyEditorTest;
	(void)Parameters;
	UUERLPolicyAsset* Shipped = LoadShippedPolicyForDetails();
	if (!TestNotNull(TEXT("shipped planar policy for host conflict checks"), Shipped))
	{
		return false;
	}

	FPropertyEditorModule& PropertyEditor = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));

	// 1. Blueprint inheriting ACharacter + UUERLRobotMovementComponent SCS template must be flagged across checks, Details, and Validator.
	UBlueprint* CharBP = FKismetEditorUtilities::CreateBlueprint(
		ACharacter::StaticClass(),
		GetTransientPackage(),
		MakeUniqueObjectName(GetTransientPackage(), UBlueprint::StaticClass(), TEXT("BP_UERLConflictCharacterTest")),
		BPTYPE_Normal,
		UBlueprint::StaticClass(),
		UBlueprintGeneratedClass::StaticClass());
	if (!TestNotNull(TEXT("ACharacter Blueprint created"), CharBP) || !CharBP->SimpleConstructionScript)
	{
		return false;
	}
	USCS_Node* CharMoveNode = CharBP->SimpleConstructionScript->CreateNode(
		UUERLRobotMovementComponent::StaticClass(), TEXT("RobotMove"));
	CharBP->SimpleConstructionScript->AddNode(CharMoveNode);
	UUERLRobotMovementComponent* CharMoveTemplate = Cast<UUERLRobotMovementComponent>(CharMoveNode->ComponentTemplate);
	if (!TestNotNull(TEXT("SCS movement template on ACharacter"), CharMoveTemplate))
	{
		return false;
	}
	CharMoveTemplate->DefaultBehavior = Shipped;

	FUERLHostCompatibilityReport CharHostReport;
	TestFalse(TEXT("EvaluateMovementComponentHost rejects ACharacter Blueprint"),
		UERLPolicyEditorChecks::EvaluateMovementComponentHost(*CharMoveTemplate, CharHostReport));
	TestTrue(TEXT("ACharacter host conflict is an error"), CharHostReport.bIsError);
	TestTrue(TEXT("ACharacter conflict mentions [CONFLICT]"), CharHostReport.Summary.Contains(TEXT("[CONFLICT]")));
	TestTrue(TEXT("ACharacter conflict names ACharacter"), CharHostReport.Summary.Contains(TEXT("ACharacter")));

	const FString CharDetailsText = ReadCustomDetailsText(PropertyEditor, CharMoveTemplate);
	TestTrue(TEXT("Details panel surfaces [CONFLICT] on ACharacter Blueprint template"),
		CharDetailsText.Contains(TEXT("[CONFLICT]")));

	FCompilerResultsLog CharResults;
	CharResults.bSilentMode = true;
	FUERLPolicyBlueprintValidator::ValidateBlueprint(CharBP, CharResults);
	TestTrue(TEXT("Blueprint pre-compile validator emits compile error for ACharacter + UUERLRobotMovementComponent"),
		CharResults.NumErrors >= 1);

	// 2. Blueprint APawn with default scene root (non-SkeletalMesh RootComponent) + UUERLRobotMovementComponent must conflict.
	UBlueprint* NonMeshPawnBP = FKismetEditorUtilities::CreateBlueprint(
		APawn::StaticClass(),
		GetTransientPackage(),
		MakeUniqueObjectName(GetTransientPackage(), UBlueprint::StaticClass(), TEXT("BP_UERLConflictNonMeshPawn")),
		BPTYPE_Normal,
		UBlueprint::StaticClass(),
		UBlueprintGeneratedClass::StaticClass());
	if (!TestNotNull(TEXT("non-mesh APawn Blueprint created"), NonMeshPawnBP) || !NonMeshPawnBP->SimpleConstructionScript)
	{
		return false;
	}
	USCS_Node* NonMeshMoveNode = NonMeshPawnBP->SimpleConstructionScript->CreateNode(
		UUERLRobotMovementComponent::StaticClass(), TEXT("RobotMove"));
	NonMeshPawnBP->SimpleConstructionScript->AddNode(NonMeshMoveNode);
	if (UUERLRobotMovementComponent* NonMeshMove = Cast<UUERLRobotMovementComponent>(NonMeshMoveNode->ComponentTemplate))
	{
		NonMeshMove->DefaultBehavior = Shipped;
		FUERLHostCompatibilityReport NonMeshReport;
		TestFalse(TEXT("EvaluateMovementComponentHost rejects non-SkeletalMesh root"),
			UERLPolicyEditorChecks::EvaluateMovementComponentHost(*NonMeshMove, NonMeshReport));
		TestTrue(TEXT("non-SkeletalMesh root conflict is an error"), NonMeshReport.bIsError);
		TestTrue(TEXT("non-SkeletalMesh conflict mentions RootComponent"),
			NonMeshReport.Summary.Contains(TEXT("RootComponent")));
	}

	// 3. Valid AUERLRobotPawn Blueprint subclass passes movement host compatibility.
	UBlueprint* ValidPawnBP = FKismetEditorUtilities::CreateBlueprint(
		AUERLRobotPawn::StaticClass(),
		GetTransientPackage(),
		MakeUniqueObjectName(GetTransientPackage(), UBlueprint::StaticClass(), TEXT("BP_UERLValidRobotPawn")),
		BPTYPE_Normal,
		UBlueprint::StaticClass(),
		UBlueprintGeneratedClass::StaticClass());
	if (TestNotNull(TEXT("AUERLRobotPawn Blueprint subclass created"), ValidPawnBP)
		&& TestNotNull(TEXT("AUERLRobotPawn Blueprint GeneratedClass"), ValidPawnBP->GeneratedClass.Get()))
	{
		if (AUERLRobotPawn* RobotCDO = Cast<AUERLRobotPawn>(ValidPawnBP->GeneratedClass->GetDefaultObject(false)))
		{
			RobotCDO->RobotMesh->SetSkeletalMesh(Shipped->TargetMesh);
			RobotCDO->RobotMovement->DefaultBehavior = Shipped;
			FUERLHostCompatibilityReport ValidReport;
			TestTrue(TEXT("AUERLRobotPawn Blueprint subclass passes movement host check"),
				UERLPolicyEditorChecks::EvaluateMovementComponentHost(*RobotCDO->RobotMovement, ValidReport)
					&& ValidReport.bCompatible);
		}
	}

	// 4. Placed ACharacter host checks: UUERLRobotMovementComponent fails IsDataValid & Activate; UUERLPhysicalControlComponent supports dedicated mesh vs primary mesh warning.
	TUniquePtr<FPreviewScene> Scene = MakeUnique<FPreviewScene>(
		FPreviewScene::ConstructionValues()
			.SetCreateDefaultLighting(false)
			.SetCreatePhysicsScene(true)
			.ShouldSimulatePhysics(false));
	UWorld* World = Scene->GetWorld();
	if (!TestNotNull(TEXT("host conflict preview world"), World))
	{
		return false;
	}

	FActorSpawnParameters SpawnParams;
	SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	ACharacter* PlacedChar = World->SpawnActor<ACharacter>(FVector(0.0, 0.0, 100.0), FRotator::ZeroRotator, SpawnParams);
	if (!TestNotNull(TEXT("placed ACharacter spawned"), PlacedChar))
	{
		return false;
	}

	UUERLRobotMovementComponent* PlacedMove = NewObject<UUERLRobotMovementComponent>(PlacedChar);
	PlacedMove->SetAutoActivate(false);
	PlacedMove->DefaultBehavior = Shipped;
	PlacedMove->RegisterComponent();

	FDataValidationContext MoveInvalidCtx;
	TestEqual(TEXT("placed ACharacter + UUERLRobotMovementComponent fails IsDataValid"),
		PlacedMove->IsDataValid(MoveInvalidCtx),
		EDataValidationResult::Invalid);

	AddExpectedError(
		TEXT("cannot coexist with ACharacter / UCharacterMovementComponent"),
		EAutomationExpectedErrorFlags::Contains,
		1);
	PlacedMove->Activate(false);
	TestEqual(TEXT("placed ACharacter + UUERLRobotMovementComponent activation sets Faulted"),
		PlacedMove->GetRobotState(),
		EUERLRobotState::Faulted);
	TestFalse(TEXT("placed ACharacter + UUERLRobotMovementComponent remains inactive"),
		PlacedMove->IsActive());
	PlacedMove->DestroyComponent();

	// 4a. UUERLPhysicalControlComponent with a dedicated child SkeletalMeshComponent on ACharacter is valid.
	USkeletalMeshComponent* DedicatedMech = NewObject<USkeletalMeshComponent>(PlacedChar);
	DedicatedMech->SetSkeletalMesh(Shipped->TargetMesh);
	DedicatedMech->SetupAttachment(PlacedChar->GetRootComponent());
	DedicatedMech->RegisterComponent();

	UUERLPhysicalControlComponent* PhysDedicated = NewObject<UUERLPhysicalControlComponent>(PlacedChar);
	PhysDedicated->SetAutoActivate(false);
	PhysDedicated->PolicyAsset = Shipped;
	PhysDedicated->TargetMesh = DedicatedMech;
	PhysDedicated->RegisterComponent();

	FUERLHostCompatibilityReport DedicatedReport;
	TestTrue(TEXT("UUERLPhysicalControlComponent on ACharacter with dedicated TargetMesh passes host check"),
		UERLPolicyEditorChecks::EvaluatePhysicalControlComponentHost(*PhysDedicated, DedicatedReport)
			&& DedicatedReport.bCompatible);
	PhysDedicated->DestroyComponent();
	DedicatedMech->DestroyComponent();

	// 4b. UUERLPhysicalControlComponent targeting ACharacter's primary Mesh with floating-base policy emits a warning.
	if (USkeletalMeshComponent* CharPrimaryMesh = PlacedChar->GetMesh())
	{
		CharPrimaryMesh->SetSkeletalMesh(Shipped->TargetMesh);
		UUERLPhysicalControlComponent* PhysPrimary = NewObject<UUERLPhysicalControlComponent>(PlacedChar);
		PhysPrimary->SetAutoActivate(false);
		PhysPrimary->PolicyAsset = Shipped;
		PhysPrimary->TargetMesh = CharPrimaryMesh;
		PhysPrimary->RegisterComponent();

		FUERLHostCompatibilityReport PrimaryReport;
		TestFalse(TEXT("floating-base policy targeting ACharacter primary Mesh raises compatibility warning"),
			UERLPolicyEditorChecks::EvaluatePhysicalControlComponentHost(*PhysPrimary, PrimaryReport));
		TestFalse(TEXT("ACharacter primary mesh warning is advisory (not hard error)"), PrimaryReport.bIsError);
		TestTrue(TEXT("primary mesh warning mentions [WARNING] and ACharacter"),
			PrimaryReport.Summary.Contains(TEXT("[WARNING]")) && PrimaryReport.Summary.Contains(TEXT("ACharacter")));

		FDataValidationContext PhysWarnCtx;
		TestEqual(TEXT("IsDataValid stays Valid on advisory primary mesh warning"),
			PhysPrimary->IsDataValid(PhysWarnCtx),
			EDataValidationResult::Valid);
		TestTrue(TEXT("IsDataValid records warning for floating-base policy on ACharacter primary Mesh"),
			PhysWarnCtx.GetNumWarnings() >= 1);
	}

	Scene.Reset();
	AddInfo(TEXT("[VERIFY] Host conflict diagnostics catch ACharacter & non-mesh roots across Blueprint, Details, IsDataValid, and Activate"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPhysicsDiffPreviewTest,
	"UERL.Unit.Policy.Editor.PhysicsSettingsDiffPreviewDoesNotMutate",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPhysicsDiffPreviewTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyEditorTest;
	(void)Parameters;
	UUERLPolicyAsset* Shipped = LoadShippedPolicyForDetails();
	if (!TestNotNull(TEXT("shipped policy for physics diff test"), Shipped))
	{
		return false;
	}

	struct FScopedAsyncDefaultPhysics
	{
		FScopedAsyncDefaultPhysics()
		{
			if (UPhysicsSettings* Settings = GetMutableDefault<UPhysicsSettings>())
			{
				bValid = true;
				OldAsync = Settings->bTickPhysicsAsync;
				OldAsyncDt = Settings->AsyncFixedTimeStepSize;
				OldSubstep = Settings->bSubstepping;
				OldSubstepAsync = Settings->bSubsteppingAsync;
				OldSubstepDt = Settings->MaxSubstepDeltaTime;
				OldMaxSubsteps = Settings->MaxSubsteps;
				OldMinDt = Settings->MinPhysicsDeltaTime;

				Settings->bTickPhysicsAsync = true;
				Settings->AsyncFixedTimeStepSize = 1.0f / 30.0f;
				Settings->bSubstepping = false;
				Settings->bSubsteppingAsync = false;
			}
		}

		~FScopedAsyncDefaultPhysics()
		{
			if (bValid)
			{
				if (UPhysicsSettings* Settings = GetMutableDefault<UPhysicsSettings>())
				{
					Settings->bTickPhysicsAsync = OldAsync;
					Settings->AsyncFixedTimeStepSize = OldAsyncDt;
					Settings->bSubstepping = OldSubstep;
					Settings->bSubsteppingAsync = OldSubstepAsync;
					Settings->MaxSubstepDeltaTime = OldSubstepDt;
					Settings->MaxSubsteps = OldMaxSubsteps;
					Settings->MinPhysicsDeltaTime = OldMinDt;
				}
			}
		}

		bool bValid = false;
		bool OldAsync = false;
		float OldAsyncDt = 0.0f;
		bool OldSubstep = false;
		bool OldSubstepAsync = false;
		float OldSubstepDt = 0.0f;
		int32 OldMaxSubsteps = 0;
		float OldMinDt = 0.0f;
	} Guard;

	FUERLPhysicsSettingsDiff Diff;
	TestTrue(TEXT("BuildRecommendedDeployPhysicsDiff succeeds"),
		UERLPolicyEditorChecks::BuildRecommendedDeployPhysicsDiff(Shipped, Diff));
	TestTrue(TEXT("diff reports pending changes against default UE Async physics"), Diff.bHasChanges);
	TestTrue(TEXT("diff includes at least 3 key changes"), Diff.Entries.Num() >= 3);
	TestTrue(TEXT("diff includes project-wide impact warning"),
		Diff.ProjectImpactWarning.Contains(TEXT("project-wide"), ESearchCase::IgnoreCase));

	const UPhysicsSettings* After = UPhysicsSettings::Get();
	if (TestNotNull(TEXT("UPhysicsSettings remains accessible"), After))
	{
		TestTrue(TEXT("preview did not mutate bTickPhysicsAsync"), After->bTickPhysicsAsync);
		TestFalse(TEXT("preview did not mutate bSubstepping"), After->bSubstepping);
		TestTrue(TEXT("preview did not mutate AsyncFixedTimeStepSize"),
			FMath::IsNearlyEqual(After->AsyncFixedTimeStepSize, 1.0f / 30.0f, 1e-6f));
	}

	AddInfo(TEXT("[VERIFY] BuildRecommendedDeployPhysicsDiff previews project-wide INI changes without mutating UPhysicsSettings"));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyAssetValidatorPhysicsSanityTest,
	"UERL.Unit.Policy.Editor.AssetValidatorPhysicsSanity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyAssetValidatorPhysicsSanityTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyEditorTest;
	(void)Parameters;

	USkeletalMesh* Mesh = NewObject<USkeletalMesh>(GetTransientPackageAsObject());
	UPhysicsAsset* PhysAsset = NewObject<UPhysicsAsset>(GetTransientPackageAsObject());
	Mesh->SetPhysicsAsset(PhysAsset);

	UUERLPolicyAsset* PolicyAsset = NewObject<UUERLPolicyAsset>(GetTransientPackageAsObject());
	PolicyAsset->TargetMesh = Mesh;

	auto RunFreshValidator = [PolicyAsset](FDataValidationContext& Ctx) -> EDataValidationResult
	{
		UUERLPolicyAssetValidator* FreshValidator = NewObject<UUERLPolicyAssetValidator>(GetTransientPackageAsObject());
		return FreshValidator->ValidateLoadedAsset_Implementation(FAssetData(PolicyAsset), PolicyAsset, Ctx);
	};

	// 1. Empty SkeletalBodySetups must fail with Invalid (not silently Valid).
	{
		FDataValidationContext Ctx;
		const EDataValidationResult Result = RunFreshValidator(Ctx);
		TestEqual(TEXT("Empty PhysicsAsset returns Invalid"), Result, EDataValidationResult::Invalid);
	}

	// 2. Simulated body with zero collision shapes warns while remaining Valid.
	USkeletalBodySetup* RootBody = NewObject<USkeletalBodySetup>(PhysAsset);
	RootBody->BoneName = TEXT("root");
	RootBody->PhysicsType = PhysType_Simulated;
	PhysAsset->SkeletalBodySetups.Add(RootBody);
	PhysAsset->UpdateBodySetupIndexMap();
	{
		FDataValidationContext Ctx;
		const EDataValidationResult Result = RunFreshValidator(Ctx);
		TestEqual(TEXT("Zero-shape body stays Valid"), Result, EDataValidationResult::Valid);
		TestTrue(TEXT("Zero-shape body emits warning"), Ctx.GetNumWarnings() >= 1);
	}

	// 3. Adjacent constraint with self-collision enabled emits a warning.
	RootBody->AggGeom.SphereElems.Add(FKSphereElem(10.0f));
	USkeletalBodySetup* ChildBody = NewObject<USkeletalBodySetup>(PhysAsset);
	ChildBody->BoneName = TEXT("link_1");
	ChildBody->PhysicsType = PhysType_Simulated;
	ChildBody->AggGeom.SphereElems.Add(FKSphereElem(10.0f));
	PhysAsset->SkeletalBodySetups.Add(ChildBody);
	PhysAsset->UpdateBodySetupIndexMap();
	PhysAsset->EnableCollision(0, 1);

	UPhysicsConstraintTemplate* Constraint = NewObject<UPhysicsConstraintTemplate>(PhysAsset);
	Constraint->DefaultInstance.JointName = TEXT("joint_1");
	Constraint->DefaultInstance.ConstraintBone1 = TEXT("root");
	Constraint->DefaultInstance.ConstraintBone2 = TEXT("link_1");
	PhysAsset->ConstraintSetup.Add(Constraint);

	{
		FDataValidationContext Ctx;
		const EDataValidationResult Result = RunFreshValidator(Ctx);
		TestEqual(TEXT("Adjacent self-collision stays Valid"), Result, EDataValidationResult::Valid);
		TestTrue(TEXT("Adjacent self-collision emits warning"), Ctx.GetNumWarnings() >= 1);
	}

	// 4. Disabling adjacent self-collision clears warnings.
	PhysAsset->DisableCollision(0, 1);
	{
		FDataValidationContext Ctx;
		const EDataValidationResult Result = RunFreshValidator(Ctx);
		TestEqual(TEXT("Clean PhysicsAsset returns Valid"), Result, EDataValidationResult::Valid);
		TestEqual(TEXT("Clean PhysicsAsset emits zero warnings"), Ctx.GetNumWarnings(), 0);
	}

	return true;
}

#endif
