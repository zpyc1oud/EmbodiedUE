#pragma once

#include "CoreMinimal.h"
#include "UERLPolicyPhysicsGate.h"

class UUERLPhysicalControlComponent;
class UUERLPolicyAsset;
class UUERLRobotMovementComponent;
class UWorld;

struct FUERLProjectCheckIssue
{
	FName Category;
	FString Message;
	EUERLPhysicsCompatibilityTier PhysicsTier = EUERLPhysicsCompatibilityTier::Ready;
};

struct FUERLHostCompatibilityReport
{
	bool bCompatible = true;
	bool bIsError = false;
	FString Summary;
	FString Guidance;
};

struct FUERLPhysicsSettingsDiffEntry
{
	FString Key;
	FString CurrentValue;
	FString ProposedValue;
};

struct FUERLPhysicsSettingsDiff
{
	bool bHasChanges = false;
	FString ConfigFilePath;
	FString SectionName;
	FString ProjectImpactWarning;
	TArray<FUERLPhysicsSettingsDiffEntry> Entries;

	FString FormatDialogMessage() const;
};

namespace UERLPolicyEditorChecks
{
	bool EvaluatePackagingReadiness(bool bHasGameModule, bool bHasPrebuiltGameBinaries, FString& OutMessage);

	bool HasProjectCppGameTarget();

	bool HasPrebuiltGameBinaries(FString& OutFoundPath);

	bool CheckNNEOrtRuntime(FString& OutMessage);

	bool EvaluateMovementComponentHost(
		const UUERLRobotMovementComponent& Component,
		FUERLHostCompatibilityReport& OutReport);

	bool EvaluatePhysicalControlComponentHost(
		const UUERLPhysicalControlComponent& Component,
		FUERLHostCompatibilityReport& OutReport);

	EUERLPhysicsCompatibilityTier EvaluateAssetDeployPhysics(
		UWorld& World,
		const UUERLPolicyAsset& Asset,
		FString& OutDetail);

	int32 CollectArtifactIssues(TArray<FUERLProjectCheckIssue>& OutIssues);

	int32 CollectDeployPhysicsIssues(UWorld& World, TArray<FUERLProjectCheckIssue>& OutIssues);

	bool BuildRecommendedDeployPhysicsDiff(
		const UUERLPolicyAsset* FocusedAsset,
		FUERLPhysicsSettingsDiff& OutDiff);

	bool ApplyRecommendedDeployPhysicsSettings(
		FString& OutSummary,
		const UUERLPolicyAsset* FocusedAsset = nullptr);

	bool ConfirmAndApplyRecommendedDeployPhysicsSettings(
		const UUERLPolicyAsset* FocusedAsset,
		FString& OutSummary);
}
