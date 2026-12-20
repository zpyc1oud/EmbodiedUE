#include "Modules/ModuleManager.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetToolsModule.h"
#include "ContentBrowserModule.h"
#include "DesktopPlatformModule.h"
#include "IAssetTools.h"
#include "IDesktopPlatform.h"
#include "Misc/Paths.h"
#include "ObjectTools.h"
#include "UObject/Package.h"
#include "Editor.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Notifications/NotificationManager.h"
#include "IContentBrowserSingleton.h"
#include "PropertyEditorModule.h"
#include "ScopedTransaction.h"
#include "Styling/AppStyle.h"
#include "ToolMenus.h"
#include "UERLPhysicalControlComponent.h"
#include "UERLPolicyArtifactFactory.h"
#include "UERLPolicyAsset.h"
#include "UERLPolicyBlueprintValidator.h"
#include "UERLPolicyDetailsCustomization.h"
#include "UERLPolicyEditorChecks.h"
#include "UERLPolicyEditorSubsystem.h"
#include "UERLPolicyPreviewTab.h"
#include "UERLPolicyViewportOverlay.h"
#include "UERLRobotMovementComponent.h"
#include "UERLRobotPawn.h"
#include "Widgets/Notifications/SNotificationList.h"

namespace
{
	void NotifyMenuAction(const FString& Message, bool bSuccess)
	{
		if (IsRunningCommandlet() || !FSlateApplication::IsInitialized())
		{
			return;
		}
		FNotificationInfo Info(FText::FromString(Message));
		Info.bFireAndForget = true;
		Info.ExpireDuration = 5.0f;
		if (TSharedPtr<SNotificationItem> Item = FSlateNotificationManager::Get().AddNotification(Info))
		{
			Item->SetCompletionState(bSuccess ? SNotificationItem::CS_Success : SNotificationItem::CS_Fail);
		}
	}

	void SpawnAutonomousRobotPawnInLevel()
	{
		if (!GEditor)
		{
			return;
		}
		UWorld* World = GEditor->GetEditorWorldContext().World();
		if (!World)
		{
			NotifyMenuAction(TEXT("No active editor World to spawn AUERLRobotPawn."), false);
			return;
		}

		const FScopedTransaction Transaction(
			NSLOCTEXT("UERL", "SpawnRobotPawnTx", "Spawn Autonomous UERL Robot Pawn"));
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AdjustIfPossibleButAlwaysSpawn;
		AUERLRobotPawn* Spawned = World->SpawnActor<AUERLRobotPawn>(
			AUERLRobotPawn::StaticClass(),
			FVector(0.0, 0.0, 50.0),
			FRotator::ZeroRotator,
			Params);
		if (!Spawned)
		{
			NotifyMenuAction(TEXT("Failed to spawn AUERLRobotPawn."), false);
			return;
		}
		GEditor->SelectNone(false, true);
		GEditor->SelectActor(Spawned, true, true);
		NotifyMenuAction(TEXT("Spawned AUERLRobotPawn. Assign RobotMesh and DefaultBehavior in Details."), true);
	}

	void ImportOnnxPolicy()
	{
		IDesktopPlatform* Desktop = FDesktopPlatformModule::Get();
		TArray<FString> Files;
		if (!Desktop || !Desktop->OpenFileDialog(
			FSlateApplication::Get().FindBestParentWindowHandleForDialogs(nullptr),
			TEXT("Import ONNX Policy"), FPaths::ProjectDir(), TEXT(""),
			TEXT("ONNX Policy (*.onnx)|*.onnx"), EFileDialogFlags::None, Files) || Files.IsEmpty())
		{
			return;
		}

		FString PackageName;
		FString AssetName;
		const FString BaseName = ObjectTools::SanitizeObjectName(FPaths::GetBaseFilename(Files[0]));
		FAssetToolsModule::GetModule().Get().CreateUniqueAssetName(
			TEXT("/Game/Policies/") + BaseName, TEXT(""), PackageName, AssetName);
		UPackage* Package = CreatePackage(*PackageName);
		bool bCanceled = false;
		UUERLPolicyArtifactFactory* Factory = NewObject<UUERLPolicyArtifactFactory>();
		UObject* Asset = Package ? Factory->FactoryCreateFile(
			UUERLPolicyAsset::StaticClass(), Package, FName(*AssetName), RF_Public | RF_Standalone,
			Files[0], nullptr, GWarn, bCanceled) : nullptr;
		if (!Asset)
		{
			NotifyMenuAction(TEXT("Policy import failed. Check the Output Log for ONNX validation errors."), false);
			return;
		}
		FAssetRegistryModule::AssetCreated(Asset);
		Package->MarkPackageDirty();
		GEditor->SyncBrowserToObjects(TArray<UObject*>{Asset});
		NotifyMenuAction(FString::Printf(TEXT("Imported %s. Save the asset to keep it."), *PackageName), true);
	}

	void RunProjectCheckFromMenu()
	{
		if (UUERLPolicyEditorSubsystem* Subsystem = GEditor
			? GEditor->GetEditorSubsystem<UUERLPolicyEditorSubsystem>()
			: nullptr)
		{
			Subsystem->RunProjectChecks();
		}
	}

	void ReviewPhysicsDiffFromMenu()
	{
		FString Summary;
		const bool bOk = UERLPolicyEditorChecks::ConfirmAndApplyRecommendedDeployPhysicsSettings(nullptr, Summary);
		NotifyMenuAction(Summary, bOk);
	}

	void OpenPolicyPreviewFromMenu()
	{
		UUERLPolicyAsset* SelectedPolicy = nullptr;
		if (FModuleManager::Get().IsModuleLoaded(TEXT("ContentBrowser")))
		{
			FContentBrowserModule& CB = FModuleManager::GetModuleChecked<FContentBrowserModule>(TEXT("ContentBrowser"));
			TArray<FAssetData> SelectedAssets;
			CB.Get().GetSelectedAssets(SelectedAssets);
			for (const FAssetData& Data : SelectedAssets)
			{
				if (UUERLPolicyAsset* Candidate = Cast<UUERLPolicyAsset>(Data.GetAsset()))
				{
					SelectedPolicy = Candidate;
					break;
				}
			}
		}
		if (UUERLPolicyEditorSubsystem* Subsystem = GEditor
			? GEditor->GetEditorSubsystem<UUERLPolicyEditorSubsystem>()
			: nullptr)
		{
			Subsystem->OpenBehaviorPreview(SelectedPolicy);
		}
		else
		{
			FUERLPolicyPreviewTab::OpenForAsset(SelectedPolicy);
		}
	}
}

class FUERLPolicyEditorModule final : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		ReimportHandler = MakeUnique<FUERLPolicyArtifactReimportHandler>();

		FPropertyEditorModule& PropertyModule =
			FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
		PropertyModule.RegisterCustomClassLayout(
			UUERLPolicyAsset::StaticClass()->GetFName(),
			FOnGetDetailCustomizationInstance::CreateStatic(&FUERLPolicyAssetDetails::MakeInstance));
		PropertyModule.RegisterCustomClassLayout(
			UUERLRobotMovementComponent::StaticClass()->GetFName(),
			FOnGetDetailCustomizationInstance::CreateStatic(&FUERLRobotMovementComponentDetails::MakeInstance));
		PropertyModule.RegisterCustomClassLayout(
			UUERLPhysicalControlComponent::StaticClass()->GetFName(),
			FOnGetDetailCustomizationInstance::CreateStatic(&FUERLPhysicalControlComponentDetails::MakeInstance));
		PropertyModule.NotifyCustomizationModuleChanged();

		BlueprintValidator = MakeUnique<FUERLPolicyBlueprintValidator>();
		BlueprintValidator->Startup();

		ViewportOverlay = MakeUnique<FUERLPolicyViewportOverlayController>();
		ViewportOverlay->Startup();

		if (!IsRunningCommandlet() && FSlateApplication::IsInitialized())
		{
			FUERLPolicyPreviewTab::RegisterTabSpawner();
		}

		UToolMenus::RegisterStartupCallback(
			FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FUERLPolicyEditorModule::RegisterMenus));
	}

	virtual void ShutdownModule() override
	{
		UToolMenus::UnRegisterStartupCallback(this);
		UToolMenus::UnregisterOwner(this);

		if (!IsRunningCommandlet())
		{
			FUERLPolicyPreviewTab::UnregisterTabSpawner();
		}

		if (ViewportOverlay)
		{
			ViewportOverlay->Shutdown();
			ViewportOverlay.Reset();
		}
		if (BlueprintValidator)
		{
			BlueprintValidator->Shutdown();
			BlueprintValidator.Reset();
		}
		if (FModuleManager::Get().IsModuleLoaded(TEXT("PropertyEditor")))
		{
			FPropertyEditorModule& PropertyModule =
				FModuleManager::GetModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
			PropertyModule.UnregisterCustomClassLayout(UUERLPolicyAsset::StaticClass()->GetFName());
			PropertyModule.UnregisterCustomClassLayout(UUERLRobotMovementComponent::StaticClass()->GetFName());
			PropertyModule.UnregisterCustomClassLayout(UUERLPhysicalControlComponent::StaticClass()->GetFName());
			PropertyModule.NotifyCustomizationModuleChanged();
		}
		if (ReimportHandler)
		{
			ReimportHandler.Reset();
		}
	}

private:
	void RegisterMenus()
	{
		FToolMenuOwnerScoped OwnerScoped(this);
		UToolMenu* ToolsMenu = UToolMenus::Get()->ExtendMenu(TEXT("LevelEditor.MainMenu.Tools"));
		if (!ToolsMenu)
		{
			return;
		}
		FToolMenuSection& Section = ToolsMenu->FindOrAddSection(TEXT("UERL"));
		Section.Label = NSLOCTEXT("UERL", "ToolsSectionLabel", "KineGen");
		Section.AddSubMenu(
			TEXT("UERLToolsSubMenu"),
			NSLOCTEXT("UERL", "ToolsSubMenuLabel", "KineGen (UERL)"),
			NSLOCTEXT("UERL", "ToolsSubMenuTooltip", "Autonomous robot Pawns, health diagnostics, physics settings diff, and behavior preview."),
			FNewToolMenuDelegate::CreateLambda([](UToolMenu* SubMenu)
			{
				FToolMenuSection& SubSection = SubMenu->FindOrAddSection(TEXT("UERLActions"));
				SubSection.AddMenuEntry(
					TEXT("ImportOnnxPolicy"),
					NSLOCTEXT("UERL", "ImportOnnxEntry", "Import ONNX Policy..."),
					NSLOCTEXT("UERL", "ImportOnnxTooltip", "Create a policy asset in /Game/Policies from an ONNX model with deployment metadata."),
					FSlateIcon(),
					FUIAction(FExecuteAction::CreateStatic(&ImportOnnxPolicy)));
				SubSection.AddMenuEntry(
					TEXT("SpawnAutonomousRobotPawn"),
					NSLOCTEXT("UERL", "SpawnPawnEntry", "Spawn Autonomous Robot Pawn (AUERLRobotPawn)"),
					NSLOCTEXT("UERL", "SpawnPawnTooltip", "Place an autonomous physical robot Pawn (SkeletalMesh root + UERLRobotMovementComponent) in the current level."),
					FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Plus"),
					FUIAction(FExecuteAction::CreateStatic(&SpawnAutonomousRobotPawnInLevel)));
				SubSection.AddMenuEntry(
					TEXT("RunProjectHealthCheck"),
					NSLOCTEXT("UERL", "RunHealthCheckEntry", "Run Project Health Check (UERL.CheckProject)"),
					NSLOCTEXT("UERL", "RunHealthCheckTooltip", "Run read-only runtime, packaging, artifact, and physics checks."),
					FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Info"),
					FUIAction(FExecuteAction::CreateStatic(&RunProjectCheckFromMenu)));
				SubSection.AddMenuEntry(
					TEXT("ReviewPhysicsSettingsDiff"),
					NSLOCTEXT("UERL", "ReviewPhysicsDiffEntry", "Review Project Physics Settings Diff..."),
					NSLOCTEXT("UERL", "ReviewPhysicsDiffTooltip", "Inspect the Config/DefaultEngine.ini Chaos substepping diff and project-wide impact before applying."),
					FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Settings"),
					FUIAction(FExecuteAction::CreateStatic(&ReviewPhysicsDiffFromMenu)));
				SubSection.AddMenuEntry(
					TEXT("OpenPolicyPreview"),
					NSLOCTEXT("UERL", "OpenPolicyPreviewEntry", "Open Policy Behavior Preview"),
					NSLOCTEXT("UERL", "OpenPolicyPreviewTooltip", "Open the live 3D Stand / Forward / Turn / Stop preview for the selected UERLPolicyAsset."),
					FSlateIcon(FAppStyle::GetAppStyleSetName(), "LevelEditor.Tabs.Viewports"),
					FUIAction(FExecuteAction::CreateStatic(&OpenPolicyPreviewFromMenu)));
			}));
	}

	TUniquePtr<FUERLPolicyArtifactReimportHandler> ReimportHandler;
	TUniquePtr<FUERLPolicyBlueprintValidator> BlueprintValidator;
	TUniquePtr<FUERLPolicyViewportOverlayController> ViewportOverlay;
};

IMPLEMENT_MODULE(FUERLPolicyEditorModule, UERLPolicyEditor);
