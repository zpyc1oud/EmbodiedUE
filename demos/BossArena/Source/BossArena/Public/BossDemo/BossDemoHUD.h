#pragma once

#include "CoreMinimal.h"
#include "GameFramework/HUD.h"
#include "BossDemoHUD.generated.h"

/** Clean tactical Canvas HUD displaying Boss combat status and live UERLEngine telemetry. */
UCLASS()
class BOSSARENA_API ABossDemoHUD : public AHUD
{
	GENERATED_BODY()

public:
	virtual void DrawHUD() override;
};
