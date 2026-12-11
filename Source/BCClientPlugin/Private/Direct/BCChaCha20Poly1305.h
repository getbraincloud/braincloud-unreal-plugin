// Copyright 2026 bitHeads, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

#if BRAINCLOUD_DIRECT_CONNECT_MANAGED_CIPHER

/** AEAD_CHACHA20_POLY1305 (RFC 8439) in plain C++, for platforms where the engine has no OpenSSL. */
struct BCCLIENTPLUGIN_API FBCChaCha20Poly1305
{
    static constexpr int32 KEY_LENGTH = 32;
    static constexpr int32 NONCE_LENGTH = 12;
    static constexpr int32 TAG_LENGTH = 16;

    /** The ciphertext of InLength bytes of InPlaintext, then the 16-byte tag. False for a bad key or nonce. */
    static bool Seal(const uint8* InKey, const uint8* InNonce, const uint8* InAad, int32 InAadLength,
        const uint8* InPlaintext, int32 InLength, TArray<uint8>& OutSealed);

    /** Checks the tag ending InLength bytes of InSealed, then decrypts the rest. False if it does not match. */
    static bool Open(const uint8* InKey, const uint8* InNonce, const uint8* InAad, int32 InAadLength,
        const uint8* InSealed, int32 InLength, TArray<uint8>& OutPlaintext);
};

/** The ChaCha20 stream cipher (RFC 8439 2.4), with a 96-bit nonce and 32-bit block counter. */
struct BCCLIENTPLUGIN_API FBCChaCha20
{
    /** One 64-byte block of key stream (RFC 8439 2.3). */
    static void Block(const uint8* InKey, const uint8* InNonce, uint32 InCounter, uint8* OutBlock);

    /** XORs InLength bytes of InInput with the key stream from block InCounter. False if the counter would wrap. */
    static bool Xor(const uint8* InKey, const uint8* InNonce, uint32 InCounter, const uint8* InInput, uint8* OutOutput, int32 InLength);
};

/** Incremental Poly1305 (RFC 8439 2.5), in five 26-bit limbs so every product fits in 64 bits. */
class BCCLIENTPLUGIN_API FBCPoly1305
{
public:
    /** InKey is the 32-byte one-time key: r, then s. */
    explicit FBCPoly1305(const uint8* InKey);

    /** False once finished. */
    bool Update(const uint8* InData, int32 InLength);

    /** Writes the 16-byte tag. False if already finished. */
    bool Finish(uint8* OutTag);

private:
    void ProcessBlock(const uint8* InBlock, uint32 InHiBit);

    uint32 R0, R1, R2, R3, R4;
    uint32 S1, S2, S3, S4;
    uint32 Pad0, Pad1, Pad2, Pad3;
    uint32 H0 = 0, H1 = 0, H2 = 0, H3 = 0, H4 = 0;
    uint8 Buffer[16];
    int32 Buffered = 0;
    bool bFinished = false;
};

#endif
