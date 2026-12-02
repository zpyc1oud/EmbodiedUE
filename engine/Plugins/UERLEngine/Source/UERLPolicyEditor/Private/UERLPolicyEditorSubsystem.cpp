#include "UERLPolicyEditorSubsystem.h"

#include "Editor.h"
#include "Engine/Engine.h"
#include "Framework/Notifications/NotificationManager.h"
#include "HAL/IConsoleManager.h"
#include "Logging/MessageLog.h"
#include "Misc/CoreDelegates.h"
#include "Misc/PackageName.h"
#include "UObject/SoftObjectPath.h"
#include "UERLPolicyAsset.h"
#include "UERLPolicyEditorChecks.h"
#include "UERLPolicyPreviewTab.h"
#include "Widgets/Notifications/SNotificationList.h"

DEFINE_LOG_CATEGORY_STATIC(LogUERLPolicyEditor, Log, All);

namespace
{
	FSoftObjectPath MakeAssetHistoryKey(const UUERLPolicyAsset& Asset)
	{
		return FSoftObjectPath(Asset.GetPathName());
	}

	UUERLPolicyAsset* ResolvePolicyAssetFromArg(const FString& Arg)
	{
		if (Arg.IsEmpty())
		{
			return nullptr;
		}
		FString ObjectPath = Arg;
		if (!ObjectPath.Contains(TEXT(".")))
		{
			ObjectPath += TEXT(".") + FPackageName::GetShortName(ObjectPath);
		}
		return Cast<UUERLPolicyAsset>(FSoftObjectPath(ObjectPath).TryLoad());
	}
}

void UUERLPolicyEditorSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	CheckProjectCommand = IConsoleManager::Get().RegisterConsoleCommand(
		TEXT("UERL.CheckProject"),
		TEXT("Run the UERL project health checks (packaging readiness, NNERuntimeORT, policy artifact integrity, deploy physics settings) and report to the UERL message log"),
		FConsoleCommandDelegate::CreateUObject(this, &UUERLPolicyEditorSubsystem::RunProjectChecks),
		ECVF_Default);
	VerifyPolicyCommand = IConsoleManager::Get().RegisterConsoleCommand(
		TEXT("UERL.VerifyPolicy"),
		TEXT("Run repeatable behavior verification (Stand / Forward / Turn / Stop) for a UERLPolicyAsset: UERL.VerifyPolicy /Game/Path/Asset"),
		FConsoleCommandWithArgsDelegate::CreateUObject(this, &UUERLPolicyEditorSubsystem::HandleVerifyPolicyCommand),
		ECVF_Default);
	PreviewPolicyCommand = IConsoleManager::Get().RegisterConsoleCommand(
		TEXT("UERL.PreviewPolicy"),
		TEXT("Open the live 3D UERL Policy Behavior Preview tab for a UERLPolicyAsset: UERL.PreviewPolicy /Game/Path/Asset"),
		FConsoleCommandWithArgsDelegate::CreateUObject(this, &UUERLPolicyEditorSubsystem::HandlePreviewPolicyCommand),
		ECVF_Default);

	if (IsRunningCommandlet())
	{
		return;
	}
	TWeakObjectPtr<UUERLPolicyEditorSubsystem> WeakThis(this);
	FCoreDelegates::OnFEngineLoopInitComplete.AddLambda([WeakThis]()
	{
		if (UUERLPolicyEditorSubsystem* Self = WeakThis.Get())
		{
			Self->RunProjectChecks();
		}
	});
}

void UUERLPolicyEditorSubsystem::Deinitialize()
{
	if (PreviewPolicyCommand)
	{
		IConsoleManager::Get().UnregisterConsoleObject(PreviewPolicyCommand);
		PreviewPolicyCommand = nullptr;
	}
	if (VerifyPolicyCommand)
	{
		IConsoleManager::Get().UnregisterConsoleObject(VerifyPolicyCommand);
		VerifyPolicyCommand = nullptr;
	}
	if (CheckProjectCommand)
	{
		IConsoleManager::Get().UnregisterConsoleObject(CheckProjectCommand);
		CheckProjectCommand = nullptr;
	}
	VerificationHistory.Reset();
	Super::Deinitialize();
}

void UUERLPolicyEditorSubsystem::RunProjectChecks()
{
	TArray<FUERLProjectCheckIssue> Issues;

	FString OrtMessage;
	if (!UERLPolicyEditorChecks::CheckNNEOrtRuntime(OrtMessage))
	{
		FUERLProjectCheckIssue& Issue = Issues.AddDefaulted_GetRef();
		Issue.Category = FName(TEXT("Runtime"));
		Issue.Message = OrtMessage;
	}

	FString FoundBinary;
	FString PackagingMessage;
	if (!UERLPolicyEditorChecks::EvaluatePackagingReadiness(
		UERLPolicyEditorChecks::HasProjectCppGameTarget(),
		UERLPolicyEditorChecks::HasPrebuiltGameBinaries(FoundBinary),
		PackagingMessage))
	{
		FUERLProjectCheckIssue& Issue = Issues.AddDefaulted_GetRef();
		Issue.Category = FName(TEXT("Packaging"));
		Issue.Message = PackagingMessage;
	}

	UERLPolicyEditorChecks::CollectArtifactIssues(Issues);
	if (UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr)
	{
		UERLPolicyEditorChecks::CollectDeployPhysicsIssues(*World, Issues);
	}

	FMessageLog Log(TEXT("UERL"));
	if (Issues.IsEmpty())
	{
		UE_LOG(LogUERLPolicyEditor, Display, TEXT("UERL project check: no issues (runtime, packaging, artifacts, deploy physics)"));
		Log.Info(FText::FromString(TEXT("UERL project check passed: runtime, packaging, artifacts and deploy physics are ready")));
		return;
	}
	for (const FUERLProjectCheckIssue& Issue : Issues)
	{
		UE_LOG(LogUERLPolicyEditor, Warning, TEXT("UERL project check [%s] %s"), *Issue.Category.ToString(), *Issue.Message);
		Log.Warning(FText::FromString(FString::Printf(TEXT("[%s] %s"), *Issue.Category.ToString(), *Issue.Message)));
	}
	Log.Open(EMessageSeverity::Warning, true);
	FNotificationInfo Info(FText::Format(
		NSLOCTEXT("UERL", "ProjectCheckFailed", "UERL project check found {0} issue(s) — see the UERL message log"),
		Issues.Num()));
	Info.bFireAndForget = true;
	Info.ExpireDuration = 6.0f;
	FSlateNotificationManager::Get().AddNotification(Info);
}

FUERLBehaviorVerificationReport UUERLPolicyEditorSubsystem::RunBehaviorVerification(
	UUERLPolicyAsset* Asset,
	bool bRecordHistory,
	bool bStrictPhysics)
{
	FUERLBehaviorVerificationReport Report;
	if (!Asset)
	{
		Report.Status = EUERLBehaviorVerificationStatus::Failed;
		Report.Headline = TEXT("No UERLPolicyAsset provided for behavior verification.");
		return Report;
	}

	UERLPolicyBehaviorVerifier::RunSynchronous(*Asset, Report, bStrictPhysics);
	if (bRecordHistory)
	{
		RecordBehaviorVerificationReport(*Asset, Report);
	}
	return Report;
}

void UUERLPolicyEditorSubsystem::RecordBehaviorVerificationReport(
	const UUERLPolicyAsset& Asset,
	const FUERLBehaviorVerificationReport& Report)
{
	FUERLAssetVerificationHistory& Entry = VerificationHistory.FindOrAdd(MakeAssetHistoryKey(Asset));
	if (Entry.bHasLatest)
	{
		Entry.Previous = Entry.Latest;
		Entry.bHasPrevious = true;
	}
	Entry.Latest = Report;
	Entry.bHasLatest = true;
	VerificationHistoryChanged.Broadcast();
}

EUERLBehaviorVerificationStatus UUERLPolicyEditorSubsystem::GetVerificationStatus(
	const UUERLPolicyAsset& Asset,
	const FUERLBehaviorVerificationReport*& OutLatest,
	const FUERLBehaviorVerificationReport*& OutPrevious) const
{
	OutLatest = nullptr;
	OutPrevious = nullptr;
	const FUERLAssetVerificationHistory* Entry = VerificationHistory.Find(MakeAssetHistoryKey(Asset));
	if (!Entry || !Entry->bHasLatest)
	{
		return EUERLBehaviorVerificationStatus::NotVerified;
	}

	OutLatest = &Entry->Latest;
	OutPrevious = Entry->bHasPrevious ? &Entry->Previous : nullptr;

	const FUERLBehaviorVerificationFingerprint CurrentFP = UERLPolicyBehaviorVerifier::ComputeFingerprint(Asset);
	if (Entry->Latest.Fingerprint != CurrentFP)
	{
		return EUERLBehaviorVerificationStatus::Stale;
	}
	return Entry->Latest.Status;
}

void UUERLPolicyEditorSubsystem::OpenBehaviorPreview(UUERLPolicyAsset* Asset)
{
	FUERLPolicyPreviewTab::OpenForAsset(Asset);
}

void UUERLPolicyEditorSubsystem::HandleVerifyPolicyCommand(const TArray<FString>& Args)
{
	if (Args.IsEmpty())
	{
		UE_LOG(LogUERLPolicyEditor, Warning, TEXT("Usage: UERL.VerifyPolicy /Game/Path/To/PolicyAsset"));
		return;
	}
	UUERLPolicyAsset* Asset = ResolvePolicyAssetFromArg(Args[0]);
	if (!Asset)
	{
		UE_LOG(LogUERLPolicyEditor, Error, TEXT("UERL.VerifyPolicy could not load asset '%s'"), *Args[0]);
		return;
	}
	const FUERLBehaviorVerificationReport Report = RunBehaviorVerification(Asset, /*bRecordHistory=*/true);

	const FUERLBehaviorVerificationReport* Latest = nullptr;
	const FUERLBehaviorVerificationReport* Previous = nullptr;
	GetVerificationStatus(*Asset, Latest, Previous);
	const FString Summary = Report.FormatMultilineSummary(Previous);

	FMessageLog Log(TEXT("UERL"));
	if (Report.Status == EUERLBehaviorVerificationStatus::Passed)
	{
		UE_LOG(LogUERLPolicyEditor, Display, TEXT("UERL.VerifyPolicy [PASS] %s\n%s"), *Asset->GetPathName(), *Summary);
		Log.Info(FText::FromString(FString::Printf(TEXT("[VerifyPolicy] %s\n%s"), *Asset->GetName(), *Summary)));
	}
	else
	{
		UE_LOG(LogUERLPolicyEditor, Warning, TEXT("UERL.VerifyPolicy [FAIL] %s\n%s"), *Asset->GetPathName(), *Summary);
		Log.Warning(FText::FromString(FString::Printf(TEXT("[VerifyPolicy] %s\n%s"), *Asset->GetName(), *Summary)));
		Log.Open(EMessageSeverity::Warning, true);
	}
}

void UUERLPolicyEditorSubsystem::HandlePreviewPolicyCommand(const TArray<FString>& Args)
{
	UUERLPolicyAsset* Asset = Args.IsEmpty() ? nullptr : ResolvePolicyAssetFromArg(Args[0]);
	if (!Args.IsEmpty() && !Asset)
	{
		UE_LOG(LogUERLPolicyEditor, Warning, TEXT("UERL.PreviewPolicy could not load asset '%s'"), *Args[0]);
	}
	OpenBehaviorPreview(Asset);
}
