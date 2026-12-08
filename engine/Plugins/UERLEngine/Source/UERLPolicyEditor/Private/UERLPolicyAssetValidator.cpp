#include "UERLPolicyAssetValidator.h"

#include "Engine/SkeletalMesh.h"
#include "Misc/DataValidation.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/PhysicsConstraintTemplate.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "UERLPolicyAsset.h"

namespace
{
	bool ValidatePhysicsAssetSanity(
		const UPhysicsAsset& PhysicsAsset,
		FDataValidationContext& Context,
		FString& OutFatalError)
	{
		if (PhysicsAsset.SkeletalBodySetups.IsEmpty())
		{
			OutFatalError = FString::Printf(
				TEXT("PhysicsAsset '%s' has no SkeletalBodySetups."),
				*PhysicsAsset.GetPathName());
			return false;
		}

		for (const USkeletalBodySetup* BodySetup : PhysicsAsset.SkeletalBodySetups)
		{
			if (!BodySetup)
			{
				continue;
			}
			const bool bIsSimulated = BodySetup->PhysicsType == PhysType_Simulated
				|| BodySetup->PhysicsType == PhysType_Default;
			if (bIsSimulated && BodySetup->AggGeom.GetElementCount() == 0)
			{
				Context.AddWarning(FText::FromString(FString::Printf(
					TEXT("PhysicsAsset '%s' body '%s' is simulated but has zero collision shapes (zero inertia in Chaos)."),
					*PhysicsAsset.GetPathName(),
					*BodySetup->BoneName.ToString())));
			}
		}

		for (const UPhysicsConstraintTemplate* Constraint : PhysicsAsset.ConstraintSetup)
		{
			if (!Constraint)
			{
				continue;
			}
			const FName Bone1 = Constraint->DefaultInstance.ConstraintBone1;
			const FName Bone2 = Constraint->DefaultInstance.ConstraintBone2;
			const int32 Idx1 = PhysicsAsset.FindBodyIndex(Bone1);
			const int32 Idx2 = PhysicsAsset.FindBodyIndex(Bone2);
			if (Idx1 != INDEX_NONE && Idx2 != INDEX_NONE && PhysicsAsset.IsCollisionEnabled(Idx1, Idx2))
			{
				Context.AddWarning(FText::FromString(FString::Printf(
					TEXT("PhysicsAsset '%s' constraint '%s' (%s <-> %s) has adjacent self-collision enabled; Chaos joints may jitter."),
					*PhysicsAsset.GetPathName(),
					*Constraint->DefaultInstance.JointName.ToString(),
					*Bone1.ToString(),
					*Bone2.ToString())));
			}
		}
		return true;
	}
}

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

	if (const USkeletalMesh* TargetMesh = PolicyAsset->TargetMesh.Get())
	{
		if (const UPhysicsAsset* PhysicsAsset = TargetMesh->GetPhysicsAsset())
		{
			FString PhysicsError;
			if (!ValidatePhysicsAssetSanity(*PhysicsAsset, Context, PhysicsError))
			{
				AssetFails(InAsset, FText::FromString(PhysicsError));
				return EDataValidationResult::Invalid;
			}
		}
	}

	AssetPasses(InAsset);
	return EDataValidationResult::Valid;
}
