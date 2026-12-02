#pragma once

#include "CoreMinimal.h"
#include "UERLPolicyPhysicsGate.h"

class UUERLPhysicalControlComponent;
class UUERLPolicyAsset;
class UUERLRobotMovementComponent;
class UWorld;

/** One actionable project-health finding reported by the editor checks. */
struct FUERLProjectCheckIssue
{
	FName Category;
	FString Message;
	EUERLPhysicsCompatibilityTier PhysicsTier = EUERLPhysicsCompatibilityTier::Ready;
};

/** Host compatibility result for UUERLRobotMovementComponent or UUERLPhysicalControlComponent. */
struct FUERLHostCompatibilityReport
{
	bool bCompatible = true;
	bool bIsError = false;
	FString Summary;
	FString Guidance;
};

/** One key-level diff entry for project-wide UPhysicsSettings changes. */
struct FUERLPhysicsSettingsDiffEntry
{
	FString Key;
	FString CurrentValue;
	FString ProposedValue;
};

/** Read-only preview of project-wide DefaultEngine.ini PhysicsSettings changes. */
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
	/** Pure packaging readiness decision for projects on installed engine builds. */
	bool EvaluatePackagingReadiness(bool bHasGameModule, bool bHasPrebuiltGameBinaries, FString& OutMessage);

	/** Whether the current project declares a C++ Game Target / project module. */
	bool HasProjectCppGameTarget();

	/** Whether any prebuilt game-target UERL binary exists in the project or plugin Binaries. */
	bool HasPrebuiltGameBinaries(FString& OutFoundPath);

	/** Verify that NNERuntimeORT is enabled and available in the editor session. */
	bool CheckNNEOrtRuntime(FString& OutMessage);

	/** Evaluate host Actor / Blueprint SCS compatibility for UUERLRobotMovementComponent. */
	bool EvaluateMovementComponentHost(
		const UUERLRobotMovementComponent& Component,
		FUERLHostCompatibilityReport& OutReport);

	/** Evaluate host Actor / Blueprint SCS compatibility for UUERLPhysicalControlComponent. */
	bool EvaluatePhysicalControlComponentHost(
		const UUERLPhysicalControlComponent& Component,
		FUERLHostCompatibilityReport& OutReport);

	/** Evaluate deploy-physics compatibility tier for one policy asset against the current World/UPhysicsSettings. */
	EUERLPhysicsCompatibilityTier EvaluateAssetDeployPhysics(
		UWorld& World,
		const UUERLPolicyAsset& Asset,
		FString& OutDetail);

	/** Report asset integrity issues (bytes/TargetMesh) for every UUERLPolicyAsset. */
	int32 CollectArtifactIssues(TArray<FUERLProjectCheckIssue>& OutIssues);

	/** Report deploy-physics advisories/failures for every UUERLPolicyAsset in the project. */
	int32 CollectDeployPhysicsIssues(UWorld& World, TArray<FUERLProjectCheckIssue>& OutIssues);

	/** Build a read-only Config/DefaultEngine.ini diff for recommended synchronous Chaos substepping. */
	bool BuildRecommendedDeployPhysicsDiff(
		const UUERLPolicyAsset* FocusedAsset,
		FUERLPhysicsSettingsDiff& OutDiff);

	/**
	 * Apply recommended synchronous Chaos substepping settings to UPhysicsSettings and
	 * persist them to Config/DefaultEngine.ini. Must only be invoked by an explicit user action.
	 */
	bool ApplyRecommendedDeployPhysicsSettings(
		FString& OutSummary,
		const UUERLPolicyAsset* FocusedAsset = nullptr);

	/**
	 * Present the project-wide Config/DefaultEngine.ini diff + impact warning to the user
	 * and persist changes only after explicit confirmation.
	 */
	bool ConfirmAndApplyRecommendedDeployPhysicsSettings(
		const UUERLPolicyAsset* FocusedAsset,
		FString& OutSummary);
}
