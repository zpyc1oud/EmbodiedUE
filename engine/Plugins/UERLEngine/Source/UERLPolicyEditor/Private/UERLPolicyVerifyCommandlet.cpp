#include "UERLPolicyVerifyCommandlet.h"

#include "Misc/PackageName.h"
#include "UObject/SoftObjectPath.h"
#include "UERLPolicyAsset.h"
#include "UERLPolicyBehaviorVerifier.h"

DEFINE_LOG_CATEGORY_STATIC(LogUERLPolicyVerifyCommandlet, Log, All);

UUERLPolicyVerifyCommandlet::UUERLPolicyVerifyCommandlet(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	HelpDescription = TEXT("Verify physical standing, locomotion, turning, and stopping behavior of a UUERLPolicyAsset.");
	HelpUsage = TEXT("-asset=/Game/Policies/MyPolicy [-strict]");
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

	UE_LOG(
		LogUERLPolicyVerifyCommandlet,
		Display,
		TEXT("[%s] %s\n%s"),
		bPassed ? TEXT("PASS") : TEXT("FAIL"),
		*PolicyAsset->GetPathName(),
		*Report.FormatMultilineSummary());

	return bPassed ? 0 : 1;
}
