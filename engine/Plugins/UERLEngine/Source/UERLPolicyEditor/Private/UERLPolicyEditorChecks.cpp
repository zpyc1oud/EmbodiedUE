#include "UERLPolicyEditorChecks.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PawnMovementComponent.h"
#include "HAL/FileManager.h"
#include "Interfaces/IPluginManager.h"
#include "Interfaces/IProjectManager.h"
#include "Misc/App.h"
#include "Misc/MessageDialog.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "ProjectDescriptor.h"
#include "ScopedTransaction.h"
#include "UERLPhysicalControlComponent.h"
#include "UERLPhysicsSnapshot.h"
#include "UERLPolicyAsset.h"
#include "UERLPolicyPhysicsGate.h"
#include "UERLRobotMovementComponent.h"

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

	struct FResolvedHostContext
	{
		const AActor* PlacedOwner = nullptr;
		const UClass* HostClass = nullptr;
		const AActor* DefaultActor = nullptr;
		const UBlueprint* Blueprint = nullptr;
		TArray<const UActorComponent*> AllComponents;
		const USceneComponent* EffectiveRoot = nullptr;
		bool bHasAnyExplicitHost = false;
	};

	void GatherBlueprintComponents(const UClass* HostClass, TArray<const UActorComponent*>& OutComponents)
	{
		TArray<const UClass*> ClassChain;
		for (const UClass* Cursor = HostClass; Cursor && Cursor->IsChildOf(AActor::StaticClass()); Cursor = Cursor->GetSuperClass())
		{
			ClassChain.Add(Cursor);
		}
		for (int32 Index = ClassChain.Num() - 1; Index >= 0; --Index)
		{
			if (const UBlueprintGeneratedClass* BPGC = Cast<UBlueprintGeneratedClass>(ClassChain[Index]))
			{
				if (const UBlueprint* BP = Cast<UBlueprint>(BPGC->ClassGeneratedBy))
				{
					if (const USimpleConstructionScript* SCS = BP->SimpleConstructionScript)
					{
						for (const USCS_Node* Node : SCS->GetAllNodes())
						{
							if (Node && Node->ComponentTemplate)
							{
								OutComponents.AddUnique(Node->ComponentTemplate);
							}
						}
					}
				}
			}
		}
		if (const AActor* CDO = HostClass ? Cast<AActor>(HostClass->GetDefaultObject(false)) : nullptr)
		{
			TInlineComponentArray<UActorComponent*> NativeComponents(CDO);
			for (const UActorComponent* Comp : NativeComponents)
			{
				if (Comp)
				{
					OutComponents.AddUnique(Comp);
				}
			}
		}
	}

	const USceneComponent* ResolveBlueprintRootTemplate(const UClass* HostClass)
	{
		// Check the most-derived CDO first so inherited native roots with Blueprint-overridden
		// properties (such as AUERLRobotPawn::RobotMesh->SkeletalMesh) are inspected directly.
		if (const AActor* DerivedCDO = HostClass ? Cast<AActor>(HostClass->GetDefaultObject(false)) : nullptr)
		{
			if (const USceneComponent* DerivedRoot = DerivedCDO->GetRootComponent())
			{
				return DerivedRoot;
			}
		}

		// For Blueprints inheriting Actor/Pawn with no native RootComponent, inspect SCS RootNodes.
		TArray<const UClass*> ClassChain;
		for (const UClass* Cursor = HostClass; Cursor && Cursor->IsChildOf(AActor::StaticClass()); Cursor = Cursor->GetSuperClass())
		{
			ClassChain.Add(Cursor);
		}

		for (int32 Index = ClassChain.Num() - 1; Index >= 0; --Index)
		{
			const UClass* ClassCursor = ClassChain[Index];
			if (const UBlueprintGeneratedClass* BPGC = Cast<UBlueprintGeneratedClass>(ClassCursor))
			{
				if (const UBlueprint* BP = Cast<UBlueprint>(BPGC->ClassGeneratedBy))
				{
					if (const USimpleConstructionScript* SCS = BP->SimpleConstructionScript)
					{
						const USCS_Node* DefaultRootNode = SCS->GetDefaultSceneRootNode();
						const USceneComponent* FoundNonDefaultRoot = nullptr;
						for (const USCS_Node* RootNode : SCS->GetRootNodes())
						{
							if (!RootNode || RootNode == DefaultRootNode)
							{
								continue;
							}
							if (const USceneComponent* SceneComp = Cast<USceneComponent>(RootNode->ComponentTemplate))
							{
								FoundNonDefaultRoot = SceneComp;
								break;
							}
						}
						if (FoundNonDefaultRoot)
						{
							return FoundNonDefaultRoot;
						}
						if (DefaultRootNode)
						{
							if (const USceneComponent* DefaultSceneComp = Cast<USceneComponent>(DefaultRootNode->ComponentTemplate))
							{
								return DefaultSceneComp;
							}
						}
					}
				}
			}
		}
		return nullptr;
	}

	FResolvedHostContext ResolveHostContext(const UActorComponent& Component)
	{
		FResolvedHostContext Context;
		if (const AActor* Owner = Component.GetOwner())
		{
			Context.PlacedOwner = Owner;
			Context.HostClass = Owner->GetClass();
			Context.DefaultActor = Cast<AActor>(Context.HostClass->GetDefaultObject(false));
			Context.EffectiveRoot = Owner->GetRootComponent();
			Context.bHasAnyExplicitHost = true;
			TInlineComponentArray<UActorComponent*> OwnerComps(Owner);
			for (const UActorComponent* Comp : OwnerComps)
			{
				if (Comp)
				{
					Context.AllComponents.Add(Comp);
				}
			}
			return Context;
		}

		const UObject* Outer = Component.GetOuter();
		if (const AActor* OuterActor = Cast<AActor>(Outer))
		{
			Context.HostClass = OuterActor->GetClass();
			Context.DefaultActor = OuterActor;
			Context.bHasAnyExplicitHost = true;
		}
		else if (const UClass* OuterClass = Cast<UClass>(Outer))
		{
			if (OuterClass->IsChildOf(AActor::StaticClass()))
			{
				Context.HostClass = OuterClass;
				Context.DefaultActor = Cast<AActor>(OuterClass->GetDefaultObject(false));
				Context.bHasAnyExplicitHost = true;
			}
		}
		else if (const USCS_Node* NodeOuter = Cast<USCS_Node>(Outer))
		{
			if (const USimpleConstructionScript* SCS = Cast<USimpleConstructionScript>(NodeOuter->GetOuter()))
			{
				Context.Blueprint = SCS->GetBlueprint();
				Context.HostClass = (Context.Blueprint && Context.Blueprint->GeneratedClass)
					? Context.Blueprint->GeneratedClass.Get()
					: (Context.Blueprint ? Context.Blueprint->ParentClass.Get() : nullptr);
				Context.DefaultActor = Context.HostClass
					? Cast<AActor>(Context.HostClass->GetDefaultObject(false))
					: nullptr;
				Context.bHasAnyExplicitHost = (Context.HostClass != nullptr || Context.Blueprint != nullptr);
			}
		}
		else if (const UBlueprint* DirectBP = Cast<UBlueprint>(Outer))
		{
			Context.Blueprint = DirectBP;
			Context.HostClass = DirectBP->GeneratedClass
				? DirectBP->GeneratedClass.Get()
				: DirectBP->ParentClass.Get();
			Context.DefaultActor = Context.HostClass
				? Cast<AActor>(Context.HostClass->GetDefaultObject(false))
				: nullptr;
			Context.bHasAnyExplicitHost = true;
		}

		if (const UBlueprintGeneratedClass* BPGC = Cast<UBlueprintGeneratedClass>(Context.HostClass))
		{
			Context.Blueprint = Cast<UBlueprint>(BPGC->ClassGeneratedBy);
		}
		if (Context.HostClass)
		{
			GatherBlueprintComponents(Context.HostClass, Context.AllComponents);
			Context.EffectiveRoot = ResolveBlueprintRootTemplate(Context.HostClass);
		}
		return Context;
	}

	struct FRecommendedPhysicsTarget
	{
		bool bTickPhysicsAsync = false;
		bool bSubstepping = true;
		bool bSubsteppingAsync = false;
		float MaxSubstepDeltaTime = 0.005f;
		int32 MaxSubsteps = 7;
		float MinPhysicsDeltaTime = 0.0f;
	};

	FRecommendedPhysicsTarget ComputeRecommendedPhysicsTarget(
		const UPhysicsSettings& CurrentSettings,
		const UUERLPolicyAsset* FocusedAsset)
	{
		double MinPhysicsDt = 0.005;
		double MaxDtMax = 0.035;
		double MinDtMin = 0.005;

		TArray<const UUERLPolicyAsset*> PolicyAssets;
		TArray<UUERLPolicyAsset*> RegistryAssets;
		CollectPolicyAssets(RegistryAssets);
		for (const UUERLPolicyAsset* Asset : RegistryAssets)
		{
			if (Asset)
			{
				PolicyAssets.AddUnique(Asset);
			}
		}
		if (FocusedAsset)
		{
			PolicyAssets.AddUnique(FocusedAsset);
		}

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

		FRecommendedPhysicsTarget Target;
		Target.MaxSubstepDeltaTime =
			(CurrentSettings.MaxSubstepDeltaTime <= 0.0f || CurrentSettings.MaxSubstepDeltaTime > TargetSubstepDelta)
			? TargetSubstepDelta
			: CurrentSettings.MaxSubstepDeltaTime;

		const int32 EffectiveRequiredSubsteps = FMath::Max(
			TargetMaxSubsteps,
			FMath::CeilToInt(MaxDtMax / static_cast<double>(Target.MaxSubstepDeltaTime)));
		Target.MaxSubsteps = FMath::Max(CurrentSettings.MaxSubsteps, EffectiveRequiredSubsteps);
		Target.MinPhysicsDeltaTime = (CurrentSettings.MinPhysicsDeltaTime > MinDtMin)
			? 0.0f
			: CurrentSettings.MinPhysicsDeltaTime;
		return Target;
	}
}

FString FUERLPhysicsSettingsDiff::FormatDialogMessage() const
{
	TArray<FString> Lines;
	Lines.Add(ProjectImpactWarning);
	Lines.Add(FString());
	Lines.Add(FString::Printf(TEXT("Target file: %s  (%s)"), *ConfigFilePath, *SectionName));
	for (const FUERLPhysicsSettingsDiffEntry& Entry : Entries)
	{
		Lines.Add(FString::Printf(TEXT("  %s: %s  ->  %s"), *Entry.Key, *Entry.CurrentValue, *Entry.ProposedValue));
	}
	Lines.Add(FString());
	Lines.Add(TEXT("Apply these project-wide physics changes now?"));
	return FString::Join(Lines, TEXT("\n"));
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
		"python scripts/dev.py build plugin only distributes editor/static plugin libraries and does not replace a C++ Game Target");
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

bool UERLPolicyEditorChecks::EvaluateMovementComponentHost(
	const UUERLRobotMovementComponent& Component,
	FUERLHostCompatibilityReport& OutReport)
{
	OutReport = FUERLHostCompatibilityReport();
	const FResolvedHostContext Context = ResolveHostContext(Component);
	if (!Context.bHasAnyExplicitHost)
	{
		return true;
	}

	const bool bHasCharacterMovement = Context.AllComponents.ContainsByPredicate([](const UActorComponent* Comp)
	{
		return Comp && Comp->IsA<UCharacterMovementComponent>();
	});
	const bool bIsCharacter = (Context.HostClass && Context.HostClass->IsChildOf(ACharacter::StaticClass()))
		|| bHasCharacterMovement;

	static const FString DualPathGuidance = TEXT(
		"Supported integration paths: (1) Subclass AUERLRobotPawn for an autonomous physical robot Pawn, "
		"or (2) use UUERLPhysicalControlComponent with TargetMesh for a local/attached mechanism while the host Actor keeps its own movement.");

	if (bIsCharacter)
	{
		OutReport.bCompatible = false;
		OutReport.bIsError = true;
		OutReport.Summary = TEXT(
			"[CONFLICT] UUERLRobotMovementComponent cannot coexist with ACharacter / UCharacterMovementComponent "
			"(Capsule root owns character locomotion).");
		OutReport.Guidance = DualPathGuidance;
		return false;
	}

	if (Context.HostClass && !Context.HostClass->IsChildOf(APawn::StaticClass()))
	{
		OutReport.bCompatible = false;
		OutReport.bIsError = true;
		OutReport.Summary = FString::Printf(
			TEXT("[CONFLICT] Host '%s' is not an APawn; UUERLRobotMovementComponent requires a Pawn with a USkeletalMeshComponent root."),
			*Context.HostClass->GetName());
		OutReport.Guidance = DualPathGuidance;
		return false;
	}

	const USkeletalMeshComponent* RootMesh = Cast<USkeletalMeshComponent>(Context.EffectiveRoot);
	if (!RootMesh)
	{
		const FString RootName = Context.EffectiveRoot ? Context.EffectiveRoot->GetClass()->GetName() : TEXT("none");
		OutReport.bCompatible = false;
		OutReport.bIsError = true;
		OutReport.Summary = FString::Printf(
			TEXT("[CONFLICT] Host RootComponent is '%s'; UUERLRobotMovementComponent requires a USkeletalMeshComponent root."),
			*RootName);
		OutReport.Guidance = DualPathGuidance;
		return false;
	}

	for (const UActorComponent* Comp : Context.AllComponents)
	{
		if (Comp && Comp != &Component && Comp->IsA<UPawnMovementComponent>())
		{
			OutReport.bCompatible = false;
			OutReport.bIsError = true;
			OutReport.Summary = FString::Printf(
				TEXT("[CONFLICT] Host already defines UPawnMovementComponent '%s'; keep only one movement component."),
				*Comp->GetName());
			OutReport.Guidance = DualPathGuidance;
			return false;
		}
	}

	if (Component.DefaultBehavior && Component.DefaultBehavior->TargetMesh
		&& RootMesh->GetSkeletalMeshAsset() != Component.DefaultBehavior->TargetMesh)
	{
		OutReport.bCompatible = false;
		OutReport.bIsError = true;
		OutReport.Summary = FString::Printf(
			TEXT("[CONFLICT] Root SkeletalMeshComponent '%s' uses '%s' instead of DefaultBehavior TargetMesh '%s'."),
			*RootMesh->GetName(),
			*GetPathNameSafe(RootMesh->GetSkeletalMeshAsset()),
			*Component.DefaultBehavior->TargetMesh->GetPathName());
		OutReport.Guidance = TEXT("Assign matching SkeletalMesh on RootComponent or update DefaultBehavior.");
		return false;
	}

	return true;
}

bool UERLPolicyEditorChecks::EvaluatePhysicalControlComponentHost(
	const UUERLPhysicalControlComponent& Component,
	FUERLHostCompatibilityReport& OutReport)
{
	OutReport = FUERLHostCompatibilityReport();
	const FResolvedHostContext Context = ResolveHostContext(Component);
	if (!Context.bHasAnyExplicitHost)
	{
		return true;
	}

	const USkeletalMesh* RequiredMesh = Component.PolicyAsset ? Component.PolicyAsset->TargetMesh.Get() : nullptr;
	if (Component.TargetMesh && RequiredMesh && Component.TargetMesh->GetSkeletalMeshAsset() != RequiredMesh)
	{
		OutReport.bCompatible = false;
		OutReport.bIsError = true;
		OutReport.Summary = FString::Printf(
			TEXT("[ERROR] TargetMesh '%s' uses SkeletalMesh '%s' instead of PolicyAsset TargetMesh '%s'."),
			*Component.TargetMesh->GetName(),
			*GetPathNameSafe(Component.TargetMesh->GetSkeletalMeshAsset()),
			*RequiredMesh->GetPathName());
		OutReport.Guidance = TEXT("Assign a matching SkeletalMeshComponent to TargetMesh or update PolicyAsset.");
		return false;
	}

	if (!Component.TargetMesh && RequiredMesh)
	{
		int32 MatchingCandidates = 0;
		for (const UActorComponent* Comp : Context.AllComponents)
		{
			if (const USkeletalMeshComponent* SkelComp = Cast<USkeletalMeshComponent>(Comp))
			{
				if (SkelComp->GetSkeletalMeshAsset() == RequiredMesh)
				{
					++MatchingCandidates;
				}
			}
		}
		if (MatchingCandidates == 0)
		{
			OutReport.bCompatible = false;
			OutReport.bIsError = (Context.PlacedOwner != nullptr);
			OutReport.Summary = FString::Printf(
				TEXT("[%s] Host has no SkeletalMeshComponent matching PolicyAsset TargetMesh '%s'."),
				OutReport.bIsError ? TEXT("ERROR") : TEXT("WARNING"),
				*RequiredMesh->GetPathName());
			OutReport.Guidance = TEXT("Add a SkeletalMeshComponent with the matching mesh or assign TargetMesh explicitly.");
			return false;
		}
		if (MatchingCandidates > 1)
		{
			OutReport.bCompatible = false;
			OutReport.bIsError = true;
			OutReport.Summary = TEXT("[ERROR] Host has multiple matching SkeletalMeshComponents; assign TargetMesh explicitly.");
			OutReport.Guidance = TEXT("Select the exact mechanism SkeletalMeshComponent in TargetMesh.");
			return false;
		}
	}

	const bool bIsCharacter = Context.HostClass && Context.HostClass->IsChildOf(ACharacter::StaticClass());
	if (bIsCharacter && Component.PolicyAsset && Component.PolicyAsset->Overview.bFloatingBase && RequiredMesh)
	{
		const ACharacter* CharActor = Context.PlacedOwner
			? Cast<ACharacter>(Context.PlacedOwner)
			: Cast<ACharacter>(Context.DefaultActor);
		const USkeletalMeshComponent* CharPrimaryMesh = CharActor ? CharActor->GetMesh() : nullptr;
		const bool bTargetsCharPrimaryMesh =
			(Component.TargetMesh != nullptr && Component.TargetMesh == CharPrimaryMesh)
			|| (Component.TargetMesh == nullptr && CharPrimaryMesh && CharPrimaryMesh->GetSkeletalMeshAsset() == RequiredMesh);
		if (bTargetsCharPrimaryMesh)
		{
			OutReport.bCompatible = false;
			OutReport.bIsError = false;
			OutReport.Summary = TEXT(
				"[WARNING] Floating-base policy targets ACharacter's primary Mesh, which can conflict with UCharacterMovementComponent.");
			OutReport.Guidance = TEXT(
				"Attach a dedicated mechanism SkeletalMeshComponent in TargetMesh, or use AUERLRobotPawn for full-body locomotion.");
			return false;
		}
	}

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

bool UERLPolicyEditorChecks::BuildRecommendedDeployPhysicsDiff(
	const UUERLPolicyAsset* FocusedAsset,
	FUERLPhysicsSettingsDiff& OutDiff)
{
	OutDiff = FUERLPhysicsSettingsDiff();
	OutDiff.ConfigFilePath = TEXT("Config/DefaultEngine.ini");
	OutDiff.SectionName = TEXT("[/Script/Engine.PhysicsSettings]");
	OutDiff.ProjectImpactWarning = TEXT(
		"Warning: this changes project-wide Chaos physics settings in Config/DefaultEngine.ini and affects "
		"all vehicles, ragdolls, rigid bodies, and characters across the entire project — not only UERL robots.");

	const UPhysicsSettings* Settings = UPhysicsSettings::Get();
	if (!Settings)
	{
		return false;
	}

	const FRecommendedPhysicsTarget Target = ComputeRecommendedPhysicsTarget(*Settings, FocusedAsset);
	auto AddIfDifferent = [&OutDiff](const TCHAR* Key, const FString& Current, const FString& Proposed)
	{
		if (Current != Proposed)
		{
			OutDiff.Entries.Add({ Key, Current, Proposed });
		}
	};

	AddIfDifferent(
		TEXT("bTickPhysicsAsync"),
		Settings->bTickPhysicsAsync ? TEXT("True") : TEXT("False"),
		Target.bTickPhysicsAsync ? TEXT("True") : TEXT("False"));
	AddIfDifferent(
		TEXT("bSubstepping"),
		Settings->bSubstepping ? TEXT("True") : TEXT("False"),
		Target.bSubstepping ? TEXT("True") : TEXT("False"));
	AddIfDifferent(
		TEXT("bSubsteppingAsync"),
		Settings->bSubsteppingAsync ? TEXT("True") : TEXT("False"),
		Target.bSubsteppingAsync ? TEXT("True") : TEXT("False"));
	if (!FMath::IsNearlyEqual(Settings->MaxSubstepDeltaTime, Target.MaxSubstepDeltaTime, 1e-6f))
	{
		OutDiff.Entries.Add({
			TEXT("MaxSubstepDeltaTime"),
			FString::Printf(TEXT("%.6f s"), Settings->MaxSubstepDeltaTime),
			FString::Printf(TEXT("%.6f s"), Target.MaxSubstepDeltaTime),
		});
	}
	if (Settings->MaxSubsteps != Target.MaxSubsteps)
	{
		OutDiff.Entries.Add({
			TEXT("MaxSubsteps"),
			FString::FromInt(Settings->MaxSubsteps),
			FString::FromInt(Target.MaxSubsteps),
		});
	}
	if (!FMath::IsNearlyEqual(Settings->MinPhysicsDeltaTime, Target.MinPhysicsDeltaTime, 1e-6f))
	{
		OutDiff.Entries.Add({
			TEXT("MinPhysicsDeltaTime"),
			FString::Printf(TEXT("%.6f s"), Settings->MinPhysicsDeltaTime),
			FString::Printf(TEXT("%.6f s"), Target.MinPhysicsDeltaTime),
		});
	}

	OutDiff.bHasChanges = !OutDiff.Entries.IsEmpty();
	return true;
}

bool UERLPolicyEditorChecks::ApplyRecommendedDeployPhysicsSettings(
	FString& OutSummary,
	const UUERLPolicyAsset* FocusedAsset)
{
	UPhysicsSettings* Settings = GetMutableDefault<UPhysicsSettings>();
	if (!Settings)
	{
		OutSummary = TEXT("UPhysicsSettings is unavailable");
		return false;
	}

	const FRecommendedPhysicsTarget Target = ComputeRecommendedPhysicsTarget(*Settings, FocusedAsset);

	const FScopedTransaction Transaction(
		NSLOCTEXT("UERL", "ApplyDeployPhysicsSettings", "Apply UERL Recommended Physics Settings"));
	Settings->Modify();
	Settings->bTickPhysicsAsync = Target.bTickPhysicsAsync;
	Settings->bSubstepping = Target.bSubstepping;
	Settings->bSubsteppingAsync = Target.bSubsteppingAsync;
	Settings->MaxSubstepDeltaTime = Target.MaxSubstepDeltaTime;
	Settings->MaxSubsteps = Target.MaxSubsteps;
	Settings->MinPhysicsDeltaTime = Target.MinPhysicsDeltaTime;
	Settings->PostEditChange();
	Settings->TryUpdateDefaultConfigFile();
	OutSummary = FString::Printf(
		TEXT("Saved Config/DefaultEngine.ini: bTickPhysicsAsync=False, bSubstepping=True, MaxSubstepDeltaTime=%.4fs, MaxSubsteps=%d"),
		Settings->MaxSubstepDeltaTime,
		Settings->MaxSubsteps);
	return true;
}

bool UERLPolicyEditorChecks::ConfirmAndApplyRecommendedDeployPhysicsSettings(
	const UUERLPolicyAsset* FocusedAsset,
	FString& OutSummary)
{
	FUERLPhysicsSettingsDiff Diff;
	if (!BuildRecommendedDeployPhysicsDiff(FocusedAsset, Diff))
	{
		OutSummary = TEXT("UPhysicsSettings is unavailable");
		return false;
	}
	if (!Diff.bHasChanges)
	{
		OutSummary = TEXT("Project physics settings already satisfy recommended UERL timing.");
		return true;
	}
	if (IsRunningCommandlet() || FApp::IsUnattended() || !FSlateApplication::IsInitialized())
	{
		OutSummary = TEXT("Interactive confirmation is required before modifying Config/DefaultEngine.ini.");
		return false;
	}

	const EAppReturnType::Type Choice = FMessageDialog::Open(
		EAppMsgCategory::Warning,
		EAppMsgType::YesNo,
		EAppReturnType::No,
		FText::FromString(Diff.FormatDialogMessage()),
		NSLOCTEXT("UERL", "ConfirmPhysicsDiffTitle", "Review Project-Wide Physics Settings Change"));
	if (Choice != EAppReturnType::Yes)
	{
		OutSummary = TEXT("Canceled: Config/DefaultEngine.ini was not modified.");
		return false;
	}

	return ApplyRecommendedDeployPhysicsSettings(OutSummary, FocusedAsset);
}
