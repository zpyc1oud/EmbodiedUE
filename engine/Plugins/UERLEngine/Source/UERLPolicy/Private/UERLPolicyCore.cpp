#include "UERLPolicyCore.h"

void FUERLScalarBlendRamp::Reset(float InitialValue)
{
	CurrentValue = InitialValue;
	StartValue = InitialValue;
	TargetValue = InitialValue;
	BlendElapsed = 0.0f;
	BlendDuration = 0.0f;
	LastSyncedProperty = InitialValue;
}

void FUERLScalarBlendRamp::BeginBlendIn(float InTargetValue, float DurationSeconds)
{
	if (FMath::IsFinite(DurationSeconds) && DurationSeconds > 0.0f)
	{
		StartValue = 0.0f;
		TargetValue = InTargetValue;
		CurrentValue = 0.0f;
		BlendElapsed = 0.0f;
		BlendDuration = DurationSeconds;
		LastSyncedProperty = InTargetValue;
	}
	else
	{
		Reset(InTargetValue);
	}
}

void FUERLScalarBlendRamp::SetTarget(float InTargetValue, float DurationSeconds, float MinValue, float MaxValue)
{
	const float Clamped = FMath::Clamp(InTargetValue, MinValue, MaxValue);
	LastSyncedProperty = Clamped;
	if (!FMath::IsFinite(DurationSeconds) || DurationSeconds <= 0.0f)
	{
		StartValue = Clamped;
		TargetValue = Clamped;
		CurrentValue = Clamped;
		BlendElapsed = 0.0f;
		BlendDuration = 0.0f;
	}
	else
	{
		StartValue = CurrentValue;
		TargetValue = Clamped;
		BlendElapsed = 0.0f;
		BlendDuration = DurationSeconds;
	}
}

void FUERLScalarBlendRamp::SyncExternalProperty(float PropertyValue, float MinValue, float MaxValue)
{
	const float Clamped = FMath::Clamp(PropertyValue, MinValue, MaxValue);
	if (Clamped != LastSyncedProperty)
	{
		Reset(Clamped);
	}
}

void FUERLScalarBlendRamp::Advance(float DeltaSeconds)
{
	if (BlendDuration <= 0.0f)
	{
		return;
	}
	BlendElapsed += FMath::Max(0.0f, DeltaSeconds);
	const float Alpha = FMath::Clamp(BlendElapsed / BlendDuration, 0.0f, 1.0f);
	CurrentValue = FMath::Lerp(StartValue, TargetValue, FMath::SmoothStep(0.0f, 1.0f, Alpha));
	if (Alpha >= 1.0f)
	{
		CurrentValue = TargetValue;
		BlendDuration = 0.0f;
		BlendElapsed = 0.0f;
	}
	LastSyncedProperty = CurrentValue;
}
