#pragma once

#include "Dom/JsonObject.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

#if WITH_DEV_AUTOMATION_TESTS
namespace UERLPolicyArtifactTestsPrivate
{
	inline bool ReadArtifactJson(const TArray<uint8>& Bytes, TSharedPtr<FJsonObject>& OutObject, FString& OutError)
	{
		if (Bytes.Num() < 16)
		{
			OutError = TEXT("artifact bytes are too short for a JSON segment");
			return false;
		}
		uint32 JsonLength = 0;
		FMemory::Memcpy(&JsonLength, Bytes.GetData() + 12, sizeof(JsonLength));
		if (JsonLength > static_cast<uint32>(Bytes.Num() - 16))
		{
			OutError = TEXT("artifact JSON segment exceeds the input");
			return false;
		}
		const FUTF8ToTCHAR Converted(
			reinterpret_cast<const ANSICHAR*>(Bytes.GetData() + 16), static_cast<int32>(JsonLength));
		const FString JsonText(Converted.Length(), Converted.Get());
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonText);
		if (!FJsonSerializer::Deserialize(Reader, OutObject) || !OutObject.IsValid())
		{
			OutError = TEXT("artifact JSON segment failed to deserialize");
			return false;
		}
		return true;
	}

	inline bool RewriteArtifactJson(
		const TArray<uint8>& Original,
		const TSharedRef<FJsonObject>& Root,
		TArray<uint8>& OutBytes,
		FString& OutError)
	{
		if (Original.Num() < 16)
		{
			OutError = TEXT("artifact bytes are too short for JSON rewrite");
			return false;
		}
		uint32 OriginalJsonLength = 0;
		FMemory::Memcpy(&OriginalJsonLength, Original.GetData() + 12, sizeof(OriginalJsonLength));
		const int64 OnnxLengthOffset = 16ll + OriginalJsonLength;
		if (OnnxLengthOffset < 16 || OnnxLengthOffset + 8 > Original.Num())
		{
			OutError = TEXT("artifact JSON length is invalid for rewrite");
			return false;
		}
		uint64 OnnxLength = 0;
		FMemory::Memcpy(&OnnxLength, Original.GetData() + OnnxLengthOffset, sizeof(OnnxLength));
		if (OnnxLength > static_cast<uint64>(Original.Num()) - static_cast<uint64>(OnnxLengthOffset + 8))
		{
			OutError = TEXT("artifact ONNX length is invalid for rewrite");
			return false;
		}

		FString JsonText;
		const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
			TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&JsonText);
		if (!FJsonSerializer::Serialize(Root, Writer))
		{
			OutError = TEXT("artifact JSON rewrite failed to serialize");
			return false;
		}
		const FTCHARToUTF8 JsonUtf8(*JsonText);
		if (static_cast<uint64>(JsonUtf8.Length()) > static_cast<uint64>(TNumericLimits<uint32>::Max()))
		{
			OutError = TEXT("artifact JSON rewrite is too large");
			return false;
		}

		OutBytes.Reset();
		OutBytes.Append(Original.GetData(), 16);
		const uint32 NewJsonLength = static_cast<uint32>(JsonUtf8.Length());
		FMemory::Memcpy(OutBytes.GetData() + 12, &NewJsonLength, sizeof(NewJsonLength));
		OutBytes.Append(reinterpret_cast<const uint8*>(JsonUtf8.Get()), JsonUtf8.Length());
		OutBytes.Append(
			Original.GetData() + OnnxLengthOffset,
			static_cast<int32>(8 + OnnxLength));
		return true;
	}
}
#endif
