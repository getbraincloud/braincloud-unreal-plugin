// Copyright 2026 bitHeads, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Policies/CondensedJsonPrintPolicy.h"

/** Direct connect time: milliseconds on a monotonic clock. Integer, so tests can step it exactly. */
struct BCCLIENTPLUGIN_API FBCDirectClock
{
    static int64 Now() { return (int64)(FPlatformTime::Seconds() * 1000.0); }
};

struct FBCDirectPeerStatus
{
    FString CxId;
    int32 NetId = 0;
    const TCHAR* State = TEXT("");
    int32 RttMs = -1;
    int32 SilentMs = -1;
};

struct FBCDirectStatus
{
    const TCHAR* Stage = TEXT("None");
    FString LobbyId;
    int32 MsLeft = -1;
    FString LastEvent;
    TArray<FBCDirectPeerStatus> Peers;
};

namespace BCDirectJson
{
    inline TSharedPtr<FJsonObject> Object(const TSharedPtr<FJsonObject>& InObject, const TCHAR* InField)
    {
        const TSharedPtr<FJsonObject>* Found = nullptr;
        if (InObject.IsValid() && InObject->TryGetObjectField(InField, Found) && Found) return *Found;
        return nullptr;
    }

    inline FString String(const TSharedPtr<FJsonObject>& InObject, const TCHAR* InField)
    {
        if (!InObject.IsValid()) return FString();
        const TSharedPtr<FJsonValue> Value = InObject->TryGetField(InField);
        return Value.IsValid() && Value->Type == EJson::String ? Value->AsString() : FString();
    }

    /** InFallback unless the field is a whole number in int32 range. */
    inline int32 Int(const TSharedPtr<FJsonObject>& InObject, const TCHAR* InField, int32 InFallback)
    {
        if (!InObject.IsValid()) return InFallback;
        const TSharedPtr<FJsonValue> Value = InObject->TryGetField(InField);
        if (!Value.IsValid() || Value->Type != EJson::Number) return InFallback;
        const double Number = Value->AsNumber();
        if (Number != FMath::FloorToDouble(Number) || Number < MIN_int32 || Number > MAX_int32) return InFallback;
        return (int32)Number;
    }

    inline const TArray<TSharedPtr<FJsonValue>>* Array(const TSharedPtr<FJsonObject>& InObject, const TCHAR* InField)
    {
        const TArray<TSharedPtr<FJsonValue>>* Found = nullptr;
        if (InObject.IsValid() && InObject->TryGetArrayField(InField, Found)) return Found;
        return nullptr;
    }

    inline FString Write(const TSharedRef<FJsonObject>& InObject)
    {
        FString Out;
        TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Out);
        FJsonSerializer::Serialize(InObject, Writer);
        return Out;
    }

    inline TSharedPtr<FJsonObject> Read(const FString& InJson)
    {
        TSharedPtr<FJsonObject> Out;
        TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(InJson);
        if (!FJsonSerializer::Deserialize(Reader, Out)) return nullptr;
        return Out;
    }
}
