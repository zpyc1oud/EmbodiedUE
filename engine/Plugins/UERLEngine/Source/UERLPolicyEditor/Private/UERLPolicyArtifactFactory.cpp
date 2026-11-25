#include "UERLPolicyArtifactFactory.h"

#include "AssetRegistry/AssetRegistryModule.h"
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
}

UUERLPolicyArtifactFactory::UUERLPolicyArtifactFactory()
{
	SupportedClass = UUERLPolicyArtifactAsset::StaticClass();
	bEditorImport = true;
	bText = false;
	Formats.Add(TEXT("uerlpol;UERL policy artifact"));
}

bool UUERLPolicyArtifactFactory::FactoryCanImport(const FString& Filename)
{
	return FPaths::GetExtension(Filename, false).Equals(TEXT("uerlpol"), ESearchCase::IgnoreCase);
}

bool UUERLPolicyArtifactFactory::AutoMatchRobotMesh(UUERLPolicyArtifactAsset* Asset, FString& OutStatusMessage)
{
	OutStatusMessage.Reset();
	if (!Asset)
	{
		OutStatusMessage = TEXT("No policy asset supplied for RobotMesh matching.");
		return false;
	}
	FUERLPolicyArtifact Parsed;
	FString ParseError;
	if (!Asset->LoadArtifact(Parsed, ParseError))
	{
		OutStatusMessage = FString::Printf(TEXT("Cannot auto-match RobotMesh: %s"), *ParseError);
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
		if (!UUERLPolicyArtifactAsset::ValidateCandidateMesh(Parsed, Candidate, ValidateError))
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
				"Open the policy asset and assign RobotMesh manually."),
			*RobotIdStr);
		return false;
	}

	if (Matches.Num() == 1)
	{
		Asset->RobotMesh = Matches[0].Mesh;
		OutStatusMessage = FString::Printf(
			TEXT("Auto-bound RobotMesh '%s' to policy '%s'."),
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
		Asset->RobotMesh = Matches[0].Mesh;
		OutStatusMessage = FString::Printf(
			TEXT("Auto-bound best-matching RobotMesh '%s' to policy '%s'."),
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
		TEXT("Ambiguous RobotMesh match (%d candidates tied: %s). RobotMesh left unassigned; "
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
	UUERLPolicyArtifactAsset* Asset = NewObject<UUERLPolicyArtifactAsset>(InParent, InClass, InName, Flags);
	FString Error;
	if (!Asset->SetImportedBytes(Bytes, Error))
	{
		if (Warn)
		{
			Warn->Logf(ELogVerbosity::Error, TEXT("UERL policy artifact import failed: %s"), *Error);
		}
		Asset->MarkAsGarbage();
		return nullptr;
	}
#if WITH_EDITORONLY_DATA
	Asset->SourceFilePath = Filename;
#endif
	FString MatchStatus;
	if (AutoMatchRobotMesh(Asset, MatchStatus))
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
	UUERLPolicyArtifactAsset* Asset = Cast<UUERLPolicyArtifactAsset>(Obj);
#if WITH_EDITORONLY_DATA
	if (Asset && !Asset->SourceFilePath.IsEmpty() && FPaths::FileExists(Asset->SourceFilePath))
	{
		OutFilenames.Add(Asset->SourceFilePath);
		return true;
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
	if (UUERLPolicyArtifactAsset* Asset = Cast<UUERLPolicyArtifactAsset>(Obj))
	{
		if (NewReimportPaths.Num() > 0)
		{
			Asset->SourceFilePath = NewReimportPaths[0];
		}
	}
#else
	(void)Obj;
	(void)NewReimportPaths;
#endif
}

EReimportResult::Type FUERLPolicyArtifactReimportHandler::Reimport(UObject* Obj)
{
	UUERLPolicyArtifactAsset* Asset = Cast<UUERLPolicyArtifactAsset>(Obj);
#if WITH_EDITORONLY_DATA
	if (!Asset || Asset->SourceFilePath.IsEmpty())
	{
		return EReimportResult::Failed;
	}
	TArray<uint8> Bytes;
	if (!FFileHelper::LoadFileToArray(Bytes, *Asset->SourceFilePath))
	{
		return EReimportResult::Failed;
	}
	FString Error;
	if (!Asset->SetImportedBytes(Bytes, Error))
	{
		return EReimportResult::Failed;
	}
	if (Asset->RobotMesh)
	{
		FString MeshError;
		if (!Asset->ValidateRobotMesh(MeshError))
		{
			Asset->RobotMesh = nullptr;
			ShowEditorToast(
				FString::Printf(TEXT("Reimported '%s', cleared incompatible RobotMesh: %s"), *Asset->GetName(), *MeshError),
				SNotificationItem::CS_Fail);
		}
	}
	else
	{
		FString MatchStatus;
		if (UUERLPolicyArtifactFactory::AutoMatchRobotMesh(Asset, MatchStatus))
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
