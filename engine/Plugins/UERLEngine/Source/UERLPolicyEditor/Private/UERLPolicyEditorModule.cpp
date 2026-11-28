#include "Modules/ModuleManager.h"

#include "PropertyEditorModule.h"
#include "UERLPhysicalControlComponent.h"
#include "UERLPolicyArtifactFactory.h"
#include "UERLPolicyAsset.h"
#include "UERLPolicyBlueprintValidator.h"
#include "UERLPolicyDetailsCustomization.h"
#include "UERLPolicyViewportOverlay.h"
#include "UERLRobotMovementComponent.h"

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
	}

	virtual void ShutdownModule() override
	{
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
				FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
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
	TUniquePtr<FUERLPolicyArtifactReimportHandler> ReimportHandler;
	TUniquePtr<FUERLPolicyBlueprintValidator> BlueprintValidator;
	TUniquePtr<FUERLPolicyViewportOverlayController> ViewportOverlay;
};

IMPLEMENT_MODULE(FUERLPolicyEditorModule, UERLPolicyEditor);
