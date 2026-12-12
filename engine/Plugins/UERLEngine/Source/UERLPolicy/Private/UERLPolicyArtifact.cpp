#include "UERLPolicyArtifact.h"

#include "Dom/JsonObject.h"
#include "Misc/FileHelper.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

namespace UERLPolicyArtifactDetail
{
	constexpr int32 GUERLPolicyArtifactMagicSize = 8;
	constexpr ANSICHAR GUERLPolicyArtifactMagic[GUERLPolicyArtifactMagicSize] = {
		'U', 'E', 'R', 'L', 'P', 'O', 'L', '\0'};
	constexpr uint32 GUERLPolicyArtifactFormatVersion = 1;
	const TCHAR* GUERLControlCoordinateFrame = TEXT("ue_left_handed_z_up");

	bool ArtifactFail(FString& OutError, const FString& Message)
	{
		OutError = Message;
		return false;
	}

	bool RejectUnknownKeys(
		const TSharedPtr<FJsonObject>& Object,
		TConstArrayView<const TCHAR*> AllowedKeys,
		const TCHAR* Context,
		FString& OutError)
	{
		for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : Object->Values)
		{
			bool bAllowed = false;
			for (const TCHAR* Allowed : AllowedKeys)
			{
				if (Pair.Key.Equals(Allowed, ESearchCase::CaseSensitive))
				{
					bAllowed = true;
					break;
				}
			}
			if (!bAllowed)
			{
				return ArtifactFail(
					OutError,
					FString::Printf(TEXT("%s contains unknown key '%s'"), Context, *Pair.Key));
			}
		}
		return true;
	}

	bool TryGetStrictString(
		const TSharedPtr<FJsonObject>& Object,
		const TCHAR* Field,
		FString& OutText)
	{
		const TSharedPtr<FJsonValue> Value = Object->TryGetField(Field);
		return Value.IsValid() && Value->Type == EJson::String && Value->TryGetString(OutText);
	}

	bool TryGetStrictInt32(
		const TSharedPtr<FJsonValue>& Value,
		int32 MinValue,
		int32& OutInt)
	{
		if (!Value.IsValid() || Value->Type != EJson::Number)
		{
			return false;
		}
		double Number = 0.0;
		if (!Value->TryGetNumber(Number) || !FMath::IsFinite(Number))
		{
			return false;
		}
		if (FMath::FloorToDouble(Number) != Number
			|| Number < static_cast<double>(MinValue)
			|| Number > static_cast<double>(TNumericLimits<int32>::Max()))
		{
			return false;
		}
		OutInt = static_cast<int32>(Number);
		return true;
	}

	bool TryGetRequiredObjectField(
		const TSharedPtr<FJsonObject>& Root,
		const TCHAR* FieldName,
		TSharedPtr<FJsonObject>& OutObject,
		FString& OutError)
	{
		const TSharedPtr<FJsonObject>* ObjectPtr = nullptr;
		if (!Root->TryGetObjectField(FieldName, ObjectPtr) || !ObjectPtr || !ObjectPtr->IsValid())
		{
			return ArtifactFail(
				OutError,
				FString::Printf(TEXT("missing required field '%s'"), FieldName));
		}
		OutObject = *ObjectPtr;
		return true;
	}

	bool IsValidPositiveInt32Double(double Value)
	{
		return FMath::IsFinite(Value)
			&& FMath::FloorToDouble(Value) == Value
			&& Value >= 1.0
			&& Value <= static_cast<double>(TNumericLimits<int32>::Max());
	}

	bool ParseFiniteFloatArray(
		const TSharedPtr<FJsonObject>& Object,
		const TCHAR* Field,
		int32 ExpectedWidth,
		const FString& ChannelName,
		TArray<float>& OutValues,
		FString& OutError)
	{
		const TSharedPtr<FJsonValue> FieldValue = Object->TryGetField(Field);
		if (!FieldValue.IsValid() || FieldValue->Type != EJson::Array)
		{
			return ArtifactFail(
				OutError,
				FString::Printf(TEXT("control_interface.channels.%s.%s must be an array"), *ChannelName, Field));
		}
		const TArray<TSharedPtr<FJsonValue>>& Items = FieldValue->AsArray();
		if (Items.Num() != ExpectedWidth)
		{
			return ArtifactFail(
				OutError,
				FString::Printf(
					TEXT("control_interface.channels.%s.%s length %d != width %d"),
					*ChannelName,
					Field,
					Items.Num(),
					ExpectedWidth));
		}
		OutValues.Reset(ExpectedWidth);
		for (int32 Index = 0; Index < Items.Num(); ++Index)
		{
			const TSharedPtr<FJsonValue>& Item = Items[Index];
			if (!Item.IsValid() || Item->Type != EJson::Number)
			{
				return ArtifactFail(
					OutError,
					FString::Printf(
						TEXT("control_interface.channels.%s.%s[%d] must be a finite number"),
						*ChannelName,
						Field,
						Index));
			}
			double Number = 0.0;
			if (!Item->TryGetNumber(Number) || !FMath::IsFinite(Number))
			{
				return ArtifactFail(
					OutError,
					FString::Printf(
						TEXT("control_interface.channels.%s.%s[%d] must be finite"),
						*ChannelName,
						Field,
						Index));
			}
			const float FloatValue = static_cast<float>(Number);
			if (!FMath::IsFinite(FloatValue))
			{
				return ArtifactFail(
					OutError,
					FString::Printf(
						TEXT("control_interface.channels.%s.%s[%d] overflows float"),
						*ChannelName,
						Field,
						Index));
			}
			OutValues.Add(FloatValue);
		}
		return true;
	}

	bool IsSupportedControlUnit(const FString& UnitText)
	{
		static constexpr const TCHAR* SupportedUnits[] = {
			TEXT("m/s"),
			TEXT("rad/s"),
			TEXT("m"),
			TEXT("rad"),
			TEXT("scalar"),
		};
		for (const TCHAR* Unit : SupportedUnits)
		{
			if (UnitText.Equals(Unit, ESearchCase::CaseSensitive))
			{
				return true;
			}
		}
		return false;
	}

	bool ParseControlUnitArray(
		const TSharedPtr<FJsonObject>& Object,
		int32 ExpectedWidth,
		const FString& ChannelName,
		TArray<FName>& OutUnits,
		FString& OutError)
	{
		const TSharedPtr<FJsonValue> FieldValue = Object->TryGetField(TEXT("units"));
		if (!FieldValue.IsValid() || FieldValue->Type != EJson::Array)
		{
			return ArtifactFail(
				OutError,
				FString::Printf(TEXT("control_interface.channels.%s.units must be an array"), *ChannelName));
		}
		const TArray<TSharedPtr<FJsonValue>>& Items = FieldValue->AsArray();
		if (Items.Num() != ExpectedWidth)
		{
			return ArtifactFail(
				OutError,
				FString::Printf(
					TEXT("control_interface.channels.%s.units length %d != width %d"),
					*ChannelName,
					Items.Num(),
					ExpectedWidth));
		}
		OutUnits.Reset(ExpectedWidth);
		for (int32 Index = 0; Index < Items.Num(); ++Index)
		{
			const TSharedPtr<FJsonValue>& Item = Items[Index];
			FString UnitText;
			if (!Item.IsValid() || Item->Type != EJson::String || !Item->TryGetString(UnitText) || !IsSupportedControlUnit(UnitText))
			{
				return ArtifactFail(
					OutError,
					FString::Printf(
						TEXT("control_interface.channels.%s.units[%d] has unsupported unit '%s'"),
						*ChannelName,
						Index,
						*UnitText));
			}
			OutUnits.Add(FName(*UnitText));
		}
		return true;
	}

	bool ParseControlChannelEntry(
		const TSharedPtr<FJsonValue>& Entry,
		int32 Index,
		TSet<FName>& SeenChannelNames,
		FUERLControlChannelSpec& OutSpec,
		FString& OutError)
	{
		static constexpr const TCHAR* ChannelKeys[] = {
			TEXT("name"),
			TEXT("width"),
			TEXT("default_values"),
			TEXT("recommended_min"),
			TEXT("recommended_max"),
			TEXT("units"),
		};

		const TSharedPtr<FJsonObject>* ChannelObj = nullptr;
		if (!Entry.IsValid() || Entry->Type != EJson::Object || !Entry->TryGetObject(ChannelObj) || !ChannelObj || !ChannelObj->IsValid())
		{
			return ArtifactFail(
				OutError,
				FString::Printf(TEXT("control_interface.channels[%d] must be an object"), Index));
		}
		const FString ChannelCtx = FString::Printf(TEXT("control_interface.channels[%d]"), Index);
		if (!RejectUnknownKeys(*ChannelObj, ChannelKeys, *ChannelCtx, OutError))
		{
			return false;
		}

		FString NameText;
		if (!TryGetStrictString(*ChannelObj, TEXT("name"), NameText) || NameText.IsEmpty())
		{
			return ArtifactFail(
				OutError,
				FString::Printf(TEXT("control_interface.channels[%d].name must be a non-empty string"), Index));
		}
		const FName ChannelName(*NameText);
		if (SeenChannelNames.Contains(ChannelName))
		{
			return ArtifactFail(
				OutError,
				FString::Printf(TEXT("duplicate control_interface channel '%s'"), *NameText));
		}
		SeenChannelNames.Add(ChannelName);

		int32 Width = 0;
		if (!TryGetStrictInt32((*ChannelObj)->TryGetField(TEXT("width")), 1, Width))
		{
			return ArtifactFail(
				OutError,
				FString::Printf(TEXT("control_interface.channels.%s.width must be a positive integer"), *NameText));
		}

		OutSpec.Name = ChannelName;
		OutSpec.Width = Width;
		if (!ParseFiniteFloatArray(*ChannelObj, TEXT("default_values"), Width, NameText, OutSpec.DefaultValues, OutError)
			|| !ParseFiniteFloatArray(*ChannelObj, TEXT("recommended_min"), Width, NameText, OutSpec.RecommendedMin, OutError)
			|| !ParseFiniteFloatArray(*ChannelObj, TEXT("recommended_max"), Width, NameText, OutSpec.RecommendedMax, OutError)
			|| !ParseControlUnitArray(*ChannelObj, Width, NameText, OutSpec.Units, OutError))
		{
			return false;
		}

		for (int32 ElemIndex = 0; ElemIndex < Width; ++ElemIndex)
		{
			if (OutSpec.RecommendedMin[ElemIndex] > OutSpec.DefaultValues[ElemIndex])
			{
				return ArtifactFail(
					OutError,
					FString::Printf(
						TEXT("control_interface.channels.%s[%d] violates recommended_min <= default_values"),
						*NameText,
						ElemIndex));
			}
			if (OutSpec.DefaultValues[ElemIndex] > OutSpec.RecommendedMax[ElemIndex])
			{
				return ArtifactFail(
					OutError,
					FString::Printf(
						TEXT("control_interface.channels.%s[%d] violates default_values <= recommended_max"),
						*NameText,
						ElemIndex));
			}
		}
		return true;
	}

	bool ParseLocomotionAxisIndices(
		const TSharedPtr<FJsonObject>& LocoObj,
		FUERLLocomotionMapping& OutLocomotion,
		FString& OutError)
	{
		if (!TryGetStrictInt32(LocoObj->TryGetField(TEXT("forward_index")), 0, OutLocomotion.ForwardIndex))
		{
			return ArtifactFail(OutError, TEXT("control_interface.locomotion.forward_index must be a non-negative integer"));
		}
		if (!TryGetStrictInt32(LocoObj->TryGetField(TEXT("yaw_rate_index")), 0, OutLocomotion.YawRateIndex))
		{
			return ArtifactFail(OutError, TEXT("control_interface.locomotion.yaw_rate_index must be a non-negative integer"));
		}

		const TSharedPtr<FJsonValue> LateralValue = LocoObj->TryGetField(TEXT("lateral_index"));
		if (!LateralValue.IsValid() || LateralValue->Type == EJson::Null)
		{
			OutLocomotion.bHasLateral = false;
			OutLocomotion.LateralIndex = INDEX_NONE;
		}
		else if (TryGetStrictInt32(LateralValue, 0, OutLocomotion.LateralIndex))
		{
			OutLocomotion.bHasLateral = true;
		}
		else
		{
			return ArtifactFail(
				OutError,
				TEXT("control_interface.locomotion.lateral_index must be a non-negative integer or null"));
		}

		if (OutLocomotion.ForwardIndex == OutLocomotion.YawRateIndex
			|| (OutLocomotion.bHasLateral
				&& (OutLocomotion.LateralIndex == OutLocomotion.ForwardIndex
					|| OutLocomotion.LateralIndex == OutLocomotion.YawRateIndex)))
		{
			return ArtifactFail(OutError, TEXT("control_interface.locomotion axis indices must be distinct"));
		}
		return true;
	}

	bool ValidateLocomotionChannelUnits(
		const FUERLControlInterface& Control,
		const FString& LocoChannelText,
		FString& OutError)
	{
		const FUERLControlChannelSpec* TargetChannel = Control.FindChannel(Control.Locomotion.Channel);
		if (TargetChannel == nullptr)
		{
			return ArtifactFail(
				OutError,
				FString::Printf(
					TEXT("control_interface.locomotion.channel '%s' is not declared in channels"),
					*LocoChannelText));
		}
		if (Control.Locomotion.ForwardIndex >= TargetChannel->Width
			|| Control.Locomotion.YawRateIndex >= TargetChannel->Width
			|| (Control.Locomotion.bHasLateral && Control.Locomotion.LateralIndex >= TargetChannel->Width))
		{
			return ArtifactFail(
				OutError,
				FString::Printf(
					TEXT("control_interface.locomotion axis index out of bounds for channel '%s' width %d"),
					*LocoChannelText,
					TargetChannel->Width));
		}
		static const FName UnitMetersPerSec(TEXT("m/s"));
		static const FName UnitRadPerSec(TEXT("rad/s"));
		if (TargetChannel->Units[Control.Locomotion.ForwardIndex] != UnitMetersPerSec)
		{
			return ArtifactFail(OutError, TEXT("control_interface.locomotion forward_index unit must be 'm/s'"));
		}
		if (TargetChannel->Units[Control.Locomotion.YawRateIndex] != UnitRadPerSec)
		{
			return ArtifactFail(OutError, TEXT("control_interface.locomotion yaw_rate_index unit must be 'rad/s'"));
		}
		if (Control.Locomotion.bHasLateral
			&& TargetChannel->Units[Control.Locomotion.LateralIndex] != UnitMetersPerSec)
		{
			return ArtifactFail(OutError, TEXT("control_interface.locomotion lateral_index unit must be 'm/s'"));
		}
		return true;
	}

	bool ParseControlLocomotion(
		const TSharedPtr<FJsonObject>& Object,
		FUERLControlInterface& InOutControl,
		FString& OutError)
	{
		const TSharedPtr<FJsonValue> LocomotionValue = Object->TryGetField(TEXT("locomotion"));
		if (InOutControl.Kind == EUERLControlInterfaceKind::Custom)
		{
			if (LocomotionValue.IsValid() && LocomotionValue->Type != EJson::Null)
			{
				return ArtifactFail(OutError, TEXT("custom control_interface must not declare locomotion"));
			}
			InOutControl.Locomotion.Reset();
			return true;
		}

		if (!LocomotionValue.IsValid() || LocomotionValue->Type != EJson::Object)
		{
			return ArtifactFail(OutError, TEXT("planar_locomotion control_interface requires a locomotion object"));
		}
		const TSharedPtr<FJsonObject> LocoObj = LocomotionValue->AsObject();
		if (!LocoObj.IsValid())
		{
			return ArtifactFail(OutError, TEXT("planar_locomotion control_interface requires a valid locomotion object"));
		}
		static constexpr const TCHAR* LocomotionKeys[] = {
			TEXT("channel"),
			TEXT("forward_index"),
			TEXT("lateral_index"),
			TEXT("yaw_rate_index"),
		};
		if (!RejectUnknownKeys(LocoObj, LocomotionKeys, TEXT("control_interface.locomotion"), OutError))
		{
			return false;
		}

		FString LocoChannelText;
		if (!TryGetStrictString(LocoObj, TEXT("channel"), LocoChannelText) || LocoChannelText.IsEmpty())
		{
			return ArtifactFail(OutError, TEXT("control_interface.locomotion.channel must be a non-empty string"));
		}
		InOutControl.Locomotion.Channel = FName(*LocoChannelText);

		if (!ParseLocomotionAxisIndices(LocoObj, InOutControl.Locomotion, OutError))
		{
			return false;
		}
		return ValidateLocomotionChannelUnits(InOutControl, LocoChannelText, OutError);
	}

	bool ParseControlInterface(
		const TSharedPtr<FJsonObject>& Object,
		FUERLControlInterface& OutControl,
		FString& OutError)
	{
		OutControl.Reset();
		static constexpr const TCHAR* ControlInterfaceKeys[] = {
			TEXT("kind"),
			TEXT("coordinate_frame"),
			TEXT("channels"),
			TEXT("locomotion"),
		};
		if (!RejectUnknownKeys(Object, ControlInterfaceKeys, TEXT("control_interface"), OutError))
		{
			return false;
		}

		FString KindText;
		if (!TryGetStrictString(Object, TEXT("kind"), KindText))
		{
			return ArtifactFail(OutError, TEXT("control_interface.kind must be a string"));
		}
		if (KindText.Equals(TEXT("custom"), ESearchCase::CaseSensitive))
		{
			OutControl.Kind = EUERLControlInterfaceKind::Custom;
		}
		else if (KindText.Equals(TEXT("planar_locomotion"), ESearchCase::CaseSensitive))
		{
			OutControl.Kind = EUERLControlInterfaceKind::PlanarLocomotion;
		}
		else
		{
			return ArtifactFail(
				OutError,
				FString::Printf(TEXT("unsupported control_interface.kind '%s'"), *KindText));
		}

		FString FrameText;
		if (!TryGetStrictString(Object, TEXT("coordinate_frame"), FrameText)
			|| !FrameText.Equals(GUERLControlCoordinateFrame, ESearchCase::CaseSensitive))
		{
			return ArtifactFail(
				OutError,
				FString::Printf(
					TEXT("unsupported control_interface.coordinate_frame '%s'; expected '%s'"),
					*FrameText,
					GUERLControlCoordinateFrame));
		}
		OutControl.CoordinateFrame = FName(*FrameText);

		const TSharedPtr<FJsonValue> ChannelsValue = Object->TryGetField(TEXT("channels"));
		if (!ChannelsValue.IsValid() || ChannelsValue->Type != EJson::Array)
		{
			return ArtifactFail(OutError, TEXT("control_interface.channels must be an array"));
		}
		const TArray<TSharedPtr<FJsonValue>>& ChannelsJson = ChannelsValue->AsArray();
		OutControl.Channels.Reserve(ChannelsJson.Num());

		TSet<FName> SeenChannelNames;
		for (int32 Index = 0; Index < ChannelsJson.Num(); ++Index)
		{
			FUERLControlChannelSpec Spec;
			if (!ParseControlChannelEntry(ChannelsJson[Index], Index, SeenChannelNames, Spec, OutError))
			{
				return false;
			}
			OutControl.Channels.Add(MoveTemp(Spec));
		}

		return ParseControlLocomotion(Object, OutControl, OutError);
	}

	class FArtifactReader
	{
	public:
		explicit FArtifactReader(TConstArrayView<uint8> InBytes)
			: Bytes(InBytes)
		{
		}

		template <typename T>
		bool Read(T& Out)
		{
			if (Offset > static_cast<SIZE_T>(Bytes.Num())
				|| sizeof(T) > static_cast<SIZE_T>(Bytes.Num()) - Offset)
			{
				return false;
			}
			FMemory::Memcpy(&Out, Bytes.GetData() + Offset, sizeof(T));
			Offset += sizeof(T);
			return true;
		}

		bool ReadBytes(uint64 Count, TArray<uint8>& Out)
		{
			if (Count > static_cast<uint64>(TNumericLimits<int32>::Max()))
			{
				return false;
			}
			const int32 ByteCount = static_cast<int32>(Count);
			if (Offset > static_cast<SIZE_T>(Bytes.Num())
				|| static_cast<SIZE_T>(ByteCount) > static_cast<SIZE_T>(Bytes.Num()) - Offset)
			{
				return false;
			}
			Out.SetNumUninitialized(ByteCount);
			FMemory::Memcpy(Out.GetData(), Bytes.GetData() + Offset, ByteCount);
			Offset += ByteCount;
			return true;
		}

		bool AtEnd() const { return Offset == static_cast<SIZE_T>(Bytes.Num()); }

	private:
		TConstArrayView<uint8> Bytes;
		SIZE_T Offset = 0;
	};

	bool ReadArtifactContainer(
		TConstArrayView<uint8> Bytes,
		uint32& OutFormatVersion,
		TArray<uint8>& OutJsonBytes,
		TArray<uint8>& OutOnnxBytes,
		FString& OutError)
	{
		FArtifactReader Reader(Bytes);
		ANSICHAR Magic[GUERLPolicyArtifactMagicSize] = {};
		for (int32 Index = 0; Index < GUERLPolicyArtifactMagicSize; ++Index)
		{
			if (!Reader.Read(Magic[Index]))
			{
				return ArtifactFail(OutError, TEXT("artifact header is truncated"));
			}
		}
		if (FMemory::Memcmp(Magic, GUERLPolicyArtifactMagic, GUERLPolicyArtifactMagicSize) != 0)
		{
			return ArtifactFail(OutError, TEXT("artifact magic does not match UERLPOL"));
		}

		uint32 FormatVersion = 0;
		uint32 JsonLength = 0;
		if (!Reader.Read(FormatVersion) || !Reader.Read(JsonLength))
		{
			return ArtifactFail(OutError, TEXT("artifact header is truncated"));
		}
		if (FormatVersion != GUERLPolicyArtifactFormatVersion)
		{
			return ArtifactFail(
				OutError,
				FString::Printf(
					TEXT("unsupported format_version %u; expected %u"),
					FormatVersion,
					GUERLPolicyArtifactFormatVersion));
		}

		if (!Reader.ReadBytes(JsonLength, OutJsonBytes))
		{
			return ArtifactFail(OutError, TEXT("JSON segment is truncated"));
		}

		uint64 OnnxLength = 0;
		if (!Reader.Read(OnnxLength))
		{
			return ArtifactFail(OutError, TEXT("onnx_length field is truncated"));
		}
		if (!Reader.ReadBytes(OnnxLength, OutOnnxBytes))
		{
			return ArtifactFail(OutError, TEXT("onnx_length exceeds remaining bytes"));
		}
		if (!Reader.AtEnd())
		{
			return ArtifactFail(OutError, TEXT("artifact contains trailing data after ONNX segment"));
		}

		OutFormatVersion = FormatVersion;
		return true;
	}

	bool DeserializeArtifactRootJson(
		TConstArrayView<uint8> JsonBytes,
		TSharedPtr<FJsonObject>& OutRoot,
		FString& OutError)
	{
		TArray<char> JsonNullTerminated;
		JsonNullTerminated.Append(reinterpret_cast<const char*>(JsonBytes.GetData()), JsonBytes.Num());
		JsonNullTerminated.Add('\0');
		const FString JsonText = UTF8_TO_TCHAR(JsonNullTerminated.GetData());
		const TSharedRef<TJsonReader<>> JsonReader = TJsonReaderFactory<>::Create(JsonText);
		if (!FJsonSerializer::Deserialize(JsonReader, OutRoot) || !OutRoot.IsValid())
		{
			return ArtifactFail(OutError, TEXT("JSON segment is truncated or invalid"));
		}

		static constexpr const TCHAR* RootKeys[] = {
			TEXT("task_id"),
			TEXT("robot_id"),
			TEXT("observation_plan"),
			TEXT("action_plan"),
			TEXT("robot_runtime"),
			TEXT("control_interface"),
			TEXT("timing"),
			TEXT("metadata"),
			TEXT("input_contract"),
		};
		return RejectUnknownKeys(OutRoot, RootKeys, TEXT("artifact root"), OutError);
	}

	bool ParseArtifactTiming(
		const TSharedPtr<FJsonObject>& TimingObject,
		FUERLPolicyArtifactTiming& OutTiming,
		FString& OutError)
	{
		double PhysicsDt = 0.0;
		double DecimationMinNumber = 0.0;
		double DecimationMaxNumber = 0.0;
		const bool bHasFields = TimingObject->TryGetNumberField(TEXT("physics_dt"), PhysicsDt)
			&& TimingObject->TryGetNumberField(TEXT("decimation_min"), DecimationMinNumber)
			&& TimingObject->TryGetNumberField(TEXT("decimation_max"), DecimationMaxNumber);
		const bool bValidValues = bHasFields
			&& FMath::IsFinite(PhysicsDt) && PhysicsDt > 0.0
			&& IsValidPositiveInt32Double(DecimationMinNumber)
			&& IsValidPositiveInt32Double(DecimationMaxNumber)
			&& DecimationMinNumber <= DecimationMaxNumber
			&& FMath::IsFinite(PhysicsDt * DecimationMaxNumber);
		if (!bValidValues)
		{
			return ArtifactFail(OutError, TEXT("timing contains invalid values"));
		}
		OutTiming.PhysicsDt = PhysicsDt;
		OutTiming.DecimationMin = static_cast<int32>(DecimationMinNumber);
		OutTiming.DecimationMax = static_cast<int32>(DecimationMaxNumber);
		return true;
	}

	bool ParseRobotRuntimeActuators(
		const TSharedPtr<FJsonObject>& RobotRuntimeObject,
		FUERLPolicyRobotRuntime& OutRuntime,
		FString& OutError)
	{
		const TArray<TSharedPtr<FJsonValue>>* ActuatorsJson = nullptr;
		if (!RobotRuntimeObject->TryGetArrayField(TEXT("actuators"), ActuatorsJson)
			|| ActuatorsJson == nullptr
			|| ActuatorsJson->Num() == 0)
		{
			return ArtifactFail(OutError, TEXT("robot_runtime.actuators must be a non-empty array"));
		}

		OutRuntime.Actuators.Reserve(ActuatorsJson->Num());
		for (int32 Index = 0; Index < ActuatorsJson->Num(); ++Index)
		{
			const TSharedPtr<FJsonValue>& Entry = (*ActuatorsJson)[Index];
			const TSharedPtr<FJsonObject>* ActuatorObject = nullptr;
			if (!Entry.IsValid() || !Entry->TryGetObject(ActuatorObject) || !ActuatorObject || !ActuatorObject->IsValid())
			{
				return ArtifactFail(
					OutError,
					FString::Printf(TEXT("robot_runtime.actuators[%d] must be an object"), Index));
			}

			FString JointText;
			double Stiffness = 0.0;
			double Damping = 0.0;
			double EffortLimit = 0.0;
			double DefaultPosition = 0.0;
			if (!(*ActuatorObject)->TryGetStringField(TEXT("joint"), JointText) || JointText.IsEmpty()
				|| !(*ActuatorObject)->TryGetNumberField(TEXT("stiffness"), Stiffness)
				|| !(*ActuatorObject)->TryGetNumberField(TEXT("damping"), Damping)
				|| !(*ActuatorObject)->TryGetNumberField(TEXT("effort_limit"), EffortLimit)
				|| !(*ActuatorObject)->TryGetNumberField(TEXT("default_position"), DefaultPosition))
			{
				return ArtifactFail(
					OutError,
					FString::Printf(
						TEXT("robot_runtime.actuators[%d] missing joint/stiffness/damping/effort_limit/default_position"),
						Index));
			}
			if (!FMath::IsFinite(Stiffness) || !FMath::IsFinite(Damping)
				|| !FMath::IsFinite(EffortLimit) || !FMath::IsFinite(DefaultPosition))
			{
				return ArtifactFail(
					OutError,
					FString::Printf(TEXT("robot_runtime.actuators[%d] has non-finite parameter"), Index));
			}

			FUERLPolicyRobotRuntimeActuator& Actuator = OutRuntime.Actuators.AddDefaulted_GetRef();
			Actuator.JointName = FName(*JointText);
			Actuator.Stiffness = Stiffness;
			Actuator.Damping = Damping;
			Actuator.EffortLimit = EffortLimit;
			Actuator.DefaultPosition = DefaultPosition;
		}
		return true;
	}

	bool ValidateObservationCommandChannels(
		const FUERLObservationPlan& ObservationPlan,
		const FUERLControlInterface& ControlInterface,
		FString& OutError)
	{
		for (int32 OpIndex = 0; OpIndex < ObservationPlan.Ops.Num(); ++OpIndex)
		{
			const FUERLPlanOp& Op = ObservationPlan.Ops[OpIndex];
			if (Op.Op != FName(TEXT("command")))
			{
				continue;
			}
			const FString* ChannelText = Op.Params.Strings.Find(FName(TEXT("channel")));
			if (ChannelText == nullptr || ChannelText->IsEmpty())
			{
				return ArtifactFail(
					OutError,
					FString::Printf(TEXT("observation_plan.ops[%d] command op is missing params.channel"), OpIndex));
			}
			const FUERLControlChannelSpec* ChannelSpec = ControlInterface.FindChannel(FName(**ChannelText));
			if (ChannelSpec == nullptr)
			{
				return ArtifactFail(
					OutError,
					FString::Printf(
						TEXT("observation_plan.ops[%d] command op references unknown control channel '%s'"),
						OpIndex,
						**ChannelText));
			}
			if (Op.Width != ChannelSpec->Width)
			{
				return ArtifactFail(
					OutError,
					FString::Printf(
						TEXT("observation_plan.ops[%d] command op width %d != control channel '%s' width %d"),
						OpIndex,
						Op.Width,
						**ChannelText,
						ChannelSpec->Width));
			}
		}
		return true;
	}
}

const FUERLControlChannelSpec* FUERLControlInterface::FindChannel(FName Name) const
{
	for (const FUERLControlChannelSpec& Channel : Channels)
	{
		if (Channel.Name == Name)
		{
			return &Channel;
		}
	}
	return nullptr;
}

void FUERLControlInterface::Reset()
{
	Kind = EUERLControlInterfaceKind::Custom;
	CoordinateFrame = NAME_None;
	Channels.Reset();
	Locomotion.Reset();
}

void FUERLPolicyArtifact::Reset()
{
	bLoaded = false;
	Version = 0;
	Task = NAME_None;
	Robot = NAME_None;
	Observation.Reset();
	Action.Reset();
	Runtime.Reset();
	Control.Reset();
	Inputs.Reset();
	ArtifactTiming = FUERLPolicyArtifactTiming();
	Onnx.Reset();
}

bool FUERLPolicyArtifact::Load(const FString& Path, FString& OutError)
{
	using namespace UERLPolicyArtifactDetail;

	TArray<uint8> Bytes;
	if (!FFileHelper::LoadFileToArray(Bytes, *Path))
	{
		return ArtifactFail(OutError, FString::Printf(TEXT("could not load policy artifact '%s'"), *Path));
	}
	return LoadFromBytes(Bytes, OutError);
}

bool FUERLPolicyArtifact::LoadFromBytes(TConstArrayView<uint8> Bytes, FString& OutError)
{
	using namespace UERLPolicyArtifactDetail;

	Reset();
	OutError.Reset();

	uint32 FormatVersion = 0;
	TArray<uint8> JsonBytes;
	TArray<uint8> OnnxBytes;
	if (!ReadArtifactContainer(Bytes, FormatVersion, JsonBytes, OnnxBytes, OutError))
	{
		return false;
	}

	TSharedPtr<FJsonObject> Root;
	if (!DeserializeArtifactRootJson(JsonBytes, Root, OutError))
	{
		return false;
	}

	TSharedPtr<FJsonObject> ContractObject;
	if (!TryGetRequiredObjectField(Root, TEXT("input_contract"), ContractObject, OutError))
	{
		return false;
	}
	if (!ParseUERLInputContract(ContractObject, Inputs, true, OutError))
	{
		return false;
	}

	FString TaskText;
	FString RobotText;
	if (!Root->TryGetStringField(TEXT("task_id"), TaskText) || TaskText.IsEmpty())
	{
		return ArtifactFail(OutError, TEXT("missing required field 'task_id'"));
	}
	if (!Root->TryGetStringField(TEXT("robot_id"), RobotText) || RobotText.IsEmpty())
	{
		return ArtifactFail(OutError, TEXT("missing required field 'robot_id'"));
	}

	TSharedPtr<FJsonObject> ObservationObject;
	TSharedPtr<FJsonObject> ActionObject;
	TSharedPtr<FJsonObject> RobotRuntimeObject;
	TSharedPtr<FJsonObject> ControlInterfaceObject;
	TSharedPtr<FJsonObject> TimingObject;
	if (!TryGetRequiredObjectField(Root, TEXT("observation_plan"), ObservationObject, OutError)
		|| !TryGetRequiredObjectField(Root, TEXT("action_plan"), ActionObject, OutError)
		|| !TryGetRequiredObjectField(Root, TEXT("robot_runtime"), RobotRuntimeObject, OutError)
		|| !TryGetRequiredObjectField(Root, TEXT("control_interface"), ControlInterfaceObject, OutError))
	{
		return false;
	}

	FUERLControlInterface ParsedControlInterface;
	if (!ParseControlInterface(ControlInterfaceObject, ParsedControlInterface, OutError))
	{
		return false;
	}

	if (!TryGetRequiredObjectField(Root, TEXT("timing"), TimingObject, OutError))
	{
		return false;
	}
	FUERLPolicyArtifactTiming ParsedTiming;
	if (!ParseArtifactTiming(TimingObject, ParsedTiming, OutError))
	{
		return false;
	}

	FUERLPolicyRobotRuntime ParsedRuntime;
	if (!ParseRobotRuntimeActuators(RobotRuntimeObject, ParsedRuntime, OutError))
	{
		return false;
	}

	FUERLObservationPlan ParsedObservation;
	FUERLActionPlan ParsedAction;
	if (!ParsedObservation.ParseJson(ObservationObject.ToSharedRef(), OutError)
		|| !ParsedAction.ParseJson(ActionObject.ToSharedRef(), OutError)
		|| !ValidateObservationCommandChannels(ParsedObservation, ParsedControlInterface, OutError))
	{
		return false;
	}

	Version = FormatVersion;
	Task = FName(*TaskText);
	Robot = FName(*RobotText);
	Observation = MoveTemp(ParsedObservation);
	Action = MoveTemp(ParsedAction);
	Runtime = MoveTemp(ParsedRuntime);
	Control = MoveTemp(ParsedControlInterface);
	ArtifactTiming = ParsedTiming;
	Onnx = MoveTemp(OnnxBytes);
	bLoaded = true;
	OutError.Reset();
	return true;
}
