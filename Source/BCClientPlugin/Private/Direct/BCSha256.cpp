// Copyright 2026 bitHeads, Inc. All Rights Reserved.

#include "Direct/BCSha256.h"

namespace
{
    const uint32 K[64] =
    {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
    };

    inline uint32 Rotr(uint32 V, int32 N)
    {
        return (V >> N) | (V << (32 - N));
    }
}

FBCSha256::FBCSha256()
{
    const uint32 Initial[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    FMemory::Memcpy(H, Initial, sizeof(H));
}

bool FBCSha256::Update(const uint8* InData, int32 InLength)
{
    if (bFinished || InLength < 0) return false;
    UpdateInternal(InData, InLength);
    return true;
}

void FBCSha256::UpdateInternal(const uint8* InData, int32 InLength)
{
    Length += (uint64)InLength;
    int32 I = 0;
    if (Buffered > 0)
    {
        const int32 Take = FMath::Min(BLOCK_LENGTH - Buffered, InLength);
        FMemory::Memcpy(Buffer + Buffered, InData, Take);
        Buffered += Take;
        I = Take;
        if (Buffered < BLOCK_LENGTH) return;
        ProcessBlock(Buffer);
        Buffered = 0;
    }
    for (; I + BLOCK_LENGTH <= InLength; I += BLOCK_LENGTH) ProcessBlock(InData + I);
    if (I < InLength)
    {
        FMemory::Memcpy(Buffer, InData + I, InLength - I);
        Buffered = InLength - I;
    }
}

bool FBCSha256::Finish(uint8* OutHash)
{
    if (bFinished) return false;
    bFinished = true;
    const uint64 Bits = Length * 8;
    // A 1 bit, zeros up to 56 bytes into a block, then the length in bits
    uint8 Padding[BLOCK_LENGTH * 2] = { 0 };
    const int32 PaddingLength = (Buffered < 56 ? 56 : 120) - Buffered + 8;
    Padding[0] = 0x80;
    for (int32 I = 0; I < 8; ++I) Padding[PaddingLength - 1 - I] = (uint8)(Bits >> (8 * I));
    UpdateInternal(Padding, PaddingLength);

    for (int32 I = 0; I < 8; ++I)
    {
        OutHash[4 * I] = (uint8)(H[I] >> 24);
        OutHash[4 * I + 1] = (uint8)(H[I] >> 16);
        OutHash[4 * I + 2] = (uint8)(H[I] >> 8);
        OutHash[4 * I + 3] = (uint8)H[I];
    }
    return true;
}

void FBCSha256::ProcessBlock(const uint8* B)
{
    for (int32 I = 0; I < 16; ++I)
    {
        W[I] = ((uint32)B[4 * I] << 24) | ((uint32)B[4 * I + 1] << 16) | ((uint32)B[4 * I + 2] << 8) | B[4 * I + 3];
    }
    for (int32 I = 16; I < 64; ++I)
    {
        const uint32 S0 = Rotr(W[I - 15], 7) ^ Rotr(W[I - 15], 18) ^ (W[I - 15] >> 3);
        const uint32 S1 = Rotr(W[I - 2], 17) ^ Rotr(W[I - 2], 19) ^ (W[I - 2] >> 10);
        W[I] = W[I - 16] + S0 + W[I - 7] + S1;
    }

    uint32 A = H[0], Bb = H[1], C = H[2], D = H[3], E = H[4], F = H[5], G = H[6], Hh = H[7];
    for (int32 I = 0; I < 64; ++I)
    {
        const uint32 T1 = Hh + (Rotr(E, 6) ^ Rotr(E, 11) ^ Rotr(E, 25)) + ((E & F) ^ (~E & G)) + K[I] + W[I];
        const uint32 T2 = (Rotr(A, 2) ^ Rotr(A, 13) ^ Rotr(A, 22)) + ((A & Bb) ^ (A & C) ^ (Bb & C));
        Hh = G; G = F; F = E; E = D + T1;
        D = C; C = Bb; Bb = A; A = T1 + T2;
    }
    H[0] += A; H[1] += Bb; H[2] += C; H[3] += D;
    H[4] += E; H[5] += F; H[6] += G; H[7] += Hh;
}

TArray<uint8> FBCSha256::Hash(const uint8* InData, int32 InLength)
{
    FBCSha256 Sha;
    Sha.Update(InData, InLength);
    TArray<uint8> Result;
    Result.SetNumUninitialized(HASH_LENGTH);
    Sha.Finish(Result.GetData());
    return Result;
}

TArray<uint8> FBCHmacSha256::Compute(const TArray<uint8>& InKey, const uint8* InData, int32 InLength)
{
    const TArray<uint8> Key = InKey.Num() > FBCSha256::BLOCK_LENGTH ? FBCSha256::Hash(InKey) : InKey;
    uint8 Inner[FBCSha256::BLOCK_LENGTH];
    uint8 Outer[FBCSha256::BLOCK_LENGTH];
    for (int32 I = 0; I < FBCSha256::BLOCK_LENGTH; ++I)
    {
        const uint8 Kb = I < Key.Num() ? Key[I] : 0;
        Inner[I] = Kb ^ 0x36;
        Outer[I] = Kb ^ 0x5c;
    }

    uint8 InnerHash[FBCSha256::HASH_LENGTH];
    FBCSha256 Sha;
    Sha.Update(Inner, FBCSha256::BLOCK_LENGTH);
    Sha.Update(InData, InLength);
    Sha.Finish(InnerHash);

    TArray<uint8> Result;
    Result.SetNumUninitialized(FBCSha256::HASH_LENGTH);
    FBCSha256 OuterSha;
    OuterSha.Update(Outer, FBCSha256::BLOCK_LENGTH);
    OuterSha.Update(InnerHash, FBCSha256::HASH_LENGTH);
    OuterSha.Finish(Result.GetData());
    return Result;
}

bool FBCHmacSha256::Hkdf(const TArray<uint8>& InSalt, const TArray<uint8>& InIkm, const TArray<uint8>& InInfo, int32 InLength, TArray<uint8>& OutKey)
{
    return HkdfExpand(HkdfExtract(InSalt, InIkm), InInfo, InLength, OutKey);
}

TArray<uint8> FBCHmacSha256::HkdfExtract(const TArray<uint8>& InSalt, const TArray<uint8>& InIkm)
{
    TArray<uint8> Salt = InSalt;
    if (Salt.Num() == 0) Salt.SetNumZeroed(FBCSha256::HASH_LENGTH);
    return Compute(Salt, InIkm);
}

bool FBCHmacSha256::HkdfExpand(const TArray<uint8>& InPrk, const TArray<uint8>& InInfo, int32 InLength, TArray<uint8>& OutKey)
{
    if (InLength < 0 || InLength > 255 * FBCSha256::HASH_LENGTH) return false;
    OutKey.SetNumUninitialized(InLength);
    TArray<uint8> T;
    for (int32 Done = 0, Counter = 1; Done < InLength; ++Counter)
    {
        TArray<uint8> Input;
        Input.Reserve(T.Num() + InInfo.Num() + 1);
        Input.Append(T);
        Input.Append(InInfo);
        Input.Add((uint8)Counter);
        T = Compute(InPrk, Input);
        const int32 N = FMath::Min(T.Num(), InLength - Done);
        FMemory::Memcpy(OutKey.GetData() + Done, T.GetData(), N);
        Done += N;
    }
    return true;
}
