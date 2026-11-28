#include "Modules/ModuleManager.h"

#include "PropertyEditorModule.h"
#include "UERLPolicyArtifactAsset.h"
#include "UERLPolicyArtifactFactory.h"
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
			UUERLRobotMovementComponent::StaticClass()->GetFName(),
			FOnGetDetailCustomizationInstance::CreateStatic(&FUERLRobotMovementComponentDetails::MakeInstance));
		PropertyModule.RegisterCustomClassLayout(
			UUERLPolicyArtifactAsset::StaticClass()->GetFName(),
			FOnGetDetailCustomizationInstance::CreateStatic(&FUERLPolicyArtifactAssetDetails::MakeInstance));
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
			PropertyModule.UnregisterCustomClassLayout(UUERLRobotMovementComponent::StaticClass()->GetFName());
			PropertyModule.UnregisterCustomClassLayout(UUERLPolicyArtifactAsset::StaticClass()->GetFName());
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
