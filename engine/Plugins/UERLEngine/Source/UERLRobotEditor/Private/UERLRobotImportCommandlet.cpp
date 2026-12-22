#include "UERLRobotImportCommandlet.h"

#include "Animation/Skeleton.h"
#include "AssetCompilingManager.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "CompGeom/ConvexDecomposition3.h"
#include "Components/SkeletalMeshComponent.h"
#include "Dom/JsonObject.h"
#include "Engine/SkeletalMesh.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionVertexColor.h"
#include "MeshDescription.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Modules/ModuleManager.h"
#include "PhysicsAssetUtils.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/PhysicsConstraintTemplate.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "PreviewScene.h"
#include "Serialization/JsonSerializer.h"
#include "SkeletalMeshAttributes.h"
#include "StaticToSkeletalMeshConverter.h"
#include "UERLPhysicsSnapshot.h"
#include "UObject/SavePackage.h"

IMPLEMENT_MODULE(FDefaultModuleImpl, UERLRobotEditor)
DEFINE_LOG_CATEGORY_STATIC(LogUERLRobotImport, Log, All);

namespace
{
	using FJsonArray = TArray<TSharedPtr<FJsonValue>>;

	FVector Vector(const FJsonArray& Values)
	{
		return FVector(Values[0]->AsNumber(), Values[1]->AsNumber(), Values[2]->AsNumber());
	}

	FVector Vector(const FJsonObject& Json, const TCHAR* Name)
	{
		return Vector(Json.GetArrayField(Name));
	}

	FQuat Quat(const FJsonObject& Json, const TCHAR* Name)
	{
		const FJsonArray& Values = Json.GetArrayField(Name);
		return FQuat(Values[0]->AsNumber(), Values[1]->AsNumber(), Values[2]->AsNumber(), Values[3]->AsNumber()).GetNormalized();
	}

	const FJsonObject* JointOf(const FJsonObject& Body)
	{
		const TSharedPtr<FJsonObject>* Joint = nullptr;
		return Body.TryGetObjectField(TEXT("joint"), Joint) && Joint ? Joint->Get() : nullptr;
	}

	FName NameOf(const FJsonObject& Json)
	{
		return FName(*Json.GetStringField(TEXT("name")));
	}

	FTransform PoseOf(const FJsonObject& Body)
	{
		return FTransform(Quat(Body, TEXT("rotation")), Vector(Body, TEXT("position")));
	}

	FTransform FrameOf(const FJsonObject& Frame)
	{
		const FQuat Rotation(FRotationMatrix::MakeFromXY(Vector(Frame, TEXT("x")), Vector(Frame, TEXT("y"))));
		return FTransform(Rotation, Vector(Frame, TEXT("position")));
	}

	template<class T> T* NewAsset(const FString& PackagePath)
	{
		return NewObject<T>(CreatePackage(*PackagePath), FName(*FPackageName::GetShortName(PackagePath)),
			RF_Public | RF_Standalone);
	}

	bool SaveAsset(UObject& Asset)
	{
		FAssetRegistryModule::AssetCreated(&Asset);
		UPackage* Package = Asset.GetOutermost();
		Package->MarkPackageDirty();
		FSavePackageArgs Args;
		Args.TopLevelFlags = RF_Public | RF_Standalone;
		const FString File = FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
		return UPackage::SavePackage(Package, &Asset, *File, Args);
	}

	UMaterial* BuildDisplayMaterial(const FString& Path)
	{
		UMaterial* Material = NewAsset<UMaterial>(Path);
		UMaterialExpressionVertexColor* Color = NewObject<UMaterialExpressionVertexColor>(Material);
		Material->GetExpressionCollection().AddExpression(Color);
		Material->GetEditorOnlyData()->BaseColor.Connect(0, Color);
		Material->PostEditChange();
		return Material;
	}

	bool BuildSkin(USkeletalMesh& Mesh, const FJsonArray& Bodies, const FJsonArray& Visuals, UMaterial& Material)
	{
		FReferenceSkeleton Bones;
		FMeshDescription Description;
		FSkeletalMeshAttributes Attributes(Description);
		Attributes.Register();
		int32 VertexCount = 0;
		int32 FaceCount = 0;
		for (const TSharedPtr<FJsonValue>& Item : Visuals)
		{
			VertexCount += Item->AsObject()->GetArrayField(TEXT("points")).Num();
			FaceCount += Item->AsObject()->GetArrayField(TEXT("faces")).Num();
		}
		UE_LOG(LogUERLRobotImport, Display, TEXT("[USD] assembling %d visual vertices and %d triangles"), VertexCount, FaceCount);
		Description.ReserveNewVertices(VertexCount);
		Description.ReserveNewVertexInstances(FaceCount * 3);
		Description.ReserveNewTriangles(FaceCount);
		Description.ReserveNewPolygons(FaceCount);
		Description.ReserveNewEdges(FaceCount * 3);
		auto Positions = Attributes.GetVertexPositions();
		auto Colors = Attributes.GetVertexInstanceColors();
		auto UVs = Attributes.GetVertexInstanceUVs();
		auto Normals = Attributes.GetVertexInstanceNormals();
		auto Tangents = Attributes.GetVertexInstanceTangents();
		auto Signs = Attributes.GetVertexInstanceBinormalSigns();
		UVs.SetNumChannels(1);
		auto Weights = Attributes.GetVertexSkinWeights();
		const FPolygonGroupID Group = Description.CreatePolygonGroup();
		Attributes.GetPolygonGroupMaterialSlotNames()[Group] = TEXT("USDDisplay");
		{
			FReferenceSkeletonModifier Modifier(Bones, nullptr);
			for (const TSharedPtr<FJsonValue>& Item : Bodies)
			{
				const FJsonObject& Body = *Item->AsObject();
				const FJsonObject* Joint = JointOf(Body);
				const int32 Parent = Joint ? Joint->GetIntegerField(TEXT("parent")) : INDEX_NONE;
				const FTransform Pose = Parent == INDEX_NONE ? PoseOf(Body)
					: PoseOf(Body).GetRelativeTransform(PoseOf(*Bodies[Parent]->AsObject()));
				const FName Name = NameOf(Body);
				Modifier.Add(FMeshBoneInfo(Name, Name.ToString(), Parent), Pose);
				const FBoneID Bone = Attributes.CreateBone();
				Attributes.GetBoneNames().Set(Bone, Name);
				Attributes.GetBoneParentIndices().Set(Bone, Parent);
				Attributes.GetBonePoses().Set(Bone, Pose);
			}
		}
		for (const TSharedPtr<FJsonValue>& Item : Visuals)
		{
			const FJsonObject& Visual = *Item->AsObject();
			const int32 Body = Visual.GetIntegerField(TEXT("body"));
			const FVector Tint = Vector(Visual, TEXT("color"));
			const auto Binding = UE::AnimationCore::FBoneWeights::Create(
				{UE::AnimationCore::FBoneWeight(static_cast<FBoneIndexType>(Body), 1.0f)});
			TArray<FVertexID> Vertices;
			for (const TSharedPtr<FJsonValue>& Point : Visual.GetArrayField(TEXT("points")))
			{
				const FVertexID Vertex = Description.CreateVertex();
				Vertices.Add(Vertex);
				Positions[Vertex] = FVector3f(Vector(Point->AsArray()));
				Weights.Set(Vertex, Binding);
			}
			for (const TSharedPtr<FJsonValue>& Face : Visual.GetArrayField(TEXT("faces")))
			{
				const FJsonArray& Corners = Face->AsArray();
				const int32 A = static_cast<int32>(Corners[0]->AsNumber());
				const int32 B = static_cast<int32>(Corners[1]->AsNumber());
				const int32 C = static_cast<int32>(Corners[2]->AsNumber());
				if (!Vertices.IsValidIndex(A) || !Vertices.IsValidIndex(B) || !Vertices.IsValidIndex(C))
				{
					return false;
				}
				const FVector3f Edge = Positions[Vertices[B]] - Positions[Vertices[A]];
				const FVector3f Normal = FVector3f::CrossProduct(Positions[Vertices[C]] - Positions[Vertices[A]], Edge).GetSafeNormal();
				if (Normal.IsNearlyZero()) { continue; }
				const FVector3f Tangent = Edge.GetSafeNormal();
				TArray<FVertexInstanceID, TInlineAllocator<3>> Triangle;
				for (const int32 Index : {A, B, C})
				{
					const FVertexInstanceID Instance = Description.CreateVertexInstance(Vertices[Index]);
					Triangle.Add(Instance);
					Colors[Instance] = FVector4f(Tint.X, Tint.Y, Tint.Z, 1.0f);
					UVs.Set(Instance, 0, FVector2f::ZeroVector);
					Normals[Instance] = Normal;
					Tangents[Instance] = Tangent;
					Signs[Instance] = 1.0f;
				}
				Description.CreateTriangle(Group, Triangle);
			}
		}
		const TArray<FSkeletalMaterial> Materials = {
			FSkeletalMaterial(&Material, true, false, TEXT("USDDisplay"), TEXT("USDDisplay"))};
		FStaticToSkeletalMeshConverter::FInitializationParams Params;
		Params.Materials = Materials;
		Params.bRecomputeTangents = false;
		const FMeshDescription* LOD = &Description;
		UE_LOG(LogUERLRobotImport, Display, TEXT("[USD] building native Skeletal Mesh LOD"));
		return FStaticToSkeletalMeshConverter::InitializeSkeletalMeshFromMeshDescriptions(
			&Mesh, MakeArrayView(&LOD, 1), Bones, Params);
	}

	bool AddMassShape(USkeletalBodySetup& Setup, const FJsonObject& Body, bool bSimShapeForMassOnly)
	{
		const FJsonArray* InertiaValues = nullptr;
		const FJsonArray* Center = nullptr;
		double Mass = 0.0;
		if (!Body.TryGetNumberField(TEXT("mass"), Mass) || Mass <= 0.0) { return false; }
		Setup.DefaultInstance.SetMassOverride(Mass, true);
		if (!Body.TryGetArrayField(TEXT("inertia"), InertiaValues) || !Body.TryGetArrayField(TEXT("center"), Center))
		{
			return false;
		}
		const FVector Inertia = Vector(*InertiaValues);
		const FVector Squares = (FVector(Inertia.X + Inertia.Y + Inertia.Z) - Inertia * 2.0) * (6.0 / Mass);
		if (Squares.GetMin() <= 0.0) { return false; }
		FKBoxElem Box;
		Box.X = FMath::Sqrt(Squares.X);
		Box.Y = FMath::Sqrt(Squares.Y);
		Box.Z = FMath::Sqrt(Squares.Z);
		Box.Center = Vector(*Center);
		Box.Rotation = Quat(Body, TEXT("principal")).Rotator();
		Box.SetName(TEXT("USD_AuthoredInertia"));
		Box.SetCollisionEnabled(bSimShapeForMassOnly ? ECollisionEnabled::PhysicsOnly : ECollisionEnabled::NoCollision);
		Setup.AggGeom.BoxElems.Add(Box);
		return true;
	}

	bool AddCollisionShapes(USkeletalBodySetup& Setup, const FJsonObject& Collider, bool bContributeToMass)
	{
		const FName Source(*Collider.GetStringField(TEXT("source")));
		const FString Mode = Collider.GetStringField(TEXT("mode"));
		if (Mode == TEXT("box"))
		{
			const FVector Size = Vector(Collider, TEXT("size"));
			if (Size.GetMin() <= 0.0) { return false; }
			FKBoxElem Box;
			Box.Center = Vector(Collider, TEXT("center"));
			Box.Rotation = FRotationMatrix::MakeFromXY(Vector(Collider, TEXT("x")), Vector(Collider, TEXT("y"))).Rotator();
			Box.X = Size.X;
			Box.Y = Size.Y;
			Box.Z = Size.Z;
			Box.SetName(Source);
			Box.SetContributeToMass(bContributeToMass);
			Setup.AggGeom.BoxElems.Add(Box);
			return true;
		}
		if (Mode == TEXT("sphere"))
		{
			FKSphereElem Sphere;
			Sphere.Radius = Collider.GetNumberField(TEXT("radius"));
			if (Sphere.Radius <= 0.0f) { return false; }
			Sphere.Center = Vector(Collider, TEXT("center"));
			Sphere.SetName(Source);
			Sphere.SetContributeToMass(bContributeToMass);
			Setup.AggGeom.SphereElems.Add(Sphere);
			return true;
		}
		if (Mode == TEXT("capsule"))
		{
			FKSphylElem Capsule;
			Capsule.Center = Vector(Collider, TEXT("center"));
			Capsule.Radius = Collider.GetNumberField(TEXT("radius"));
			Capsule.Length = Collider.GetNumberField(TEXT("length"));
			if (Capsule.Radius <= 0.0f || Capsule.Length < 0.0f) { return false; }
			Capsule.Rotation = FQuat::FindBetweenNormals(FVector::UpVector, Vector(Collider, TEXT("axis"))).Rotator();
			Capsule.SetName(Source);
			Capsule.SetContributeToMass(bContributeToMass);
			Setup.AggGeom.SphylElems.Add(Capsule);
			return true;
		}

		const auto AddHull = [&](TArray<FVector>&& Vertices)
		{
			if (Vertices.Num() < 4) { return false; }
			FKConvexElem Convex;
			Convex.VertexData = MoveTemp(Vertices);
			Convex.UpdateElemBox();
			Convex.SetName(Source);
			Convex.SetContributeToMass(bContributeToMass);
			Setup.AggGeom.ConvexElems.Add(MoveTemp(Convex));
			return true;
		};
		const auto ReadPoints = [](const FJsonArray& Values)
		{
			TArray<FVector> Points;
			for (const TSharedPtr<FJsonValue>& Point : Values) { Points.Add(Vector(Point->AsArray())); }
			return Points;
		};
		if (Mode == TEXT("physx_hulls"))
		{
			const FJsonArray& Hulls = Collider.GetArrayField(TEXT("hulls"));
			for (const TSharedPtr<FJsonValue>& Hull : Hulls)
			{
				if (!AddHull(ReadPoints(Hull->AsArray()))) { return false; }
			}
			UE_LOG(LogUERLRobotImport, Display, TEXT("[USD] collider=%s physx_hulls=%d"), *Source.ToString(), Hulls.Num());
			return !Hulls.IsEmpty();
		}
		TArray<FVector> Points = ReadPoints(Collider.GetArrayField(TEXT("points")));
		if (Mode == TEXT("hull")) { return AddHull(MoveTemp(Points)); }
		if (Mode != TEXT("decomposition") || Points.Num() < 4) { return false; }

		TArray<FVector3f> Vertices;
		Vertices.Reserve(Points.Num());
		for (const FVector& Point : Points) { Vertices.Emplace(Point); }
		TArray<FIntVector> Triangles;
		for (const TSharedPtr<FJsonValue>& Face : Collider.GetArrayField(TEXT("faces")))
		{
			const FJsonArray& Indices = Face->AsArray();
			const FIntVector Triangle(Indices[0]->AsNumber(), Indices[1]->AsNumber(), Indices[2]->AsNumber());
			if (!Vertices.IsValidIndex(Triangle.X) || !Vertices.IsValidIndex(Triangle.Y) || !Vertices.IsValidIndex(Triangle.Z))
			{
				return false;
			}
			Triangles.Add(Triangle);
		}
		if (Triangles.IsEmpty()) { return false; }
		UE::Geometry::FConvexDecomposition3 Decomposition;
		Decomposition.InitializeFromIndexMesh(Vertices, Triangles, true);
		Decomposition.bTreatAsSolid = Decomposition.IsInputSolid();
		Decomposition.Compute(1, 8, 0.1, 0.0, 16);
		for (int32 Index = 0; Index < Decomposition.NumHulls(); ++Index)
		{
			const TArray<FVector> VerticesById = Decomposition.GetVertices<double>(Index);
			TSet<int32> HullVertexIds;
			for (const UE::Geometry::FIndex3i& Triangle : Decomposition.GetTriangles(Index))
			{
				HullVertexIds.Add(Triangle.A);
				HullVertexIds.Add(Triangle.B);
				HullVertexIds.Add(Triangle.C);
			}
			TArray<FVector> HullVertices;
			for (int32 HullVertexId : HullVertexIds) { HullVertices.Add(VerticesById[HullVertexId]); }
			if (!AddHull(MoveTemp(HullVertices))) { return false; }
		}
		UE_LOG(LogUERLRobotImport, Display, TEXT("[USD] collider=%s convex_hulls=%d"), *Source.ToString(), Decomposition.NumHulls());
		return Decomposition.NumHulls() > 0;
	}

	bool CheckCollisionShapes(const USkeletalBodySetup& Setup, const FJsonArray& Colliders)
	{
		const bool bExpectMassOnlySimShape = Colliders.IsEmpty();
		const EBodyCollisionResponse::Type ExpectedResponse = bExpectMassOnlySimShape
			? EBodyCollisionResponse::BodyCollision_Disabled
			: EBodyCollisionResponse::BodyCollision_Enabled;
		if (Setup.CollisionReponse != ExpectedResponse) { return false; }
		const ECollisionEnabled::Type ExpectedMassShapeCollision = bExpectMassOnlySimShape
			? ECollisionEnabled::PhysicsOnly
			: ECollisionEnabled::NoCollision;
		int32 BoxCount = Setup.AggGeom.BoxElems.Num();
		for (const FKBoxElem& Box : Setup.AggGeom.BoxElems)
		{
			if (Box.GetName() == TEXT("USD_AuthoredInertia"))
			{
				if (Box.GetCollisionEnabled() != ExpectedMassShapeCollision) { return false; }
				--BoxCount;
			}
		}
		int32 HullCount = 0;
		int32 SphereCount = 0;
		int32 CapsuleCount = 0;
		for (const TSharedPtr<FJsonValue>& Item : Colliders)
		{
			const FJsonObject& Collider = *Item->AsObject();
			const FName Source(*Collider.GetStringField(TEXT("source")));
			const FString Mode = Collider.GetStringField(TEXT("mode"));
			if (Mode == TEXT("box"))
			{
				--BoxCount;
				const FKBoxElem* Box = Setup.AggGeom.BoxElems.FindByPredicate(
					[Source](const FKBoxElem& Shape) { return Shape.GetName() == Source; });
				if (!Box || Box->GetCollisionEnabled() == ECollisionEnabled::NoCollision
					|| !Box->Center.Equals(Vector(Collider, TEXT("center")), 0.001)
					|| !FVector(Box->X, Box->Y, Box->Z).Equals(Vector(Collider, TEXT("size")), 0.001)
					|| FVector::DotProduct(Box->Rotation.RotateVector(FVector::XAxisVector), Vector(Collider, TEXT("x"))) < 0.99999
					|| FVector::DotProduct(Box->Rotation.RotateVector(FVector::YAxisVector), Vector(Collider, TEXT("y"))) < 0.99999)
				{
					return false;
				}
				continue;
			}
			if (Mode == TEXT("sphere"))
			{
				++SphereCount;
				const FKSphereElem* Sphere = Setup.AggGeom.SphereElems.FindByPredicate(
					[Source](const FKSphereElem& Shape) { return Shape.GetName() == Source; });
				if (!Sphere || Sphere->GetCollisionEnabled() == ECollisionEnabled::NoCollision
					|| !Sphere->Center.Equals(Vector(Collider, TEXT("center")), 0.001)
					|| !FMath::IsNearlyEqual(Sphere->Radius, Collider.GetNumberField(TEXT("radius")), 0.001))
				{
					return false;
				}
				continue;
			}
			if (Mode == TEXT("capsule"))
			{
				++CapsuleCount;
				const FKSphylElem* Capsule = Setup.AggGeom.SphylElems.FindByPredicate(
					[Source](const FKSphylElem& Shape) { return Shape.GetName() == Source; });
				if (!Capsule || Capsule->GetCollisionEnabled() == ECollisionEnabled::NoCollision
					|| !Capsule->Center.Equals(Vector(Collider, TEXT("center")), 0.001)
					|| !FMath::IsNearlyEqual(Capsule->Radius, Collider.GetNumberField(TEXT("radius")), 0.001)
					|| !FMath::IsNearlyEqual(Capsule->Length, Collider.GetNumberField(TEXT("length")), 0.001)
					|| FVector::DotProduct(Capsule->Rotation.RotateVector(FVector::UpVector), Vector(Collider, TEXT("axis"))) < 0.99999)
				{
					return false;
				}
				continue;
			}
			const FJsonArray* ExpectedHulls = nullptr;
			if (Mode == TEXT("physx_hulls") && !Collider.TryGetArrayField(TEXT("hulls"), ExpectedHulls)) { return false; }
			int32 SourceHulls = 0;
			for (const FKConvexElem& Hull : Setup.AggGeom.ConvexElems)
			{
				if (Hull.GetName() != Source) { continue; }
				if (Hull.VertexData.Num() < 4 || Hull.GetCollisionEnabled() == ECollisionEnabled::NoCollision) { return false; }
				const FJsonArray* Points = nullptr;
				if (ExpectedHulls)
				{
					if (!ExpectedHulls->IsValidIndex(SourceHulls)) { return false; }
					Points = &(*ExpectedHulls)[SourceHulls]->AsArray();
				}
				else if (Mode == TEXT("hull"))
				{
					Points = &Collider.GetArrayField(TEXT("points"));
				}
				if (Points)
				{
					if (Points->Num() != Hull.VertexData.Num()) { return false; }
					for (int32 Id = 0; Id < Points->Num(); ++Id)
					{
						if (!Hull.VertexData[Id].Equals(Vector((*Points)[Id]->AsArray()), 0.001)) { return false; }
					}
				}
				++SourceHulls;
			}
			if (SourceHulls < 1 || (Mode == TEXT("hull") && SourceHulls != 1)) { return false; }
			if (ExpectedHulls && ExpectedHulls->Num() != SourceHulls) { return false; }
			HullCount += SourceHulls;
		}
		return BoxCount == 0 && HullCount == Setup.AggGeom.ConvexElems.Num()
			&& SphereCount == Setup.AggGeom.SphereElems.Num() && CapsuleCount == Setup.AggGeom.SphylElems.Num();
	}

	bool BuildPhysics(UPhysicsAsset& Asset, const FJsonArray& Bodies, bool bSelfCollision, bool bConditionInertia)
	{
		for (const TSharedPtr<FJsonValue>& Item : Bodies)
		{
			const FJsonObject& Body = *Item->AsObject();
			const int32 Index = FPhysicsAssetUtils::CreateNewBody(&Asset, NameOf(Body), FPhysAssetCreateParams());
			USkeletalBodySetup& Setup = *Asset.SkeletalBodySetups[Index];
			Setup.PhysicsType = Body.GetBoolField(TEXT("fixed")) ? PhysType_Kinematic : PhysType_Simulated;
			Setup.DefaultInstance.SetInertiaConditioningEnabled(bConditionInertia && Setup.PhysicsType == PhysType_Simulated);
			const auto& Colliders = Body.GetArrayField(TEXT("colliders"));
			const bool bHasColliders = !Colliders.IsEmpty();
			Setup.CollisionReponse = bHasColliders
				? EBodyCollisionResponse::BodyCollision_Enabled
				: EBodyCollisionResponse::BodyCollision_Disabled;
			const bool bAuthoredInertia = AddMassShape(Setup, Body, !bHasColliders);
			for (const TSharedPtr<FJsonValue>& CollisionItem : Colliders)
			{
				const FJsonObject& Collider = *CollisionItem->AsObject();
				if (!AddCollisionShapes(Setup, Collider, !bAuthoredInertia))
				{
					UE_LOG(LogUERLRobotImport, Error, TEXT("could not import collider %s"), *Collider.GetStringField(TEXT("source")));
					return false;
				}
			}
			if (!bAuthoredInertia)
			{
				UE_LOG(LogUERLRobotImport, Display, TEXT("[USD] deriving inertia from collision for %s"), *NameOf(Body).ToString());
			}
			Setup.InvalidatePhysicsData();
		}
		for (int32 Child = 1; Child < Bodies.Num(); ++Child)
		{
			const FJsonObject* Joint = JointOf(*Bodies[Child]->AsObject());
			if (!Joint) { return false; }
			const int32 Parent = Joint->GetIntegerField(TEXT("parent"));
			const int32 Index = FPhysicsAssetUtils::CreateNewConstraint(&Asset, NameOf(*Joint));
			UPhysicsConstraintTemplate& Template = *Asset.ConstraintSetup[Index];
			FConstraintInstance& Constraint = Template.DefaultInstance;
			Constraint.ConstraintBone1 = NameOf(*Bodies[Child]->AsObject());
			Constraint.ConstraintBone2 = NameOf(*Bodies[Parent]->AsObject());
			Constraint.SetLinearXLimit(LCM_Locked, 0.0f);
			Constraint.SetLinearYLimit(LCM_Locked, 0.0f);
			Constraint.SetLinearZLimit(LCM_Locked, 0.0f);
			Constraint.SetAngularTwistLimit(ACM_Locked, 0.0f);
			Constraint.SetAngularSwing1Limit(ACM_Locked, 0.0f);
			Constraint.SetAngularSwing2Limit(ACM_Locked, 0.0f);
			FTransform ParentFrame = FrameOf(*Joint->GetObjectField(TEXT("parent_frame")));
			const FString Kind = Joint->GetStringField(TEXT("kind"));
			const FJsonArray* Limits = nullptr;
			const bool bLimited = Joint->TryGetArrayField(TEXT("limits"), Limits);
			const double Min = bLimited ? (*Limits)[0]->AsNumber() : 0.0;
			const double Max = bLimited ? (*Limits)[1]->AsNumber() : 0.0;
			const double Mid = (Min + Max) * 0.5;
			const double Half = (Max - Min) * 0.5;
			if (Kind == TEXT("revolute"))
			{
				ParentFrame.SetRotation(ParentFrame.GetRotation() * FQuat(FVector::XAxisVector, FMath::DegreesToRadians(Mid)));
				Constraint.SetAngularTwistLimit(bLimited ? ACM_Limited : ACM_Free, Half);
			}
			else if (Kind == TEXT("prismatic"))
			{
				ParentFrame.AddToTranslation(ParentFrame.GetUnitAxis(EAxis::X) * Mid);
				Constraint.SetLinearXLimit(bLimited ? LCM_Limited : LCM_Free, Half);
			}
			Constraint.SetRefFrame(EConstraintFrame::Frame1, FrameOf(*Joint->GetObjectField(TEXT("child_frame"))));
			Constraint.SetRefFrame(EConstraintFrame::Frame2, ParentFrame);
			Constraint.DisableProjection();
			Template.SetDefaultProfile(Constraint);
			if (!Joint->GetBoolField(TEXT("collide"))) { Asset.DisableCollision(Parent, Child); }
			UE_LOG(LogUERLRobotImport, Display, TEXT("[USD] joint=%s type=%s centered_offset=%.6f half_range=%.6f"),
				*NameOf(*Joint).ToString(), *Kind, Mid, Half);
		}
		if (!bSelfCollision)
		{
			for (int32 Child = 1; Child < Bodies.Num(); ++Child)
			{
				for (int32 Other = 0; Other < Child; ++Other)
				{
					Asset.DisableCollision(Other, Child);
				}
			}
		}
		Asset.UpdateBodySetupIndexMap();
		Asset.UpdateBoundsBodiesArray();
		return true;
	}

	bool VerifyAssets(
		const FString& MeshPath, const FJsonArray& Bodies, const FJsonArray& Visuals,
		bool bSelfCollision, bool bConditionInertia)
	{
		USkeletalMesh* Mesh = LoadObject<USkeletalMesh>(nullptr, *MeshPath);
		if (!Mesh || !Mesh->GetSkeleton() || !Mesh->GetPhysicsAsset()) { return false; }
		FAssetCompilingManager::Get().FinishAllCompilation();
		const UPhysicsAsset& Physics = *Mesh->GetPhysicsAsset();
		if (!bSelfCollision)
		{
			for (int32 Child = 1; Child < Bodies.Num(); ++Child)
			{
				for (int32 Other = 0; Other < Child; ++Other)
				{
					if (Physics.IsCollisionEnabled(Other, Child)) { return false; }
				}
			}
		}
		if (Mesh->GetRefSkeleton().GetRawBoneNum() != Bodies.Num() || Physics.SkeletalBodySetups.Num() != Bodies.Num()
			|| Physics.ConstraintSetup.Num() != Bodies.Num() - 1) { return false; }
		FBox SourceBounds(ForceInit);
		for (const TSharedPtr<FJsonValue>& Visual : Visuals)
		{
			for (const TSharedPtr<FJsonValue>& Point : Visual->AsObject()->GetArrayField(TEXT("points")))
			{
				SourceBounds += Vector(Point->AsArray());
			}
		}
		const FBox Bounds = Mesh->GetBounds().GetBox();
		if (!Bounds.Min.Equals(SourceBounds.Min, 0.01) || !Bounds.Max.Equals(SourceBounds.Max, 0.01)) { return false; }
		FPreviewScene Scene(FPreviewScene::ConstructionValues().SetCreateDefaultLighting(false).SetCreatePhysicsScene(true));
		AActor* Owner = Scene.GetWorld()->SpawnActor<AActor>();
		USkeletalMeshComponent* Component = NewObject<USkeletalMeshComponent>(Owner);
		Owner->SetRootComponent(Component);
		Owner->AddInstanceComponent(Component);
		Component->SetSkeletalMeshAsset(Mesh);
		Component->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		Component->RegisterComponent();
		double MaxTensorRelativeError = 0.0;
		for (int32 Index = 0; Index < Bodies.Num(); ++Index)
		{
			const FJsonObject& Body = *Bodies[Index]->AsObject();
			const FName Name = NameOf(Body);
			const FReferenceSkeleton& Skeleton = Mesh->GetRefSkeleton();
			const FJsonObject* Joint = JointOf(Body);
			const int32 Parent = Joint ? Joint->GetIntegerField(TEXT("parent")) : INDEX_NONE;
			const FTransform Expected = Joint ? PoseOf(Body).GetRelativeTransform(PoseOf(*Bodies[Parent]->AsObject())) : PoseOf(Body);
			if (Skeleton.GetBoneName(Index) != Name || Skeleton.GetParentIndex(Index) != Parent
				|| !Skeleton.GetRawRefBonePose()[Index].Equals(Expected, 0.001)) { return false; }
			FUERLSimulatedBodyMassSnapshot MassSnapshot;
			const bool bHasBodyMass = ReadUERLSimulatedBodyMass(*Component, Name, MassSnapshot);
			const USkeletalBodySetup& Setup = *Physics.SkeletalBodySetups[Index];
			const bool bFixed = Body.GetBoolField(TEXT("fixed"));
			const bool bExpectedConditioning = bConditionInertia && !bFixed;
			double SourceMass = 0.0;
			const bool bHasMass = Body.TryGetNumberField(TEXT("mass"), SourceMass);
			int32 BoxCount = 0;
			for (const FKBoxElem& Box : Setup.AggGeom.BoxElems)
			{
				if (Box.GetName() != TEXT("USD_AuthoredInertia") && Box.GetCollisionEnabled() != ECollisionEnabled::NoCollision) { ++BoxCount; }
			}
			UE_LOG(LogUERLRobotImport, Display, TEXT("[USD] body=%s mass_kg=%.6f box_colliders=%d sphere_colliders=%d capsule_colliders=%d convex_colliders=%d"),
				*Name.ToString(), bHasBodyMass ? MassSnapshot.MassKg : -1.0, BoxCount, Setup.AggGeom.SphereElems.Num(),
				Setup.AggGeom.SphylElems.Num(), Setup.AggGeom.ConvexElems.Num());
			if (Setup.BoneName != Name || Setup.PhysicsType != (bFixed ? PhysType_Kinematic : PhysType_Simulated)
				|| Setup.DefaultInstance.IsInertiaConditioningEnabled() != bExpectedConditioning
				|| !CheckCollisionShapes(Setup, Body.GetArrayField(TEXT("colliders"))) || !bHasBodyMass
				|| MassSnapshot.bInertiaConditioningEnabled != bExpectedConditioning
				|| (bHasMass && !FMath::IsNearlyEqual(MassSnapshot.MassKg, SourceMass, 0.001))) { return false; }
			const FJsonArray* Principal = nullptr;
			const FJsonArray* Center = nullptr;
			if (!bFixed && Body.TryGetArrayField(TEXT("inertia"), Principal)
				&& Body.TryGetArrayField(TEXT("center"), Center))
			{
				const FVector Actual = MassSnapshot.InertiaTensor;
				const FVector ExpectedMoments = Vector(*Principal);
				const FQuat ActualAxes = MassSnapshot.MassSpaceLocalRotation;
				const FQuat ExpectedAxes = Quat(Body, TEXT("principal"));
				double TensorError = 0.0;
				for (const FVector& Axis : {FVector::XAxisVector, FVector::YAxisVector, FVector::ZAxisVector})
				{
					const FVector ActualColumn = ActualAxes.RotateVector(Actual * ActualAxes.UnrotateVector(Axis));
					const FVector ExpectedColumn = ExpectedAxes.RotateVector(ExpectedMoments * ExpectedAxes.UnrotateVector(Axis));
					TensorError = FMath::Max(TensorError, (ActualColumn - ExpectedColumn).GetAbsMax() / ExpectedMoments.GetMax());
				}
				MaxTensorRelativeError = FMath::Max(TensorError, MaxTensorRelativeError);
				TArray<double> A = {Actual.X, Actual.Y, Actual.Z};
				TArray<double> B = {ExpectedMoments.X, ExpectedMoments.Y, ExpectedMoments.Z};
				A.Sort();
				B.Sort();
				const FVector ActualCenter = MassSnapshot.LocalCenterOfMass;
				if (!ActualCenter.Equals(Vector(*Center), 0.05)
					|| !FMath::IsNearlyEqual(A[0], B[0], B[0] * 0.02)
					|| !FMath::IsNearlyEqual(A[1], B[1], B[1] * 0.02)
					|| !FMath::IsNearlyEqual(A[2], B[2], B[2] * 0.02)
					|| TensorError > 0.02)
				{
					UE_LOG(LogUERLRobotImport, Error, TEXT("inertia or COM mismatch for %s: UE inertia=%s USD=%s; UE COM=%s USD=%s; tensor relative error=%.6g"),
						*Name.ToString(), *Actual.ToString(), *ExpectedMoments.ToString(), *ActualCenter.ToString(), *Vector(*Center).ToString(), TensorError);
					return false;
				}
			}
			if (!Joint) { continue; }
			const FConstraintInstance& Constraint = Physics.ConstraintSetup[Index - 1]->DefaultInstance;
			const FString Kind = Joint->GetStringField(TEXT("kind"));
			const bool bAngular = Kind == TEXT("revolute");
			const bool bLinear = Kind == TEXT("prismatic");
			const FJsonArray* Limits = nullptr;
			const bool bLimited = Joint->TryGetArrayField(TEXT("limits"), Limits);
			const double Mid = bLimited ? ((*Limits)[0]->AsNumber() + (*Limits)[1]->AsNumber()) * 0.5 : 0.0;
			const double Half = bLimited ? ((*Limits)[1]->AsNumber() - (*Limits)[0]->AsNumber()) * 0.5 : 0.0;
			FTransform ParentFrame = FrameOf(*Joint->GetObjectField(TEXT("parent_frame")));
			if (bAngular) { ParentFrame.SetRotation(ParentFrame.GetRotation() * FQuat(FVector::XAxisVector, FMath::DegreesToRadians(Mid))); }
			if (bLinear) { ParentFrame.AddToTranslation(ParentFrame.GetUnitAxis(EAxis::X) * Mid); }
			if (Constraint.JointName != NameOf(*Joint)
				|| Constraint.ConstraintBone1 != Name || Constraint.ConstraintBone2 != Skeleton.GetBoneName(Parent)
				|| !Constraint.GetRefFrame(EConstraintFrame::Frame1).Equals(FrameOf(*Joint->GetObjectField(TEXT("child_frame"))), 0.001)
				|| !Constraint.GetRefFrame(EConstraintFrame::Frame2).Equals(ParentFrame, 0.001)
				|| Constraint.GetLinearYMotion() != LCM_Locked || Constraint.GetLinearZMotion() != LCM_Locked
				|| Constraint.GetAngularSwing1Motion() != ACM_Locked || Constraint.GetAngularSwing2Motion() != ACM_Locked
				|| Constraint.GetLinearXMotion() != (bLinear ? (bLimited ? LCM_Limited : LCM_Free) : LCM_Locked)
				|| Constraint.GetAngularTwistMotion() != (bAngular ? (bLimited ? ACM_Limited : ACM_Free) : ACM_Locked)
				|| (bLinear && bLimited && !FMath::IsNearlyEqual(Constraint.GetLinearLimit(), Half, 0.001))
				|| (bAngular && bLimited && !FMath::IsNearlyEqual(Constraint.GetAngularTwistLimit(), Half, 0.001))) { return false; }
		}
		UE_LOG(LogUERLRobotImport, Display, TEXT("[PASS] %s bodies=%d joints=%d visual_prims=%d bounds_cm=%s max_authored_tensor_relative_error=%.6g"),
			*MeshPath, Bodies.Num(), Physics.ConstraintSetup.Num(), Visuals.Num(), *Bounds.GetSize().ToString(), MaxTensorRelativeError);
		return true;
	}
}

UUERLRobotImportCommandlet::UUERLRobotImportCommandlet()
{
	IsClient = false;
	IsServer = false;
	IsEditor = true;
	LogToConsole = true;
	ShowErrorCount = true;
	UseCommandletResultAsExitCode = true;
}

int32 UUERLRobotImportCommandlet::Main(const FString& Params)
{
	FString Manifest, Destination, Name, Json;
	TSharedPtr<FJsonObject> Data;
	if (!FParse::Value(*Params, TEXT("manifest="), Manifest) || !FParse::Value(*Params, TEXT("dest="), Destination)
		|| !FParse::Value(*Params, TEXT("name="), Name) || !FFileHelper::LoadFileToString(Json, *Manifest)
		|| !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Data) || !Data.IsValid())
	{
		UE_LOG(LogUERLRobotImport, Error, TEXT("Expected -manifest=<file> -dest=/Game/Folder -name=<Robot>"));
		return 1;
	}
	const FString MeshPath = Destination / (TEXT("SK_") + Name);
	const FString SkeletonPath = Destination / (TEXT("SKEL_") + Name);
	const FString PhysicsPath = Destination / (TEXT("PA_") + Name);
	const FString MaterialPath = Destination / (TEXT("M_") + Name);
	for (const FString& Path : { MeshPath, SkeletonPath, PhysicsPath, MaterialPath })
	{
		if (!Path.StartsWith(TEXT("/Game/")) || !FPackageName::IsValidLongPackageName(Path))
		{
			UE_LOG(LogUERLRobotImport, Error, TEXT("Invalid project package %s"), *Path);
			return 1;
		}
	}
	const FJsonArray& Bodies = Data->GetArrayField(TEXT("bodies"));
	const FJsonArray& Visuals = Data->GetArrayField(TEXT("visuals"));
	bool bSelfCollision = true;
	Data->TryGetBoolField(TEXT("self_collision"), bSelfCollision);
	const FJsonArray* Merges = nullptr;
	const bool bConditionInertia = Data->TryGetArrayField(TEXT("fixed_link_merges"), Merges) && !Merges->IsEmpty();
	UE_LOG(LogUERLRobotImport, Display, TEXT("[USD] fixed_links_merged=%d chaos_inertia_conditioning=%d"),
		bConditionInertia ? Merges->Num() : 0, bConditionInertia);
	if (FParse::Param(*Params, TEXT("verify")))
	{
		if (VerifyAssets(MeshPath, Bodies, Visuals, bSelfCollision, bConditionInertia)) { return 0; }
		UE_LOG(LogUERLRobotImport, Error, TEXT("Reloaded assets differ from the USD manifest"));
		return 1;
	}
	for (const FString& Path : { MeshPath, SkeletonPath, PhysicsPath, MaterialPath })
	{
		if (FPackageName::DoesPackageExist(Path))
		{
			UE_LOG(LogUERLRobotImport, Error, TEXT("Refusing to replace %s"), *Path);
			return 1;
		}
	}
	USkeletalMesh* Mesh = NewAsset<USkeletalMesh>(MeshPath);
	UPhysicsAsset* Physics = NewAsset<UPhysicsAsset>(PhysicsPath);
	USkeleton* Skeleton = NewAsset<USkeleton>(SkeletonPath);
	UMaterial* Material = BuildDisplayMaterial(MaterialPath);
	if (!BuildSkin(*Mesh, Bodies, Visuals, *Material) || !Skeleton->MergeAllBonesToBoneTree(Mesh)
		|| !BuildPhysics(*Physics, Bodies, bSelfCollision, bConditionInertia))
	{
		UE_LOG(LogUERLRobotImport, Error, TEXT("Could not construct robot mesh, skeleton, or physics asset"));
		return 1;
	}
	Mesh->SetSkeleton(Skeleton);
	Physics->SetPreviewMesh(Mesh);
	Mesh->SetPhysicsAsset(Physics);
	FAssetCompilingManager::Get().FinishAllCompilation();
	if (!SaveAsset(*Material) || !SaveAsset(*Skeleton) || !SaveAsset(*Physics) || !SaveAsset(*Mesh))
	{
		UE_LOG(LogUERLRobotImport, Error, TEXT("Failed to save robot assets under %s"), *Destination);
		return 1;
	}
	UE_LOG(LogUERLRobotImport, Display, TEXT("[PASS] Saved %s"), *MeshPath);
	return 0;
}
