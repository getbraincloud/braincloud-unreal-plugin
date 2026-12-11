// Copyright 2026 bitHeads, Inc. All Rights Reserved.

#include "Direct/BCChaCha20Poly1305.h"

#if BRAINCLOUD_DIRECT_CONNECT_MANAGED_CIPHER

namespace
{
    inline uint32 ReadU32LE(const uint8* B)
    {
        return (uint32)B[0] | ((uint32)B[1] << 8) | ((uint32)B[2] << 16) | ((uint32)B[3] << 24);
    }

    inline void WriteU32LE(uint8* B, uint32 V)
    {
        B[0] = (uint8)V; B[1] = (uint8)(V >> 8); B[2] = (uint8)(V >> 16); B[3] = (uint8)(V >> 24);
    }

    inline void WriteU64LE(uint8* B, uint64 V)
    {
        for (int32 I = 0; I < 8; ++I) B[I] = (uint8)(V >> (8 * I));
    }

    inline uint32 Rotl(uint32 V, int32 N)
    {
        return (V << N) | (V >> (32 - N));
    }

    void InitialState(const uint8* InKey, const uint8* InNonce, uint32 InCounter, uint32* S)
    {
        // "expand 32-byte k"
        S[0] = 0x61707865; S[1] = 0x3320646e; S[2] = 0x79622d32; S[3] = 0x6b206574;
        for (int32 I = 0; I < 8; ++I) S[4 + I] = ReadU32LE(InKey + 4 * I);
        S[12] = InCounter;
        for (int32 I = 0; I < 3; ++I) S[13 + I] = ReadU32LE(InNonce + 4 * I);
    }

    inline void QuarterRound(uint32* X, int32 A, int32 B, int32 C, int32 D)
    {
        X[A] += X[B]; X[D] = Rotl(X[D] ^ X[A], 16);
        X[C] += X[D]; X[B] = Rotl(X[B] ^ X[C], 12);
        X[A] += X[B]; X[D] = Rotl(X[D] ^ X[A], 8);
        X[C] += X[D]; X[B] = Rotl(X[B] ^ X[C], 7);
    }

    void KeyStreamBlock(const uint32* InState, uint8* OutBlock)
    {
        uint32 X[16];
        FMemory::Memcpy(X, InState, sizeof(X));
        for (int32 Round = 0; Round < 10; ++Round)
        {
            // Columns, then diagonals
            QuarterRound(X, 0, 4, 8, 12);
            QuarterRound(X, 1, 5, 9, 13);
            QuarterRound(X, 2, 6, 10, 14);
            QuarterRound(X, 3, 7, 11, 15);
            QuarterRound(X, 0, 5, 10, 15);
            QuarterRound(X, 1, 6, 11, 12);
            QuarterRound(X, 2, 7, 8, 13);
            QuarterRound(X, 3, 4, 9, 14);
        }
        for (int32 I = 0; I < 16; ++I) WriteU32LE(OutBlock + 4 * I, X[I] + InState[I]);
    }

    // RFC 8439 2.8: Poly1305 over the AAD and ciphertext, each padded to 16 bytes, then both lengths
    void ComputeTag(const uint8* InKey, const uint8* InNonce, const uint8* InAad, int32 InAadLength,
        const uint8* InCipher, int32 InLength, uint8* OutTag)
    {
        // The one-time Poly1305 key is the first half of key stream block 0 (RFC 8439 2.6)
        uint8 Block0[64];
        FBCChaCha20::Block(InKey, InNonce, 0, Block0);
        FBCPoly1305 Mac(Block0);

        const uint8 Zeros[16] = { 0 };
        if (InAadLength > 0) Mac.Update(InAad, InAadLength);
        Mac.Update(Zeros, (16 - InAadLength % 16) % 16);
        Mac.Update(InCipher, InLength);
        Mac.Update(Zeros, (16 - InLength % 16) % 16);

        uint8 Lengths[16];
        WriteU64LE(Lengths, (uint64)InAadLength);
        WriteU64LE(Lengths + 8, (uint64)InLength);
        Mac.Update(Lengths, 16);
        Mac.Finish(OutTag);
        FMemory::Memzero(Block0, sizeof(Block0));
    }
}

void FBCChaCha20::Block(const uint8* InKey, const uint8* InNonce, uint32 InCounter, uint8* OutBlock)
{
    uint32 State[16];
    InitialState(InKey, InNonce, InCounter, State);
    KeyStreamBlock(State, OutBlock);
}

bool FBCChaCha20::Xor(const uint8* InKey, const uint8* InNonce, uint32 InCounter, const uint8* InInput, uint8* OutOutput, int32 InLength)
{
    // The 32-bit block counter must not wrap: block 0 is where the Poly1305 key comes from
    if (InLength < 0 || (uint64)InCounter + ((uint64)InLength + 63) / 64 > (uint64)MAX_uint32 + 1) return false;
    uint32 State[16];
    InitialState(InKey, InNonce, InCounter, State);
    uint8 KeyStream[64];
    for (int32 Done = 0; Done < InLength; Done += 64)
    {
        KeyStreamBlock(State, KeyStream);
        const int32 N = FMath::Min(64, InLength - Done);
        for (int32 I = 0; I < N; ++I) OutOutput[Done + I] = InInput[Done + I] ^ KeyStream[I];
        ++State[12];
    }
    FMemory::Memzero(KeyStream, sizeof(KeyStream));
    return true;
}

bool FBCChaCha20Poly1305::Seal(const uint8* InKey, const uint8* InNonce, const uint8* InAad, int32 InAadLength,
    const uint8* InPlaintext, int32 InLength, TArray<uint8>& OutSealed)
{
    if (!InKey || !InNonce || InLength < 0 || (InLength > 0 && !InPlaintext) || InAadLength < 0) return false;
    OutSealed.SetNumUninitialized(InLength + TAG_LENGTH);
    if (!FBCChaCha20::Xor(InKey, InNonce, 1, InPlaintext, OutSealed.GetData(), InLength)) return false;
    ComputeTag(InKey, InNonce, InAad, InAadLength, OutSealed.GetData(), InLength, OutSealed.GetData() + InLength);
    return true;
}

bool FBCChaCha20Poly1305::Open(const uint8* InKey, const uint8* InNonce, const uint8* InAad, int32 InAadLength,
    const uint8* InSealed, int32 InLength, TArray<uint8>& OutPlaintext)
{
    if (!InKey || !InNonce || !InSealed || InLength < TAG_LENGTH || InAadLength < 0) return false;
    const int32 CipherLength = InLength - TAG_LENGTH;
    uint8 Expected[TAG_LENGTH];
    ComputeTag(InKey, InNonce, InAad, InAadLength, InSealed, CipherLength, Expected);

    // Constant-time compare: the timing reveals nothing about the tag
    uint8 Difference = 0;
    for (int32 I = 0; I < TAG_LENGTH; ++I) Difference |= Expected[I] ^ InSealed[CipherLength + I];
    if (Difference != 0) return false;

    OutPlaintext.SetNumUninitialized(CipherLength);
    return FBCChaCha20::Xor(InKey, InNonce, 1, InSealed, OutPlaintext.GetData(), CipherLength);
}

FBCPoly1305::FBCPoly1305(const uint8* InKey)
{
    // Clamp r (RFC 8439 2.5), then split it into 26-bit limbs
    R0 = ReadU32LE(InKey + 0) & 0x3ffffff;
    R1 = (ReadU32LE(InKey + 3) >> 2) & 0x3ffff03;
    R2 = (ReadU32LE(InKey + 6) >> 4) & 0x3ffc0ff;
    R3 = (ReadU32LE(InKey + 9) >> 6) & 0x3f03fff;
    R4 = (ReadU32LE(InKey + 12) >> 8) & 0x00fffff;
    S1 = R1 * 5; S2 = R2 * 5; S3 = R3 * 5; S4 = R4 * 5;
    Pad0 = ReadU32LE(InKey + 16);
    Pad1 = ReadU32LE(InKey + 20);
    Pad2 = ReadU32LE(InKey + 24);
    Pad3 = ReadU32LE(InKey + 28);
}

bool FBCPoly1305::Update(const uint8* InData, int32 InLength)
{
    if (bFinished || InLength < 0) return false;
    int32 I = 0;
    if (Buffered > 0)
    {
        const int32 Take = FMath::Min(16 - Buffered, InLength);
        FMemory::Memcpy(Buffer + Buffered, InData, Take);
        Buffered += Take;
        I = Take;
        if (Buffered < 16) return true;
        ProcessBlock(Buffer, 1u << 24);
        Buffered = 0;
    }
    for (; I + 16 <= InLength; I += 16) ProcessBlock(InData + I, 1u << 24);
    if (I < InLength)
    {
        FMemory::Memcpy(Buffer, InData + I, InLength - I);
        Buffered = InLength - I;
    }
    return true;
}

bool FBCPoly1305::Finish(uint8* OutTag)
{
    static constexpr uint32 MASK26 = 0x3ffffff;
    if (bFinished) return false;
    bFinished = true;
    if (Buffered > 0)
    {
        // A short last block gets a 1 byte after it, and no high bit
        Buffer[Buffered] = 1;
        for (int32 I = Buffered + 1; I < 16; ++I) Buffer[I] = 0;
        ProcessBlock(Buffer, 0);
    }

    // Carry fully
    uint32 C;
    C = H1 >> 26; H1 &= MASK26; H2 += C;
    C = H2 >> 26; H2 &= MASK26; H3 += C;
    C = H3 >> 26; H3 &= MASK26; H4 += C;
    C = H4 >> 26; H4 &= MASK26; H0 += C * 5;
    C = H0 >> 26; H0 &= MASK26; H1 += C;

    // g = h + 5 - 2^130; use it in place of h when it is not negative, i.e. h >= 2^130 - 5
    uint32 G0 = H0 + 5; C = G0 >> 26; G0 &= MASK26;
    uint32 G1 = H1 + C; C = G1 >> 26; G1 &= MASK26;
    uint32 G2 = H2 + C; C = G2 >> 26; G2 &= MASK26;
    uint32 G3 = H3 + C; C = G3 >> 26; G3 &= MASK26;
    uint32 G4 = H4 + C - (1u << 26);

    const uint32 UseG = (G4 >> 31) - 1;   // all ones when g4 did not go negative
    const uint32 UseH = ~UseG;
    H0 = (H0 & UseH) | (G0 & UseG);
    H1 = (H1 & UseH) | (G1 & UseG);
    H2 = (H2 & UseH) | (G2 & UseG);
    H3 = (H3 & UseH) | (G3 & UseG);
    H4 = (H4 & UseH) | (G4 & UseG);

    // Back to four 32-bit words, then add s modulo 2^128
    uint32 W0 = H0 | (H1 << 26);
    uint32 W1 = (H1 >> 6) | (H2 << 20);
    uint32 W2 = (H2 >> 12) | (H3 << 14);
    uint32 W3 = (H3 >> 18) | (H4 << 8);

    uint64 F = (uint64)W0 + Pad0; W0 = (uint32)F;
    F = (uint64)W1 + Pad1 + (F >> 32); W1 = (uint32)F;
    F = (uint64)W2 + Pad2 + (F >> 32); W2 = (uint32)F;
    F = (uint64)W3 + Pad3 + (F >> 32); W3 = (uint32)F;

    WriteU32LE(OutTag, W0);
    WriteU32LE(OutTag + 4, W1);
    WriteU32LE(OutTag + 8, W2);
    WriteU32LE(OutTag + 12, W3);
    return true;
}

void FBCPoly1305::ProcessBlock(const uint8* M, uint32 InHiBit)
{
    static constexpr uint32 MASK26 = 0x3ffffff;
    H0 += ReadU32LE(M + 0) & MASK26;
    H1 += (ReadU32LE(M + 3) >> 2) & MASK26;
    H2 += (ReadU32LE(M + 6) >> 4) & MASK26;
    H3 += (ReadU32LE(M + 9) >> 6) & MASK26;
    H4 += (ReadU32LE(M + 12) >> 8) | InHiBit;

    // h *= r, modulo 2^130 - 5 (the s values fold the high part back in, times 5)
    uint64 D0 = (uint64)H0 * R0 + (uint64)H1 * S4 + (uint64)H2 * S3 + (uint64)H3 * S2 + (uint64)H4 * S1;
    uint64 D1 = (uint64)H0 * R1 + (uint64)H1 * R0 + (uint64)H2 * S4 + (uint64)H3 * S3 + (uint64)H4 * S2;
    uint64 D2 = (uint64)H0 * R2 + (uint64)H1 * R1 + (uint64)H2 * R0 + (uint64)H3 * S4 + (uint64)H4 * S3;
    uint64 D3 = (uint64)H0 * R3 + (uint64)H1 * R2 + (uint64)H2 * R1 + (uint64)H3 * R0 + (uint64)H4 * S4;
    uint64 D4 = (uint64)H0 * R4 + (uint64)H1 * R3 + (uint64)H2 * R2 + (uint64)H3 * R1 + (uint64)H4 * R0;

    uint64 C;
    C = D0 >> 26; H0 = (uint32)D0 & MASK26; D1 += C;
    C = D1 >> 26; H1 = (uint32)D1 & MASK26; D2 += C;
    C = D2 >> 26; H2 = (uint32)D2 & MASK26; D3 += C;
    C = D3 >> 26; H3 = (uint32)D3 & MASK26; D4 += C;
    C = D4 >> 26; H4 = (uint32)D4 & MASK26;
    H0 += (uint32)C * 5;
    const uint32 C2 = H0 >> 26; H0 &= MASK26; H1 += C2;
}

#endif
