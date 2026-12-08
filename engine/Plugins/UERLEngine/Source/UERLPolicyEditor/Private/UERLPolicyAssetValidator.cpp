#include "UERLPolicyAssetValidator.h"

#include "Misc/DataValidation.h"
#include "UERLPolicyAsset.h"

bool UUERLPolicyAssetValidator::CanValidateAsset_Implementation(
	const FAssetData& InAssetData,
	UObject* InObject,
	FDataValidationContext& InContext) const
{
	return InObject != nullptr && InObject->IsA<UUERLPolicyAsset>();
}

EDataValidationResult UUERLPolicyAssetValidator::ValidateLoadedAsset_Implementation(
	const FAssetData& InAssetData,
	UObject* InAsset,
	FDataValidationContext& Context)
{
	const UUERLPolicyAsset* PolicyAsset = Cast<UUERLPolicyAsset>(InAsset);
	if (!PolicyAsset)
	{
		return EDataValidationResult::NotValidated;
	}

	FString DeployError;
	if (!PolicyAsset->ValidateForDeployment(DeployError))
	{
		AssetFails(
			InAsset,
			FText::FromString(FString::Printf(
				TEXT("UERLPolicyAsset '%s' failed deployment validation: %s"),
				*PolicyAsset->GetPathName(),
				*DeployError)));
		return EDataValidationResult::Invalid;
	}

	AssetPasses(InAsset);
	return EDataValidationResult::Valid;
}
