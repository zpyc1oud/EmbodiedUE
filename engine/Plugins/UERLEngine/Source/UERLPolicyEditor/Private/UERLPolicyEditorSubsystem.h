#pragma once

#include "CoreMinimal.h"
#include "EditorSubsystem.h"
#include "UObject/SoftObjectPath.h"
#include "UERLPolicyBehaviorVerifier.h"
#include "UERLPolicyEditorSubsystem.generated.h"

struct IConsoleCommand;
class UUERLPolicyAsset;

/** Latest and previous behavior verification snapshots for one policy asset. */
struct FUERLAssetVerificationHistory
{
	bool bHasLatest = false;
	FUERLBehaviorVerificationReport Latest;
	bool bHasPrevious = false;
	FUERLBehaviorVerificationReport Previous;
};

/** One-time and on-demand project health checks and behavior verification state for UERL. */
UCLASS()
class UERLPOLICYEDITOR_API UUERLPolicyEditorSubsystem final : public UEditorSubsystem
{
	GENERATED_BODY()

public:
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;

	/** Run packaging/artifact/physics checks and report through the UERL message log. */
	void RunProjectChecks();

	/** Execute the repeatable behavior check for Asset synchronously and optionally record history. */
	FUERLBehaviorVerificationReport RunBehaviorVerification(
		UUERLPolicyAsset* Asset,
		bool bRecordHistory = true,
		bool bStrictPhysics = false);

	/** Store a completed verification report (e.g., from a full preview run) for Details display & delta comparison. */
	void RecordBehaviorVerificationReport(
		const UUERLPolicyAsset& Asset,
		const FUERLBehaviorVerificationReport& Report);

	/**
	 * Query current verification status for Asset, automatically returning Stale if
	 * Asset bytes, TargetMesh, PhysicsAsset masses/constraints, or project UPhysicsSettings changed.
	 */
	EUERLBehaviorVerificationStatus GetVerificationStatus(
		const UUERLPolicyAsset& Asset,
		const FUERLBehaviorVerificationReport*& OutLatest,
		const FUERLBehaviorVerificationReport*& OutPrevious) const;

	/** Open or focus the live 3D Policy Behavior Preview tab for Asset. */
	void OpenBehaviorPreview(UUERLPolicyAsset* Asset);

	FSimpleMulticastDelegate& OnVerificationHistoryChanged() { return VerificationHistoryChanged; }

private:
	void HandleVerifyPolicyCommand(const TArray<FString>& Args);
	void HandlePreviewPolicyCommand(const TArray<FString>& Args);

	IConsoleCommand* CheckProjectCommand = nullptr;
	IConsoleCommand* VerifyPolicyCommand = nullptr;
	IConsoleCommand* PreviewPolicyCommand = nullptr;

	TMap<FSoftObjectPath, FUERLAssetVerificationHistory> VerificationHistory;
	FSimpleMulticastDelegate VerificationHistoryChanged;
};
