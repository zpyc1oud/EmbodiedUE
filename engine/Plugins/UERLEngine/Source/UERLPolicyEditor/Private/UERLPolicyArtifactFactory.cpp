#include "UERLPolicyArtifactFactory.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "EditorFramework/AssetImportData.h"
#include "Engine/SkeletalMesh.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Notifications/NotificationManager.h"
#include "Misc/App.h"
#include "Misc/FeedbackContext.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "UERLTopologyReflector.h"
#include "Widgets/Notifications/SNotificationList.h"

namespace
{
	void ShowEditorToast(const FString& Message, SNotificationItem::ECompletionState State)
	{
		if (IsRunningCommandlet() || FApp::IsUnattended() || !FSlateApplication::IsInitialized())
		{
			return;
		}
		FNotificationInfo Info(FText::FromString(Message));
		Info.bFireAndForget = true;
		Info.ExpireDuration = State == SNotificationItem::CS_Success ? 5.0f : 8.0f;
		if (TSharedPtr<SNotificationItem> Item = FSlateNotificationManager::Get().AddNotification(Info))
		{
			Item->SetCompletionState(State);
		}
	}

	struct FScoredMeshCandidate
	{
		USkeletalMesh* Mesh = nullptr;
		int32 Score = 0;
	};

#if WITH_EDITORONLY_DATA
	UAssetImportData* EnsureAssetImportData(UUERLPolicyAsset* Asset)
	{
		if (!Asset)
		{
			return nullptr;
		}
		if (!Asset->AssetImportData)
		{
			Asset->AssetImportData = NewObject<UAssetImportData>(Asset, TEXT("AssetImportData"));
		}
		return Asset->AssetImportData;
	}
#endif
}

UUERLPolicyArtifactFactory::UUERLPolicyArtifactFactory()
{
	SupportedClass = UUERLPolicyAsset::StaticClass();
	bEditorImport = true;
	bText = false;
	Formats.Add(TEXT("uerlpol;UERL policy asset"));
}

bool UUERLPolicyArtifactFactory::FactoryCanImport(const FString& Filename)
{
	return FPaths::GetExtension(Filename, false).Equals(TEXT("uerlpol"), ESearchCase::IgnoreCase);
}

bool UUERLPolicyArtifactFactory::AutoMatchTargetMesh(UUERLPolicyAsset* Asset, FString& OutStatusMessage)
{
	OutStatusMessage.Reset();
	if (!Asset)
	{
		OutStatusMessage = TEXT("No policy asset supplied for TargetMesh matching.");
		return false;
	}
	FUERLPolicyArtifact Parsed;
	FString ParseError;
	if (!Asset->LoadArtifact(Parsed, ParseError))
	{
		OutStatusMessage = FString::Printf(TEXT("Cannot auto-match TargetMesh: %s"), *ParseError);
		return false;
	}

	FAssetRegistryModule& AssetRegistryModule =
		FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
	FARFilter Filter;
	Filter.ClassPaths.Add(USkeletalMesh::StaticClass()->GetClassPathName());
	Filter.PackagePaths.Add(FName(TEXT("/UERLEngine")));
	Filter.PackagePaths.Add(FName(TEXT("/Game")));
	Filter.bRecursivePaths = true;
	Filter.bRecursiveClasses = true;

	TArray<FAssetData> MeshAssets;
	AssetRegistryModule.Get().GetAssets(Filter, MeshAssets);

	const FString RobotIdStr = Parsed.RobotId().ToString();
	const int32 ExpectedActuatorCount = Parsed.RobotRuntime().Actuators.Num();
	TArray<FScoredMeshCandidate> Matches;
	for (const FAssetData& Data : MeshAssets)
	{
		FString PhysicsAssetTag;
		if (Data.GetTagValue(FName(TEXT("PhysicsAsset")), PhysicsAssetTag)
			&& (PhysicsAssetTag.IsEmpty() || PhysicsAssetTag == TEXT("None")))
		{
			continue;
		}
		USkeletalMesh* Candidate = Cast<USkeletalMesh>(Data.GetAsset());
		if (!Candidate)
		{
			continue;
		}
		FString ValidateError;
		if (!UUERLPolicyAsset::ValidateCandidateMesh(Parsed, Candidate, ValidateError))
		{
			continue;
		}

		int32 Score = 0;
		FUERLRobotTopology Topology;
		FString TopologyError;
		if (FUERLTopologyReflector::ReflectSkeletalMesh(Candidate, Topology, TopologyError)
			&& Topology.Joints.Num() == ExpectedActuatorCount)
		{
			Score += 2;
		}
		if (!RobotIdStr.IsEmpty() && Data.GetObjectPathString().Contains(RobotIdStr, ESearchCase::IgnoreCase))
		{
			Score += 1;
		}
		if (Data.PackagePath.ToString().StartsWith(TEXT("/UERLEngine/Samples/")))
		{
			Score += 1;
		}
		Matches.Add({ Candidate, Score });
	}

	if (Matches.IsEmpty())
	{
		OutStatusMessage = FString::Printf(
			TEXT("No SkeletalMesh under /UERLEngine or /Game matched all required joints/bodies for robot '%s'. "
				"Open the policy asset and assign TargetMesh manually."),
			*RobotIdStr);
		return false;
	}

	if (Matches.Num() == 1)
	{
		Asset->TargetMesh = Matches[0].Mesh;
		OutStatusMessage = FString::Printf(
			TEXT("Auto-bound TargetMesh '%s' to policy '%s'."),
			*Matches[0].Mesh->GetPathName(),
			*Asset->GetName());
		return true;
	}

	Matches.Sort([](const FScoredMeshCandidate& A, const FScoredMeshCandidate& B)
	{
		return A.Score > B.Score;
	});
	if (Matches[0].Score > Matches[1].Score)
	{
		Asset->TargetMesh = Matches[0].Mesh;
		OutStatusMessage = FString::Printf(
			TEXT("Auto-bound best-matching TargetMesh '%s' to policy '%s'."),
			*Matches[0].Mesh->GetPathName(),
			*Asset->GetName());
		return true;
	}

	TArray<FString> CandidateNames;
	for (const FScoredMeshCandidate& Candidate : Matches)
	{
		if (Candidate.Score == Matches[0].Score)
		{
			CandidateNames.Add(Candidate.Mesh->GetPathName());
		}
	}
	OutStatusMessage = FString::Printf(
		TEXT("Ambiguous TargetMesh match (%d candidates tied: %s). TargetMesh left unassigned; "
			"open the policy asset and pick the intended mesh."),
		CandidateNames.Num(),
		*FString::Join(CandidateNames, TEXT(", ")));
	return false;
}

UObject* UUERLPolicyArtifactFactory::FactoryCreateFile(
	UClass* InClass,
	UObject* InParent,
	FName InName,
	EObjectFlags Flags,
	const FString& Filename,
	const TCHAR* Parms,
	FFeedbackContext* Warn,
	bool& bOutOperationCanceled)
{
	(void)Parms;
	bOutOperationCanceled = false;
	TArray<uint8> Bytes;
	if (!FFileHelper::LoadFileToArray(Bytes, *Filename))
	{
		if (Warn)
		{
			Warn->Logf(ELogVerbosity::Error, TEXT("Could not read UERL policy artifact '%s'"), *Filename);
		}
		return nullptr;
	}
	UClass* AssetClass = (InClass && InClass->IsChildOf(UUERLPolicyAsset::StaticClass()))
		? InClass
		: UUERLPolicyAsset::StaticClass();
	UUERLPolicyAsset* Asset = NewObject<UUERLPolicyAsset>(InParent, AssetClass, InName, Flags);
	FString Error;
	if (!Asset->SetImportedBytes(Bytes, Error))
	{
		if (Warn)
		{
			Warn->Logf(ELogVerbosity::Error, TEXT("UERL policy asset import failed: %s"), *Error);
		}
		Asset->MarkAsGarbage();
		return nullptr;
	}
#if WITH_EDITORONLY_DATA
	if (UAssetImportData* ImportData = EnsureAssetImportData(Asset))
	{
		ImportData->Update(Filename);
	}
#endif
	FString MatchStatus;
	if (AutoMatchTargetMesh(Asset, MatchStatus))
	{
		ShowEditorToast(MatchStatus, SNotificationItem::CS_Success);
	}
	else if (!MatchStatus.IsEmpty())
	{
		if (Warn)
		{
			Warn->Logf(ELogVerbosity::Warning, TEXT("%s"), *MatchStatus);
		}
		ShowEditorToast(MatchStatus, SNotificationItem::CS_Fail);
	}
	return Asset;
}

bool FUERLPolicyArtifactReimportHandler::CanReimport(UObject* Obj, TArray<FString>& OutFilenames)
{
	UUERLPolicyAsset* Asset = Cast<UUERLPolicyAsset>(Obj);
#if WITH_EDITORONLY_DATA
	if (Asset && Asset->AssetImportData)
	{
		const FString SourcePath = Asset->AssetImportData->GetFirstFilename();
		if (!SourcePath.IsEmpty() && FPaths::FileExists(SourcePath))
		{
			OutFilenames.Add(SourcePath);
			return true;
		}
	}
#else
	(void)Asset;
#endif
	return false;
}

void FUERLPolicyArtifactReimportHandler::SetReimportPaths(
	UObject* Obj,
	const TArray<FString>& NewReimportPaths)
{
#if WITH_EDITORONLY_DATA
	if (UUERLPolicyAsset* Asset = Cast<UUERLPolicyAsset>(Obj))
	{
		if (NewReimportPaths.Num() > 0)
		{
			if (UAssetImportData* ImportData = EnsureAssetImportData(Asset))
			{
				ImportData->UpdateFilenameOnly(NewReimportPaths[0]);
			}
		}
	}
#else
	(void)Obj;
	(void)NewReimportPaths;
#endif
}

EReimportResult::Type FUERLPolicyArtifactReimportHandler::Reimport(UObject* Obj)
{
	UUERLPolicyAsset* Asset = Cast<UUERLPolicyAsset>(Obj);
#if WITH_EDITORONLY_DATA
	if (!Asset || !Asset->AssetImportData)
	{
		return EReimportResult::Failed;
	}
	const FString SourcePath = Asset->AssetImportData->GetFirstFilename();
	if (SourcePath.IsEmpty())
	{
		return EReimportResult::Failed;
	}
	TArray<uint8> Bytes;
	if (!FFileHelper::LoadFileToArray(Bytes, *SourcePath))
	{
		return EReimportResult::Failed;
	}
	FString Error;
	if (!Asset->SetImportedBytes(Bytes, Error))
	{
		return EReimportResult::Failed;
	}
	Asset->AssetImportData->Update(SourcePath);
	if (Asset->TargetMesh)
	{
		FString MeshError;
		if (!Asset->ValidateTargetMesh(MeshError))
		{
			Asset->TargetMesh = nullptr;
			ShowEditorToast(
				FString::Printf(TEXT("Reimported '%s', cleared incompatible TargetMesh: %s"), *Asset->GetName(), *MeshError),
				SNotificationItem::CS_Fail);
		}
	}
	else
	{
		FString MatchStatus;
		if (UUERLPolicyArtifactFactory::AutoMatchTargetMesh(Asset, MatchStatus))
		{
			ShowEditorToast(MatchStatus, SNotificationItem::CS_Success);
		}
	}
	Asset->MarkPackageDirty();
	return EReimportResult::Succeeded;
#else
	(void)Asset;
	return EReimportResult::Failed;
#endif
}
