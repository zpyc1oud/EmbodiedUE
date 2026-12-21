#include "UERLPolicyArtifact.h"
#include "UERLPolicyArtifactFixture.h"

#include "Dom/JsonObject.h"
#include "Misc/FileHelper.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

namespace
{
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

	bool ValidateJsonKeys(const FString& Json, FString& OutError)
	{
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Json);
		TArray<TOptional<TSet<FString>>> Containers;
		EJsonNotation Token;
		while (Reader->ReadNext(Token))
		{
			if (Token == EJsonNotation::Error)
			{
				return ArtifactFail(OutError, TEXT("invalid policy metadata JSON"));
			}
			if (Token == EJsonNotation::ObjectEnd || Token == EJsonNotation::ArrayEnd)
			{
				Containers.Pop(EAllowShrinking::No);
				continue;
			}
			if (!Containers.IsEmpty() && Containers.Last().IsSet())
			{
				bool bDuplicate = false;
				Containers.Last().GetValue().Add(Reader->GetIdentifier(), &bDuplicate);
				if (bDuplicate)
				{
					return ArtifactFail(OutError, TEXT("duplicate policy metadata JSON key"));
				}
			}
			if (Token == EJsonNotation::ObjectStart)
			{
				Containers.AddDefaulted_GetRef().Emplace();
			}
			else if (Token == EJsonNotation::ArrayStart)
			{
				Containers.AddDefaulted();
			}
		}
		return true;
	}

	class FOnnxFields
	{
	public:
		explicit FOnnxFields(TConstArrayView<uint8> InBytes) : Bytes(InBytes) {}

		bool AtEnd() const { return Pos == Bytes.Num(); }
		int32 Position() const { return Pos; }

		bool Read(uint32& Field, uint32& Wire, TConstArrayView<uint8>& Data)
		{
			uint64 Tag;
			if (!Varint(Tag) || Tag < 8 || Tag > MAX_uint32)
			{
				return false;
			}
			Field = static_cast<uint32>(Tag >> 3);
			Wire = static_cast<uint32>(Tag & 7);
			uint64 Size;
			switch (Wire)
			{
			case 0: return Varint(Size);
			case 1: Size = 8; break;
			case 2: if (!Varint(Size)) { return false; } break;
			case 5: Size = 4; break;
			default: return false;
			}
			if (Size > static_cast<uint64>(Bytes.Num() - Pos))
			{
				return false;
			}
			Data = Bytes.Slice(Pos, static_cast<int32>(Size));
			Pos += static_cast<int32>(Size);
			return true;
		}

	private:
		bool Varint(uint64& Value)
		{
			Value = 0;
			for (int32 Shift = 0; Shift < 64 && !AtEnd(); Shift += 7)
			{
				const uint8 Byte = Bytes[Pos++];
				if (Shift == 63 && Byte > 1)
				{
					return false;
				}
				Value |= static_cast<uint64>(Byte & 127) << Shift;
				if (!(Byte & 128))
				{
					return true;
				}
			}
			return false;
		}
		TConstArrayView<uint8> Bytes;
		int32 Pos = 0;
	};

	struct FOnnxContract
	{
		FString Json;
		int32 Start = 0;
		int32 End = 0;
	};

	bool ReadOnnxContract(TConstArrayView<uint8> Bytes, FOnnxContract& Contract, FString& OutError)
	{
		FOnnxFields Model(Bytes);
		bool bGraph = false;
		while (!Model.AtEnd())
		{
			const int32 Start = Model.Position();
			uint32 Field, Wire;
			TConstArrayView<uint8> Data;
			if (!Model.Read(Field, Wire, Data))
			{
				return ArtifactFail(OutError, TEXT("invalid ONNX model encoding"));
			}
			if (Field == 7)
			{
				if (Wire != 2 || bGraph || Data.IsEmpty())
				{
					return ArtifactFail(OutError, TEXT("invalid ONNX graph"));
				}
				bGraph = true;
			}
			if (Field != 14)
			{
				continue;
			}
			if (Wire != 2)
			{
				return ArtifactFail(OutError, TEXT("invalid ONNX metadata_props"));
			}
			FOnnxFields Entry(Data);
			TConstArrayView<uint8> Parts[2];
			bool Seen[2] = {};
			bool bValidKeyValue = true;
			while (!Entry.AtEnd())
			{
				TConstArrayView<uint8> Part;
				uint32 EntryField = 0;
				uint32 EntryWire = 0;
				if (!Entry.Read(EntryField, EntryWire, Part))
				{
					bValidKeyValue = false;
					break;
				}
				if (EntryField == 1 || EntryField == 2)
				{
					if (EntryWire != 2 || Seen[EntryField - 1])
					{
						bValidKeyValue = false;
						break;
					}
					Seen[EntryField - 1] = true;
					Parts[EntryField - 1] = Part;
				}
			}
			constexpr ANSICHAR Key[] = "kinegen.policy";
			if (!Seen[0] || Parts[0].Num() != static_cast<int32>(sizeof(Key) - 1)
				|| FMemory::Memcmp(Parts[0].GetData(), Key, sizeof(Key) - 1))
			{
				continue;
			}
			if (!bValidKeyValue)
			{
				return ArtifactFail(OutError, TEXT("invalid kinegen.policy metadata entry"));
			}
			if (Contract.End)
			{
				return ArtifactFail(OutError, TEXT("duplicate kinegen.policy metadata"));
			}
			if (Parts[1].IsEmpty() || Parts[1].Contains(0))
			{
				return ArtifactFail(OutError, TEXT("invalid kinegen.policy metadata"));
			}
			const FUTF8ToTCHAR Decoded(reinterpret_cast<const ANSICHAR*>(Parts[1].GetData()), Parts[1].Num());
			Contract.Json = FString(Decoded.Length(), Decoded.Get());
			const FTCHARToUTF8 Encoded(*Contract.Json);
			if (Encoded.Length() != Parts[1].Num() || FMemory::Memcmp(Encoded.Get(), Parts[1].GetData(), Parts[1].Num()))
			{
				return ArtifactFail(OutError, TEXT("invalid UTF-8 in kinegen.policy metadata"));
			}
			Contract.Start = Start;
			Contract.End = Model.Position();
		}
		if (!bGraph || !Contract.End)
		{
			return ArtifactFail(OutError, TEXT("missing ONNX graph or kinegen.policy metadata"));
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
	Task = NAME_None;
	Robot = NAME_None;
	Observation.Reset();
	Action.Reset();
	Runtime.Reset();
	Control.Reset();
	Inputs.Reset();
	ArtifactTiming = FUERLPolicyArtifactTiming();
	FrameSlots.Reset();
	OutputColumns.Reset();
	CachedFrameWidth = 0;
	Onnx.Reset();
}

namespace
{
	bool ParseFrameLayout(
		const TSharedPtr<FJsonObject>& Root,
		const FUERLObservationPlan& ObsPlan,
		const FUERLActionPlan& ActPlan,
		const FUERLControlInterface& ControlInterface,
		TArray<FUERLFrameSlot>& OutSlots,
		int32& OutFrameWidth,
		FString& OutError)
	{
		OutSlots.Reset();
		OutFrameWidth = 0;
		const TArray<TSharedPtr<FJsonValue>>* RawSlots = nullptr;
		if (!Root->TryGetArrayField(TEXT("frame_layout"), RawSlots) || !RawSlots || RawSlots->IsEmpty())
		{
			return ArtifactFail(OutError, TEXT("artifact missing non-empty 'frame_layout'"));
		}

		static constexpr const TCHAR* SlotKeys[] = {
			TEXT("name"),
			TEXT("kind"),
			TEXT("offset"),
			TEXT("width"),
			TEXT("source"),
			TEXT("unit"),
			TEXT("frequency_hz"),
		};
		TSet<FName> SeenNames;
		TArray<FName> StateFields;
		int32 ExpectedOffset = 0;
		for (int32 Idx = 0; Idx < RawSlots->Num(); ++Idx)
		{
			const TSharedPtr<FJsonObject>* SlotObj = nullptr;
			if (!(*RawSlots)[Idx].IsValid() || !(*RawSlots)[Idx]->TryGetObject(SlotObj) || !SlotObj || !SlotObj->IsValid())
			{
				return ArtifactFail(OutError, FString::Printf(TEXT("frame_layout[%d] must be an object"), Idx));
			}
			if (!RejectUnknownKeys(*SlotObj, SlotKeys, TEXT("frame_layout"), OutError))
			{
				return false;
			}
			FString NameStr, KindStr, SourceStr, UnitStr;
			int32 Offset = 0;
			int32 Width = 0;
			if (!TryGetStrictString(*SlotObj, TEXT("name"), NameStr) || NameStr.IsEmpty()
				|| !TryGetStrictString(*SlotObj, TEXT("kind"), KindStr) || KindStr.IsEmpty()
				|| !TryGetStrictInt32((*SlotObj)->TryGetField(TEXT("offset")), 0, Offset)
				|| !TryGetStrictInt32((*SlotObj)->TryGetField(TEXT("width")), 1, Width)
				|| !TryGetStrictString(*SlotObj, TEXT("source"), SourceStr) || SourceStr.IsEmpty()
				|| !TryGetStrictString(*SlotObj, TEXT("unit"), UnitStr) || UnitStr.IsEmpty())
			{
				return ArtifactFail(OutError, FString::Printf(TEXT("frame_layout[%d] has invalid fields"), Idx));
			}
			if (Offset != ExpectedOffset)
			{
				return ArtifactFail(OutError, FString::Printf(TEXT("frame_layout[%d] offset %d != expected %d"), Idx, Offset, ExpectedOffset));
			}
			const FName SlotName(*NameStr);
			if (SeenNames.Contains(SlotName))
			{
				return ArtifactFail(OutError, FString::Printf(TEXT("duplicate frame_layout slot '%s'"), *NameStr));
			}
			SeenNames.Add(SlotName);

			FUERLFrameSlot Slot;
			Slot.Name = SlotName;
			Slot.Offset = Offset;
			Slot.Width = Width;
			Slot.Source = FName(*SourceStr);
			Slot.Unit = FName(*UnitStr);
			if (KindStr == TEXT("state"))
			{
				Slot.Kind = EUERLFrameSlotKind::State;
				StateFields.Add(Slot.Source);
			}
			else if (KindStr == TEXT("command"))
			{
				Slot.Kind = EUERLFrameSlotKind::Command;
				const FUERLControlChannelSpec* Ch = ControlInterface.FindChannel(Slot.Source);
				if (Ch == nullptr || Ch->Width != Width)
				{
					return ArtifactFail(OutError, FString::Printf(TEXT("frame_layout[%d] command '%s' disagrees with control_interface"), Idx, *SourceStr));
				}
			}
			else if (KindStr == TEXT("previous_action"))
			{
				Slot.Kind = EUERLFrameSlotKind::PreviousAction;
				if (Width != ActPlan.PolicyWidth)
				{
					return ArtifactFail(OutError, FString::Printf(TEXT("frame_layout[%d] previous_action width %d != policy_width %d"), Idx, Width, ActPlan.PolicyWidth));
				}
			}
			else if (KindStr == TEXT("control_frame_dt"))
			{
				Slot.Kind = EUERLFrameSlotKind::ControlFrameDt;
				if (Width != 1)
				{
					return ArtifactFail(OutError, TEXT("frame_layout control_frame_dt width must be 1"));
				}
			}
			else if (KindStr == TEXT("phase_clock"))
			{
				Slot.Kind = EUERLFrameSlotKind::PhaseClock;
				double Freq = 0.0;
				if (Width != 2 || !(*SlotObj)->TryGetNumberField(TEXT("frequency_hz"), Freq) || !FMath::IsFinite(Freq) || Freq <= 0.0)
				{
					return ArtifactFail(OutError, FString::Printf(TEXT("frame_layout[%d] phase_clock requires width 2 and positive frequency_hz"), Idx));
				}
				Slot.FrequencyHz = Freq;
			}
			else
			{
				return ArtifactFail(OutError, FString::Printf(TEXT("frame_layout[%d] unsupported kind '%s'"), Idx, *KindStr));
			}
			OutSlots.Add(MoveTemp(Slot));
			ExpectedOffset += Width;
		}
		if (StateFields != ObsPlan.StateRequirements)
		{
			return ArtifactFail(OutError, TEXT("frame_layout state fields must match observation_plan.state_requirements in order"));
		}
		TMap<FName, int32> SelectWidths;
		for (const FUERLPlanOp& Op : ObsPlan.Ops)
		{
			if (Op.Op == FName(TEXT("select")))
			{
				if (const FString* FieldStr = Op.Params.Strings.Find(FName(TEXT("field"))))
				{
					SelectWidths.Add(FName(**FieldStr), Op.Width);
				}
			}
		}
		TArray<FUERLFrameSlot> ExpectedSlots;
		int32 CanonicalOffset = 0;
		for (const FName& Field : ObsPlan.StateRequirements)
		{
			const int32* WidthPtr = SelectWidths.Find(Field);
			if (WidthPtr == nullptr)
			{
				continue;
			}
			FUERLFrameSlot Expected;
			Expected.Name = Field;
			Expected.Kind = EUERLFrameSlotKind::State;
			Expected.Offset = CanonicalOffset;
			Expected.Width = *WidthPtr;
			Expected.Source = Field;
			ExpectedSlots.Add(Expected);
			CanonicalOffset += Expected.Width;
		}
		TSet<FName> SeenCmdChannels;
		for (const FUERLPlanOp& Op : ObsPlan.Ops)
		{
			if (Op.Op != FName(TEXT("command")))
			{
				continue;
			}
			const FString* ChannelStr = Op.Params.Strings.Find(FName(TEXT("channel")));
			if (ChannelStr == nullptr || ChannelStr->IsEmpty())
			{
				continue;
			}
			const FName ChannelName(**ChannelStr);
			if (SeenCmdChannels.Contains(ChannelName))
			{
				continue;
			}
			SeenCmdChannels.Add(ChannelName);
			FUERLFrameSlot Expected;
			Expected.Name = FName(*FString::Printf(TEXT("command:%s"), **ChannelStr));
			Expected.Kind = EUERLFrameSlotKind::Command;
			Expected.Offset = CanonicalOffset;
			Expected.Width = Op.Width;
			Expected.Source = ChannelName;
			ExpectedSlots.Add(Expected);
			CanonicalOffset += Expected.Width;
		}
		bool bUsesPrevAction = false;
		for (const FUERLPlanOp& Op : ObsPlan.Ops)
		{
			if (Op.Op == FName(TEXT("previous_action")))
			{
				bUsesPrevAction = true;
				break;
			}
		}
		if (!bUsesPrevAction)
		{
			for (const FUERLPlanOp& Op : ActPlan.Ops)
			{
				if (Op.Op == FName(TEXT("previous_action")))
				{
					bUsesPrevAction = true;
					break;
				}
			}
		}
		if (bUsesPrevAction)
		{
			FUERLFrameSlot Expected;
			Expected.Name = FName(TEXT("previous_action"));
			Expected.Kind = EUERLFrameSlotKind::PreviousAction;
			Expected.Offset = CanonicalOffset;
			Expected.Width = ActPlan.PolicyWidth;
			Expected.Source = FName(TEXT("previous_action"));
			ExpectedSlots.Add(Expected);
			CanonicalOffset += Expected.Width;
		}
		bool bUsesControlDt = false;
		for (const FUERLPlanOp& Op : ObsPlan.Ops)
		{
			if (Op.Op == FName(TEXT("control_frame_dt")))
			{
				bUsesControlDt = true;
				break;
			}
		}
		if (bUsesControlDt)
		{
			FUERLFrameSlot Expected;
			Expected.Name = FName(TEXT("control_frame_dt"));
			Expected.Kind = EUERLFrameSlotKind::ControlFrameDt;
			Expected.Offset = CanonicalOffset;
			Expected.Width = 1;
			Expected.Source = FName(TEXT("observation_dt_s"));
			ExpectedSlots.Add(Expected);
			CanonicalOffset += 1;
		}
		TArray<double> SeenPhaseFreqs;
		for (const FUERLPlanOp& Op : ObsPlan.Ops)
		{
			if (Op.Op != FName(TEXT("phase_clock")))
			{
				continue;
			}
			const double* FreqPtr = Op.Params.Scalars.Find(FName(TEXT("frequency_hz")));
			if (FreqPtr == nullptr || !FMath::IsFinite(*FreqPtr) || *FreqPtr <= 0.0)
			{
				return ArtifactFail(OutError, TEXT("observation_plan phase_clock op missing valid frequency_hz"));
			}
			const double Freq = *FreqPtr;
			if (!SeenPhaseFreqs.Contains(Freq))
			{
				const int32 PhaseIdx = SeenPhaseFreqs.Num();
				SeenPhaseFreqs.Add(Freq);
				FUERLFrameSlot Expected;
				Expected.Name = FName(*FString::Printf(TEXT("phase_clock:%d"), PhaseIdx));
				Expected.Kind = EUERLFrameSlotKind::PhaseClock;
				Expected.Offset = CanonicalOffset;
				Expected.Width = 2;
				Expected.Source = FName(TEXT("episode_elapsed_s"));
				Expected.FrequencyHz = Freq;
				ExpectedSlots.Add(Expected);
				CanonicalOffset += 2;
			}
		}
		if (OutSlots.Num() != ExpectedSlots.Num())
		{
			return ArtifactFail(
				OutError,
				FString::Printf(
					TEXT("frame_layout slot count %d != expected canonical count %d"),
					OutSlots.Num(),
					ExpectedSlots.Num()));
		}
		for (int32 SlotIdx = 0; SlotIdx < ExpectedSlots.Num(); ++SlotIdx)
		{
			const FUERLFrameSlot& Actual = OutSlots[SlotIdx];
			const FUERLFrameSlot& Expected = ExpectedSlots[SlotIdx];
			if (Actual.Kind != Expected.Kind
				|| Actual.Name != Expected.Name
				|| Actual.Source != Expected.Source
				|| Actual.Width != Expected.Width
				|| Actual.Offset != Expected.Offset
				|| (Expected.Kind == EUERLFrameSlotKind::PhaseClock
					&& !FMath::IsNearlyEqual(Actual.FrequencyHz, Expected.FrequencyHz, 1e-9)))
			{
				return ArtifactFail(
					OutError,
					FString::Printf(
						TEXT("frame_layout[%d] ('%s') disagrees with canonical observation_plan layout (expected '%s')"),
						SlotIdx,
						*Actual.Name.ToString(),
						*Expected.Name.ToString()));
			}
		}
		OutFrameWidth = ExpectedOffset;
		return true;
	}

	bool ParseOutputLayout(
		const TSharedPtr<FJsonObject>& Root,
		const FUERLPolicyRobotRuntime& Runtime,
		TArray<FUERLOutputColumn>& OutColumns,
		FString& OutError)
	{
		OutColumns.Reset();
		const TArray<TSharedPtr<FJsonValue>>* RawCols = nullptr;
		if (!Root->TryGetArrayField(TEXT("output_layout"), RawCols) || !RawCols || RawCols->Num() != Runtime.Actuators.Num())
		{
			return ArtifactFail(OutError, TEXT("artifact output_layout must bind every robot_runtime actuator"));
		}
		static constexpr const TCHAR* ColKeys[] = {
			TEXT("index"),
			TEXT("joint"),
			TEXT("field"),
			TEXT("target_mode"),
			TEXT("unit"),
			TEXT("source"),
		};
		for (int32 Idx = 0; Idx < RawCols->Num(); ++Idx)
		{
			const TSharedPtr<FJsonObject>* ColObj = nullptr;
			if (!(*RawCols)[Idx].IsValid() || !(*RawCols)[Idx]->TryGetObject(ColObj) || !ColObj || !ColObj->IsValid())
			{
				return ArtifactFail(OutError, FString::Printf(TEXT("output_layout[%d] must be an object"), Idx));
			}
			if (!RejectUnknownKeys(*ColObj, ColKeys, TEXT("output_layout"), OutError))
			{
				return false;
			}
			int32 IndexVal = -1;
			int32 SourceVal = -1;
			FString JointStr, FieldStr, ModeStr, UnitStr;
			if (!TryGetStrictInt32((*ColObj)->TryGetField(TEXT("index")), 0, IndexVal)
				|| !TryGetStrictInt32((*ColObj)->TryGetField(TEXT("source")), 0, SourceVal)
				|| !TryGetStrictString(*ColObj, TEXT("joint"), JointStr)
				|| !TryGetStrictString(*ColObj, TEXT("field"), FieldStr)
				|| !TryGetStrictString(*ColObj, TEXT("target_mode"), ModeStr)
				|| !TryGetStrictString(*ColObj, TEXT("unit"), UnitStr))
			{
				return ArtifactFail(OutError, FString::Printf(TEXT("output_layout[%d] has invalid fields"), Idx));
			}
			const FUERLPolicyRobotRuntimeActuator& Act = Runtime.Actuators[Idx];
			if (IndexVal != Idx || FName(*JointStr) != Act.JointName || ModeStr != Act.TargetMode || UnitStr != Act.Unit)
			{
				return ArtifactFail(OutError, FString::Printf(TEXT("output_layout[%d] disagrees with robot_runtime.actuators[%d]"), Idx, Idx));
			}
			FUERLOutputColumn Col;
			Col.Index = IndexVal;
			Col.Joint = FName(*JointStr);
			Col.Field = FName(*FieldStr);
			Col.TargetMode = FName(*ModeStr);
			Col.Unit = FName(*UnitStr);
			Col.Source = SourceVal;
			OutColumns.Add(MoveTemp(Col));
		}
		return true;
	}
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

	FOnnxContract Metadata;
	if (!ReadOnnxContract(Bytes, Metadata, OutError) || !ValidateJsonKeys(Metadata.Json, OutError))
	{
		return false;
	}
	TSharedPtr<FJsonObject> Root;
	const TSharedRef<TJsonReader<>> JsonReader = TJsonReaderFactory<>::Create(Metadata.Json);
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
		TEXT("frame_layout"),
		TEXT("output_layout"),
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

	const TSharedPtr<FJsonObject>* MetadataObject = nullptr;
	if (!Root->TryGetObjectField(TEXT("metadata"), MetadataObject)
		|| !MetadataObject
		|| !MetadataObject->IsValid())
	{
		return ArtifactFail(OutError, TEXT("missing required field 'metadata'"));
	}
	static constexpr const TCHAR* MetadataKeys[] = {
		TEXT("run_hash"),
		TEXT("git_identity"),
	};
	if (!RejectUnknownKeys(*MetadataObject, MetadataKeys, TEXT("metadata"), OutError))
	{
		return false;
	}

	const TSharedPtr<FJsonObject>* RobotRuntimeObject = nullptr;
	if (!Root->TryGetObjectField(TEXT("robot_runtime"), RobotRuntimeObject)
		|| !RobotRuntimeObject
		|| !RobotRuntimeObject->IsValid())
	{
		return ArtifactFail(OutError, TEXT("missing required field 'robot_runtime'"));
	}
	static constexpr const TCHAR* RobotRuntimeKeys[] = {
		TEXT("actuators"),
	};
	if (!RejectUnknownKeys(*RobotRuntimeObject, RobotRuntimeKeys, TEXT("robot_runtime"), OutError))
	{
		return false;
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
	static constexpr const TCHAR* TimingKeys[] = {
		TEXT("physics_dt"),
		TEXT("decimation_min"),
		TEXT("decimation_max"),
	};
	if (!RejectUnknownKeys(*TimingObject, TimingKeys, TEXT("timing"), OutError))
	{
		return false;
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
	for (const TPair<FName, TArray<FName>>& GroupPair : ParsedObservation.Groups)
	{
		if (GroupPair.Key != FName(TEXT("policy")))
		{
			return ArtifactFail(
				OutError,
				FString::Printf(
					TEXT("deployable policy artifact must only contain the 'policy' observation group, got '%s'"),
					*GroupPair.Key.ToString()));
		}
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

	TArray<FUERLFrameSlot> ParsedFrameSlots;
	TArray<FUERLOutputColumn> ParsedOutputColumns;
	int32 ParsedFrameWidth = 0;
	if (!ParseFrameLayout(Root, ParsedObservation, ParsedAction, ParsedControlInterface, ParsedFrameSlots, ParsedFrameWidth, OutError)
		|| !ParseOutputLayout(Root, ParsedRuntime, ParsedOutputColumns, OutError))
	{
		return false;
	}
	FrameSlots = MoveTemp(ParsedFrameSlots);
	OutputColumns = MoveTemp(ParsedOutputColumns);
	CachedFrameWidth = ParsedFrameWidth;
	Task = FName(*TaskText);
	Robot = FName(*RobotText);
	Observation = MoveTemp(ParsedObservation);
	Action = MoveTemp(ParsedAction);
	Runtime = MoveTemp(ParsedRuntime);
	Control = MoveTemp(ParsedControlInterface);
	ArtifactTiming = ParsedTiming;
	Onnx.Append(Bytes.GetData(), Bytes.Num());
	bLoaded = true;
	OutError.Reset();
	return true;
}

#if WITH_DEV_AUTOMATION_TESTS
namespace UERLPolicyArtifactTestsPrivate
{
	bool ReadArtifactJson(const TArray<uint8>& Bytes, TSharedPtr<FJsonObject>& OutObject, FString& OutError)
	{
		FOnnxContract Contract;
		if (!ReadOnnxContract(Bytes, Contract, OutError))
		{
			return false;
		}
		return FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Contract.Json), OutObject);
	}

	static void AppendStringField(TArray<uint8>& Bytes, uint8 Tag, const uint8* Data, int32 Length)
	{
		Bytes.Add(Tag);
		for (int32 Size = Length; ; Size >>= 7)
		{
			Bytes.Add(static_cast<uint8>((Size & 127) | (Size > 127 ? 128 : 0)));
			if (Size <= 127)
			{
				break;
			}
		}
		Bytes.Append(Data, Length);
	}

	bool RewriteArtifactJson(
		const TArray<uint8>& Original,
		const TSharedRef<FJsonObject>& Root,
		TArray<uint8>& OutBytes,
		FString& OutError)
	{
		FOnnxContract Contract;
		FString Json;
		if (!ReadOnnxContract(Original, Contract, OutError)
			|| !FJsonSerializer::Serialize(Root, TJsonWriterFactory<>::Create(&Json)))
		{
			return false;
		}
		const FTCHARToUTF8 Value(*Json);
		constexpr ANSICHAR Key[] = "kinegen.policy";
		TArray<uint8> Entry;
		AppendStringField(Entry, 10, reinterpret_cast<const uint8*>(Key), sizeof(Key) - 1);
		AppendStringField(Entry, 18, reinterpret_cast<const uint8*>(Value.Get()), Value.Length());
		TArray<uint8> Result;
		Result.Append(Original.GetData(), Contract.Start);
		AppendStringField(Result, 114, Entry.GetData(), Entry.Num());
		Result.Append(Original.GetData() + Contract.End, Original.Num() - Contract.End);
		OutBytes = MoveTemp(Result);
		return true;
	}
}
#endif
