#pragma once

#include "CoreMinimal.h"
#include "UERLPolicyPhysicsGate.h"

class UUERLPolicyAsset;
class UWorld;

/** One actionable project-health finding reported by the editor checks. */
struct FUERLProjectCheckIssue
{
	FName Category;
	FString Message;
	EUERLPhysicsCompatibilityTier PhysicsTier = EUERLPhysicsCompatibilityTier::Ready;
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

	/** Evaluate deploy-physics compatibility tier for one policy asset against the current World/UPhysicsSettings. */
	EUERLPhysicsCompatibilityTier EvaluateAssetDeployPhysics(
		UWorld& World,
		const UUERLPolicyAsset& Asset,
		FString& OutDetail);

	/** Report asset integrity issues (bytes/TargetMesh) for every UUERLPolicyAsset. */
	int32 CollectArtifactIssues(TArray<FUERLProjectCheckIssue>& OutIssues);

	/** Report deploy-physics advisories/failures for every UUERLPolicyAsset in the project. */
	int32 CollectDeployPhysicsIssues(UWorld& World, TArray<FUERLProjectCheckIssue>& OutIssues);

	/**
	 * Apply recommended synchronous Chaos substepping settings to UPhysicsSettings and
	 * persist them to Config/DefaultEngine.ini. Must only be invoked by an explicit user action.
	 */
	bool ApplyRecommendedDeployPhysicsSettings(FString& OutSummary);
}
