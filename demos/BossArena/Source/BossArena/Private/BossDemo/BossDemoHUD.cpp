#include "BossDemo/BossDemoHUD.h"

#include "BossDemo/BossDemoGameMode.h"
#include "BossDemo/BossDemoPlayerCharacter.h"
#include "BossDemo/BossDemoSpiderActor.h"
#include "Engine/Canvas.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Components/SkeletalMeshComponent.h"
#include "UERLRobotMovementComponent.h"

void ABossDemoHUD::DrawHUD()
{
	Super::DrawHUD();
	if (!Canvas || !GetWorld())
	{
		return;
	}

	const float W = Canvas->SizeX;
	const float H = Canvas->SizeY;
	const float CX = W * 0.5f;
	const float CY = H * 0.5f;

	ABossDemoPlayerCharacter* Player = Cast<ABossDemoPlayerCharacter>(GetOwningPawn());
	ABossDemoGameMode* GM = GetWorld()->GetAuthGameMode<ABossDemoGameMode>();
	ABossDemoSpiderActor* Boss = GM ? GM->FindActiveBoss() : nullptr;

	// Crosshair
	const float Gap = 6.0f;
	const float Arm = 9.0f;
	const FLinearColor CrosshairColor(0.85f, 0.96f, 1.0f, 0.9f);
	DrawLine(CX - Gap - Arm, CY, CX - Gap, CY, CrosshairColor, 1.5f);
	DrawLine(CX + Gap, CY, CX + Gap + Arm, CY, CrosshairColor, 1.5f);
	DrawLine(CX, CY - Gap - Arm, CX, CY - Gap, CrosshairColor, 1.5f);
	DrawLine(CX, CY + Gap, CX, CY + Gap + Arm, CrosshairColor, 1.5f);

	// Hitmarker
	if (Player)
	{
		const FBossDemoHitRecord& HitRec = Player->GetRecentHitMarker();
		const double Age = GetWorld()->GetTimeSeconds() - HitRec.TimestampSeconds;
		if (Age >= 0.0 && Age < 0.55 && HitRec.Zone != EBossDemoHitZone::None)
		{
			FLinearColor HitColor = FLinearColor::White;
			FString ZoneTag = TEXT("ARMOR HIT");
			if (HitRec.Zone == EBossDemoHitZone::Leg)
			{
				HitColor = FLinearColor(1.0f, 0.65f, 0.1f, 1.0f);
				ZoneTag = TEXT("LEG HIT");
			}
			else if (HitRec.Zone == EBossDemoHitZone::CoreCritical)
			{
				HitColor = FLinearColor(1.0f, 0.25f, 0.15f, 1.0f);
				ZoneTag = TEXT("CRITICAL CORE!");
			}
			DrawLine(CX - 12, CY - 12, CX - 5, CY - 5, HitColor, 2.2f);
			DrawLine(CX + 12, CY - 12, CX + 5, CY - 5, HitColor, 2.2f);
			DrawLine(CX - 12, CY + 12, CX - 5, CY + 5, HitColor, 2.2f);
			DrawLine(CX + 12, CY + 12, CX + 5, CY + 5, HitColor, 2.2f);
			DrawText(
				FString::Printf(TEXT("%s [%s] %.0f dmg | %.0f N*s"), *ZoneTag, *HitRec.BoneName.ToString(), HitRec.Damage, HitRec.ImpulseNs),
				HitColor,
				CX + 18.0f,
				CY - 12.0f,
				nullptr,
				1.15f);
		}
	}

	// Top Boss Header & HP Bar
	if (Boss)
	{
		const float BarW = FMath::Min(540.0f, W * 0.48f);
		const float BarX = CX - BarW * 0.5f;
		const float BarY = 26.0f;
		const float Frac = FMath::Clamp(Boss->GetHealth() / FMath::Max(1.0f, Boss->GetMaxHealth()), 0.0f, 1.0f);

		DrawRect(FLinearColor(0.05f, 0.06f, 0.08f, 0.78f), BarX - 10.0f, BarY - 22.0f, BarW + 20.0f, 52.0f);
		DrawText(
			FString::Printf(TEXT("PHANTOMX-III TITAN (3.0x / 42.2 kg)   [%s]"), *Boss->GetAIStateLabel()),
			FLinearColor(0.95f, 0.90f, 0.80f, 1.0f),
			BarX,
			BarY - 18.0f,
			nullptr,
			1.1f);
		DrawRect(FLinearColor(0.18f, 0.18f, 0.22f, 0.9f), BarX, BarY, BarW, 14.0f);
		DrawRect(FLinearColor(0.92f, 0.22f, 0.16f, 1.0f), BarX, BarY, BarW * Frac, 14.0f);
		const float StaggerFrac = FMath::Clamp(Boss->GetLegStaggerMeter() / 100.0f, 0.0f, 1.0f);
		DrawRect(FLinearColor(0.95f, 0.65f, 0.12f, 0.95f), BarX, BarY + 17.0f, BarW * StaggerFrac, 5.0f);
	}

	// Bottom-Left Player Shield / HP & Controls
	if (Player)
	{
		const float PanelY = H - 140.0f;
		DrawRect(FLinearColor(0.04f, 0.05f, 0.07f, 0.75f), 20.0f, PanelY, 390.0f, 120.0f);
		DrawText(
			FString::Printf(TEXT("SHIELD: %.0f/%.0f   HP: %.0f/%.0f"),
				Player->GetShield(), Player->GetMaxShield(), Player->GetHealth(), Player->GetMaxHealth()),
			FLinearColor(0.45f, 0.92f, 1.0f, 1.0f),
			32.0f,
			PanelY + 10.0f,
			nullptr,
			1.15f);
		DrawText(TEXT("WASD/Shift/Space: Move  |  LMB: Fire  |  1/2/3/RMB: Weapon"),
			FLinearColor::White, 32.0f, PanelY + 38.0f, nullptr, 0.95f);
		DrawText(TEXT("T: Hold/Hunt Boss  |  R: Reset Arena  |  F1: Telemetry"),
			FLinearColor(0.85f, 0.85f, 0.85f, 1.0f), 32.0f, PanelY + 60.0f, nullptr, 0.95f);
		const FString CapLabel = Player->GetActiveFpsCap() == 0 ? TEXT("Uncapped") : FString::Printf(TEXT("%d"), Player->GetActiveFpsCap());
		DrawText(FString::Printf(TEXT("F2/F3/F4: 30/60/Uncapped FPS (Current: %s)"), *CapLabel),
			FLinearColor(0.85f, 0.85f, 0.85f, 1.0f), 32.0f, PanelY + 82.0f, nullptr, 0.95f);

		// Bottom-Right Active Weapon
		DrawRect(FLinearColor(0.04f, 0.05f, 0.07f, 0.75f), W - 360.0f, H - 72.0f, 340.0f, 52.0f);
		DrawText(Player->GetActiveWeaponName(), FLinearColor(1.0f, 0.82f, 0.25f, 1.0f), W - 346.0f, H - 56.0f, nullptr, 1.1f);
	}

	// Top-Right Live UERLEngine Telemetry Panel (toggle F1)
	if (Player && Player->IsTelemetryOverlayVisible() && Boss && Boss->GetPolicyComponent())
	{
		const FUERLRobotTelemetry T = Boss->GetPolicyComponent()->GetTelemetry();
		const float PX = W - 375.0f;
		const float PY = 20.0f;
		DrawRect(FLinearColor(0.04f, 0.06f, 0.09f, 0.78f), PX, PY, 355.0f, 195.0f);
		DrawText(TEXT("UERLEngine Live Robot Telemetry"), FLinearColor(0.35f, 0.95f, 0.65f, 1.0f), PX + 12.0f, PY + 10.0f, nullptr, 1.05f);
		const float Fps = GetWorld()->GetDeltaSeconds() > 1e-4f ? 1.0f / GetWorld()->GetDeltaSeconds() : 0.0f;
		DrawText(
			FString::Printf(TEXT("FPS: %.1f | Speed: %.1f cm/s | Infer: %.2f ms"), Fps, T.SpeedCmPerSec, T.InferenceTimeMs),
			FLinearColor::White, PX + 12.0f, PY + 34.0f, nullptr, 0.98f);
		const FVector Cmd = Boss->GetCommandedPlanarVelocity();
		const FVector ActWorldVelCm = Boss->GetBossMesh() ? Boss->GetBossMesh()->GetPhysicsLinearVelocity() : FVector::ZeroVector;
		const FVector ActLocalMps = Boss->GetActorQuat().UnrotateVector(ActWorldVelCm) / 100.0;
		const float ActYawRad = Boss->GetBossMesh() ? Boss->GetBossMesh()->GetPhysicsAngularVelocityInRadians().Z : 0.0f;
		DrawText(
			FString::Printf(TEXT("Cmd (fwd,lat,yaw): (%.2f, %.2f, %.2f)"), Cmd.X, Cmd.Y, Cmd.Z),
			FLinearColor(0.75f, 0.9f, 1.0f, 1.0f), PX + 12.0f, PY + 56.0f, nullptr, 0.98f);
		DrawText(
			FString::Printf(TEXT("Act (fwd,lat,yaw): (%.2f, %.2f, %.2f)"), ActLocalMps.X, ActLocalMps.Y, ActYawRad),
			FLinearColor(0.95f, 0.95f, 0.7f, 1.0f), PX + 12.0f, PY + 76.0f, nullptr, 0.98f);
		DrawText(
			FString::Printf(TEXT("Clearance: %.1f cm | Tilt: %.1f deg | Strength: %.2f"), T.BodyClearanceCm, T.TiltAngleDegrees, Boss->GetPolicyComponent()->ActuatorStrengthScale),
			FLinearColor::White, PX + 12.0f, PY + 98.0f, nullptr, 0.98f);
		DrawText(
			FString::Printf(TEXT("Active Contacts: %d / 6 | Fallen: %s"), T.ActiveContactCount, T.bFallDetected ? TEXT("YES") : TEXT("NO")),
			T.bFallDetected ? FLinearColor::Red : FLinearColor(0.6f, 1.0f, 0.6f, 1.0f),
			PX + 12.0f, PY + 120.0f, nullptr, 0.98f);

		// 6 foot contact LED boxes
		static const TCHAR* FootLabels[6] = { TEXT("RF"), TEXT("RM"), TEXT("RR"), TEXT("LF"), TEXT("LM"), TEXT("LR") };
		static const FName FootNames[6] = {
			TEXT("tibia_rf"), TEXT("tibia_rm"), TEXT("tibia_rr"),
			TEXT("tibia_lf"), TEXT("tibia_lm"), TEXT("tibia_lr")
		};
		const TMap<FName, bool>& Contacts = Boss->GetFootContactMap();
		for (int32 i = 0; i < 6; ++i)
		{
			const bool bOn = Contacts.FindRef(FootNames[i]);
			const float BX = PX + 14.0f + i * 54.0f;
			const float BY = PY + 148.0f;
			DrawRect(bOn ? FLinearColor(0.2f, 0.95f, 0.45f, 0.95f) : FLinearColor(0.25f, 0.25f, 0.28f, 0.85f), BX, BY, 44.0f, 22.0f);
			DrawText(FootLabels[i], bOn ? FLinearColor::Black : FLinearColor::White, BX + 12.0f, BY + 4.0f, nullptr, 0.95f);
		}
	}
}
