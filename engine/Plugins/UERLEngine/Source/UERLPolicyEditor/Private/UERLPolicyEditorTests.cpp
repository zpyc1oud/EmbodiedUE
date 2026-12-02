#include "Misc/AutomationTest.h"

#include "Animation/SkeletalMeshActor.h"
#include "AssetDefinition.h"
#include "AssetDefinitionRegistry.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "EdGraphSchema_K2.h"
#include "Editor.h"
#include "EditorFramework/AssetImportData.h"
#include "Engine/Blueprint.h"
#include "Engine/Engine.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "Factories/Factory.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/Pawn.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "IDetailTreeNode.h"
#include "IDetailsView.h"
#include "IPropertyRowGenerator.h"
#include "K2Node_CallFunction.h"
#include "K2Node_MakeArray.h"
#include "Kismet2/CompilerResultsLog.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Layout/Children.h"
#include "Misc/App.h"
#include "Misc/DataValidation.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "PhysicsEngine/BodySetup.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "PreviewScene.h"
#include "PropertyEditorModule.h"
#include "PropertyHandle.h"
#include "PropertyPath.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "StaticMeshCompiler.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "UERLPhysicalControlComponent.h"
#include "UERLPolicyArtifactFactory.h"
#include "UERLPolicyAsset.h"
#include "UERLPolicyBehaviorVerifier.h"
#include "UERLPolicyBlueprintValidator.h"
#include "UERLPolicyEditorChecks.h"
#include "UERLPolicyEditorSubsystem.h"
#include "UERLRobotMovementComponent.h"
#include "UERLRobotPawn.h"
#include "Widgets/Text/STextBlock.h"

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

	bool DetailsShowsProperty(const IDetailsView& View, FName PropertyName)
	{
		return View.GetPropertiesInOrderDisplayed().ContainsByPredicate([PropertyName](const FPropertyPath& Path)
		{
			const FProperty* Property = Path.IsValid() ? Path.GetLeafMostProperty().Property.Get() : nullptr;
			return Property && Property->GetFName() == PropertyName;
		});
	}

	void AppendVisibleSlateText(const TSharedPtr<SWidget>& Widget, TArray<FString>& OutText)
	{
		if (!Widget || !Widget->GetVisibility().IsVisible())
		{
			return;
		}
		if (Widget->GetType() == FName(TEXT("STextBlock")))
		{
			OutText.Add(StaticCastSharedPtr<STextBlock>(Widget)->GetText().ToString());
		}
		FChildren* Children = Widget->GetChildren();
		for (int32 Index = 0; Index < Children->Num(); ++Index)
		{
			AppendVisibleSlateText(Children->GetChildAt(Index), OutText);
		}
	}

	void AppendCustomRowText(const TArray<TSharedRef<IDetailTreeNode>>& Nodes, TArray<FString>& OutText)
	{
		for (const TSharedRef<IDetailTreeNode>& Node : Nodes)
		{
			if (Node->GetNodeType() == EDetailNodeType::Item && !Node->CreatePropertyHandle())
			{
				const FNodeWidgets Widgets = Node->CreateNodeWidgets();
				AppendVisibleSlateText(Widgets.WholeRowWidget, OutText);
				AppendVisibleSlateText(Widgets.NameWidget, OutText);
				AppendVisibleSlateText(Widgets.ValueWidget, OutText);
			}
			TArray<TSharedRef<IDetailTreeNode>> Children;
			Node->GetChildren(Children);
			AppendCustomRowText(Children, OutText);
		}
	}

	FString ReadCustomDetailsText(const IPropertyRowGenerator& Rows)
	{
		TArray<FString> Text;
		AppendCustomRowText(Rows.GetRootTreeNodes(), Text);
		return FString::Join(Text, TEXT("\n"));
	}

	FString ReadCustomDetailsText(FPropertyEditorModule& PropertyEditor, UObject* Object)
	{
		const TSharedRef<IPropertyRowGenerator> Rows = PropertyEditor.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
		Rows->SetObjects({ Object });
		return ReadCustomDetailsText(*Rows);
	}

	TSharedPtr<IPropertyHandle> FindDetailsProperty(
		const TArray<TSharedRef<IDetailTreeNode>>& Nodes, FName PropertyName)
	{
		for (const TSharedRef<IDetailTreeNode>& Node : Nodes)
		{
			if (Node->GetNodeType() == EDetailNodeType::Item && Node->GetNodeName() == PropertyName)
			{
				return Node->CreatePropertyHandle();
			}
			TArray<TSharedRef<IDetailTreeNode>> Children;
			Node->GetChildren(Children);
			if (TSharedPtr<IPropertyHandle> Property = FindDetailsProperty(Children, PropertyName))
			{
				return Property;
			}
		}
		return nullptr;
	}

	UUERLPolicyAsset* LoadShippedPolicyForDetails()
	{
		return LoadObject<UUERLPolicyAsset>(nullptr,
			TEXT("/UERLEngine/Samples/PhantomX/DA_PhantomX_FlatWalk.DA_PhantomX_FlatWalk"));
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
	FString OriginalPath;
	FString ReplacementPath;
	TArray<uint8> Original;
	TArray<uint8> Replacement;
	if (!TestTrue(TEXT("load original CartPole artifact"), ResolveEditorArtifact(OriginalPath)
		&& FFileHelper::LoadFileToArray(Original, *OriginalPath))
		|| !TestTrue(TEXT("load valid no-command CartPole replacement"),
			ResolveParityArtifact(TEXT("controller"), TEXT("cartpole_no_commands.uerlpol"), ReplacementPath)
			&& FFileHelper::LoadFileToArray(Replacement, *ReplacementPath))
		|| !TestTrue(TEXT("replacement bytes differ from the original"), Original != Replacement))
	{
		return false;
	}
	const FString TempDirectory = FPaths::ConvertRelativePathToFull(FPaths::ProjectIntermediateDir());
	const FString SourcePath = FPaths::CreateTempFilename(*TempDirectory, TEXT("UERLPolicyReimport"), TEXT(".uerlpol"));
	ON_SCOPE_EXIT { IFileManager::Get().Delete(*SourcePath); };
	if (!TestTrue(TEXT("write temporary import source"), FFileHelper::SaveArrayToFile(Original, *SourcePath)))
	{
		return false;
	}
	bool bCanceled = false;
	UObject* ImportedObject = Factory->FactoryCreateFile(
		UUERLPolicyAsset::StaticClass(),
		GetTransientPackageAsObject(),
		TEXT("TransientPolicyAsset"),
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
	TestTrue(TEXT("asset details generate the Reimport button"), PolicyText.Contains(TEXT("Reimport .uerlpol")));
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

	// Verify live status banner refresh + EditCondition transition on UUERLRobotMovementComponent speed overrides.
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

	// Verify early missing-TargetMesh activation fault surfaces in Details before Start() runs.
	UUERLPolicyAsset* NoMeshAsset = DuplicateObject(Asset, GetTransientPackage());
	NoMeshAsset->TargetMesh = nullptr;
	Physical->PolicyAsset = NoMeshAsset;
	AddExpectedError(TEXT("PolicyAsset has no TargetMesh assigned"), EAutomationExpectedErrorFlags::Contains, 1);
	Physical->Activate(false);
	TestEqual(TEXT("early missing-mesh activation sets Faulted state"), Physical->GetRobotState(), EUERLRobotState::Faulted);
	const FString EarlyFaultText = ReadCustomDetailsText(*PhysicalRows);
	TestTrue(TEXT("details show [FAULTED] for early activation failure"), EarlyFaultText.Contains(TEXT("[FAULTED]")));
	TestTrue(TEXT("details expose missing-TargetMesh error"), EarlyFaultText.Contains(TEXT("PolicyAsset has no TargetMesh assigned")));

	// Tear down the preview world cleanly before running a full GC purge while row generators still hold status lambdas.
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
	FUERLBehaviorVerificationAndComparisonTest,
	"UERL.Integration.Policy.Editor.BehaviorVerificationAndReimportComparison",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUERLBehaviorVerificationAndComparisonTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	struct FScopedSyncPhysics5ms
	{
		FScopedSyncPhysics5ms()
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

				Settings->bTickPhysicsAsync = false;
				Settings->bSubstepping = true;
				Settings->bSubsteppingAsync = false;
				Settings->MaxSubstepDeltaTime = 0.005f;
				Settings->MaxSubsteps = 10;
				Settings->MinPhysicsDeltaTime = 0.0f;
			}
		}

		~FScopedSyncPhysics5ms()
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
	} PhysicsGuard;

	UUERLPolicyAsset* Shipped = LoadShippedPolicyForDetails();
	if (!TestNotNull(TEXT("shipped planar policy for behavior verification"), Shipped))
	{
		return false;
	}
	UUERLPolicyEditorSubsystem* Subsystem = GEditor ? GEditor->GetEditorSubsystem<UUERLPolicyEditorSubsystem>() : nullptr;
	if (!TestNotNull(TEXT("UERLPolicyEditorSubsystem available"), Subsystem))
	{
		return false;
	}

	UUERLPolicyAsset* Asset = DuplicateObject(Shipped, GetTransientPackage());
	if (!TestNotNull(TEXT("transient policy copy created"), Asset))
	{
		return false;
	}
	FPropertyEditorModule& PropertyEditor = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));

	// 1. Before running behavior check: Binding is Valid, Behavior Verification is Not Verified.
	const FString InitialDetails = ReadCustomDetailsText(PropertyEditor, Asset);
	TestTrue(TEXT("policy Details shows valid TargetMesh binding before behavior check"),
		InitialDetails.Contains(TEXT("Binding: Valid")));
	TestTrue(TEXT("policy Details separates Behavior Verification as Not Verified initially"),
		InitialDetails.Contains(TEXT("Behavior Verification: Not Verified")));

	// 2. Run synchronous Stand / Forward / Turn / Stop behavior verification.
	const FUERLBehaviorVerificationReport Report1 = Subsystem->RunBehaviorVerification(Asset, /*bRecordHistory=*/true);
	TestEqual(TEXT("behavior verification passes all phases"), Report1.Status, EUERLBehaviorVerificationStatus::Passed);
	TestEqual(TEXT("planar policy runs 4 standard verification phases"), Report1.Phases.Num(), 4);
	for (const FUERLBehaviorPhaseResult& Phase : Report1.Phases)
	{
		TestTrue(FString::Printf(TEXT("phase '%s' passes (%s)"), *Phase.PhaseName.ToString(), *Phase.Summary), Phase.bPassed);
	}
	TestTrue(TEXT("verified policy Details shows Verified (Pass)"),
		ReadCustomDetailsText(PropertyEditor, Asset).Contains(TEXT("Behavior Verification: Verified (Pass)")));

	// 3. Mutating ArtifactBytes must mark previous verification Stale immediately.
	const FUERLBehaviorVerificationReport* Latest = nullptr;
	const FUERLBehaviorVerificationReport* Previous = nullptr;
	const TArray<uint8> OriginalBytes = Asset->ArtifactBytes;
	Asset->ArtifactBytes.Add(0);
	TestEqual(TEXT("mutating policy bytes marks verification Stale"),
		Subsystem->GetVerificationStatus(*Asset, Latest, Previous),
		EUERLBehaviorVerificationStatus::Stale);
	TestTrue(TEXT("Details reflects Stale verification state"),
		ReadCustomDetailsText(PropertyEditor, Asset).Contains(TEXT("Behavior Verification: Stale")));
	Asset->ArtifactBytes = OriginalBytes;

	// 4. Mutating PhysicsAsset body mass on a transient copy also invalidates fingerprint to Stale.
	USkeletalMesh* DupMesh = Asset->TargetMesh ? DuplicateObject(Asset->TargetMesh.Get(), GetTransientPackage()) : nullptr;
	UPhysicsAsset* DupPhys = (DupMesh && DupMesh->GetPhysicsAsset())
		? DuplicateObject(DupMesh->GetPhysicsAsset(), GetTransientPackage())
		: nullptr;
	if (DupMesh && DupPhys && !DupPhys->SkeletalBodySetups.IsEmpty() && DupPhys->SkeletalBodySetups[0])
	{
		DupPhys->SkeletalBodySetups[0]->DefaultInstance.MassScale *= 1.05f;
		DupMesh->SetPhysicsAsset(DupPhys);
		Asset->TargetMesh = DupMesh;
		TestEqual(TEXT("mutating PhysicsAsset body mass marks verification Stale"),
			Subsystem->GetVerificationStatus(*Asset, Latest, Previous),
			EUERLBehaviorVerificationStatus::Stale);
		Asset->TargetMesh = Shipped->TargetMesh;
	}

	// 5. Updating UPhysicsSettings marks verification Stale, then re-running computes delta vs prev.
	if (UPhysicsSettings* Settings = GetMutableDefault<UPhysicsSettings>())
	{
		Settings->MaxSubstepDeltaTime = 0.004f;
		Settings->MaxSubsteps = 12;
	}
	TestEqual(TEXT("changing UPhysicsSettings marks verification Stale"),
		Subsystem->GetVerificationStatus(*Asset, Latest, Previous),
		EUERLBehaviorVerificationStatus::Stale);

	const FUERLBehaviorVerificationReport Report2 = Subsystem->RunBehaviorVerification(Asset, /*bRecordHistory=*/true);
	TestEqual(TEXT("second behavior verification run passes"), Report2.Status, EUERLBehaviorVerificationStatus::Passed);
	TestEqual(TEXT("status is Passed after re-run"),
		Subsystem->GetVerificationStatus(*Asset, Latest, Previous),
		EUERLBehaviorVerificationStatus::Passed);
	TestNotNull(TEXT("previous verification snapshot retained for comparison"), Previous);
	const FString ComparisonSummary = Latest ? Latest->FormatMultilineSummary(Previous) : FString();
	TestTrue(TEXT("comparison summary includes delta vs prev metrics"),
		ComparisonSummary.Contains(TEXT("delta vs prev:")));

	// 6. Verify ACharacter and AUERLRobotPawn coexist in the same UWorld and standard locomotion input drives movement & stop cleanly.
	TUniquePtr<FPreviewScene> CoexistScene = MakeUnique<FPreviewScene>(
		FPreviewScene::ConstructionValues()
			.SetCreateDefaultLighting(false)
			.SetCreatePhysicsScene(true)
			.ShouldSimulatePhysics(true));
	UWorld* CoexistWorld = CoexistScene->GetWorld();
	UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	if (!TestNotNull(TEXT("coexistence preview world"), CoexistWorld) || !TestNotNull(TEXT("cube mesh"), CubeMesh))
	{
		return false;
	}
	if (CubeMesh->IsCompiling())
	{
		FStaticMeshCompilingManager::Get().FinishCompilation({ CubeMesh });
	}
	FActorSpawnParameters SpawnParams;
	SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	AStaticMeshActor* Ground = CoexistWorld->SpawnActor<AStaticMeshActor>(
		FVector(0.0, 0.0, -25.0), FRotator::ZeroRotator, SpawnParams);
	if (Ground && Ground->GetStaticMeshComponent())
	{
		UStaticMeshComponent* GroundComp = Ground->GetStaticMeshComponent();
		GroundComp->SetStaticMesh(CubeMesh);
		GroundComp->SetMobility(EComponentMobility::Static);
		GroundComp->SetCollisionObjectType(ECC_WorldStatic);
		GroundComp->SetCollisionResponseToAllChannels(ECR_Block);
		GroundComp->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		GroundComp->SetWorldScale3D(FVector(40.0, 40.0, 0.5));
	}

	ACharacter* CoexistingChar = CoexistWorld->SpawnActor<ACharacter>(
		FVector(300.0, 0.0, 100.0), FRotator::ZeroRotator, SpawnParams);
	const double RobotSpawnZ = UERLPolicyBehaviorVerifier::ComputeRecommendedSpawnHeightCm(*Asset);
	AUERLRobotPawn* CoexistingRobot = CoexistWorld->SpawnActor<AUERLRobotPawn>(
		FVector(0.0, 0.0, RobotSpawnZ), FRotator::ZeroRotator, SpawnParams);
	if (!TestNotNull(TEXT("coexisting ACharacter spawned"), CoexistingChar)
		|| !TestNotNull(TEXT("coexisting AUERLRobotPawn spawned"), CoexistingRobot))
	{
		return false;
	}
	CoexistingRobot->RobotMesh->SetSkeletalMesh(Shipped->TargetMesh);
	CoexistingRobot->RobotMovement->DefaultBehavior = Asset;
	CoexistingRobot->RobotMovement->CommandSmoothingRate = 0.0f;
	CoexistingRobot->RobotMovement->Activate(false);
	TestEqual(TEXT("coexisting robot Pawn activates beside ACharacter"),
		CoexistingRobot->RobotMovement->GetRobotState(),
		EUERLRobotState::Active);

	for (int32 Tick = 0; Tick < 15; ++Tick)
	{
		CoexistingRobot->AddMovementInput(FVector(1.0, 0.0, 0.0), 1.0f);
		CoexistWorld->Tick(ELevelTick::LEVELTICK_All, 0.010f);
		++GFrameCounter;
	}
	TestTrue(TEXT("AddMovementInput drives positive forward locomotion command"),
		CoexistingRobot->RobotMovement->GetCurrentLocomotionCommandUE().ForwardCmPerSec > 5.0f);

	for (int32 Tick = 0; Tick < 15; ++Tick)
	{
		CoexistingRobot->RobotMovement->RequestPathMove(FVector(80.0, 0.0, 0.0));
		CoexistWorld->Tick(ELevelTick::LEVELTICK_All, 0.010f);
		++GFrameCounter;
	}
	TestTrue(TEXT("RequestPathMove drives positive forward locomotion command"),
		CoexistingRobot->RobotMovement->GetCurrentLocomotionCommandUE().ForwardCmPerSec > 5.0f);

	CoexistingRobot->RobotMovement->StopActiveMovement();
	for (int32 Tick = 0; Tick < 15; ++Tick)
	{
		CoexistWorld->Tick(ELevelTick::LEVELTICK_All, 0.010f);
		++GFrameCounter;
	}
	TestTrue(TEXT("StopActiveMovement clears forward locomotion command"),
		FMath::Abs(CoexistingRobot->RobotMovement->GetCurrentLocomotionCommandUE().ForwardCmPerSec) < 5.0f);
	TestNotNull(TEXT("coexisting ACharacter retains UCharacterMovementComponent"),
		CoexistingChar->GetCharacterMovement());

	CoexistScene.Reset();
	AddInfo(TEXT("[VERIFY] Behavior verification, staleness detection, delta comparison, and ACharacter + AUERLRobotPawn coexistence pass"));
	return true;
}

#endif
