#pragma once

#include "CoreMinimal.h"
#include "EditorValidatorBase.h"
#include "UERLPolicyAssetValidator.generated.h"

/**
 * DataValidation validator for UUERLPolicyAsset so invalid artifacts are caught
 * on asset save, Validate Assets in Content Browser, and headless -run=DataValidation.
 */
UCLASS()
class UUERLPolicyAssetValidator final : public UEditorValidatorBase
{
	GENERATED_BODY()

public:
	bool CanValidateAsset_Implementation(const FAssetData& InAssetData, UObject* InObject, FDataValidationContext& InContext) const override;
	EDataValidationResult ValidateLoadedAsset_Implementation(const FAssetData& InAssetData, UObject* InAsset, FDataValidationContext& Context) override;
};
