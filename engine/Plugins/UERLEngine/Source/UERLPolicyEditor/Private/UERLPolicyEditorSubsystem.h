#pragma once

#include "CoreMinimal.h"
#include "EditorSubsystem.h"
#include "UObject/SoftObjectPath.h"
#include "UERLPolicyBehaviorVerifier.h"
#include "UERLPolicyEditorSubsystem.generated.h"

struct IConsoleCommand;
class UUERLPolicyAsset;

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

	void RunProjectChecks();

	FUERLBehaviorVerificationReport RunBehaviorVerification(
		UUERLPolicyAsset* Asset,
		bool bRecordHistory = true,
		bool bStrictPhysics = false);

	void RecordBehaviorVerificationReport(
		const UUERLPolicyAsset& Asset,
		const FUERLBehaviorVerificationReport& Report);

	EUERLBehaviorVerificationStatus GetVerificationStatus(
		const UUERLPolicyAsset& Asset,
		const FUERLBehaviorVerificationReport*& OutLatest,
		const FUERLBehaviorVerificationReport*& OutPrevious) const;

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
