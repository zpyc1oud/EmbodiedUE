#include "UERLPolicyArtifact.h"

#include "Dom/JsonObject.h"
#include "Misc/FileHelper.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

namespace
{
	constexpr int32 GUERLPolicyArtifactMagicSize = 8;
	constexpr ANSICHAR GUERLPolicyArtifactMagic[GUERLPolicyArtifactMagicSize] = {
		'U', 'E', 'R', 'L', 'P', 'O', 'L', '\0'};
	constexpr uint32 GUERLPolicyArtifactFormatVersion = 2;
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

	// Walk the validated DAG backwards: a grouped field may span several raw policy columns.
	using FActionProducers = TMap<FName, const FUERLPlanOp*>;

	int32 PolicyColumn(const FActionProducers& Producers, const FUERLPlanOp* Op, int32 Column, int32 PolicyWidth)
	{
		while (Op && Column >= 0 && Column < Op->Width)
		{
			if (Op->Op == TEXT("policy_action"))
			{
				return Op->Width == PolicyWidth ? Column : INDEX_NONE;
			}
			if (Op->Op == TEXT("concat"))
			{
				const FUERLPlanOp* Next = nullptr;
				for (const FName Input : Op->InputNames)
				{
					const FUERLPlanOp* Part = Producers.FindRef(Input);
					if (!Part) { return INDEX_NONE; }
					if (Column < Part->Width) { Next = Part; break; }
					Column -= Part->Width;
				}
				Op = Next;
				continue;
			}
			if (Op->InputNames.Num() != 1) { return INDEX_NONE; }
			if (Op->Op == TEXT("slice"))
			{
				const double* Start = Op->Params.Scalars.Find(TEXT("start"));
				const double* Width = Op->Params.Scalars.Find(TEXT("width"));
				if (!Start || !Width || *Width != Op->Width || !FMath::IsFinite(*Start)
					|| *Start < 0 || *Start > MAX_int32 - Op->Width || *Start != static_cast<int32>(*Start))
				{
					return INDEX_NONE;
				}
				Column += static_cast<int32>(*Start);
			}
			else if (Op->Op != TEXT("clip") && Op->Op != TEXT("scale") && Op->Op != TEXT("offset"))
			{
				return INDEX_NONE;
			}
			Op = Producers.FindRef(Op->InputNames[0]);
		}
		return INDEX_NONE;
	}

	bool ValidateActionColumns(const TSharedPtr<FJsonObject>& Root, const FUERLActionPlan& Plan,
		const FUERLPolicyRobotRuntime& Runtime, FString& OutError)
	{
		const TArray<TSharedPtr<FJsonValue>>* Columns = nullptr;
		if (!Root->TryGetArrayField(TEXT("action_columns"), Columns) || !Columns || Columns->Num() != Runtime.Actuators.Num())
		{
			return ArtifactFail(OutError, TEXT("action_columns must bind each robot_runtime actuator"));
		}
		FActionProducers Producers;
		for (const FUERLPlanOp& Op : Plan.Ops) { Producers.Add(Op.OutputName, &Op); }
		int32 Index = 0;
		for (const FName Field : Plan.CommandFields)
		{
			const FUERLPlanOp* Op = Producers.FindRef(Field);
			if (!Op || Op->Width > Columns->Num() - Index)
			{
				return ArtifactFail(OutError, TEXT("invalid action_plan.command_fields actuator width"));
			}
			for (int32 Offset = 0; Offset < Op->Width; ++Offset, ++Index)
			{
				const TSharedPtr<FJsonObject>* Row = nullptr;
				const auto& Value = (*Columns)[Index];
				if (!Value.IsValid() || !Value->TryGetObject(Row) || !Row || !Row->IsValid() || (*Row)->Values.Num() != 3)
				{
					return ArtifactFail(OutError, FString::Printf(TEXT("invalid action_columns[%d]"), Index));
				}
				FString Name;
				if (!TryGetStrictString(*Row, TEXT("joint"), Name) || FName(*Name) != Runtime.Actuators[Index].JointName)
				{
					return ArtifactFail(OutError, FString::Printf(TEXT("robot_runtime.actuators[%d].joint differs from action_columns"), Index));
				}
				if (!TryGetStrictString(*Row, TEXT("field"), Name) || FName(*Name) != Field)
				{
					return ArtifactFail(OutError, FString::Printf(TEXT("action_plan.command_fields differ at actuator %d"), Index));
				}
				int32 Source;
				if (!TryGetStrictInt32((*Row)->TryGetField(TEXT("source")), 0, Source)
					|| Source != PolicyColumn(Producers, Op, Offset, Plan.PolicyWidth))
				{
					return ArtifactFail(OutError, FString::Printf(TEXT("action_plan slice source differs at actuator %d"), Index));
				}
			}
		}
		return Index == Columns->Num() || ArtifactFail(OutError, TEXT("incomplete action_plan.command_fields for actuators"));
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

		static constexpr const TCHAR* ChannelKeys[] = {
			TEXT("name"),
			TEXT("width"),
			TEXT("default_values"),
			TEXT("recommended_min"),
			TEXT("recommended_max"),
			TEXT("units"),
		};
		TSet<FName> SeenChannelNames;
		for (int32 Index = 0; Index < ChannelsJson.Num(); ++Index)
		{
			const TSharedPtr<FJsonValue>& Entry = ChannelsJson[Index];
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

			FUERLControlChannelSpec Spec;
			Spec.Name = ChannelName;
			Spec.Width = Width;
			if (!ParseFiniteFloatArray(*ChannelObj, TEXT("default_values"), Width, NameText, Spec.DefaultValues, OutError)
				|| !ParseFiniteFloatArray(*ChannelObj, TEXT("recommended_min"), Width, NameText, Spec.RecommendedMin, OutError)
				|| !ParseFiniteFloatArray(*ChannelObj, TEXT("recommended_max"), Width, NameText, Spec.RecommendedMax, OutError)
				|| !ParseControlUnitArray(*ChannelObj, Width, NameText, Spec.Units, OutError))
			{
				return false;
			}

			for (int32 ElemIndex = 0; ElemIndex < Width; ++ElemIndex)
			{
				if (Spec.RecommendedMin[ElemIndex] > Spec.DefaultValues[ElemIndex])
				{
					return ArtifactFail(
						OutError,
						FString::Printf(
							TEXT("control_interface.channels.%s[%d] violates recommended_min <= default_values"),
							*NameText,
							ElemIndex));
				}
				if (Spec.DefaultValues[ElemIndex] > Spec.RecommendedMax[ElemIndex])
				{
					return ArtifactFail(
						OutError,
						FString::Printf(
							TEXT("control_interface.channels.%s[%d] violates default_values <= recommended_max"),
							*NameText,
							ElemIndex));
				}
			}

			OutControl.Channels.Add(MoveTemp(Spec));
		}

		const TSharedPtr<FJsonValue> LocomotionValue = Object->TryGetField(TEXT("locomotion"));
		if (OutControl.Kind == EUERLControlInterfaceKind::Custom)
		{
			if (LocomotionValue.IsValid() && LocomotionValue->Type != EJson::Null)
			{
				return ArtifactFail(OutError, TEXT("custom control_interface must not declare locomotion"));
			}
			OutControl.Locomotion.Reset();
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
		OutControl.Locomotion.Channel = FName(*LocoChannelText);

		if (!TryGetStrictInt32(LocoObj->TryGetField(TEXT("forward_index")), 0, OutControl.Locomotion.ForwardIndex))
		{
			return ArtifactFail(OutError, TEXT("control_interface.locomotion.forward_index must be a non-negative integer"));
		}
		if (!TryGetStrictInt32(LocoObj->TryGetField(TEXT("yaw_rate_index")), 0, OutControl.Locomotion.YawRateIndex))
		{
			return ArtifactFail(OutError, TEXT("control_interface.locomotion.yaw_rate_index must be a non-negative integer"));
		}

		const TSharedPtr<FJsonValue> LateralValue = LocoObj->TryGetField(TEXT("lateral_index"));
		if (!LateralValue.IsValid() || LateralValue->Type == EJson::Null)
		{
			OutControl.Locomotion.bHasLateral = false;
			OutControl.Locomotion.LateralIndex = INDEX_NONE;
		}
		else if (TryGetStrictInt32(LateralValue, 0, OutControl.Locomotion.LateralIndex))
		{
			OutControl.Locomotion.bHasLateral = true;
		}
		else
		{
			return ArtifactFail(
				OutError,
				TEXT("control_interface.locomotion.lateral_index must be a non-negative integer or null"));
		}

		if (OutControl.Locomotion.ForwardIndex == OutControl.Locomotion.YawRateIndex
			|| (OutControl.Locomotion.bHasLateral
				&& (OutControl.Locomotion.LateralIndex == OutControl.Locomotion.ForwardIndex
					|| OutControl.Locomotion.LateralIndex == OutControl.Locomotion.YawRateIndex)))
		{
			return ArtifactFail(OutError, TEXT("control_interface.locomotion axis indices must be distinct"));
		}

		const FUERLControlChannelSpec* TargetChannel = OutControl.FindChannel(OutControl.Locomotion.Channel);
		if (TargetChannel == nullptr)
		{
			return ArtifactFail(
				OutError,
				FString::Printf(
					TEXT("control_interface.locomotion.channel '%s' is not declared in channels"),
					*LocoChannelText));
		}
		if (OutControl.Locomotion.ForwardIndex >= TargetChannel->Width
			|| OutControl.Locomotion.YawRateIndex >= TargetChannel->Width
			|| (OutControl.Locomotion.bHasLateral && OutControl.Locomotion.LateralIndex >= TargetChannel->Width))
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
		if (TargetChannel->Units[OutControl.Locomotion.ForwardIndex] != UnitMetersPerSec)
		{
			return ArtifactFail(OutError, TEXT("control_interface.locomotion forward_index unit must be 'm/s'"));
		}
		if (TargetChannel->Units[OutControl.Locomotion.YawRateIndex] != UnitRadPerSec)
		{
			return ArtifactFail(OutError, TEXT("control_interface.locomotion yaw_rate_index unit must be 'rad/s'"));
		}
		if (OutControl.Locomotion.bHasLateral
			&& TargetChannel->Units[OutControl.Locomotion.LateralIndex] != UnitMetersPerSec)
		{
			return ArtifactFail(OutError, TEXT("control_interface.locomotion lateral_index unit must be 'm/s'"));
		}

		return true;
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
	TArray<uint8> Bytes;
	if (!FFileHelper::LoadFileToArray(Bytes, *Path))
	{
		return ArtifactFail(OutError, FString::Printf(TEXT("could not load policy artifact '%s'"), *Path));
	}
	return LoadFromBytes(Bytes, OutError);
}

bool FUERLPolicyArtifact::LoadFromBytes(TConstArrayView<uint8> Bytes, FString& OutError)
{
	Reset();
	OutError.Reset();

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

	TArray<uint8> JsonBytes;
	if (!Reader.ReadBytes(JsonLength, JsonBytes))
	{
		return ArtifactFail(OutError, TEXT("JSON segment is truncated"));
	}

	uint64 OnnxLength = 0;
	if (!Reader.Read(OnnxLength))
	{
		return ArtifactFail(OutError, TEXT("onnx_length field is truncated"));
	}
	TArray<uint8> OnnxBytes;
	if (!Reader.ReadBytes(OnnxLength, OnnxBytes))
	{
		return ArtifactFail(OutError, TEXT("onnx_length exceeds remaining bytes"));
	}
	if (!Reader.AtEnd())
	{
		return ArtifactFail(OutError, TEXT("artifact contains trailing data after ONNX segment"));
	}

	TArray<char> JsonNullTerminated;
	JsonNullTerminated.Append(reinterpret_cast<const char*>(JsonBytes.GetData()), JsonBytes.Num());
	JsonNullTerminated.Add('\0');
	const FString JsonText = UTF8_TO_TCHAR(JsonNullTerminated.GetData());
	TSharedPtr<FJsonObject> Root;
	const TSharedRef<TJsonReader<>> JsonReader = TJsonReaderFactory<>::Create(JsonText);
	if (!FJsonSerializer::Deserialize(JsonReader, Root) || !Root.IsValid())
	{
		return ArtifactFail(OutError, TEXT("JSON segment is truncated or invalid"));
	}

	static constexpr const TCHAR* RootKeys[] = {
		TEXT("task_id"),
		TEXT("robot_id"),
		TEXT("observation_plan"),
		TEXT("action_plan"),
		TEXT("action_columns"),
		TEXT("robot_runtime"),
		TEXT("control_interface"),
		TEXT("timing"),
		TEXT("metadata"),
		TEXT("input_contract"),
	};
	if (!RejectUnknownKeys(Root, RootKeys, TEXT("artifact root"), OutError))
	{
		return false;
	}

	const TSharedPtr<FJsonObject>* Contract = nullptr;
	if (!Root->TryGetObjectField(TEXT("input_contract"), Contract))
	{
		return ArtifactFail(OutError, TEXT("missing required field 'input_contract'"));
	}
	if (!ParseUERLInputContract(*Contract, Inputs, true, OutError))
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

	const TSharedPtr<FJsonObject>* ObservationObject = nullptr;
	const TSharedPtr<FJsonObject>* ActionObject = nullptr;
	if (!Root->TryGetObjectField(TEXT("observation_plan"), ObservationObject) || !ObservationObject || !ObservationObject->IsValid())
	{
		return ArtifactFail(OutError, TEXT("missing required field 'observation_plan'"));
	}
	if (!Root->TryGetObjectField(TEXT("action_plan"), ActionObject) || !ActionObject || !ActionObject->IsValid())
	{
		return ArtifactFail(OutError, TEXT("missing required field 'action_plan'"));
	}

	const TSharedPtr<FJsonObject>* RobotRuntimeObject = nullptr;
	if (!Root->TryGetObjectField(TEXT("robot_runtime"), RobotRuntimeObject)
		|| !RobotRuntimeObject
		|| !RobotRuntimeObject->IsValid())
	{
		return ArtifactFail(OutError, TEXT("missing required field 'robot_runtime'"));
	}

	const TSharedPtr<FJsonObject>* ControlInterfaceObject = nullptr;
	if (!Root->TryGetObjectField(TEXT("control_interface"), ControlInterfaceObject)
		|| !ControlInterfaceObject
		|| !ControlInterfaceObject->IsValid())
	{
		return ArtifactFail(OutError, TEXT("missing required field 'control_interface'"));
	}
	FUERLControlInterface ParsedControlInterface;
	if (!ParseControlInterface(*ControlInterfaceObject, ParsedControlInterface, OutError))
	{
		return false;
	}

	const TSharedPtr<FJsonObject>* TimingObject = nullptr;
	if (!Root->TryGetObjectField(TEXT("timing"), TimingObject) || !TimingObject || !TimingObject->IsValid())
	{
		return ArtifactFail(OutError, TEXT("missing required field 'timing'"));
	}
	double PhysicsDt = 0.0;
	double DecimationMinNumber = 0.0;
	double DecimationMaxNumber = 0.0;
	if (!(*TimingObject)->TryGetNumberField(TEXT("physics_dt"), PhysicsDt)
		|| !(*TimingObject)->TryGetNumberField(TEXT("decimation_min"), DecimationMinNumber)
		|| !(*TimingObject)->TryGetNumberField(TEXT("decimation_max"), DecimationMaxNumber)
		|| !FMath::IsFinite(PhysicsDt) || PhysicsDt <= 0.0
		|| !FMath::IsFinite(DecimationMinNumber) || !FMath::IsFinite(DecimationMaxNumber)
		|| FMath::FloorToDouble(DecimationMinNumber) != DecimationMinNumber
		|| FMath::FloorToDouble(DecimationMaxNumber) != DecimationMaxNumber
		|| DecimationMinNumber < 1.0 || DecimationMaxNumber < 1.0
		|| DecimationMinNumber > static_cast<double>(TNumericLimits<int32>::Max())
		|| DecimationMaxNumber > static_cast<double>(TNumericLimits<int32>::Max())
		|| DecimationMinNumber > DecimationMaxNumber
		|| !FMath::IsFinite(PhysicsDt * DecimationMaxNumber))
	{
		return ArtifactFail(OutError, TEXT("timing contains invalid values"));
	}
	FUERLPolicyArtifactTiming ParsedTiming;
	ParsedTiming.PhysicsDt = PhysicsDt;
	ParsedTiming.DecimationMin = static_cast<int32>(DecimationMinNumber);
	ParsedTiming.DecimationMax = static_cast<int32>(DecimationMaxNumber);

	const TArray<TSharedPtr<FJsonValue>>* ActuatorsJson = nullptr;
	if (!(*RobotRuntimeObject)->TryGetArrayField(TEXT("actuators"), ActuatorsJson)
		|| ActuatorsJson == nullptr
		|| ActuatorsJson->Num() == 0)
	{
		return ArtifactFail(OutError, TEXT("robot_runtime.actuators must be a non-empty array"));
	}

	FUERLPolicyRobotRuntime ParsedRuntime;
	TSet<FName> SeenJoints;
	ParsedRuntime.Actuators.Reserve(ActuatorsJson->Num());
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

		const FJsonObject& Object = **ActuatorObject;
		const auto Invalid = [&OutError, Index](const TCHAR* Field)
		{
			return ArtifactFail(OutError, FString::Printf(TEXT("robot_runtime.actuators[%d].%s missing or invalid"), Index, Field));
		};
		const auto StringField = [&Object](const TCHAR* Name, FString& Value)
		{
			return Object.HasTypedField<EJson::String>(Name) && Object.TryGetStringField(Name, Value);
		};
		const auto NumberField = [&Object](const TCHAR* Name, double& Value)
		{
			return Object.HasTypedField<EJson::Number>(Name) && Object.TryGetNumberField(Name, Value);
		};
		double Column = 0.0;
		if (!NumberField(TEXT("index"), Column) || Column != Index) { return Invalid(TEXT("index")); }
		FUERLPolicyRobotRuntimeActuator& Actuator = ParsedRuntime.Actuators.AddDefaulted_GetRef();
		FString JointText;
		if (!StringField(TEXT("joint"), JointText)) { return Invalid(TEXT("joint")); }
		Actuator.JointName = FName(*JointText);
		if (SeenJoints.Contains(Actuator.JointName)) { return Invalid(TEXT("joint")); }
		SeenJoints.Add(Actuator.JointName);
		if (!StringField(TEXT("coordinate"), Actuator.Coordinate)) { return Invalid(TEXT("coordinate")); }
		if (!StringField(TEXT("axis"), Actuator.Axis)) { return Invalid(TEXT("axis")); }
		if (!StringField(TEXT("target_mode"), Actuator.TargetMode)) { return Invalid(TEXT("target_mode")); }
		if (!StringField(TEXT("unit"), Actuator.Unit)) { return Invalid(TEXT("unit")); }
		if (!NumberField(TEXT("stiffness"), Actuator.Stiffness)) { return Invalid(TEXT("stiffness")); }
		if (!NumberField(TEXT("damping"), Actuator.Damping)) { return Invalid(TEXT("damping")); }
		if (!NumberField(TEXT("effort_limit"), Actuator.EffortLimit)) { return Invalid(TEXT("effort_limit")); }
		if (!NumberField(TEXT("default_position"), Actuator.DefaultPosition)) { return Invalid(TEXT("default_position")); }
		if (const TCHAR* Field = Actuator.InvalidField()) { return Invalid(Field); }
		if (Object.Values.Num() != 10) { return Invalid(TEXT("unknown_field")); }
	}

	FUERLObservationPlan ParsedObservation;
	FUERLActionPlan ParsedAction;
	if (!ParsedObservation.ParseJson(ObservationObject->ToSharedRef(), OutError))
	{
		return false;
	}
	if (!ParsedAction.ParseJson(ActionObject->ToSharedRef(), OutError))
	{
		return false;
	}

	if (!ValidateActionColumns(Root, ParsedAction, ParsedRuntime, OutError))
	{
		return false;
	}

	for (int32 OpIndex = 0; OpIndex < ParsedObservation.Ops.Num(); ++OpIndex)
	{
		const FUERLPlanOp& Op = ParsedObservation.Ops[OpIndex];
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
		const FUERLControlChannelSpec* ChannelSpec = ParsedControlInterface.FindChannel(FName(**ChannelText));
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
