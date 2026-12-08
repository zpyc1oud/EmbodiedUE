#include "UERLPolicyVerifyCommandlet.h"

#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/SoftObjectPath.h"
#include "UERLPolicyAsset.h"
#include "UERLPolicyBehaviorVerifier.h"

DEFINE_LOG_CATEGORY_STATIC(LogUERLPolicyVerifyCommandlet, Log, All);

namespace
{
bool WriteBehaviorReportJson(
	const FString& OutputPath,
	const FString& PolicyPath,
	const bool bPassed,
	const FUERLBehaviorVerificationReport& Report)
{
	const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetStringField(TEXT("policy"), PolicyPath);
	Root->SetBoolField(TEXT("passed"), bPassed);
	Root->SetStringField(TEXT("status"), FUERLBehaviorVerificationReport::StatusToString(Report.Status));
	Root->SetStringField(TEXT("physics_tier"), FUERLPhysicsGateReport::TierToString(Report.PhysicsTier));
	Root->SetStringField(TEXT("physics_mode_summary"), Report.PhysicsModeSummary);
	Root->SetNumberField(TEXT("total_control_steps"), Report.TotalControlSteps);
	Root->SetNumberField(TEXT("mean_inference_ms"), Report.MeanInferenceMs);
	Root->SetStringField(TEXT("headline"), Report.Headline);
	if (!Report.FaultError.IsEmpty())
	{
		Root->SetStringField(TEXT("fault_error"), Report.FaultError);
	}

	TArray<TSharedPtr<FJsonValue>> PhaseValues;
	PhaseValues.Reserve(Report.Phases.Num());
	for (const FUERLBehaviorPhaseResult& Phase : Report.Phases)
	{
		const TSharedRef<FJsonObject> PhaseObj = MakeShared<FJsonObject>();
		PhaseObj->SetStringField(TEXT("phase_name"), Phase.PhaseName.ToString());
		PhaseObj->SetBoolField(TEXT("passed"), Phase.bPassed);
		PhaseObj->SetNumberField(TEXT("control_steps"), Phase.ControlSteps);
		PhaseObj->SetNumberField(TEXT("duration_seconds"), Phase.DurationSeconds);
		PhaseObj->SetNumberField(TEXT("target_forward_cm_per_sec"), Phase.TargetForwardCmPerSec);
		PhaseObj->SetNumberField(TEXT("target_yaw_rate_deg_per_sec"), Phase.TargetYawRateDegPerSec);
		PhaseObj->SetNumberField(TEXT("mean_forward_speed_cm_per_sec"), Phase.MeanForwardSpeedCmPerSec);
		PhaseObj->SetNumberField(TEXT("max_tilt_deg"), Phase.MaxTiltDeg);
		PhaseObj->SetNumberField(TEXT("contact_step_ratio"), Phase.ContactStepRatio);
		PhaseObj->SetStringField(TEXT("summary"), Phase.Summary);
		PhaseValues.Add(MakeShared<FJsonValueObject>(PhaseObj));
	}
	Root->SetArrayField(TEXT("phases"), PhaseValues);

	FString Serialized;
	const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Serialized);
	if (!FJsonSerializer::Serialize(Root, Writer))
	{
		return false;
	}

	const FString Directory = FPaths::GetPath(OutputPath);
	if (!Directory.IsEmpty())
	{
		IFileManager::Get().MakeDirectory(*Directory, /*Tree=*/true);
	}
	return FFileHelper::SaveStringToFile(
		Serialized,
		*OutputPath,
		FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
}
} // namespace

UUERLPolicyVerifyCommandlet::UUERLPolicyVerifyCommandlet(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	HelpDescription = TEXT("Verify physical standing, locomotion, turning, and stopping behavior of a UUERLPolicyAsset.");
	HelpUsage = TEXT("-asset=/Game/Policies/MyPolicy [-strict] [-json=/Path/To/behavior_report.json]");
	IsClient = false;
	IsServer = false;
	IsEditor = true;
	LogToConsole = true;
	ShowErrorCount = true;
	ShowProgress = false;
	FastExit = true;
	UseCommandletResultAsExitCode = true;
}

int32 UUERLPolicyVerifyCommandlet::Main(const FString& Params)
{
	TArray<FString> Tokens;
	TArray<FString> Switches;
	TMap<FString, FString> ParamValues;
	ParseCommandLine(*Params, Tokens, Switches, ParamValues);

	if (Switches.Contains(TEXT("help")) || Switches.Contains(TEXT("?")))
	{
		UE_LOG(LogUERLPolicyVerifyCommandlet, Display, TEXT("Usage: -run=UERLPolicyVerify %s"), *HelpUsage);
		return 0;
	}

	const FString AssetParam = ParamValues.FindRef(TEXT("asset"));
	if (AssetParam.IsEmpty())
	{
		UE_LOG(LogUERLPolicyVerifyCommandlet, Error, TEXT("Missing required parameter -asset=/Path/To/PolicyAsset"));
		return 1;
	}

	FString ObjectPath = AssetParam;
	if (!ObjectPath.Contains(TEXT(".")))
	{
		ObjectPath += TEXT(".") + FPackageName::GetShortName(ObjectPath);
	}
	UUERLPolicyAsset* PolicyAsset = Cast<UUERLPolicyAsset>(FSoftObjectPath(ObjectPath).TryLoad());
	if (!PolicyAsset)
	{
		UE_LOG(LogUERLPolicyVerifyCommandlet, Error, TEXT("Could not load UUERLPolicyAsset '%s'"), *ObjectPath);
		return 1;
	}

	const bool bStrictPhysics = Switches.Contains(TEXT("strict"));
	FUERLBehaviorVerificationReport Report;
	const bool bPassed = UERLPolicyBehaviorVerifier::RunSynchronous(*PolicyAsset, Report, bStrictPhysics);

	const FString JsonOutputPath = ParamValues.FindRef(TEXT("json"));
	if (!JsonOutputPath.IsEmpty())
	{
		if (!WriteBehaviorReportJson(JsonOutputPath, PolicyAsset->GetPathName(), bPassed, Report))
		{
			UE_LOG(LogUERLPolicyVerifyCommandlet, Error, TEXT("Failed to write JSON behavior report to '%s'"), *JsonOutputPath);
			return 1;
		}
		UE_LOG(LogUERLPolicyVerifyCommandlet, Display, TEXT("Wrote JSON behavior report to '%s'"), *JsonOutputPath);
	}

	UE_LOG(
		LogUERLPolicyVerifyCommandlet,
		Display,
		TEXT("[%s] %s\n%s"),
		bPassed ? TEXT("PASS") : TEXT("FAIL"),
		*PolicyAsset->GetPathName(),
		*Report.FormatMultilineSummary());

	return bPassed ? 0 : 1;
}
