#pragma once

#include "CoreMinimal.h"
#include "AssetDefinitionDefault.h"
#include "UERLPolicyAsset.h"
#include "UERLPolicyAssetDefinition.generated.h"

UCLASS()
class UAssetDefinition_UERLPolicyAsset final : public UAssetDefinitionDefault
{
	GENERATED_BODY()

public:
	virtual FText GetAssetDisplayName() const override;
	virtual FLinearColor GetAssetColor() const override;
	virtual TSoftClassPtr<UObject> GetAssetClass() const override;
	virtual TConstArrayView<FAssetCategoryPath> GetAssetCategories() const override;
	virtual bool CanImport() const override { return false; }
};
