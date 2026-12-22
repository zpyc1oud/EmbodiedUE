#include "UERLCollisionReview.h"

#include "Editor.h"
#include "Engine/SkeletalMesh.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "UObject/Package.h"

DEFINE_LOG_CATEGORY_STATIC(LogUERLCollisionReview, Log, All);

bool UUERLCollisionReview::OpenActiveCollisionPreview(USkeletalMesh* Mesh)
{
	const UPhysicsAsset* Source = Mesh ? Mesh->GetPhysicsAsset() : nullptr;
	if (!GEditor || !Source)
	{
		UE_LOG(LogUERLCollisionReview, Error, TEXT("Select a Skeletal Mesh with a Physics Asset."));
		return false;
	}

	UPackage* TransientPackage = GetTransientPackage();
	const FName PreviewName = MakeUniqueObjectName(TransientPackage, UPhysicsAsset::StaticClass(),
		FName(*(Source->GetName() + TEXT("_ActiveCollisions_ReviewOnly"))));
	UPhysicsAsset* Preview = DuplicateObject<UPhysicsAsset>(Source, TransientPackage, PreviewName);
	Preview->SetFlags(RF_Transient);
	Preview->ClearFlags(RF_Public | RF_Standalone | RF_Transactional);
	Preview->SetPreviewMesh(Mesh);

	int32 ActiveShapes = 0;
	int32 AssetShapes = 0;
	for (USkeletalBodySetup* Body : Preview->SkeletalBodySetups)
	{
		if (!Body)
		{
			continue;
		}
		if (!ensure(Body->IsIn(Preview)))
		{
			return false;
		}
		FKAggregateGeom Active;
		if (Body->CollisionReponse != EBodyCollisionResponse::BodyCollision_Disabled
			&& CollisionEnabledHasPhysics(Body->DefaultInstance.GetCollisionEnabled(false)))
		{
			Body->AggGeom.VisitSimElements([&Active](const FKShapeElem& Shape)
			{
				if (CollisionEnabledHasPhysics(Shape.GetCollisionEnabled()))
				{
					Active.AddElement(Shape);
				}
			});
		}
		AssetShapes += Body->AggGeom.GetElementCount();
		ActiveShapes += Active.GetElementCount();
		Body->AggGeom = Active;
		Body->InvalidatePhysicsData();
		UE_LOG(LogUERLCollisionReview, Display,
			TEXT("[COLLISION REVIEW] %s boxes=%d spheres=%d capsules=%d convex=%d"),
			*Body->BoneName.ToString(), Active.BoxElems.Num(), Active.SphereElems.Num(),
			Active.SphylElems.Num(), Active.ConvexElems.Num());
	}
	Preview->UpdateBoundsBodiesArray();
	if (ActiveShapes == 0)
	{
		UE_LOG(LogUERLCollisionReview, Warning, TEXT("No simulation collision shapes in %s."), *Source->GetPathName());
		return false;
	}

	UAssetEditorSubsystem* Editor = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	if (!Editor || !Editor->OpenEditorForAsset(Preview))
	{
		UE_LOG(LogUERLCollisionReview, Error, TEXT("Unable to open the transient collision preview."));
		return false;
	}
	UE_LOG(LogUERLCollisionReview, Display, TEXT("[COLLISION REVIEW] %s opens %d simulation shapes from %d asset shapes"),
		*Preview->GetName(), ActiveShapes, AssetShapes);
	return true;
}
