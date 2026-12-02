#include "UERLGameplayDebuggerCategory.h"

#if WITH_GAMEPLAY_DEBUGGER

#include "GameFramework/Actor.h"
#include "UERLPhysicalControlComponent.h"
#include "UERLPolicyAsset.h"
#include "UERLPolicyController.h"
#include "UERLRobotMovementComponent.h"

namespace
{
	const TCHAR* StateColorTag(EUERLRobotState State)
	{
		switch (State)
		{
		case EUERLRobotState::Active: return TEXT("{green}");
		case EUERLRobotState::Fallen:
		case EUERLRobotState::Ragdoll: return TEXT("{yellow}");
		case EUERLRobotState::Faulted: return TEXT("{red}");
		case EUERLRobotState::Idle:
		default: return TEXT("{grey}");
		}
	}

	const TCHAR* StateName(EUERLRobotState State)
	{
		switch (State)
		{
		case EUERLRobotState::Active: return TEXT("Active");
		case EUERLRobotState::Fallen: return TEXT("Fallen");
		case EUERLRobotState::Ragdoll: return TEXT("Ragdoll");
		case EUERLRobotState::Faulted: return TEXT("Faulted");
		case EUERLRobotState::Idle:
		default: return TEXT("Idle");
		}
	}

	const TCHAR* RotationModeName(EUERLRobotRotationMode Mode)
	{
		switch (Mode)
		{
		case EUERLRobotRotationMode::OrientToMovement: return TEXT("OrientToMovement");
		case EUERLRobotRotationMode::FaceControllerYaw: return TEXT("FaceControllerYaw");
		case EUERLRobotRotationMode::Manual: return TEXT("Manual");
		default: return TEXT("Unknown");
		}
	}
}

FGameplayDebuggerCategory_UERL::FGameplayDebuggerCategory_UERL()
{
	bShowOnlyWithDebugActor = true;
}

TSharedRef<FGameplayDebuggerCategory> FGameplayDebuggerCategory_UERL::MakeInstance()
{
	return MakeShareable(new FGameplayDebuggerCategory_UERL());
}

void FGameplayDebuggerCategory_UERL::CollectData(APlayerController* OwnerPC, AActor* DebugActor)
{
	(void)OwnerPC;
	if (!DebugActor)
	{
		return;
	}

	if (const UUERLRobotMovementComponent* MoveComp = DebugActor->FindComponentByClass<UUERLRobotMovementComponent>())
	{
		const FUERLRobotTelemetry T = MoveComp->GetTelemetry();
		const UUERLPolicyAsset* ActiveBehavior = MoveComp->GetActiveBehavior();
		const FUERLControlTiming Timing = MoveComp->GetPolicyController().LastControlTiming();
		const FUERLLocomotionCommandUE Cmd = MoveComp->GetCurrentLocomotionCommandUE();

		AddTextLine(FString::Printf(
			TEXT("{white}Component: {cyan}UERLRobotMovementComponent  {white}State: %s%s"),
			StateColorTag(T.State),
			StateName(T.State)));
		AddTextLine(FString::Printf(
			TEXT("{white}Policy: {cyan}%s  {white}Task: {yellow}%s  {white}Robot: {yellow}%s"),
			ActiveBehavior ? *ActiveBehavior->GetName() : TEXT("(none)"),
			*T.ActiveTaskId.ToString(),
			*T.ActiveRobotId.ToString()));
		AddTextLine(FString::Printf(
			TEXT("{white}Target: {yellow}Fwd %.1f / Strafe %.1f cm/s, Yaw %.1f deg/s  {white}| Actual: {cyan}%.1f cm/s"),
			Cmd.ForwardCmPerSec,
			Cmd.StrafeCmPerSec,
			Cmd.YawRateDegPerSec,
			T.SpeedCmPerSec));
		AddTextLine(FString::Printf(
			TEXT("{white}Speed: {cyan}%.1f cm/s  {white}Tilt: {cyan}%.1f deg  {white}Clearance: {cyan}%.1f cm  {white}Contacts: {green}%d"),
			T.SpeedCmPerSec,
			T.TiltAngleDegrees,
			T.BodyClearanceCm,
			T.ActiveContactCount));
		AddTextLine(FString::Printf(
			TEXT("{white}Mode: {cyan}%s / %s  {white}Limits: {cyan}%.0f / %.0f cm/s, %.0f deg/s"),
			MoveComp->InputMode == EUERLRobotInputMode::StandardMovement ? TEXT("Standard") : TEXT("Manual"),
			RotationModeName(MoveComp->RotationMode),
			MoveComp->GetEffectiveMaxForwardSpeed(),
			MoveComp->GetEffectiveMaxStrafeSpeed(),
			MoveComp->GetEffectiveMaxTurnRate()));
		AddTextLine(FString::Printf(
			TEXT("{white}Strength: {cyan}%.2f  {white}Blend: {cyan}%.2f  {white}Inference: {cyan}%.2f ms  {white}ObsDt: {cyan}%.1f ms  {white}SolverDt: {cyan}%.2f ms"),
			MoveComp->ActuatorStrengthScale,
			MoveComp->ActionBlendWeight,
			T.InferenceTimeMs,
			Timing.ObservationDtSeconds * 1000.0,
			Timing.LastSolverStepSeconds * 1000.0));

		const FString LastError = MoveComp->GetLastError();
		if (!LastError.IsEmpty())
		{
			AddTextLine(FString::Printf(TEXT("{red}Fault: %s"), *LastError));
		}

		// Visual world markers: feet anchor + target (yellow) vs actual (green) velocity vectors.
		const FVector ActorLoc = DebugActor->GetActorLocation();
		const FVector FeetLoc = MoveComp->GetActorFeetLocation();
		if (FMath::IsFinite(FeetLoc.X) && FMath::IsFinite(FeetLoc.Y) && FMath::IsFinite(FeetLoc.Z))
		{
			AddShape(FGameplayDebuggerShape::MakePoint(FeetLoc, 8.0f, FColor::Cyan, TEXT("Feet")));
		}
		const float YawRad = FMath::DegreesToRadians(DebugActor->GetActorRotation().Yaw);
		const FVector ForwardDir(FMath::Cos(YawRad), FMath::Sin(YawRad), 0.0);
		const FVector RightDir(-ForwardDir.Y, ForwardDir.X, 0.0);
		const FVector TargetPlanar = ForwardDir * Cmd.ForwardCmPerSec + RightDir * Cmd.StrafeCmPerSec;
		if (TargetPlanar.Size() > 5.0)
		{
			AddShape(FGameplayDebuggerShape::MakeArrow(
				ActorLoc + FVector(0.0, 0.0, 24.0),
				ActorLoc + FVector(0.0, 0.0, 24.0) + TargetPlanar,
				12.0f,
				2.5f,
				FColor::Yellow,
				FString::Printf(TEXT("Target %.0f cm/s"), TargetPlanar.Size())));
		}
		const FVector VelPlanar(MoveComp->Velocity.X, MoveComp->Velocity.Y, 0.0);
		if (VelPlanar.Size() > 5.0)
		{
			AddShape(FGameplayDebuggerShape::MakeArrow(
				ActorLoc + FVector(0.0, 0.0, 20.0),
				ActorLoc + FVector(0.0, 0.0, 20.0) + VelPlanar,
				12.0f,
				2.5f,
				FColor::Green,
				FString::Printf(TEXT("%.0f cm/s"), VelPlanar.Size())));
		}
		return;
	}

	if (const UUERLPhysicalControlComponent* ControlComp = DebugActor->FindComponentByClass<UUERLPhysicalControlComponent>())
	{
		const FUERLRobotTelemetry T = ControlComp->GetTelemetry();
		const UUERLPolicyAsset* ActiveBehavior = ControlComp->GetActiveBehavior();
		const FUERLControlTiming Timing = ControlComp->GetPolicyController().LastControlTiming();

		AddTextLine(FString::Printf(
			TEXT("{white}Component: {cyan}UERLPhysicalControlComponent  {white}State: %s%s"),
			StateColorTag(T.State),
			StateName(T.State)));
		AddTextLine(FString::Printf(
			TEXT("{white}Policy: {cyan}%s  {white}Task: {yellow}%s  {white}Robot: {yellow}%s"),
			ActiveBehavior ? *ActiveBehavior->GetName() : TEXT("(none)"),
			*T.ActiveTaskId.ToString(),
			*T.ActiveRobotId.ToString()));
		AddTextLine(FString::Printf(
			TEXT("{white}Strength: {cyan}%.2f  {white}Blend: {cyan}%.2f  {white}Inference: {cyan}%.2f ms  {white}ObsDt: {cyan}%.1f ms"),
			ControlComp->ActuatorStrengthScale,
			ControlComp->ActionBlendWeight,
			T.InferenceTimeMs,
			Timing.ObservationDtSeconds * 1000.0));

		const FString LastError = ControlComp->GetLastError();
		if (!LastError.IsEmpty())
		{
			AddTextLine(FString::Printf(TEXT("{red}Fault: %s"), *LastError));
		}
		return;
	}

	AddTextLine(TEXT("{grey}No UERLRobotMovementComponent or UERLPhysicalControlComponent on DebugActor."));
}

void FGameplayDebuggerCategory_UERL::DrawData(APlayerController* OwnerPC, FGameplayDebuggerCanvasContext& CanvasContext)
{
	(void)OwnerPC;
	(void)CanvasContext;
}

#endif // WITH_GAMEPLAY_DEBUGGER
