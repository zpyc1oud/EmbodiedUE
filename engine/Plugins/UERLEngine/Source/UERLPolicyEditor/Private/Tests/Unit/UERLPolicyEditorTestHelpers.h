#pragma once

#include "Misc/AutomationTest.h"

#include "Animation/SkeletalMeshActor.h"
#include "AssetDefinition.h"
#include "AssetDefinitionRegistry.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "EdGraphSchema_K2.h"
#include "Editor.h"
#include "EditorFramework/AssetImportData.h"
#include "Engine/Blueprint.h"
#include "Engine/Engine.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "Factories/Factory.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/Pawn.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "IDetailTreeNode.h"
#include "IDetailsView.h"
#include "IPropertyRowGenerator.h"
#include "K2Node_CallFunction.h"
#include "K2Node_MakeArray.h"
#include "Kismet2/CompilerResultsLog.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Layout/Children.h"
#include "Misc/App.h"
#include "Misc/DataValidation.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "PhysicsEngine/BodySetup.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "PreviewScene.h"
#include "PropertyEditorModule.h"
#include "PropertyHandle.h"
#include "PropertyPath.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "StaticMeshCompiler.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "UERLPhysicalControlComponent.h"
#include "UERLPolicyArtifactFactory.h"
#include "UERLPolicyAsset.h"
#include "UERLPolicyBehaviorVerifier.h"
#include "UERLPolicyBlueprintValidator.h"
#include "UERLPolicyEditorChecks.h"
#include "UERLPolicyEditorSubsystem.h"
#include "UERLRobotMovementComponent.h"
#include "UERLRobotPawn.h"
#include "Widgets/Text/STextBlock.h"


#if WITH_DEV_AUTOMATION_TESTS

namespace UERLPolicyEditorTest
{
	inline bool ResolveEditorArtifact(FString& OutPath)
	{
		const TArray<FString> Candidates = {
			FPaths::ConvertRelativePathToFull(FPaths::Combine(
				FPaths::ProjectDir(), TEXT(".."), TEXT("tests"), TEXT("parity"), TEXT("cases"), TEXT("controller"),
				TEXT("cartpole_controller.uerlpol"))),
			FPaths::ConvertRelativePathToFull(FPaths::Combine(
				FPaths::ProjectDir(), TEXT("tests"), TEXT("parity"), TEXT("cases"), TEXT("controller"),
				TEXT("cartpole_controller.uerlpol"))),
		};
		for (const FString& Candidate : Candidates)
		{
			if (FPaths::FileExists(Candidate))
			{
				OutPath = Candidate;
				return true;
			}
		}
		return false;
	}

	inline bool ResolveParityArtifact(const TCHAR* SubDir, const TCHAR* FileName, FString& OutPath)
	{
		const TArray<FString> Candidates = {
			FPaths::ConvertRelativePathToFull(FPaths::Combine(
				FPaths::ProjectDir(), TEXT(".."), TEXT("tests"), TEXT("parity"), TEXT("cases"), SubDir, FileName)),
			FPaths::ConvertRelativePathToFull(FPaths::Combine(
				FPaths::ProjectDir(), TEXT("tests"), TEXT("parity"), TEXT("cases"), SubDir, FileName)),
		};
		for (const FString& Candidate : Candidates)
		{
			if (FPaths::FileExists(Candidate))
			{
				OutPath = Candidate;
				return true;
			}
		}
		return false;
	}

	inline bool RewriteArtifactControlInterfaceJson(
		const TArray<uint8>& Original,
		TFunctionRef<void(const TSharedRef<FJsonObject>& Root)> MutateRoot,
		TArray<uint8>& OutBytes)
	{
		if (Original.Num() < 16)
		{
			return false;
		}
		uint32 OriginalJsonLen = 0;
		FMemory::Memcpy(&OriginalJsonLen, Original.GetData() + 12, sizeof(OriginalJsonLen));
		const int64 OnnxOffset = 16ll + OriginalJsonLen;
		if (OnnxOffset + 8 > Original.Num())
		{
			return false;
		}
		const FUTF8ToTCHAR Converted(
			reinterpret_cast<const ANSICHAR*>(Original.GetData() + 16),
			static_cast<int32>(OriginalJsonLen));
		const FString JsonText(Converted.Length(), Converted.Get());
		TSharedPtr<FJsonObject> Root;
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonText);
		if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid())
		{
			return false;
		}
		MutateRoot(Root.ToSharedRef());

		FString RewrittenText;
		const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
			TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&RewrittenText);
		if (!FJsonSerializer::Serialize(Root.ToSharedRef(), Writer))
		{
			return false;
		}
		const FTCHARToUTF8 Utf8(*RewrittenText);
		const uint32 NewJsonLen = static_cast<uint32>(Utf8.Length());
		OutBytes.Reset(16 + static_cast<int32>(NewJsonLen) + (Original.Num() - static_cast<int32>(OnnxOffset)));
		OutBytes.Append(Original.GetData(), 12);
		OutBytes.Append(reinterpret_cast<const uint8*>(&NewJsonLen), sizeof(NewJsonLen));
		OutBytes.Append(reinterpret_cast<const uint8*>(Utf8.Get()), static_cast<int32>(NewJsonLen));
		OutBytes.Append(Original.GetData() + OnnxOffset, Original.Num() - static_cast<int32>(OnnxOffset));
		return true;
	}

	inline bool DetailsShowsProperty(const IDetailsView& View, FName PropertyName)
	{
		return View.GetPropertiesInOrderDisplayed().ContainsByPredicate([PropertyName](const FPropertyPath& Path)
		{
			const FProperty* Property = Path.IsValid() ? Path.GetLeafMostProperty().Property.Get() : nullptr;
			return Property && Property->GetFName() == PropertyName;
		});
	}

	inline void AppendVisibleSlateText(const TSharedPtr<SWidget>& Widget, TArray<FString>& OutText)
	{
		if (!Widget || !Widget->GetVisibility().IsVisible())
		{
			return;
		}
		if (Widget->GetType() == FName(TEXT("STextBlock")))
		{
			OutText.Add(StaticCastSharedPtr<STextBlock>(Widget)->GetText().ToString());
		}
		FChildren* Children = Widget->GetChildren();
		for (int32 Index = 0; Index < Children->Num(); ++Index)
		{
			AppendVisibleSlateText(Children->GetChildAt(Index), OutText);
		}
	}

	inline void AppendCustomRowText(const TArray<TSharedRef<IDetailTreeNode>>& Nodes, TArray<FString>& OutText)
	{
		for (const TSharedRef<IDetailTreeNode>& Node : Nodes)
		{
			if (Node->GetNodeType() == EDetailNodeType::Item && !Node->CreatePropertyHandle())
			{
				const FNodeWidgets Widgets = Node->CreateNodeWidgets();
				AppendVisibleSlateText(Widgets.WholeRowWidget, OutText);
				AppendVisibleSlateText(Widgets.NameWidget, OutText);
				AppendVisibleSlateText(Widgets.ValueWidget, OutText);
			}
			TArray<TSharedRef<IDetailTreeNode>> Children;
			Node->GetChildren(Children);
			AppendCustomRowText(Children, OutText);
		}
	}

	inline FString ReadCustomDetailsText(const IPropertyRowGenerator& Rows)
	{
		TArray<FString> Text;
		AppendCustomRowText(Rows.GetRootTreeNodes(), Text);
		return FString::Join(Text, TEXT("\n"));
	}

	inline FString ReadCustomDetailsText(FPropertyEditorModule& PropertyEditor, UObject* Object)
	{
		const TSharedRef<IPropertyRowGenerator> Rows = PropertyEditor.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
		Rows->SetObjects({ Object });
		return ReadCustomDetailsText(*Rows);
	}

	inline TSharedPtr<IPropertyHandle> FindDetailsProperty(
		const TArray<TSharedRef<IDetailTreeNode>>& Nodes, FName PropertyName)
	{
		for (const TSharedRef<IDetailTreeNode>& Node : Nodes)
		{
			if (Node->GetNodeType() == EDetailNodeType::Item && Node->GetNodeName() == PropertyName)
			{
				return Node->CreatePropertyHandle();
			}
			TArray<TSharedRef<IDetailTreeNode>> Children;
			Node->GetChildren(Children);
			if (TSharedPtr<IPropertyHandle> Property = FindDetailsProperty(Children, PropertyName))
			{
				return Property;
			}
		}
		return nullptr;
	}

	inline UUERLPolicyAsset* LoadShippedPolicyForDetails()
	{
		return LoadObject<UUERLPolicyAsset>(nullptr,
			TEXT("/UERLEngine/Samples/PhantomX/DA_PhantomX_FlatWalk.DA_PhantomX_FlatWalk"));
	}
}

#endif
