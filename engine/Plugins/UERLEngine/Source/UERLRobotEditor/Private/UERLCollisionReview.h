#pragma once

#include "Kismet/BlueprintFunctionLibrary.h"
#include "UERLCollisionReview.generated.h"

class USkeletalMesh;

/** Visual review of simulation shapes from a saved skeletal mesh's Physics Asset. */
UCLASS()
class UUERLCollisionReview final : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/** Open a transient, visual-only Physics Asset with simulation collision shapes. */
	UFUNCTION(BlueprintCallable, Category = "UERL|Robot Import")
	static bool OpenActiveCollisionPreview(USkeletalMesh* Mesh);
};
