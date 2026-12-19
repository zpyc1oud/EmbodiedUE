#include "UERLPolicyEditorTestHelpers.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyEditorFactoryTest,
	"UERL.Unit.Policy.Editor.AC_UE_UNIT_COMPONENT_004.FactoryAndReimport",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyEditorFactoryTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyEditorTest;
	UUERLPolicyArtifactFactory* Factory = NewObject<UUERLPolicyArtifactFactory>(GetTransientPackageAsObject());
	TestFalse(TEXT("explicit importer leaves generic ONNX to NNE"), Factory->FactoryCanImport(TEXT("policy.onnx")));
	TestFalse(TEXT("factory rejects unrelated files"), Factory->FactoryCanImport(TEXT("policy.json")));
	FString OriginalPath;
	FString ReplacementPath;
	TArray<uint8> Original;
	TArray<uint8> Replacement;
	if (!TestTrue(TEXT("load original CartPole artifact"), ResolveEditorArtifact(OriginalPath)
		&& FFileHelper::LoadFileToArray(Original, *OriginalPath))
		|| !TestTrue(TEXT("load valid no-command CartPole replacement"),
			ResolveParityArtifact(TEXT("controller"), TEXT("cartpole_no_commands.onnx"), ReplacementPath)
			&& FFileHelper::LoadFileToArray(Replacement, *ReplacementPath))
		|| !TestTrue(TEXT("replacement bytes differ from the original"), Original != Replacement))
	{
		return false;
	}
	const FString TempDirectory = FPaths::ConvertRelativePathToFull(FPaths::ProjectIntermediateDir());
	const FString SourcePath = FPaths::CreateTempFilename(*TempDirectory, TEXT("UERLPolicyReimport"), TEXT(".onnx"));
	ON_SCOPE_EXIT { IFileManager::Get().Delete(*SourcePath); };
	if (!TestTrue(TEXT("write temporary import source"), FFileHelper::SaveArrayToFile(Original, *SourcePath)))
	{
		return false;
	}
	bool bCanceled = false;
	UObject* ImportedObject = Factory->FactoryCreateFile(
		UUERLPolicyAsset::StaticClass(),
		GetTransientPackageAsObject(),
		NAME_None,
		RF_Transient,
		SourcePath,
		nullptr,
		GWarn,
		bCanceled);
	UUERLPolicyAsset* Asset = Cast<UUERLPolicyAsset>(ImportedObject);
	TestNotNull(TEXT("factory creates UUERLPolicyAsset"), Asset);
	if (!Asset)
	{
		return false;
	}
	TestTrue(TEXT("factory stores original source bytes"), Asset->ArtifactBytes == Original);
	TestFalse(TEXT("original policy has a command channel"), Asset->CustomChannelDefaults.IsEmpty());
#if WITH_EDITORONLY_DATA
	TestNotNull(TEXT("factory initializes AssetImportData"), Asset->AssetImportData.Get());
	if (Asset->AssetImportData)
	{
		TestEqual(TEXT("factory records source path in AssetImportData"), Asset->AssetImportData->GetFirstFilename(), SourcePath);
	}
#endif
	FUERLPolicyArtifactReimportHandler Handler;
	TArray<FString> ReimportPaths;
	if (!TestTrue(TEXT("reimport handler recognizes imported UUERLPolicyAsset"), Handler.CanReimport(Asset, ReimportPaths))
		|| !TestEqual(TEXT("reimport path count"), ReimportPaths.Num(), 1))
	{
		return false;
	}
	TestEqual(TEXT("reimport keeps source path"), ReimportPaths[0], SourcePath);
	const TArray<uint8> MissingMetadata = {0x08, 0x08};
	if (!TestTrue(TEXT("write metadata-free ONNX"), FFileHelper::SaveArrayToFile(MissingMetadata, *SourcePath)))
	{
		return false;
	}
	TestEqual(TEXT("metadata-free reimport fails"), Handler.Reimport(Asset), EReimportResult::Failed);
	TestTrue(TEXT("failed reimport preserves bytes"), Asset->ArtifactBytes == Original);
	TestFalse(TEXT("failed reimport preserves bindings"), Asset->CustomChannelDefaults.IsEmpty());
	if (!TestTrue(TEXT("replace temporary source bytes"), FFileHelper::SaveArrayToFile(Replacement, *SourcePath)))
	{
		return false;
	}
	TestEqual(TEXT("reimport succeeds"), Handler.Reimport(Asset), EReimportResult::Succeeded);
	TestTrue(TEXT("reimport replaces the same asset's exact bytes"), Asset->ArtifactBytes == Replacement);
	TestTrue(TEXT("reimport clears the old command channel"), Asset->CustomChannelDefaults.IsEmpty());
	AddInfo(TEXT("[VERIFY] AC_UE_UNIT_COMPONENT_004: Editor factory imports and reimport replaces valid policy bytes and channel defaults in the original asset"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyEditorDetailsViewTest,
	"UERL.Unit.Policy.Editor.DetailsViewShowsRegisteredLayoutsAndRefreshes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyEditorDetailsViewTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyEditorTest;
	struct FScopedDeployPhysicsOverride
	{
		FScopedDeployPhysicsOverride()
		{
			if (UPhysicsSettings* Settings = GetMutableDefault<UPhysicsSettings>())
			{
				bHasSettings = true;
				OldAsync = Settings->bTickPhysicsAsync;
				OldSubstepping = Settings->bSubstepping;
				OldSubsteppingAsync = Settings->bSubsteppingAsync;
				OldAsyncDt = Settings->AsyncFixedTimeStepSize;
				OldSubstepDt = Settings->MaxSubstepDeltaTime;
				OldMaxSubsteps = Settings->MaxSubsteps;

				Settings->bTickPhysicsAsync = false;
				Settings->bSubstepping = true;
				Settings->bSubsteppingAsync = false;
				Settings->MaxSubstepDeltaTime = 0.005f;
				Settings->MaxSubsteps = 7;
			}
		}

		void Restore()
		{
			if (!bRestored && bHasSettings)
			{
				if (UPhysicsSettings* Settings = GetMutableDefault<UPhysicsSettings>())
				{
					Settings->bTickPhysicsAsync = OldAsync;
					Settings->bSubstepping = OldSubstepping;
					Settings->bSubsteppingAsync = OldSubsteppingAsync;
					Settings->AsyncFixedTimeStepSize = OldAsyncDt;
					Settings->MaxSubstepDeltaTime = OldSubstepDt;
					Settings->MaxSubsteps = OldMaxSubsteps;
				}
				bRestored = true;
			}
		}

		~FScopedDeployPhysicsOverride()
		{
			Restore();
		}

		bool bHasSettings = false;
		bool bRestored = false;
		bool OldAsync = false;
		bool OldSubstepping = false;
		bool OldSubsteppingAsync = false;
		float OldAsyncDt = 0.0f;
		float OldSubstepDt = 0.0f;
		int32 OldMaxSubsteps = 0;
	};

	FPropertyEditorModule& PropertyEditor = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
	FDetailsViewArgs Args;
	Args.bForceHiddenPropertyVisibility = true;
	const TSharedRef<IDetailsView> EmptyView = PropertyEditor.CreateDetailView(Args);
	UUERLPolicyAsset* Empty = NewObject<UUERLPolicyAsset>();
	const FName RawBytes = GET_MEMBER_NAME_CHECKED(UUERLPolicyAsset, ArtifactBytes);
	EmptyView->SetDisableCustomDetailLayouts(true);
	EmptyView->SetObject(Empty);
	TestTrue(TEXT("uncustomized property view exposes the empty raw-bytes property"), DetailsShowsProperty(*EmptyView, RawBytes));
	EmptyView->SetDisableCustomDetailLayouts(false);
	EmptyView->ForceRefresh();
	TestFalse(TEXT("registered policy details hide raw bytes"), DetailsShowsProperty(*EmptyView, RawBytes));
	TestTrue(TEXT("registered policy details show the editable mesh"),
		DetailsShowsProperty(*EmptyView, GET_MEMBER_NAME_CHECKED(UUERLPolicyAsset, TargetMesh)));

	const TSharedRef<IPropertyRowGenerator> EmptyRows = PropertyEditor.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
	EmptyRows->SetObjects({ Empty });
	const TSharedPtr<IPropertyHandle> EmptyForwardSpeed = FindDetailsProperty(EmptyRows->GetRootTreeNodes(),
		GET_MEMBER_NAME_CHECKED(UUERLPolicyAsset, DefaultMaxForwardSpeed));
	const TSharedPtr<IPropertyHandle> EmptyStrafeSpeed = FindDetailsProperty(EmptyRows->GetRootTreeNodes(),
		GET_MEMBER_NAME_CHECKED(UUERLPolicyAsset, DefaultMaxStrafeSpeed));
	if (TestNotNull(TEXT("custom policy forward speed handle"), EmptyForwardSpeed.Get())
		&& TestNotNull(TEXT("custom policy strafe speed handle"), EmptyStrafeSpeed.Get()))
	{
		TestFalse(TEXT("custom policy disables DefaultMaxForwardSpeed EditCondition"), EmptyForwardSpeed->IsEditable());
		TestFalse(TEXT("custom policy disables DefaultMaxStrafeSpeed EditCondition"), EmptyStrafeSpeed->IsEditable());
	}

	UUERLPolicyAsset* Shipped = LoadShippedPolicyForDetails();
	if (!TestNotNull(TEXT("shipped planar policy for details"), Shipped))
	{
		return false;
	}
	UUERLPolicyAsset* Asset = DuplicateObject(Shipped, GetTransientPackage());
	const float TrainedLimit = Asset->Overview.RecommendedMaxForwardSpeedCmPerSec;
	if (!TestTrue(TEXT("planar fixture has a positive trained speed limit"), TrainedLimit > 0.0f))
	{
		return false;
	}
	Asset->DefaultMaxForwardSpeed = TrainedLimit;
	Asset->DefaultMaxStrafeSpeed = Asset->Overview.RecommendedMaxStrafeSpeedCmPerSec;
	Asset->DefaultMaxTurnRate = Asset->Overview.RecommendedMaxTurnRateDegPerSec;
	const TSharedRef<IDetailsView> View = PropertyEditor.CreateDetailView(FDetailsViewArgs());
	View->SetObject(Asset);
	const TSharedRef<IPropertyRowGenerator> AssetRows = PropertyEditor.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
	AssetRows->SetObjects({ Asset });
	const FString PolicyText = ReadCustomDetailsText(*AssetRows);
	TestTrue(TEXT("asset details generate a capability summary"), PolicyText.Contains(TEXT("Trained Bounds")));
	TestTrue(TEXT("asset details generate the Auto-Match button"), PolicyText.Contains(TEXT("Auto-Match TargetMesh")));
	TestTrue(TEXT("asset details generate the Reimport button"), PolicyText.Contains(TEXT("Reimport .onnx")));
	View->SetSearchText(NSLOCTEXT("UERL", "LocoRangeWarnFilter", "Speed Warning"));
	TestEqual(TEXT("in-bounds policy has no speed warning row"), View->CountRows(), 0);
	TestFalse(TEXT("in-bounds editor rows have no warning text"), PolicyText.Contains(TEXT("Exceeds trained range")));
	const TSharedPtr<IPropertyHandle> ForwardSpeed = FindDetailsProperty(AssetRows->GetRootTreeNodes(),
		GET_MEMBER_NAME_CHECKED(UUERLPolicyAsset, DefaultMaxForwardSpeed));
	const TSharedPtr<IPropertyHandle> StrafeSpeed = FindDetailsProperty(AssetRows->GetRootTreeNodes(),
		GET_MEMBER_NAME_CHECKED(UUERLPolicyAsset, DefaultMaxStrafeSpeed));
	if (TestNotNull(TEXT("planar strafe speed editor property handle"), StrafeSpeed.Get()))
	{
		TestTrue(TEXT("3-DOF planar policy enables DefaultMaxStrafeSpeed EditCondition"), StrafeSpeed->IsEditable());
	}
	const TSharedRef<bool> RowsRefreshed = MakeShared<bool>(false);
	AssetRows->OnRowsRefreshed().AddLambda([RowsRefreshed]() { *RowsRefreshed = true; });
	if (!TestNotNull(TEXT("forward speed editor property handle"), ForwardSpeed.Get())
		|| !TestTrue(TEXT("3-DOF planar policy enables DefaultMaxForwardSpeed EditCondition"), ForwardSpeed->IsEditable())
		|| !TestEqual(TEXT("forward speed can be edited through PropertyEditor"),
			ForwardSpeed->SetValue(TrainedLimit + 10.0f, EPropertyValueSetFlags::NotTransactable), FPropertyAccess::Success))
	{
		return false;
	}
	const TStrongObjectPtr<UUERLPolicyAsset> StrongAsset(Asset);
	const double RefreshDeadline = FPlatformTime::Seconds() + 2.0;
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, AssetRows, RowsRefreshed, StrongAsset, RefreshDeadline]()
	{
		if (!*RowsRefreshed && FPlatformTime::Seconds() < RefreshDeadline)
		{
			return false;
		}
		TestTrue(TEXT("property edit requests a refresh of the existing detail rows"), *RowsRefreshed);
		TestTrue(TEXT("refreshed details show the new speed warning"),
			ReadCustomDetailsText(*AssetRows).Contains(TEXT("Exceeds trained range")));
		return true;
	}));
	View->ForceRefresh();
	TestTrue(TEXT("same details view generates the speed warning after editing the policy"), View->CountRows() > 0);
	View->ClearSearch();
	const TSharedRef<IPropertyRowGenerator> SelectedRows = PropertyEditor.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
	SelectedRows->SetObjects({ Empty, Shipped });
	const TSharedPtr<IPropertyHandle> SelectedForwardSpeed = FindDetailsProperty(SelectedRows->GetRootTreeNodes(),
		GET_MEMBER_NAME_CHECKED(UUERLPolicyAsset, DefaultMaxForwardSpeed));
	const FString* SelectedSpeedUnits = SelectedForwardSpeed
		? SelectedForwardSpeed->GetInstanceMetaData(TEXT("ForceUnits")) : nullptr;
	TestTrue(TEXT("multi-selected policies keep one speed display unit"), SelectedSpeedUnits && *SelectedSpeedUnits == TEXT("cm/s"));

	UUERLRobotMovementComponent* Movement = NewObject<UUERLRobotMovementComponent>();
	View->SetObject(Movement);
	TestTrue(TEXT("movement component details show DefaultBehavior"),
		DetailsShowsProperty(*View, GET_MEMBER_NAME_CHECKED(UUERLRobotMovementComponent, DefaultBehavior)));
	const FString MovementText = ReadCustomDetailsText(PropertyEditor, Movement);
	TestTrue(TEXT("registered movement details show the assignment prompt"), MovementText.Contains(TEXT("Assign a DefaultBehavior")));
	TestTrue(TEXT("registered movement details show the nav button"), MovementText.Contains(TEXT("Estimate Nav Props")));

	const TSharedRef<FScopedDeployPhysicsOverride> PhysicsGuard = MakeShared<FScopedDeployPhysicsOverride>();
	UUERLRobotMovementComponent* ReadyMovement = NewObject<UUERLRobotMovementComponent>();
	ReadyMovement->DefaultBehavior = Shipped;
	const TSharedRef<IPropertyRowGenerator> MoveRows = PropertyEditor.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
	MoveRows->SetObjects({ ReadyMovement });
	TestTrue(TEXT("ready movement details show [READY] status banner"),
		ReadCustomDetailsText(*MoveRows).Contains(TEXT("[READY]")));
	const TSharedPtr<IPropertyHandle> OverrideSpeedLimits = FindDetailsProperty(MoveRows->GetRootTreeNodes(),
		GET_MEMBER_NAME_CHECKED(UUERLRobotMovementComponent, bOverrideSpeedLimits));
	const TSharedPtr<IPropertyHandle> OverrideMaxForward = FindDetailsProperty(MoveRows->GetRootTreeNodes(),
		GET_MEMBER_NAME_CHECKED(UUERLRobotMovementComponent, MaxForwardSpeed));
	const TSharedRef<bool> MoveRowsRefreshed = MakeShared<bool>(false);
	MoveRows->OnRowsRefreshed().AddLambda([MoveRowsRefreshed]() { *MoveRowsRefreshed = true; });
	if (TestNotNull(TEXT("bOverrideSpeedLimits editor property handle"), OverrideSpeedLimits.Get())
		&& TestNotNull(TEXT("MaxForwardSpeed editor property handle"), OverrideMaxForward.Get()))
	{
		TestFalse(TEXT("MaxForwardSpeed EditCondition starts disabled when bOverrideSpeedLimits is false"),
			OverrideMaxForward->IsEditable());
		TestEqual(TEXT("enable bOverrideSpeedLimits through PropertyEditor"),
			OverrideSpeedLimits->SetValue(true, EPropertyValueSetFlags::NotTransactable), FPropertyAccess::Success);
		TestEqual(TEXT("set MaxForwardSpeed override through PropertyEditor"),
			OverrideMaxForward->SetValue(77.0f, EPropertyValueSetFlags::NotTransactable), FPropertyAccess::Success);

		const TStrongObjectPtr<UUERLRobotMovementComponent> StrongMovement(ReadyMovement);
		const TStrongObjectPtr<UUERLPolicyAsset> StrongShipped(Shipped);
		const double MoveRefreshDeadline = FPlatformTime::Seconds() + 2.0;
		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand(
			[this, MoveRows, MoveRowsRefreshed, StrongMovement, StrongShipped, PhysicsGuard, MoveRefreshDeadline]()
		{
			if (!*MoveRowsRefreshed && FPlatformTime::Seconds() < MoveRefreshDeadline)
			{
				return false;
			}
			TestTrue(TEXT("speed limit override requests a refresh of movement details"), *MoveRowsRefreshed);
			TestTrue(TEXT("refreshed movement details display overridden forward speed limit"),
				ReadCustomDetailsText(*MoveRows).Contains(TEXT("Max: 77 cm/s")));
			const TSharedPtr<IPropertyHandle> RefreshedMaxForward = FindDetailsProperty(
				MoveRows->GetRootTreeNodes(),
				GET_MEMBER_NAME_CHECKED(UUERLRobotMovementComponent, MaxForwardSpeed));
			TestTrue(TEXT("MaxForwardSpeed becomes editable after enabling bOverrideSpeedLimits"),
				RefreshedMaxForward.IsValid() && RefreshedMaxForward->IsEditable());
			PhysicsGuard->Restore();
			return true;
		}));
	}

	UUERLPhysicalControlComponent* Physical = NewObject<UUERLPhysicalControlComponent>();
	View->SetObject(Physical);
	TestTrue(TEXT("physical control details show PolicyAsset"),
		DetailsShowsProperty(*View, GET_MEMBER_NAME_CHECKED(UUERLPhysicalControlComponent, PolicyAsset)));
	TestTrue(TEXT("registered physical control details show the assignment prompt"),
		ReadCustomDetailsText(PropertyEditor, Physical).Contains(TEXT("Assign a PolicyAsset")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FUERLPolicyEditorDetailsFaultStatusTest,
	"UERL.Unit.Policy.Editor.DetailsViewReportsRuntimeFaults",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLPolicyEditorDetailsFaultStatusTest::RunTest(const FString& Parameters)
{
	using namespace UERLPolicyEditorTest;
	UUERLPolicyAsset* Asset = LoadShippedPolicyForDetails();
	if (!TestNotNull(TEXT("shipped floating-base policy for fault details"), Asset))
	{
		return false;
	}
	TUniquePtr<FPreviewScene> Scene = MakeUnique<FPreviewScene>(FPreviewScene::ConstructionValues()
		.SetCreateDefaultLighting(false).SetCreatePhysicsScene(true).ShouldSimulatePhysics(true));
	UWorld& World = *Scene->GetWorld();
	AUERLRobotPawn* Pawn = World.SpawnActor<AUERLRobotPawn>(FVector(0.0, 0.0, 100.0), FRotator::ZeroRotator);
	ASkeletalMeshActor* Actor = World.SpawnActor<ASkeletalMeshActor>(FVector(1000.0, 0.0, 100.0), FRotator::ZeroRotator);
	if (!TestNotNull(TEXT("preview pawn"), Pawn) || !TestNotNull(TEXT("preview skeletal mesh actor"), Actor))
	{
		return false;
	}
	Pawn->RobotMesh->SetSkeletalMesh(Asset->TargetMesh);
	Pawn->RobotMovement->DefaultBehavior = Asset;
	Actor->GetSkeletalMeshComponent()->SetSkeletalMesh(Asset->TargetMesh);
	UUERLPhysicalControlComponent* Physical = NewObject<UUERLPhysicalControlComponent>(Actor);
	Physical->SetAutoActivate(false);
	Physical->PolicyAsset = Asset;
	Physical->RegisterComponent();

	FPropertyEditorModule& PropertyEditor = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
	const TSharedRef<IPropertyRowGenerator> MovementRows = PropertyEditor.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
	MovementRows->SetObjects({ Pawn->RobotMovement.Get() });
	const TSharedRef<IPropertyRowGenerator> PhysicalRows = PropertyEditor.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
	PhysicalRows->SetObjects({ Physical });

	const FString Fault = TEXT("no ground under the robot to measure start clearance");
	AddExpectedError(Fault, EAutomationExpectedErrorFlags::Contains, 2);
	Pawn->RobotMovement->Activate(false);
	Physical->Activate(false);
	TestEqual(TEXT("floating pawn activation faults without ground"), Pawn->RobotMovement->GetRobotState(), EUERLRobotState::Faulted);
	TestEqual(TEXT("floating physical component faults without ground"), Physical->GetRobotState(), EUERLRobotState::Faulted);

	const FString MovementText = ReadCustomDetailsText(*MovementRows);
	const FString PhysicalText = ReadCustomDetailsText(*PhysicalRows);
	TestTrue(TEXT("movement details expose the runtime failure reason"), MovementText.Contains(Fault));
	TestTrue(TEXT("physical details expose the runtime failure reason"), PhysicalText.Contains(Fault));
	TestFalse(TEXT("movement details do not label a runtime fault as ready"), MovementText.Contains(TEXT("[READY]")));
	TestFalse(TEXT("physical details do not label a runtime fault as ready"), PhysicalText.Contains(TEXT("[READY]")));

	UUERLPolicyAsset* NoMeshAsset = DuplicateObject(Asset, GetTransientPackage());
	NoMeshAsset->TargetMesh = nullptr;
	Physical->PolicyAsset = NoMeshAsset;
	AddExpectedError(TEXT("PolicyAsset has no TargetMesh assigned"), EAutomationExpectedErrorFlags::Contains, 1);
	Physical->Activate(false);
	TestEqual(TEXT("early missing-mesh activation sets Faulted state"), Physical->GetRobotState(), EUERLRobotState::Faulted);
	const FString EarlyFaultText = ReadCustomDetailsText(*PhysicalRows);
	TestTrue(TEXT("details show [FAULTED] for early activation failure"), EarlyFaultText.Contains(TEXT("[FAULTED]")));
	TestTrue(TEXT("details expose missing-TargetMesh error"), EarlyFaultText.Contains(TEXT("PolicyAsset has no TargetMesh assigned")));

	Scene.Reset();
	CollectGarbage(RF_NoFlags, true);
	const FString DestroyedMovementText = ReadCustomDetailsText(*MovementRows);
	const FString DestroyedPhysicalText = ReadCustomDetailsText(*PhysicalRows);
	TestFalse(TEXT("destroyed movement details fall back safely without [FAULTED]"),
		DestroyedMovementText.Contains(TEXT("[FAULTED]")));
	TestFalse(TEXT("destroyed physical details fall back safely without [FAULTED]"),
		DestroyedPhysicalText.Contains(TEXT("[FAULTED]")));
	MovementRows->SetObjects({});
	PhysicalRows->SetObjects({});
	return true;
}

#endif
