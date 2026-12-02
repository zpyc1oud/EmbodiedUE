#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "Engine/EngineTypes.h"
#include "Templates/PimplPtr.h"
#include "UERLPolicyAsset.h"
#include "UERLPolicyController.h"
#include "UERLRobotTypes.h"
#include "UERLPhysicalControlComponent.generated.h"

class FUERLPolicyRuntimeHost;
class USkeletalMeshComponent;

/**
 * Lightweight policy driver for fixed-base or attached mechanisms (e.g., articulated arms, turrets)
 * on any Actor (including an ACharacter that keeps its own Capsule root and CharacterMovement).
 * Drives the designated TargetMesh while sharing the Chaos PT/GT runtime core.
 */
UCLASS(ClassGroup = (UERL), meta = (BlueprintSpawnableComponent, ToolTip = "Local/attached physical mechanism controller: host Actor keeps its own root and locomotion while this component drives TargetMesh joints."))
class UERLPOLICY_API UUERLPhysicalControlComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	UUERLPhysicalControlComponent();
	virtual ~UUERLPhysicalControlComponent() override;

	// === Behavior ===

	/** Policy DataAsset driving this physical assembly. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Behavior")
	TObjectPtr<UUERLPolicyAsset> PolicyAsset = nullptr;

	/** Optional explicit SkeletalMeshComponent on the owner; auto-resolved by TargetMesh when null. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Behavior")
	TObjectPtr<USkeletalMeshComponent> TargetMesh = nullptr;

	// === Physics & Ground ===

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physics & Ground")
	TEnumAsByte<ETraceTypeQuery> GroundTraceChannel = TraceTypeQuery1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physics & Ground", meta = (ClampMin = "0.0", ClampMax = "2.0"))
	float ActuatorStrengthScale = 1.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Physics & Ground", meta = (Units = "s", ClampMin = "0.0"))
	float BehaviorBlendTime = 0.25f;

	// === Events (Optional) ===

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Events", meta = (AdvancedDisplay))
	bool bEnableFallDetection = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Events", meta = (Units = "deg", ClampMin = "1.0", ClampMax = "179.0", EditCondition = "bEnableFallDetection", AdvancedDisplay))
	float FallTiltAngle = 70.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Events", meta = (Units = "cm", ClampMin = "0.0", EditCondition = "bEnableFallDetection", AdvancedDisplay))
	float MinBodyClearance = 0.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Events", meta = (EditCondition = "bEnableFallDetection", AdvancedDisplay))
	bool bRagdollOnFall = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Events", meta = (AdvancedDisplay))
	bool bEnableContactEvents = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Events", meta = (ClampMin = "0.0", EditCondition = "bEnableContactEvents", AdvancedDisplay))
	float ContactImpactThreshold = 1.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Events", meta = (EditCondition = "bEnableContactEvents", AdvancedDisplay))
	TArray<FName> MonitoredBones;

	// === Advanced ===

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Advanced", meta = (ClampMin = "0.0", ClampMax = "1.0", AdvancedDisplay))
	float ActionBlendWeight = 1.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Advanced", meta = (Units = "s", ClampMin = "0.0", AdvancedDisplay))
	float BlendInTime = 0.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Advanced", meta = (Units = "s", ClampMin = "0.0", AdvancedDisplay))
	float CommandTimeout = 0.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Advanced", meta = (AdvancedDisplay))
	bool bStrictPhysicsTimingCheck = false;

	// === Delegates ===

	UPROPERTY(BlueprintAssignable, Category = "Robot|Events")
	FUERLRobotFallenSignature OnRobotFallen;

	UPROPERTY(BlueprintAssignable, Category = "Robot|Events")
	FUERLRobotFootContactChangedSignature OnFootContactChanged;

	UPROPERTY(BlueprintAssignable, Category = "Robot|Events")
	FUERLRobotBehaviorSwitchedSignature OnBehaviorSwitched;

	UPROPERTY(BlueprintAssignable, Category = "Robot|Events")
	FUERLRobotPolicyFaultSignature OnPolicyFault;

	UPROPERTY(BlueprintAssignable, Category = "Robot|Events")
	FUERLRobotControlStepOverrunSignature OnControlStepOverrun;

	UPROPERTY(BlueprintAssignable, Category = "Robot|Events")
	FUERLRobotCommandTimeoutSignature OnCommandTimeout;

	// === Blueprint / Runtime API ===

	UFUNCTION(BlueprintCallable, Category = "Robot|Behavior")
	bool SwitchBehavior(UUERLPolicyAsset* NewBehavior, float BlendTime = -1.0f);

	UFUNCTION(BlueprintCallable, Category = "Robot|Behavior")
	bool ResetPose();

	UFUNCTION(BlueprintCallable, Category = "Robot|Behavior")
	bool SoftReset();

	UFUNCTION(BlueprintCallable, Category = "Robot|Physics")
	void SetActuatorStrengthScale(float NewScale, float BlendTime = 0.0f);

	UFUNCTION(BlueprintCallable, Category = "Robot|Physics")
	void SetActionBlendWeight(float NewWeight, float BlendTime = 0.0f);

	/** Set values for a declared command channel in UE-native units (cm, cm/s, deg, deg/s, scalar). */
	UFUNCTION(BlueprintCallable, Category = "Robot|Commands")
	bool SetChannelValues(FName ChannelName, const TArray<float>& Values);

	UFUNCTION(BlueprintCallable, Category = "Robot|Commands")
	bool SetChannelScalar(FName ChannelName, float Value);

	UFUNCTION(BlueprintCallable, Category = "Robot|Commands")
	bool SetChannelVector2D(FName ChannelName, FVector2D Value);

	UFUNCTION(BlueprintCallable, Category = "Robot|Commands")
	bool SetChannelVector(FName ChannelName, FVector Value);

	UFUNCTION(BlueprintPure, Category = "Robot|Status")
	EUERLRobotState GetRobotState() const;

	UFUNCTION(BlueprintPure, Category = "Robot|Status")
	FUERLRobotTelemetry GetTelemetry() const;

	UFUNCTION(BlueprintPure, Category = "Robot|Status")
	FString GetLastError() const;

	UFUNCTION(BlueprintPure, Category = "Robot|Behavior")
	UUERLPolicyAsset* GetActiveBehavior() const;

	FUERLPolicyController& GetPolicyController();
	const FUERLPolicyController& GetPolicyController() const;

	virtual void RegisterComponentTickFunctions(bool bRegister) override;
	virtual void SetComponentTickEnabled(bool bEnabled) override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void Activate(bool bReset = false) override;
	virtual void Deactivate() override;
	virtual void TickComponent(
		float DeltaTime,
		ELevelTick TickType,
		FActorComponentTickFunction* ThisTickFunction) override;

#if WITH_EDITOR
	virtual EDataValidationResult IsDataValid(FDataValidationContext& Context) const override;
#endif

private:
	struct FUERLPolicyRuntimeSettings BuildRuntimeSettings() const;
	struct FUERLPolicyRuntimeCallbacks BuildRuntimeCallbacks();

	FActorComponentTickFunction BootstrapTickFunction;
	TPimplPtr<FUERLPolicyRuntimeHost> Host;
};
