#include "UERLGenericRobotCommandApplier.h"

#include "UERLActuatorLaw.h"
#include "UERLGenericRobotKinematics.h"
#include "UERLRobotObservationPlan.h"

#include "Chaos/ChaosEngineInterface.h"
#include "Chaos/ChaosConstraintSettings.h"
#include "Chaos/PBDJointConstraintData.h"
#include "Chaos/PBDJointConstraints.h"
#include "Chaos/SimCallbackObject.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/World.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/ConstraintInstance.h"
#include "PhysicsProxy/JointConstraintProxy.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include <limits>

namespace
{
	/** Physics-thread copy of one effort actuator; handles stay owned by the component. */
	struct FSolverStepActuator
	{
		FPhysicsActorHandle Child = nullptr;
		FPhysicsActorHandle Parent = nullptr;
		bool bParentSimulated = false;
		bool bPrismatic = false;
		FTransform ChildRefFrame = FTransform::Identity;
		FTransform ParentRefFrame = FTransform::Identity;
		EUERLJointCoordinate Coordinate = EUERLJointCoordinate::None;
		UERLRobot::FUERLActuatorLawConfig Law;
		int32 TargetIndex = INDEX_NONE;
	};

	/** Physics-thread copy of one revolute angular-drive actuator; proxy stays owned by the constraint. */
	struct FSolverStepDriveActuator
	{
		Chaos::FJointConstraintPhysicsProxy* JointProxy = nullptr;
		EUERLJointCoordinate Coordinate = EUERLJointCoordinate::None;
		bool bTwist = false;
		double Stiffness = 0.0;
		double Damping = 0.0;
		double EffortLimit = 0.0;
		int32 TargetIndex = INDEX_NONE;
	};

	struct FSolverStepInput : public Chaos::FSimCallbackInput
	{
		TArray<FSolverStepActuator> Actuators;
		TArray<FSolverStepDriveActuator> DriveActuators;
		TArray<float> Targets;
		float TorqueScale = 1.0f;
		bool bActuatorsUpdated = false;
		bool bTorqueScaleUpdated = false;
		bool bTargetsUpdated = false;

		void Reset()
		{
			Actuators.Reset();
			DriveActuators.Reset();
			Targets.Reset();
			TorqueScale = 1.0f;
			bActuatorsUpdated = false;
			bTorqueScaleUpdated = false;
			bTargetsUpdated = false;
		}
	};

	struct FSolverStepOutput : public Chaos::FSimCallbackOutput
	{
		int32 CompletedSteps = 0;
		double SolverTime = 0.0;
		double LastDt = 0.0;

		void Reset()
		{
			CompletedSteps = 0;
			SolverTime = 0.0;
			LastDt = 0.0;
		}
	};

	UERLRobot::FUERLActuatorLawConfig MakeActuatorLawConfig(const FUERLActuatorConfig& Actuator)
	{
		const UERLRobot::EUERLActuatorLawMode Mode = Actuator.TargetMode == TEXT("effort")
			? UERLRobot::EUERLActuatorLawMode::Effort
			: UERLRobot::EUERLActuatorLawMode::Position;
		return { Actuator.Stiffness, Actuator.Damping, Actuator.EffortLimit, Mode };
	}

	bool IsDynamicBody(const Chaos::FRigidBodyHandle_Internal& Body)
	{
		const Chaos::EObjectStateType State = Body.ObjectState();
		return State == Chaos::EObjectStateType::Dynamic || State == Chaos::EObjectStateType::Sleeping;
	}

	/** Mirror ApplyGenericRobotActuatorForces for one effort actuator on the physics thread. */
	void ApplySolverStepActuator(const FSolverStepActuator& Actuator, float Target, float TorqueScale)
	{
		if (TorqueScale <= 0.0f)
		{
			return;
		}
		Chaos::FRigidBodyHandle_Internal* Child = Actuator.Child->GetPhysicsThreadAPI();
		Chaos::FRigidBodyHandle_Internal* Parent = Actuator.Parent->GetPhysicsThreadAPI();
		if (!Child || !Parent)
		{
			return;
		}
		const FTransform ChildFrame = ComposeGenericConstraintFrameWorld(
			Actuator.ChildRefFrame, FTransform(Child->R(), Child->X()));
		const FTransform ParentFrame = ComposeGenericConstraintFrameWorld(
			Actuator.ParentRefFrame, FTransform(Parent->R(), Parent->X()));
		const FVector AxisWorld = ChildFrame.TransformVectorNoScale(
			GenericJointCoordinateAxis(Actuator.Coordinate)).GetSafeNormal();
		if (AxisWorld.IsNearlyZero())
		{
			return;
		}
		const float Position = static_cast<float>(MeasureGenericJointPosition(
			ChildFrame, ParentFrame, Actuator.Coordinate));
		const float Velocity = Actuator.bPrismatic
			? static_cast<float>(FVector::DotProduct(
				FChaosEngineInterface::GetWorldVelocityAtPoint_AssumesLocked(Child, ChildFrame.GetLocation())
				- FChaosEngineInterface::GetWorldVelocityAtPoint_AssumesLocked(Parent, ParentFrame.GetLocation()),
				AxisWorld) / 100.0)
			: static_cast<float>(FVector::DotProduct(Child->W() - Parent->W(), AxisWorld));
		double Effort = UERLRobot::ComputeUnifiedActuatorEffort(
			Actuator.Law, Target, Position, Velocity);
		if (TorqueScale != 1.0f)
		{
			Effort *= static_cast<double>(TorqueScale);
		}
		const FVector Vector = AxisWorld * static_cast<float>(
			ConvertGenericJointEffortToChaos(Effort, Actuator.Coordinate));
		const bool bApplyParent = Actuator.bParentSimulated && IsDynamicBody(*Parent);
		if (Actuator.bPrismatic)
		{
			const FVector Anchor = (ChildFrame.GetLocation() + ParentFrame.GetLocation()) * 0.5;
			if (IsDynamicBody(*Child))
			{
				FChaosEngineInterface::AddForceAtPosition_AssumesLocked(
					Actuator.Child, Vector, Anchor, true, false, true);
			}
			if (bApplyParent)
			{
				FChaosEngineInterface::AddForceAtPosition_AssumesLocked(
					Actuator.Parent, -Vector, Anchor, true, false, true);
			}
		}
		else
		{
			if (IsDynamicBody(*Child))
			{
				FChaosEngineInterface::AddTorque_AssumesLocked(Actuator.Child, Vector, true, false, true);
			}
			if (bApplyParent)
			{
				FChaosEngineInterface::AddTorque_AssumesLocked(Actuator.Parent, -Vector, true, false, true);
			}
		}
	}

	/** Mirror ConfigureGenericRobotRevoluteAngularDrive + UpdateAngularDrive_AssumesLocked on PT. */
	void ApplySolverStepDriveParams(
		Chaos::FPBDJointConstraintHandle& HandlePT,
		const FSolverStepDriveActuator& Drive,
		float TorqueScale)
	{
		Chaos::FPBDJointSettings Settings = HandlePT.GetSettings();
		Settings.bAngularSLerpPositionDriveEnabled = false;
		Settings.bAngularSLerpVelocityDriveEnabled = false;
		Settings.AngularDriveForceMode = Chaos::EJointForceMode::Force;
		if (TorqueScale <= 0.0f)
		{
			Settings.bAngularTwistPositionDriveEnabled = false;
			Settings.bAngularSwingPositionDriveEnabled = false;
			Settings.bAngularTwistVelocityDriveEnabled = false;
			Settings.bAngularSwingVelocityDriveEnabled = false;
			Settings.AngularDriveStiffness = Chaos::FVec3(0.0);
			Settings.AngularDriveDamping = Chaos::FVec3(0.0);
			Settings.AngularDriveMaxTorque = Chaos::FVec3(0.0);
		}
		else
		{
			Settings.bAngularTwistPositionDriveEnabled = Drive.bTwist;
			Settings.bAngularSwingPositionDriveEnabled = !Drive.bTwist;
			Settings.bAngularTwistVelocityDriveEnabled = Drive.bTwist;
			Settings.bAngularSwingVelocityDriveEnabled = !Drive.bTwist;
			const double StiffnessScale = Chaos::ConstraintSettings::AngularDriveStiffnessScale();
			const double DampingScale = Chaos::ConstraintSettings::AngularDriveDampingScale();
			const double Scale = (TorqueScale == 1.0f) ? 1.0 : static_cast<double>(TorqueScale);
			const float StiffnessGT = static_cast<float>((Drive.Stiffness * Scale) * 10000.0 / StiffnessScale);
			const float DampingGT = static_cast<float>((Drive.Damping * Scale) * 10000.0 / DampingScale);
			const float MaxTorqueGT = static_cast<float>((Drive.EffortLimit * Scale) * 10000.0);
			// Match PhysInterface_Chaos::UpdateAngularDrive_AssumesLocked (X=Twist, Y=Swing, Z=Swing).
			Settings.AngularDriveStiffness = StiffnessScale * Chaos::FVec3(StiffnessGT, StiffnessGT, StiffnessGT);
			Settings.AngularDriveDamping = DampingScale * Chaos::FVec3(DampingGT, DampingGT, DampingGT);
			Settings.AngularDriveMaxTorque = Chaos::FVec3(MaxTorqueGT, MaxTorqueGT, MaxTorqueGT);
		}
		HandlePT.SetSettings(Settings);
	}

	class FSolverStepCallback final
		: public Chaos::TSimCallbackObject<
			FSolverStepInput,
			FSolverStepOutput,
			Chaos::ESimCallbackOptions::Presimulate | Chaos::ESimCallbackOptions::PostSolve>
	{
	public:
		virtual FName GetFNameForStatId() const override
		{
			const static FLazyName StaticName("UERLGenericRobotSolverStepCommands");
			return StaticName;
		}

	private:
		virtual void OnPreSimulate_Internal() override
		{
			// Runs once per Chaos solver step (Sync substep or Async PT step);
			// published targets and drive settings persist until the next GT publication.
			if (const FSolverStepInput* Input = GetConsumerInput_Internal())
			{
				if (Input->bActuatorsUpdated)
				{
					Actuators = Input->Actuators;
					DriveActuators = Input->DriveActuators;
					LastAppliedDriveTargets.Init(std::numeric_limits<float>::quiet_NaN(), DriveActuators.Num());
					bDriveParamsDirty = true;
				}
				if (Input->bTorqueScaleUpdated || !FMath::IsNearlyEqual(TorqueScale, Input->TorqueScale))
				{
					TorqueScale = Input->TorqueScale;
					for (float& Cached : LastAppliedDriveTargets)
					{
						Cached = std::numeric_limits<float>::quiet_NaN();
					}
					bDriveParamsDirty = true;
				}
				if (Input->bTargetsUpdated || Input->bActuatorsUpdated)
				{
					Targets = Input->Targets;
					bTargetsDirty = true;
				}
			}

			bool bAllDriveHandlesReady = true;
			for (int32 DriveIdx = 0; DriveIdx < DriveActuators.Num(); ++DriveIdx)
			{
				const FSolverStepDriveActuator& Drive = DriveActuators[DriveIdx];
				Chaos::FPBDJointConstraintHandle* HandlePT = Drive.JointProxy
					? Drive.JointProxy->GetHandle() : nullptr;
				if (!HandlePT)
				{
					bAllDriveHandlesReady = false;
					continue;
				}
				if (bDriveParamsDirty)
				{
					ApplySolverStepDriveParams(*HandlePT, Drive, TorqueScale);
				}
				if (TorqueScale > 0.0f && Targets.IsValidIndex(Drive.TargetIndex))
				{
					const float Target = Targets[Drive.TargetIndex];
					if (FMath::IsFinite(Target))
					{
						float& Cached = LastAppliedDriveTargets[DriveIdx];
						if (bDriveParamsDirty || bTargetsDirty || !FMath::IsFinite(Cached) || Cached != Target)
						{
							Cached = Target;
							HandlePT->SetAngularDrivePositionTarget(
								FQuat(GenericJointCoordinateAxis(Drive.Coordinate), Target));
						}
					}
				}
			}
			if (bAllDriveHandlesReady)
			{
				bDriveParamsDirty = false;
				bTargetsDirty = false;
			}

			if (TorqueScale <= 0.0f)
			{
				return;
			}
			for (const FSolverStepActuator& Actuator : Actuators)
			{
				if (Targets.IsValidIndex(Actuator.TargetIndex))
				{
					ApplySolverStepActuator(Actuator, Targets[Actuator.TargetIndex], TorqueScale);
				}
			}
		}

		virtual void OnPostSolve_Internal() override
		{
			const double StepDt = static_cast<double>(GetDeltaTime_Internal());
			if (!FMath::IsFinite(StepDt) || StepDt <= 0.0)
			{
				return;
			}
			CompletedSteps_Internal += 1;
			AccumulatedSolverTime_Internal += StepDt;
			FSolverStepOutput& Output = GetProducerOutputData_Internal();
			Output.CompletedSteps = CompletedSteps_Internal;
			Output.SolverTime = AccumulatedSolverTime_Internal;
			Output.LastDt = StepDt;
		}

		TArray<FSolverStepActuator> Actuators;
		TArray<FSolverStepDriveActuator> DriveActuators;
		TArray<float> LastAppliedDriveTargets;
		TArray<float> Targets;
		float TorqueScale = 1.0f;
		bool bDriveParamsDirty = false;
		bool bTargetsDirty = false;
		int32 CompletedSteps_Internal = 0;
		double AccumulatedSolverTime_Internal = 0.0;
	};

	Chaos::FPhysicsSolver* WorldSolver(UWorld* World)
	{
		FPhysScene* Scene = World ? World->GetPhysicsScene() : nullptr;
		return Scene ? Scene->GetSolver() : nullptr;
	}
}

bool IsGenericRobotDriveActuator(const FUERLActuatorConfig& Actuator)
{
	return Actuator.TargetMode == TEXT("position") && Actuator.CoordinateType == TEXT("revolute");
}

void ConfigureGenericRobotRevoluteAngularDrive(
	FConstraintInstance& Constraint,
	const FUERLActuatorConfig& Actuator,
	float TorqueScale)
{
	// TwistAndSwing drives only the unlocked swing axis, so one swing flag
	// serves both swing1 (Z) and swing2 (Y) coordinates.
	const bool bTwist = Actuator.Coordinate == UERLJointCoordinateName(EUERLJointCoordinate::Twist);
	Constraint.SetAngularDriveMode(EAngularDriveMode::TwistAndSwing);
	if (TorqueScale <= 0.0f)
	{
		Constraint.SetOrientationDriveTwistAndSwing(false, false);
		Constraint.SetAngularVelocityDriveTwistAndSwing(false, false);
		Constraint.SetAngularDriveParams(0.0f, 0.0f, 0.0f);
		Constraint.SetAngularDriveAccelerationMode(false);
		return;
	}
	Constraint.SetOrientationDriveTwistAndSwing(bTwist, !bTwist);
	Constraint.SetAngularVelocityDriveTwistAndSwing(bTwist, !bTwist);
	// UE scales angular drive gains when it builds the Chaos constraint.
	// Actuator gains are physical SI gains, so compensate at this boundary.
	// Keep the global engine settings and the torque cap unchanged.
	const double StiffnessScale = Chaos::ConstraintSettings::AngularDriveStiffnessScale();
	const double DampingScale = Chaos::ConstraintSettings::AngularDriveDampingScale();
	checkf(FMath::IsFinite(StiffnessScale) && StiffnessScale > 0.0
		&& FMath::IsFinite(DampingScale) && DampingScale > 0.0,
		TEXT("generic Robot SI angular drive gains require positive finite Chaos gain scales"));
	if (TorqueScale == 1.0f)
	{
		Constraint.SetAngularDriveParams(
			static_cast<float>(Actuator.Stiffness * 10000.0 / StiffnessScale),
			static_cast<float>(Actuator.Damping * 10000.0 / DampingScale),
			static_cast<float>(Actuator.EffortLimit * 10000.0));
	}
	else
	{
		const double Scale = static_cast<double>(TorqueScale);
		Constraint.SetAngularDriveParams(
			static_cast<float>((Actuator.Stiffness * Scale) * 10000.0 / StiffnessScale),
			static_cast<float>((Actuator.Damping * Scale) * 10000.0 / DampingScale),
			static_cast<float>((Actuator.EffortLimit * Scale) * 10000.0));
	}
	Constraint.SetAngularDriveAccelerationMode(false);
}

void ConfigureGenericRobotRevoluteAngularDrives(
	USkeletalMeshComponent& Component,
	const TArray<int32>& ConstraintIndices,
	TConstArrayView<FUERLActuatorConfig> Actuators,
	float TorqueScale)
{
	for (const FUERLActuatorConfig& Actuator : Actuators)
	{
		if (!IsGenericRobotDriveActuator(Actuator))
		{
			continue;
		}
		checkf(
			ConstraintIndices.IsValidIndex(Actuator.JointIndex),
			TEXT("generic Robot revolute drive has invalid joint index %d"), Actuator.JointIndex);
		FConstraintInstance* Constraint = Component.GetConstraintInstanceByIndex(
			ConstraintIndices[Actuator.JointIndex]);
		checkf(Constraint, TEXT("generic Robot revolute drive has no runtime constraint"));
		ConfigureGenericRobotRevoluteAngularDrive(*Constraint, Actuator, TorqueScale);
	}
}

bool ApplyGenericRobotActuatorForces(
	const FUERLRobotCommandSlotView& Slot,
	const FUERLRobotTopology& Topology,
	TConstArrayView<FUERLActuatorConfig> Actuators,
	FString& OutError,
	float TorqueScale)
{
	if (!Slot.Component || !Slot.ConstraintIndices || !Slot.Targets
		|| Slot.Targets->Num() < Actuators.Num())
	{
		OutError = TEXT("generic Robot actuator target cache is not initialized");
		return false;
	}


	for (const FUERLActuatorConfig& Actuator : Actuators)
	{
		if (!Topology.Joints.IsValidIndex(Actuator.JointIndex)
			|| !Slot.ConstraintIndices->IsValidIndex(Actuator.JointIndex)
			|| !Slot.Targets->IsValidIndex(Actuator.Index))
		{
			OutError = FString::Printf(
				TEXT("generic Robot actuator %d has an invalid cached joint index"), Actuator.Index);
			return false;
		}
		const FUERLJointTopology& Joint = Topology.Joints[Actuator.JointIndex];
		if (!Topology.BodyNames.IsValidIndex(Joint.ChildBodyIndex)
			|| !Topology.BodyNames.IsValidIndex(Joint.ParentBodyIndex))
		{
			OutError = FString::Printf(
				TEXT("generic Robot actuator '%s' has invalid joint bodies"),
				*Actuator.JointName.ToString());
			return false;
		}
		FConstraintInstance* Constraint = (Slot.Constraints && Slot.Constraints->IsValidIndex(Actuator.JointIndex))
			? (*Slot.Constraints)[Actuator.JointIndex]
			: Slot.Component->GetConstraintInstanceByIndex((*Slot.ConstraintIndices)[Actuator.JointIndex]);
		if (!Constraint)
		{
			OutError = FString::Printf(
				TEXT("generic Robot actuator '%s' has no runtime constraint"),
				*Actuator.JointName.ToString());
			return false;
		}
		// Chaos owns the position drive. Skip world-transform body locks when setting drive targets,
		// and skip redundant FRotator/FQuat work when the target float is unchanged since last apply/reset.
		if (IsGenericRobotDriveActuator(Actuator))
		{
			const float Target = (*Slot.Targets)[Actuator.Index];
			if (Slot.LastAppliedDriveTargets && Slot.LastAppliedDriveTargets->IsValidIndex(Actuator.Index))
			{
				float& CachedTarget = (*Slot.LastAppliedDriveTargets)[Actuator.Index];
				if (FMath::IsFinite(CachedTarget) && CachedTarget == Target)
				{
					continue;
				}
				CachedTarget = Target;
			}
			Constraint->SetAngularOrientationTarget(FQuat(
				GenericJointCoordinateAxis(Joint.Coordinate),
				Target));
			continue;
		}

		const FName ChildName = Topology.BodyNames[Joint.ChildBodyIndex];
		const FName ParentName = Topology.BodyNames[Joint.ParentBodyIndex];
		FBodyInstance* ChildInstance = (Slot.BodyInstances && Slot.BodyInstances->IsValidIndex(Joint.ChildBodyIndex))
			? (*Slot.BodyInstances)[Joint.ChildBodyIndex]
			: Slot.Component->GetBodyInstance(ChildName);
		FBodyInstance* ParentInstance = (Slot.BodyInstances && Slot.BodyInstances->IsValidIndex(Joint.ParentBodyIndex))
			? (*Slot.BodyInstances)[Joint.ParentBodyIndex]
			: Slot.Component->GetBodyInstance(ParentName);
		if (!ChildInstance || !ParentInstance)
		{
			OutError = FString::Printf(
				TEXT("generic Robot actuator '%s' has no runtime body instance"),
				*Actuator.JointName.ToString());
			return false;
		}
		const FTransform ChildFrame = ComposeGenericConstraintFrameWorld(
			Constraint->GetRefFrame(EConstraintFrame::Frame1),
			ChildInstance->GetUnrealWorldTransform());
		const FTransform ParentFrame = ComposeGenericConstraintFrameWorld(
			Constraint->GetRefFrame(EConstraintFrame::Frame2),
			ParentInstance->GetUnrealWorldTransform());
		const FVector AxisWorld = ChildFrame.TransformVectorNoScale(
			GenericJointCoordinateAxis(Joint.Coordinate)).GetSafeNormal();
		if (AxisWorld.IsNearlyZero())
		{
			OutError = FString::Printf(
				TEXT("generic Robot actuator '%s' has a zero constraint axis"),
				*Actuator.JointName.ToString());
			return false;
		}

		const float Position = static_cast<float>(
			MeasureGenericJointPosition(ChildFrame, ParentFrame, Joint.Coordinate));
		float Velocity = 0.0f;
		if (IsGenericAngularCoordinate(Joint.Coordinate))
		{
			const FVector RelAngVel = ChildInstance->GetUnrealWorldAngularVelocityInRadians()
				- ParentInstance->GetUnrealWorldAngularVelocityInRadians();
			Velocity = static_cast<float>(FVector::DotProduct(RelAngVel, AxisWorld));
		}
		else
		{
			const FVector RelLinVel = ChildInstance->GetUnrealWorldVelocityAtPoint(ChildFrame.GetLocation())
				- ParentInstance->GetUnrealWorldVelocityAtPoint(ParentFrame.GetLocation());
			Velocity = static_cast<float>(FVector::DotProduct(RelLinVel, AxisWorld) / 100.0);
		}
		const UERLRobot::FUERLActuatorLawConfig Law = MakeActuatorLawConfig(Actuator);
		if (TorqueScale <= 0.0f)
		{
			continue;
		}
		double Effort = UERLRobot::ComputeUnifiedActuatorEffort(
			Law, (*Slot.Targets)[Actuator.Index], Position, Velocity);
		if (TorqueScale != 1.0f)
		{
			Effort *= static_cast<double>(TorqueScale);
		}
		const FVector Anchor = (ChildFrame.GetLocation() + ParentFrame.GetLocation()) * 0.5;
		const bool bParentSimulated = Topology.BodyMotionTypes.IsValidIndex(Joint.ParentBodyIndex)
			&& Topology.BodyMotionTypes[Joint.ParentBodyIndex] == EUERLBodyMotionType::Simulated;
		if (Actuator.CoordinateType == TEXT("prismatic"))
		{
			const FVector Force = AxisWorld * static_cast<float>(
				ConvertGenericJointEffortToChaos(Effort, Joint.Coordinate));
			Slot.Component->AddForceAtLocation(Force, Anchor, ChildName);
			if (bParentSimulated)
			{
				Slot.Component->AddForceAtLocation(-Force, Anchor, ParentName);
			}
		}
		else if (Actuator.CoordinateType == TEXT("revolute"))
		{
			// Apply SI torque along the constraint Frame1 world axis.
			const FVector Torque = AxisWorld * static_cast<float>(
				ConvertGenericJointEffortToChaos(Effort, Joint.Coordinate));
			Slot.Component->AddTorqueInRadians(Torque, ChildName, false);
			if (bParentSimulated)
			{
				Slot.Component->AddTorqueInRadians(-Torque, ParentName, false);
			}
		}
		else
		{
			OutError = FString::Printf(
				TEXT("generic Robot actuator '%s' has an unknown coordinate type"),
				*Actuator.JointName.ToString());
			return false;
		}
	}
	return true;
}

class FUERLGenericRobotSolverStepCommands::FImpl
{
public:
	TWeakObjectPtr<UWorld> World;
	FSolverStepCallback* Callback = nullptr;
	TArray<FSolverStepActuator> Actuators;
	TArray<FSolverStepDriveActuator> DriveActuators;
	TArray<float> LastTargets;
	float CurrentTorqueScale = 1.0f;
	int32 CachedCompletedSteps = 0;
	double CachedSolverTime = 0.0;
	double CachedLastDt = 0.0;

	bool BuildActuators(
		const FUERLRobotCommandSlotView& Slot,
		const FUERLRobotTopology& Topology,
		TConstArrayView<FUERLActuatorConfig> InActuators,
		TArray<FSolverStepActuator>& OutSolverActuators,
		TArray<FSolverStepDriveActuator>& OutDriveActuators,
		FString& OutError) const
	{
		OutSolverActuators.Reset();
		OutDriveActuators.Reset();
		if (!Slot.Component || !Slot.ConstraintIndices)
		{
			OutError = TEXT("generic Robot solver-step commands have no Slot component");
			return false;
		}
		for (const FUERLActuatorConfig& Actuator : InActuators)
		{
			const FUERLJointTopology* Joint = Topology.Joints.IsValidIndex(Actuator.JointIndex)
				? &Topology.Joints[Actuator.JointIndex] : nullptr;
			FConstraintInstance* Constraint = Joint && Slot.ConstraintIndices->IsValidIndex(Actuator.JointIndex)
				? Slot.Component->GetConstraintInstanceByIndex((*Slot.ConstraintIndices)[Actuator.JointIndex])
				: nullptr;
			if (!Constraint)
			{
				OutError = FString::Printf(
					TEXT("generic Robot actuator '%s' has no runtime constraint"),
					*Actuator.JointName.ToString());
				return false;
			}
			if (IsGenericRobotDriveActuator(Actuator))
			{
				const FPhysicsConstraintHandle& HandleRef = Constraint->ConstraintHandle;
				Chaos::FJointConstraintPhysicsProxy* JointProxy = nullptr;
				if (HandleRef.IsValid() && HandleRef.Constraint->IsType(Chaos::EConstraintType::JointConstraintType))
				{
					Chaos::FJointConstraint* JointConstraint =
						static_cast<Chaos::FJointConstraint*>(HandleRef.Constraint);
					JointProxy = JointConstraint
						? JointConstraint->GetProxy<Chaos::FJointConstraintPhysicsProxy>() : nullptr;
				}
				if (!JointProxy)
				{
					OutError = FString::Printf(
						TEXT("generic Robot drive actuator '%s' has no Chaos joint physics proxy"),
						*Actuator.JointName.ToString());
					return false;
				}
				FSolverStepDriveActuator& Drive = OutDriveActuators.AddDefaulted_GetRef();
				Drive.JointProxy = JointProxy;
				Drive.Coordinate = Joint->Coordinate;
				Drive.bTwist = Actuator.Coordinate == UERLJointCoordinateName(EUERLJointCoordinate::Twist);
				Drive.Stiffness = Actuator.Stiffness;
				Drive.Damping = Actuator.Damping;
				Drive.EffortLimit = Actuator.EffortLimit;
				Drive.TargetIndex = Actuator.Index;
				continue;
			}
			FBodyInstance* ChildInstance = Joint && Topology.BodyNames.IsValidIndex(Joint->ChildBodyIndex)
				? Slot.Component->GetBodyInstance(Topology.BodyNames[Joint->ChildBodyIndex]) : nullptr;
			FBodyInstance* ParentInstance = Joint && Topology.BodyNames.IsValidIndex(Joint->ParentBodyIndex)
				? Slot.Component->GetBodyInstance(Topology.BodyNames[Joint->ParentBodyIndex]) : nullptr;
			if (!ChildInstance || !ParentInstance
				|| !ChildInstance->GetPhysicsActorHandle() || !ParentInstance->GetPhysicsActorHandle())
			{
				OutError = FString::Printf(
					TEXT("generic Robot actuator '%s' has no runtime physics bodies"),
					*Actuator.JointName.ToString());
				return false;
			}
			FSolverStepActuator& SolverActuator = OutSolverActuators.AddDefaulted_GetRef();
			SolverActuator.Child = ChildInstance->GetPhysicsActorHandle();
			SolverActuator.Parent = ParentInstance->GetPhysicsActorHandle();
			SolverActuator.bParentSimulated = Topology.BodyMotionTypes.IsValidIndex(Joint->ParentBodyIndex)
				&& Topology.BodyMotionTypes[Joint->ParentBodyIndex] == EUERLBodyMotionType::Simulated;
			SolverActuator.bPrismatic = Actuator.CoordinateType == TEXT("prismatic");
			SolverActuator.ChildRefFrame = Constraint->GetRefFrame(EConstraintFrame::Frame1);
			SolverActuator.ParentRefFrame = Constraint->GetRefFrame(EConstraintFrame::Frame2);
			SolverActuator.Coordinate = Joint->Coordinate;
			SolverActuator.Law = MakeActuatorLawConfig(Actuator);
			SolverActuator.TargetIndex = Actuator.Index;
		}
		return true;
	}

	void PushInput(bool bActuatorsUpdated, bool bTorqueScaleUpdated, bool bTargetsUpdated)
	{
		if (!Callback)
		{
			return;
		}
		FSolverStepInput* Input = Callback->GetProducerInputData_External();
		if (bActuatorsUpdated)
		{
			Input->Actuators = Actuators;
			Input->DriveActuators = DriveActuators;
			Input->bActuatorsUpdated = true;
		}
		if (bTorqueScaleUpdated)
		{
			Input->bTorqueScaleUpdated = true;
		}
		if (bTargetsUpdated || bActuatorsUpdated)
		{
			Input->Targets = LastTargets;
			Input->bTargetsUpdated = true;
		}
		Input->TorqueScale = CurrentTorqueScale;
	}
};

FUERLGenericRobotSolverStepCommands::FUERLGenericRobotSolverStepCommands()
	: Impl(MakeUnique<FImpl>())
{
}

FUERLGenericRobotSolverStepCommands::~FUERLGenericRobotSolverStepCommands()
{
	Unregister();
}

bool FUERLGenericRobotSolverStepCommands::Register(
	UWorld& World,
	const FUERLRobotCommandSlotView& Slot,
	const FUERLRobotTopology& Topology,
	TConstArrayView<FUERLActuatorConfig> Actuators,
	FString& OutError)
{
	Unregister();
	TArray<FSolverStepActuator> SolverActuators;
	TArray<FSolverStepDriveActuator> DriveActuators;
	if (!Impl->BuildActuators(Slot, Topology, Actuators, SolverActuators, DriveActuators, OutError))
	{
		return false;
	}
	if (SolverActuators.IsEmpty() && DriveActuators.IsEmpty())
	{
		return true;
	}
	Chaos::FPhysicsSolver* Solver = WorldSolver(&World);
	if (!Solver)
	{
		OutError = TEXT("generic Robot solver-step commands require a World Chaos solver");
		return false;
	}
	Impl->World = &World;
	Impl->Actuators = MoveTemp(SolverActuators);
	Impl->DriveActuators = MoveTemp(DriveActuators);
	Impl->CurrentTorqueScale = 1.0f;
	Impl->CachedCompletedSteps = 0;
	Impl->CachedSolverTime = 0.0;
	Impl->CachedLastDt = 0.0;
	Impl->Callback = Solver->CreateAndRegisterSimCallbackObject_External<FSolverStepCallback>();
	if (Slot.Targets)
	{
		Impl->LastTargets.Reset(Slot.Targets->Num());
		Impl->LastTargets.Append(Slot.Targets->GetData(), Slot.Targets->Num());
	}
	Impl->PushInput(true, true, Slot.Targets != nullptr);
	return true;
}

bool FUERLGenericRobotSolverStepCommands::UpdateActuators(
	UWorld& World,
	const FUERLRobotCommandSlotView& Slot,
	const FUERLRobotTopology& Topology,
	TConstArrayView<FUERLActuatorConfig> Actuators,
	FString& OutError)
{
	TArray<FSolverStepActuator> SolverActuators;
	TArray<FSolverStepDriveActuator> DriveActuators;
	if (!Impl->BuildActuators(Slot, Topology, Actuators, SolverActuators, DriveActuators, OutError))
	{
		return false;
	}
	if (SolverActuators.IsEmpty() && DriveActuators.IsEmpty())
	{
		Impl->Actuators.Reset();
		Impl->DriveActuators.Reset();
		if (Impl->Callback)
		{
			Impl->PushInput(true, false, false);
		}
		return true;
	}
	if (!Impl->Callback)
	{
		Chaos::FPhysicsSolver* Solver = WorldSolver(&World);
		if (!Solver)
		{
			OutError = TEXT("generic Robot solver-step commands require a World Chaos solver");
			return false;
		}
		Impl->World = &World;
		Impl->CachedCompletedSteps = 0;
		Impl->CachedSolverTime = 0.0;
		Impl->CachedLastDt = 0.0;
		Impl->Callback = Solver->CreateAndRegisterSimCallbackObject_External<FSolverStepCallback>();
	}
	Impl->Actuators = MoveTemp(SolverActuators);
	Impl->DriveActuators = MoveTemp(DriveActuators);
	if (Slot.Targets)
	{
		Impl->LastTargets.Reset(Slot.Targets->Num());
		Impl->LastTargets.Append(Slot.Targets->GetData(), Slot.Targets->Num());
	}
	Impl->PushInput(true, true, Slot.Targets != nullptr);
	return true;
}

void FUERLGenericRobotSolverStepCommands::PublishTargets(TConstArrayView<float> Targets)
{
	PublishTargets(Targets, Impl->CurrentTorqueScale);
}

void FUERLGenericRobotSolverStepCommands::PublishTargets(TConstArrayView<float> Targets, float TorqueScale)
{
	const bool bScaleChanged = !FMath::IsNearlyEqual(Impl->CurrentTorqueScale, TorqueScale);
	Impl->LastTargets.Reset(Targets.Num());
	Impl->LastTargets.Append(Targets.GetData(), Targets.Num());
	Impl->CurrentTorqueScale = TorqueScale;
	Impl->PushInput(false, bScaleChanged, true);
}

void FUERLGenericRobotSolverStepCommands::SetTorqueScale(float TorqueScale)
{
	Impl->CurrentTorqueScale = TorqueScale;
	Impl->PushInput(false, true, false);
}

bool FUERLGenericRobotSolverStepCommands::HasActiveCallback() const
{
	return Impl && Impl->Callback != nullptr && Impl->World.IsValid();
}

bool FUERLGenericRobotSolverStepCommands::ReadCompletedClock(
	int32& OutCompletedSteps,
	double& OutSolverTime,
	double& OutLastDt) const
{
	if (!HasActiveCallback())
	{
		return false;
	}
	while (Chaos::TSimCallbackOutputHandle<FSolverStepOutput> Output = Impl->Callback->PopOutputData_External())
	{
		if (Output->CompletedSteps >= Impl->CachedCompletedSteps
			&& FMath::IsFinite(Output->SolverTime)
			&& FMath::IsFinite(Output->LastDt))
		{
			Impl->CachedCompletedSteps = Output->CompletedSteps;
			Impl->CachedSolverTime = Output->SolverTime;
			Impl->CachedLastDt = Output->LastDt;
		}
	}
	OutCompletedSteps = Impl->CachedCompletedSteps;
	OutSolverTime = Impl->CachedSolverTime;
	OutLastDt = Impl->CachedLastDt;
	return true;
}

void FUERLGenericRobotSolverStepCommands::Unregister()
{
	if (Impl->Callback)
	{
		if (Chaos::FPhysicsSolver* Solver = WorldSolver(Impl->World.Get()))
		{
			Solver->UnregisterAndFreeSimCallbackObject_External(Impl->Callback);
		}
	}
	Impl->Callback = nullptr;
	Impl->World.Reset();
	Impl->Actuators.Reset();
	Impl->DriveActuators.Reset();
	Impl->LastTargets.Reset();
	Impl->CurrentTorqueScale = 1.0f;
	Impl->CachedCompletedSteps = 0;
	Impl->CachedSolverTime = 0.0;
	Impl->CachedLastDt = 0.0;
}
