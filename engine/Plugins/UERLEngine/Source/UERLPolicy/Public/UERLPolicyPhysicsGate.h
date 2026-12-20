#pragma once

#include "CoreMinimal.h"
#include "UERLPhysicsSnapshot.h"
#include "UERLPolicyArtifact.h"

enum class EUERLPhysicsCompatibilityTier : uint8
{
	Ready,
	TimingWarning,
	InstabilityRisk,
	Unsupported,
};

struct UERLPOLICY_API FUERLPhysicsGateItem
{
	FName Item;
	FString Actual;
	FString Requirement;
	FString Change;
};

struct UERLPOLICY_API FUERLPhysicsGateReport
{
	bool bPassed = true;
	EUERLPhysicsCompatibilityTier Tier = EUERLPhysicsCompatibilityTier::Ready;
	double EffectiveSolverDt = 0.0;
	TArray<FUERLPhysicsGateItem> Failures;
	TArray<FUERLPhysicsGateItem> Warnings;
	TArray<FUERLPhysicsGateItem> Diagnostics;

	FString ToString() const;
	const FUERLPhysicsGateItem* FindFailure(FName Item) const;
	const FUERLPhysicsGateItem* FindWarning(FName Item) const;
	static const TCHAR* TierToString(EUERLPhysicsCompatibilityTier InTier);
};

UERLPOLICY_API FUERLPhysicsGateReport CheckDeployPhysicsRequirements(
	const FUERLPhysicsSnapshot& Snapshot,
	const FUERLPolicyArtifactTiming& Timing,
	bool bStrictPhysicsTimingCheck = false);
