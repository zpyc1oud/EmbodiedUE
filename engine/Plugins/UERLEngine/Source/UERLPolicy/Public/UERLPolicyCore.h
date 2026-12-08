#pragma once

#include "CoreMinimal.h"

/**
 * Pure, UWorld-free smoothstep scalar ramp shared by UERLPolicyRuntimeHost
 * for action-blend weight and actuator-strength scaling.
 */
struct UERLPOLICY_API FUERLScalarBlendRamp
{
	void Reset(float InitialValue);
	void BeginBlendIn(float TargetValue, float DurationSeconds);
	void SetTarget(float TargetValue, float DurationSeconds, float MinValue, float MaxValue);
	void SyncExternalProperty(float PropertyValue, float MinValue, float MaxValue);
	void Advance(float DeltaSeconds);

	float Value() const { return CurrentValue; }
	bool IsBlending() const { return BlendDuration > 0.0f; }

private:
	float CurrentValue = 1.0f;
	float StartValue = 1.0f;
	float TargetValue = 1.0f;
	float BlendElapsed = 0.0f;
	float BlendDuration = 0.0f;
	float LastSyncedProperty = 1.0f;
};
