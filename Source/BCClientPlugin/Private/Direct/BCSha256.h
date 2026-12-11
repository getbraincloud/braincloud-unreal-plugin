// Copyright 2026 bitHeads, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

/** SHA-256 (FIPS 180-4) for direct connect key derivation. Plain C++, the same on every platform. */
class BCCLIENTPLUGIN_API FBCSha256
{
public:
    static constexpr int32 HASH_LENGTH = 32;
    static constexpr int32 BLOCK_LENGTH = 64;

    FBCSha256();

    /** False once finished. */
    bool Update(const uint8* InData, int32 InLength);

    /** Writes the 32-byte hash. False if already finished. */
    bool Finish(uint8* OutHash);

    static TArray<uint8> Hash(const uint8* InData, int32 InLength);
    static TArray<uint8> Hash(const TArray<uint8>& InData) { return Hash(InData.GetData(), InData.Num()); }

private:
    void UpdateInternal(const uint8* InData, int32 InLength);
    void ProcessBlock(const uint8* InBlock);

    uint32 H[8];
    uint32 W[64];
    uint8 Buffer[BLOCK_LENGTH];
    int32 Buffered = 0;
    uint64 Length = 0;
    bool bFinished = false;
};

/** HMAC-SHA256 (RFC 2104) and HKDF-SHA256 (RFC 5869). */
struct BCCLIENTPLUGIN_API FBCHmacSha256
{
    static TArray<uint8> Compute(const TArray<uint8>& InKey, const uint8* InData, int32 InLength);
    static TArray<uint8> Compute(const TArray<uint8>& InKey, const TArray<uint8>& InData) { return Compute(InKey, InData.GetData(), InData.Num()); }

    /** HKDF: InLength bytes from InIkm, InSalt and InInfo. An empty salt means zeros. False if InLength is over 8160. */
    static bool Hkdf(const TArray<uint8>& InSalt, const TArray<uint8>& InIkm, const TArray<uint8>& InInfo, int32 InLength, TArray<uint8>& OutKey);

    /** The first step of HKDF: a pseudorandom key from the input key material and salt. */
    static TArray<uint8> HkdfExtract(const TArray<uint8>& InSalt, const TArray<uint8>& InIkm);

    /** The second step of HKDF. False if InLength is negative or over 8160. */
    static bool HkdfExpand(const TArray<uint8>& InPrk, const TArray<uint8>& InInfo, int32 InLength, TArray<uint8>& OutKey);
};
