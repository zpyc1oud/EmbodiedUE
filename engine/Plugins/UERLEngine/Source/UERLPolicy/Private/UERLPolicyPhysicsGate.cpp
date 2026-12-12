#include "UERLPolicyPhysicsGate.h"

namespace UERLPolicyPhysicsGateDetail
{
	constexpr double GateTolerance = 1.0e-6;

	struct FValidationFlags
	{
		bool bTimingDtValid = false;
		bool bTimingRangeValid = false;
		bool bMinDeltaValid = false;
		bool bEffectiveDtValid = false;
	};

	void AddItem(
		TArray<FUERLPhysicsGateItem>& Items,
		FName Item,
		const FString& Actual,
		const FString& Requirement,
		const FString& Change)
	{
		FUERLPhysicsGateItem& Entry = Items.AddDefaulted_GetRef();
		Entry.Item = Item;
		Entry.Actual = Actual;
		Entry.Requirement = Requirement;
		Entry.Change = Change;
	}

	FString FormatDouble(double Value)
	{
		return FMath::IsFinite(Value)
			? FString::Printf(TEXT("%.9g"), Value)
			: TEXT("non-finite");
	}

	double BoundaryTolerance(double Quotient)
	{
		return FMath::Max(GateTolerance, 8.0 * UE_DOUBLE_SMALL_NUMBER * FMath::Max(1.0, FMath::Abs(Quotient)));
	}

	void EscalateTier(EUERLPhysicsCompatibilityTier& InOutTier, EUERLPhysicsCompatibilityTier Candidate)
	{
		if (static_cast<uint8>(Candidate) > static_cast<uint8>(InOutTier))
		{
			InOutTier = Candidate;
		}
	}

	void FailUnsupported(
		FUERLPhysicsGateReport& Report,
		FName Item,
		const FString& Actual,
		const FString& Requirement,
		const FString& Change)
	{
		Report.bPassed = false;
		EscalateTier(Report.Tier, EUERLPhysicsCompatibilityTier::Unsupported);
		AddItem(Report.Failures, Item, Actual, Requirement, Change);
	}

	void ReportTimingIssue(
		FUERLPhysicsGateReport& Report,
		bool bStrictPhysicsTimingCheck,
		EUERLPhysicsCompatibilityTier IssueTier,
		FName Item,
		const FString& Actual,
		const FString& Requirement,
		const FString& Change)
	{
		EscalateTier(Report.Tier, IssueTier);
		AddItem(Report.Warnings, Item, Actual, Requirement, Change);
		if (bStrictPhysicsTimingCheck)
		{
			Report.bPassed = false;
			AddItem(Report.Failures, Item, Actual, Requirement, Change);
		}
	}

	void ValidateCorePrerequisites(
		const FUERLPhysicsSnapshot& Snapshot,
		const FUERLPolicyArtifactTiming& Timing,
		FUERLPhysicsGateReport& Report,
		FValidationFlags& OutFlags)
	{
		OutFlags.bTimingDtValid = FMath::IsFinite(Timing.PhysicsDt) && Timing.PhysicsDt > 0.0;
		OutFlags.bTimingRangeValid = Timing.DecimationMin > 0 && Timing.DecimationMax >= Timing.DecimationMin;
		if (!OutFlags.bTimingDtValid)
		{
			FailUnsupported(
				Report,
				TEXT("timing.physics_dt"),
				FormatDouble(Timing.PhysicsDt),
				TEXT("finite and > 0"),
				TEXT("regenerate the artifact timing.physics_dt"));
		}
		if (!OutFlags.bTimingRangeValid)
		{
			FailUnsupported(
				Report,
				TEXT("timing.decimation"),
				FString::Printf(TEXT("[%d,%d]"), Timing.DecimationMin, Timing.DecimationMax),
				TEXT("positive closed range with min <= max"),
				TEXT("regenerate the artifact timing.decimation_min/max"));
		}

		if (!Snapshot.bHasSolver || Snapshot.SolverPath != FName(TEXT("Chaos")))
		{
			FailUnsupported(
				Report,
				TEXT("solver_path"),
				Snapshot.bHasSolver ? Snapshot.SolverPath.ToString() : TEXT("none"),
				TEXT("the current World Chaos solver"),
				TEXT("run deployment in a World backed by the Chaos physics solver"));
		}

		if (!FMath::IsFinite(Snapshot.WorldTimeDilation) || Snapshot.WorldTimeDilation < 0.0)
		{
			FailUnsupported(
				Report,
				TEXT("world_time_dilation"),
				FormatDouble(Snapshot.WorldTimeDilation),
				TEXT("finite and >= 0.0"),
				TEXT("World Settings > Time Dilation"));
		}

		OutFlags.bMinDeltaValid = FMath::IsFinite(Snapshot.MinPhysicsDeltaTime)
			&& Snapshot.MinPhysicsDeltaTime >= 0.0;
		if (!OutFlags.bMinDeltaValid)
		{
			FailUnsupported(
				Report,
				TEXT("MinPhysicsDeltaTime"),
				FormatDouble(Snapshot.MinPhysicsDeltaTime),
				TEXT("finite and >= 0"),
				TEXT("Project Settings > Engine > Physics > Min Physics Delta Time"));
		}
	}

	void ResolveAndCheckEffectiveSolverDt(
		const FUERLPhysicsSnapshot& Snapshot,
		const FUERLPolicyArtifactTiming& Timing,
		bool bStrictPhysicsTimingCheck,
		FUERLPhysicsGateReport& Report,
		FValidationFlags& InOutFlags)
	{
		// Determine the effective Chaos solver step size for the project's active ticking mode.
		FName EffectiveDtItem = TEXT("MaxPhysicsDeltaTime");
		FString EffectiveDtChange = TEXT("Project Settings > Engine > Physics > Async Fixed Time Step Size or Substepping");
		if (Snapshot.bTickPhysicsAsync)
		{
			Report.EffectiveSolverDt = Snapshot.AsyncFixedTimeStepSize;
			EffectiveDtItem = TEXT("AsyncFixedTimeStepSize");
			EffectiveDtChange = TEXT("Project Settings > Engine > Physics > Async Fixed Time Step Size");
		}
		else if (Snapshot.bSubstepping)
		{
			Report.EffectiveSolverDt = Snapshot.MaxSubstepDeltaTime;
			EffectiveDtItem = TEXT("MaxSubstepDeltaTime");
			EffectiveDtChange = TEXT("Project Settings > Engine > Physics > Max Substep Delta Time");
		}
		else
		{
			Report.EffectiveSolverDt = Snapshot.MaxPhysicsDeltaTime;
			EffectiveDtItem = TEXT("MaxPhysicsDeltaTime");
			EffectiveDtChange = TEXT("Project Settings > Engine > Physics > enable Substepping or Async Physics with step <= artifact physics_dt");
		}

		InOutFlags.bEffectiveDtValid = FMath::IsFinite(Report.EffectiveSolverDt) && Report.EffectiveSolverDt > 0.0;
		if (!InOutFlags.bEffectiveDtValid)
		{
			FailUnsupported(
				Report,
				EffectiveDtItem,
				FormatDouble(Report.EffectiveSolverDt),
				TEXT("finite and > 0"),
				EffectiveDtChange);
		}
		else if (InOutFlags.bTimingDtValid
			&& InOutFlags.bTimingRangeValid
			&& Report.EffectiveSolverDt > Timing.PhysicsDt + GateTolerance)
		{
			const double SolverRatio = Report.EffectiveSolverDt / Timing.PhysicsDt;
			const EUERLPhysicsCompatibilityTier StepTier =
				(Report.EffectiveSolverDt > Timing.DtMax() + GateTolerance || SolverRatio > 2.0 + GateTolerance)
				? EUERLPhysicsCompatibilityTier::InstabilityRisk
				: EUERLPhysicsCompatibilityTier::TimingWarning;
			ReportTimingIssue(
				Report,
				bStrictPhysicsTimingCheck,
				StepTier,
				TEXT("solver_step_dt"),
				FString::Printf(TEXT("%s (%s)"), *FormatDouble(Report.EffectiveSolverDt), *EffectiveDtItem.ToString()),
				FString::Printf(TEXT("<= artifact physics_dt %s (DtMax=%s)"),
					*FormatDouble(Timing.PhysicsDt), *FormatDouble(Timing.DtMax())),
				EffectiveDtChange);
		}
	}

	void CheckSubsteppingAndTimingBounds(
		const FUERLPhysicsSnapshot& Snapshot,
		const FUERLPolicyArtifactTiming& Timing,
		bool bStrictPhysicsTimingCheck,
		const FValidationFlags& Flags,
		FUERLPhysicsGateReport& Report)
	{
		if (!Snapshot.bTickPhysicsAsync && Snapshot.bSubstepping)
		{
			if (Snapshot.MaxSubsteps < 0)
			{
				ReportTimingIssue(
					Report,
					bStrictPhysicsTimingCheck,
					EUERLPhysicsCompatibilityTier::TimingWarning,
					TEXT("MaxSubsteps"),
					FString::FromInt(Snapshot.MaxSubsteps),
					TEXT("a positive finite substep capacity"),
					TEXT("Project Settings > Engine > Physics > Max Substeps"));
			}
			else if (Flags.bEffectiveDtValid && Flags.bTimingRangeValid)
			{
				const double RequiredRatio = Timing.DtMax() / Snapshot.MaxSubstepDeltaTime;
				const int32 RequiredSubsteps = FMath::Max(2, FMath::CeilToInt(RequiredRatio - BoundaryTolerance(RequiredRatio)));
				if (Snapshot.MaxSubsteps < RequiredSubsteps)
				{
					ReportTimingIssue(
						Report,
						bStrictPhysicsTimingCheck,
						EUERLPhysicsCompatibilityTier::TimingWarning,
						TEXT("MaxSubsteps"),
						FString::Printf(TEXT("%d"), Snapshot.MaxSubsteps),
						FString::Printf(TEXT(">= %d for DtMax=%s / h=%s"),
							RequiredSubsteps, *FormatDouble(Timing.DtMax()), *FormatDouble(Snapshot.MaxSubstepDeltaTime)),
						TEXT("Project Settings > Engine > Physics > Max Substeps"));
				}
			}
		}

		if (Flags.bMinDeltaValid && Flags.bTimingDtValid && Flags.bTimingRangeValid
			&& Snapshot.MinPhysicsDeltaTime > Timing.DtMin() + GateTolerance)
		{
			ReportTimingIssue(
				Report,
				bStrictPhysicsTimingCheck,
				EUERLPhysicsCompatibilityTier::TimingWarning,
				TEXT("MinPhysicsDeltaTime"),
				FormatDouble(Snapshot.MinPhysicsDeltaTime),
				FString::Printf(TEXT("<= declared DtMin %s"), *FormatDouble(Timing.DtMin())),
				TEXT("Project Settings > Engine > Physics > Min Physics Delta Time"));
		}

		if (Snapshot.bOwnerTimeDilationKnown
			&& (!FMath::IsFinite(Snapshot.OwnerTimeDilation)
				|| !FMath::IsNearlyEqual(Snapshot.OwnerTimeDilation, 1.0, GateTolerance)))
		{
			ReportTimingIssue(
				Report,
				bStrictPhysicsTimingCheck,
				EUERLPhysicsCompatibilityTier::TimingWarning,
				TEXT("owner_time_dilation"),
				FormatDouble(Snapshot.OwnerTimeDilation),
				TEXT("1.0 (UE CustomTimeDilation scales actor tick without scaling Chaos solver; control stays anchored to SolverTime)"),
				TEXT("deployed actor > Custom Time Dilation"));
		}
	}

	void AppendPhysicsGateDiagnostics(
		const FUERLPhysicsSnapshot& Snapshot,
		FUERLPhysicsGateReport& Report)
	{
		AddItem(
			Report.Diagnostics,
			TEXT("effective_solver_dt"),
			FString::Printf(TEXT("%s (%s)"), *FormatDouble(Report.EffectiveSolverDt), Snapshot.bTickPhysicsAsync ? TEXT("Async") : (Snapshot.bSubstepping ? TEXT("SyncSubstep") : TEXT("SyncFrame"))),
			TEXT("matches artifact physics_dt for optimal parity"),
			TEXT("no change required for non-strict deployment"));
		AddItem(
			Report.Diagnostics,
			TEXT("world_time_dilation"),
			FormatDouble(Snapshot.WorldTimeDilation),
			TEXT(">= 0.0 (slow-motion, pause, and fast-forward are tracked through SolverTime)"),
			TEXT("no change required"));
		AddItem(
			Report.Diagnostics,
			TEXT("MaxPhysicsDeltaTime"),
			FormatDouble(Snapshot.MaxPhysicsDeltaTime),
			TEXT("display actual value"),
			TEXT("no change required by this gate"));
		AddItem(
			Report.Diagnostics,
			TEXT("gravity_z"),
			FormatDouble(Snapshot.GravityZ),
			TEXT("display actual World gravity; no artifact baseline is declared"),
			TEXT("no change required by this gate"));
	}
}

const TCHAR* FUERLPhysicsGateReport::TierToString(EUERLPhysicsCompatibilityTier InTier)
{
	switch (InTier)
	{
	case EUERLPhysicsCompatibilityTier::Ready:
		return TEXT("Ready");
	case EUERLPhysicsCompatibilityTier::TimingWarning:
		return TEXT("TimingWarning");
	case EUERLPhysicsCompatibilityTier::InstabilityRisk:
		return TEXT("InstabilityRisk");
	case EUERLPhysicsCompatibilityTier::Unsupported:
		return TEXT("Unsupported");
	default:
		return TEXT("Unknown");
	}
}

FString FUERLPhysicsGateReport::ToString() const
{
	FString Result = FString::Printf(
		TEXT("deployment physics gate %s (tier=%s)"),
		bPassed ? TEXT("passed") : TEXT("failed"),
		TierToString(Tier));
	for (const FUERLPhysicsGateItem& Entry : Failures)
	{
		Result += FString::Printf(
			TEXT("\n[FAIL] %s: actual=%s; requirement=%s; change=%s"),
			*Entry.Item.ToString(), *Entry.Actual, *Entry.Requirement, *Entry.Change);
	}
	for (const FUERLPhysicsGateItem& Entry : Warnings)
	{
		Result += FString::Printf(
			TEXT("\n[WARN] %s: actual=%s; requirement=%s; change=%s"),
			*Entry.Item.ToString(), *Entry.Actual, *Entry.Requirement, *Entry.Change);
	}
	for (const FUERLPhysicsGateItem& Entry : Diagnostics)
	{
		Result += FString::Printf(
			TEXT("\n%s: actual=%s; requirement=%s; change=%s"),
			*Entry.Item.ToString(), *Entry.Actual, *Entry.Requirement, *Entry.Change);
	}
	return Result;
}

const FUERLPhysicsGateItem* FUERLPhysicsGateReport::FindFailure(FName Item) const
{
	return Failures.FindByPredicate([Item](const FUERLPhysicsGateItem& Entry)
	{
		return Entry.Item == Item;
	});
}

const FUERLPhysicsGateItem* FUERLPhysicsGateReport::FindWarning(FName Item) const
{
	return Warnings.FindByPredicate([Item](const FUERLPhysicsGateItem& Entry)
	{
		return Entry.Item == Item;
	});
}

FUERLPhysicsGateReport CheckDeployPhysicsRequirements(
	const FUERLPhysicsSnapshot& Snapshot,
	const FUERLPolicyArtifactTiming& Timing,
	bool bStrictPhysicsTimingCheck)
{
	using namespace UERLPolicyPhysicsGateDetail;

	FUERLPhysicsGateReport Report;
	FValidationFlags Flags;
	ValidateCorePrerequisites(Snapshot, Timing, Report, Flags);
	ResolveAndCheckEffectiveSolverDt(Snapshot, Timing, bStrictPhysicsTimingCheck, Report, Flags);
	CheckSubsteppingAndTimingBounds(Snapshot, Timing, bStrictPhysicsTimingCheck, Flags, Report);
	AppendPhysicsGateDiagnostics(Snapshot, Report);
	return Report;
}
