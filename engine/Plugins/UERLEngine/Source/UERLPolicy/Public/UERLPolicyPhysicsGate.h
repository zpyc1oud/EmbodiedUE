#pragma once

#include "CoreMinimal.h"
#include "UERLPhysicsSnapshot.h"
#include "UERLPolicyArtifact.h"

/** Tiered deployment physics compatibility classification (Option A non-intrusive model). */
enum class EUERLPhysicsCompatibilityTier : uint8
{
	Ready,
	TimingWarning,
	InstabilityRisk,
	Unsupported,
};

/** One actionable deployment-physics prerequisite failure, warning, or diagnostic. */
struct UERLPOLICY_API FUERLPhysicsGateItem
{
	FName Item;
	FString Actual;
	FString Requirement;
	FString Change;
};

/** Pure result of checking a deployment World against an artifact timing contract. */
struct UERLPOLICY_API FUERLPhysicsGateReport
{
	bool bPassed = true;
	EUERLPhysicsCompatibilityTier Tier = EUERLPhysicsCompatibilityTier::Ready;
	double EffectiveSolverDt = 0.0;
	TArray<FUERLPhysicsGateItem> Failures;
	TArray<FUERLPhysicsGateItem> Warnings;
	TArray<FUERLPhysicsGateItem> Diagnostics;

	/** Render tier, failures, warnings, and diagnostics with actual/requirement/change fields. */
	FString ToString() const;
	/** Find a failure by its stable item name. */
	const FUERLPhysicsGateItem* FindFailure(FName Item) const;
	/** Find a warning by its stable item name. */
	const FUERLPhysicsGateItem* FindWarning(FName Item) const;
	static const TCHAR* TierToString(EUERLPhysicsCompatibilityTier InTier);
};

/** Check the deployment physics contract without changing World settings. */
UERLPOLICY_API FUERLPhysicsGateReport CheckDeployPhysicsRequirements(
	const FUERLPhysicsSnapshot& Snapshot,
	const FUERLPolicyArtifactTiming& Timing,
	bool bStrictPhysicsTimingCheck = false);
