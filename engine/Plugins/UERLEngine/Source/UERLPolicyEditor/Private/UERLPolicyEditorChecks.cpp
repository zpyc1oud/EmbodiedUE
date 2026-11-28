#include "UERLPolicyEditorChecks.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "Engine/World.h"
#include "GameFramework/WorldSettings.h"
#include "HAL/FileManager.h"
#include "Interfaces/IPluginManager.h"
#include "Interfaces/IProjectManager.h"
#include "Misc/App.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "ProjectDescriptor.h"
#include "ScopedTransaction.h"
#include "UERLPhysicsSnapshot.h"
#include "UERLPolicyAsset.h"
#include "UERLPolicyPhysicsGate.h"

namespace
{
	void CollectPolicyAssets(TArray<UUERLPolicyAsset*>& OutAssets)
	{
		FAssetRegistryModule& AssetRegistryModule =
			FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
		FARFilter Filter;
		Filter.ClassPaths.Add(UUERLPolicyAsset::StaticClass()->GetClassPathName());
		Filter.bRecursiveClasses = true;
		TArray<FAssetData> AssetData;
		AssetRegistryModule.Get().GetAssets(Filter, AssetData);
		for (const FAssetData& Data : AssetData)
		{
			if (UUERLPolicyAsset* Asset = Cast<UUERLPolicyAsset>(Data.GetAsset()))
			{
				OutAssets.Add(Asset);
			}
		}
	}

	bool BuildEditorPhysicsSnapshot(UWorld& World, FUERLPhysicsSnapshot& OutSnapshot)
	{
		const UPhysicsSettings* Settings = UPhysicsSettings::Get();
		if (!Settings)
		{
			return false;
		}
		OutSnapshot = FUERLPhysicsSnapshot();
		OutSnapshot.SolverPath = FName(TEXT("Chaos"));
		OutSnapshot.bHasSolver = true;
		OutSnapshot.bTickPhysicsAsync = Settings->bTickPhysicsAsync;
		OutSnapshot.AsyncFixedTimeStepSize = static_cast<double>(Settings->AsyncFixedTimeStepSize);
		OutSnapshot.bSubsteppingAsync = Settings->bSubsteppingAsync;
		OutSnapshot.bSubstepping = Settings->bSubstepping;
		OutSnapshot.MaxSubstepDeltaTime = Settings->MaxSubstepDeltaTime;
		OutSnapshot.MaxSubsteps = Settings->MaxSubsteps;
		OutSnapshot.MinPhysicsDeltaTime = Settings->MinPhysicsDeltaTime;
		OutSnapshot.MaxPhysicsDeltaTime = Settings->MaxPhysicsDeltaTime;
		OutSnapshot.WorldTimeDilation = World.GetWorldSettings()
			? World.GetWorldSettings()->GetEffectiveTimeDilation()
			: 1.0;
		OutSnapshot.OwnerTimeDilation = 1.0;
		OutSnapshot.bOwnerTimeDilationKnown = true;
		OutSnapshot.GravityZ = Settings->DefaultGravityZ;
		return true;
	}
}

bool UERLPolicyEditorChecks::EvaluatePackagingReadiness(
	bool bHasGameModule,
	bool bHasPrebuiltGameBinaries,
	FString& OutMessage)
{
	if (bHasGameModule || bHasPrebuiltGameBinaries)
	{
		OutMessage.Reset();
		return true;
	}
	OutMessage = TEXT(
		"this is a Blueprint-only project and no prebuilt UnrealGame UERL binaries exist; "
		"packaging with an installed engine will fail at startup with 'UERLInterface could not be found'. "
		"Add any empty C++ class via Tools > New C++ Class, or run 'uerl deploy --project <dir> --init-cpp-target', "
		"so UAT links the plugin into the game target. "
		"scripts/package_plugin.py only distributes editor/static plugin libraries and does not replace a C++ Game Target");
	return false;
}

bool UERLPolicyEditorChecks::HasProjectCppGameTarget()
{
	if (FModuleManager::Get().ModuleExists(FApp::GetProjectName()))
	{
		return true;
	}
	if (const FProjectDescriptor* Project = IProjectManager::Get().GetCurrentProject())
	{
		if (Project->Modules.Num() > 0)
		{
			return true;
		}
	}
	const FString SourceDir = FPaths::Combine(FPaths::ProjectDir(), TEXT("Source"));
	TArray<FString> TargetFiles;
	IFileManager::Get().FindFiles(TargetFiles, *FPaths::Combine(SourceDir, TEXT("*.Target.cs")), true, false);
	for (const FString& FileName : TargetFiles)
	{
		if (!FileName.EndsWith(TEXT("Editor.Target.cs"), ESearchCase::IgnoreCase))
		{
			return true;
		}
	}
	return false;
}

bool UERLPolicyEditorChecks::HasPrebuiltGameBinaries(FString& OutFoundPath)
{
	const FString ProjectBinary = FPaths::Combine(
		FPaths::ProjectDir(), TEXT("Binaries"), TEXT("Win64"), TEXT("UnrealGame-UERLInterface.dll"));
	if (FPaths::FileExists(ProjectBinary))
	{
		OutFoundPath = ProjectBinary;
		return true;
	}
	const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("UERLEngine"));
	if (Plugin.IsValid())
	{
		const FString PluginBinary = FPaths::Combine(
			Plugin->GetBaseDir(), TEXT("Binaries"), TEXT("Win64"), TEXT("UnrealGame-UERLInterface.dll"));
		if (FPaths::FileExists(PluginBinary))
		{
			OutFoundPath = PluginBinary;
			return true;
		}
	}
	OutFoundPath.Reset();
	return false;
}

bool UERLPolicyEditorChecks::CheckNNEOrtRuntime(FString& OutMessage)
{
	const TSharedPtr<IPlugin> OrtPlugin = IPluginManager::Get().FindPlugin(TEXT("NNERuntimeORT"));
	if (!OrtPlugin.IsValid() || !OrtPlugin->IsEnabled())
	{
		OutMessage = TEXT(
			"NNERuntimeORT plugin is not enabled. Enable 'NNERuntimeORT' in Edit > Plugins (or the project .uproject) "
			"so UERLEngine can run ONNX policy inference.");
		return false;
	}
	OutMessage.Reset();
	return true;
}

EUERLPhysicsCompatibilityTier UERLPolicyEditorChecks::EvaluateAssetDeployPhysics(
	UWorld& World,
	const UUERLPolicyAsset& Asset,
	FString& OutDetail)
{
	OutDetail.Reset();
	FUERLPolicyArtifact Parsed;
	FString ParseError;
	if (!Asset.LoadArtifact(Parsed, ParseError))
	{
		OutDetail = ParseError;
		return EUERLPhysicsCompatibilityTier::Unsupported;
	}
	FUERLPhysicsSnapshot Snapshot;
	if (!BuildEditorPhysicsSnapshot(World, Snapshot))
	{
		OutDetail = TEXT("UPhysicsSettings is unavailable");
		return EUERLPhysicsCompatibilityTier::Unsupported;
	}
	const FUERLPhysicsGateReport Gate = CheckDeployPhysicsRequirements(Snapshot, Parsed.Timing(), true);
	if (Gate.Tier != EUERLPhysicsCompatibilityTier::Ready)
	{
		OutDetail = Gate.ToString();
	}
	return Gate.Tier;
}

int32 UERLPolicyEditorChecks::CollectArtifactIssues(TArray<FUERLProjectCheckIssue>& OutIssues)
{
	TArray<UUERLPolicyAsset*> PolicyAssets;
	CollectPolicyAssets(PolicyAssets);
	for (const UUERLPolicyAsset* Asset : PolicyAssets)
	{
		FString Error;
		if (!Asset->ValidateForDeployment(Error))
		{
			FUERLProjectCheckIssue& Issue = OutIssues.AddDefaulted_GetRef();
			Issue.Category = FName(TEXT("Artifact"));
			Issue.Message = FString::Printf(TEXT("%s: %s"), *Asset->GetPathName(), *Error);
		}
	}
	return OutIssues.Num();
}

int32 UERLPolicyEditorChecks::CollectDeployPhysicsIssues(UWorld& World, TArray<FUERLProjectCheckIssue>& OutIssues)
{
	TArray<UUERLPolicyAsset*> PolicyAssets;
	CollectPolicyAssets(PolicyAssets);
	if (PolicyAssets.IsEmpty())
	{
		return 0;
	}
	FUERLPhysicsSnapshot Snapshot;
	if (!BuildEditorPhysicsSnapshot(World, Snapshot))
	{
		FUERLProjectCheckIssue& Issue = OutIssues.AddDefaulted_GetRef();
		Issue.Category = FName(TEXT("DeployPhysics"));
		Issue.PhysicsTier = EUERLPhysicsCompatibilityTier::Unsupported;
		Issue.Message = TEXT("UPhysicsSettings is unavailable");
		return 1;
	}

	for (const UUERLPolicyAsset* Asset : PolicyAssets)
	{
		FUERLPolicyArtifact Parsed;
		FString Error;
		if (!Asset->LoadArtifact(Parsed, Error))
		{
			continue; // bytes issues are reported by CollectArtifactIssues
		}
		const FUERLPhysicsGateReport Gate = CheckDeployPhysicsRequirements(Snapshot, Parsed.Timing(), true);
		if (Gate.Tier == EUERLPhysicsCompatibilityTier::Ready)
		{
			continue;
		}
		FUERLProjectCheckIssue& Issue = OutIssues.AddDefaulted_GetRef();
		Issue.Category = FName(TEXT("DeployPhysics"));
		Issue.PhysicsTier = Gate.Tier;
		Issue.Message = FString::Printf(
			TEXT("[%s] %s: %s. Optional project tuning in Config/DefaultEngine.ini under [/Script/Engine.PhysicsSettings]: "
				"either Async Physics (bTickPhysicsAsync=True, AsyncFixedTimeStepSize <= artifact physics_dt) "
				"or Synchronous Substepping (bSubstepping=True, MaxSubstepDeltaTime <= artifact physics_dt, MaxSubsteps covering artifact DtMax). "
				"Policies still run in non-strict mode when tier is TimingWarning or InstabilityRisk."),
			FUERLPhysicsGateReport::TierToString(Gate.Tier),
			*Asset->GetPathName(),
			*Gate.ToString());
	}
	return OutIssues.Num();
}

bool UERLPolicyEditorChecks::ApplyRecommendedDeployPhysicsSettings(FString& OutSummary)
{
	UPhysicsSettings* Settings = GetMutableDefault<UPhysicsSettings>();
	if (!Settings)
	{
		OutSummary = TEXT("UPhysicsSettings is unavailable");
		return false;
	}

	double MinPhysicsDt = 0.005;
	double MaxDtMax = 0.035;
	double MinDtMin = 0.005;
	TArray<UUERLPolicyAsset*> PolicyAssets;
	CollectPolicyAssets(PolicyAssets);
	for (const UUERLPolicyAsset* Asset : PolicyAssets)
	{
		FUERLPolicyArtifact Parsed;
		FString Error;
		if (Asset && Asset->LoadArtifact(Parsed, Error))
		{
			const FUERLPolicyArtifactTiming& Timing = Parsed.Timing();
			if (Timing.PhysicsDt > 0.0)
			{
				MinPhysicsDt = FMath::Min(MinPhysicsDt, Timing.PhysicsDt);
				MaxDtMax = FMath::Max(MaxDtMax, Timing.DtMax());
				MinDtMin = FMath::Min(MinDtMin, Timing.DtMin());
			}
		}
	}

	const float TargetSubstepDelta = static_cast<float>(MinPhysicsDt);
	const int32 TargetMaxSubsteps = FMath::Max(7, FMath::CeilToInt(MaxDtMax / MinPhysicsDt));

	const FScopedTransaction Transaction(
		NSLOCTEXT("UERL", "ApplyDeployPhysicsSettings", "Apply UERL Recommended Physics Settings"));
	Settings->Modify();
	Settings->bTickPhysicsAsync = false;
	Settings->bSubstepping = true;
	Settings->bSubsteppingAsync = false;
	if (Settings->MaxSubstepDeltaTime <= 0.0f || Settings->MaxSubstepDeltaTime > TargetSubstepDelta)
	{
		Settings->MaxSubstepDeltaTime = TargetSubstepDelta;
	}
	const int32 EffectiveRequiredSubsteps = FMath::Max(
		TargetMaxSubsteps,
		FMath::CeilToInt(MaxDtMax / static_cast<double>(Settings->MaxSubstepDeltaTime)));
	if (Settings->MaxSubsteps < EffectiveRequiredSubsteps)
	{
		Settings->MaxSubsteps = EffectiveRequiredSubsteps;
	}
	if (Settings->MinPhysicsDeltaTime > MinDtMin)
	{
		Settings->MinPhysicsDeltaTime = 0.0f;
	}
	Settings->PostEditChange();
	Settings->TryUpdateDefaultConfigFile();
	OutSummary = FString::Printf(
		TEXT("Saved UPhysicsSettings: bTickPhysicsAsync=False, bSubstepping=True, MaxSubstepDeltaTime=%.4fs, MaxSubsteps=%d"),
		Settings->MaxSubstepDeltaTime,
		Settings->MaxSubsteps);
	return true;
}
