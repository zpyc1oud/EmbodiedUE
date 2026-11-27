#include "UERLPolicyAssetDefinition.h"

FText UAssetDefinition_UERLPolicyAsset::GetAssetDisplayName() const
{
	return NSLOCTEXT("UERLPolicyEditor", "AssetDefinition_UERLPolicyAsset", "UERL Policy Asset");
}

FLinearColor UAssetDefinition_UERLPolicyAsset::GetAssetColor() const
{
	return FLinearColor(FColor(58, 168, 224));
}

TSoftClassPtr<UObject> UAssetDefinition_UERLPolicyAsset::GetAssetClass() const
{
	return UUERLPolicyAsset::StaticClass();
}

TConstArrayView<FAssetCategoryPath> UAssetDefinition_UERLPolicyAsset::GetAssetCategories() const
{
	static const TArray<FAssetCategoryPath> Categories = {
		EAssetCategoryPaths::Physics,
	};
	return Categories;
}
