// Copyright 2026 bitHeads, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "HAL/CriticalSection.h"
#include "Misc/ScopeLock.h"
#include <atomic>

// Shared by the connector, mesh and STUN client, which build together
namespace BCDirectWire
{
    constexpr uint8 PUNCH = 16;
    constexpr uint8 PUNCH_ACK = 17;
    constexpr int64 KEEP_MAPPING_INTERVAL_MS = 5000;

    inline uint32 Read32(const uint8* InBytes)
    {
        return ((uint32)InBytes[0] << 24) | ((uint32)InBytes[1] << 16) | ((uint32)InBytes[2] << 8) | InBytes[3];
    }
}

/**
 * The datagram players send each other when connected directly. Every client library produces it
 * byte for byte. chacha20-poly1305 encrypts the packet; hmac-sha256 only authenticates it.
 *
 *   offset  size  field
 *        0     1  FORMAT (0xB1): brainCloud direct connect, format 1
 *        1     1  sender's net id
 *        2     1  receiver's net id
 *        3     8  sender's epoch: 4 random bytes fixed for the attempt, then a 4-byte big-endian count
 *       11     8  sequence number, big-endian, from 0 within the epoch
 *       19     n  packet: encrypted with chacha20-poly1305, unchanged with hmac-sha256
 *     19+n    16  authentication tag
 *
 * Each epoch of each direction has its own key (DeriveKey), bound to the cipher name.
 * chacha20-poly1305: nonce = 4 zero bytes then the sequence; associated data = the header.
 * hmac-sha256: tag = first 16 bytes of HMAC-SHA256 of header then packet.
 * Functions return false where the input is unusable.
 */
struct BCCLIENTPLUGIN_API FBCDirectPacket
{
    static constexpr uint8 FORMAT = 0xB1;
    static constexpr int32 EPOCH_LENGTH = 8;
    static constexpr int32 HEADER_LENGTH = 19;
    static constexpr int32 KEY_LENGTH = 32;
    static constexpr int32 NONCE_LENGTH = 12;
    static constexpr int32 TAG_LENGTH = 16;
    static constexpr int32 OVERHEAD = HEADER_LENGTH + TAG_LENGTH;
    /** The UDP payload that fits IPv6's 1,280-byte minimum MTU. Larger datagrams are dropped before decrypting. */
    static constexpr int32 MAX_DATAGRAM_LENGTH = 1232;
    /** Length of the secret brainCloud gives each pair of players (DIRECT_CONNECT peers[].pairKey). */
    static constexpr int32 PAIR_KEY_LENGTH = 16;

    static const FString CIPHER_CHACHA20_POLY1305;
    static const FString CIPHER_HMAC_SHA256;

    /** Ciphers this player can use, most preferred first. */
    static TArray<FString> SupportedCiphers();
    static bool IsSupported(const FString& InCipher);

    /**
     * Key for InSender to InReceiver in the sender's epoch: HKDF-SHA256 with the pair key as input key
     * material, salt "brainCloud direct connect", info = cipher name, a 0 byte, sender, receiver, epoch.
     */
    static bool DeriveKey(const TArray<uint8>& InPairKey, const FString& InCipher, int32 InSender, int32 InReceiver, const TArray<uint8>& InEpoch, TArray<uint8>& OutKey);
    /** The epoch-independent first step of DeriveKey. */
    static bool ExtractKey(const TArray<uint8>& InPairKey, TArray<uint8>& OutExtracted);
    static bool DeriveKeyFromExtracted(const TArray<uint8>& InExtracted, const FString& InCipher, int32 InSender, int32 InReceiver, const TArray<uint8>& InEpoch, TArray<uint8>& OutKey);

    /** The datagram carrying InLength bytes of InPacket. */
    static bool Seal(const FString& InCipher, const TArray<uint8>& InKey, int32 InSender, int32 InReceiver, const TArray<uint8>& InEpoch, uint64 InSequence,
        const uint8* InPacket, int32 InLength, TArray<uint8>& OutDatagram);

    /** Reads the header of the first InLength bytes of a received datagram; false if not this format. */
    static bool TryReadHeader(const TArray<uint8>& InDatagram, int32 InLength, int32& OutSender, int32& OutReceiver, TArray<uint8>& OutEpoch, uint64& OutSequence);

    /**
     * The packet in a received datagram; false if it is not from InExpectedSender to InExpectedReceiver
     * or does not open. Take the expected ids from the key, never the header. An unsupported cipher is
     * logged as an error.
     */
    static bool Open(const FString& InCipher, const TArray<uint8>& InKey, int32 InExpectedSender, int32 InExpectedReceiver,
        const TArray<uint8>& InDatagram, int32 InLength, TArray<uint8>& OutPacket);

    /** A copy of the first InLength bytes, or false for a bad length. Everything after reads only the copy. */
    static bool CopyReceived(const TArray<uint8>& InDatagram, int32 InLength, TArray<uint8>& OutCopy);
    /** Open, for a datagram already copied with CopyReceived. */
    static bool OpenCopy(const FString& InCipher, const TArray<uint8>& InKey, int32 InExpectedSender, int32 InExpectedReceiver,
        const TArray<uint8>& InDatagram, TArray<uint8>& OutPacket);

    /** A new random epoch prefix, per attempt, from the platform's cryptographic generator. */
    static bool RandomPrefix(TArray<uint8>& OutPrefix);
    /** False on platforms without a known secure generator, where direct connect is unavailable. */
    static bool HasSecureRandom();
    static TArray<uint8> MakeEpoch(const TArray<uint8>& InPrefix, uint32 InCount);
    static bool SamePrefix(const TArray<uint8>& A, const TArray<uint8>& B);
    static uint32 EpochCount(const TArray<uint8>& InEpoch);
    static bool IsNetId(int32 InNetId) { return InNetId >= 0 && InNetId <= 255; }
};

/** A cipher as direct connect uses it: 32-byte key, 12-byte nonce, header as associated data, tag after the packet. */
class BCCLIENTPLUGIN_API IBCDirectAead
{
public:
    virtual ~IBCDirectAead() {}
    virtual bool Seal(const uint8* InKey, const uint8* InNonce, const uint8* InAad, int32 InAadLength,
        const uint8* InPlaintext, int32 InLength, TArray<uint8>& OutSealed) = 0;
    /** False if the tag does not match. */
    virtual bool Open(const uint8* InKey, const uint8* InNonce, const uint8* InAad, int32 InAadLength,
        const uint8* InSealed, int32 InLength, TArray<uint8>& OutPlaintext) = 0;
};

/** hmac-sha256: the packet in the clear, then the first 16 bytes of HMAC-SHA256 of header then packet. */
class BCCLIENTPLUGIN_API FBCHmacSha256Authentication : public IBCDirectAead
{
public:
    virtual bool Seal(const uint8* InKey, const uint8* InNonce, const uint8* InAad, int32 InAadLength,
        const uint8* InPlaintext, int32 InLength, TArray<uint8>& OutSealed) override;
    virtual bool Open(const uint8* InKey, const uint8* InNonce, const uint8* InAad, int32 InAadLength,
        const uint8* InSealed, int32 InLength, TArray<uint8>& OutPlaintext) override;
};

#if BRAINCLOUD_DIRECT_CONNECT_MANAGED_CIPHER
/** ChaCha20-Poly1305 as implemented in this plugin. */
class BCCLIENTPLUGIN_API FBCManagedChaCha20Poly1305 : public IBCDirectAead
{
public:
    virtual bool Seal(const uint8* InKey, const uint8* InNonce, const uint8* InAad, int32 InAadLength,
        const uint8* InPlaintext, int32 InLength, TArray<uint8>& OutSealed) override;
    virtual bool Open(const uint8* InKey, const uint8* InNonce, const uint8* InAad, int32 InAadLength,
        const uint8* InSealed, int32 InLength, TArray<uint8>& OutPlaintext) override;
};
#endif

#if BRAINCLOUD_DIRECT_CONNECT_OPENSSL
/** ChaCha20-Poly1305 from the engine's OpenSSL. */
class BCCLIENTPLUGIN_API FBCOpenSslChaCha20Poly1305 : public IBCDirectAead
{
public:
    virtual bool Seal(const uint8* InKey, const uint8* InNonce, const uint8* InAad, int32 InAadLength,
        const uint8* InPlaintext, int32 InLength, TArray<uint8>& OutSealed) override;
    virtual bool Open(const uint8* InKey, const uint8* InNonce, const uint8* InAad, int32 InAadLength,
        const uint8* InSealed, int32 InLength, TArray<uint8>& OutPlaintext) override;
};
#endif

/**
 * Which implementation protects traffic with each cipher. hmac-sha256 is always available.
 * chacha20-poly1305 exists only with BRAINCLOUD_DIRECT_CONNECT_ENCRYPTION, from the engine's OpenSSL
 * where it has one, else this plugin's own. Without it the plugin has no encryption code.
 */
struct BCCLIENTPLUGIN_API FBCDirectCipher
{
    /** The implementation of InCipher, or null when there is none. */
    static IBCDirectAead* For(const FString& InCipher);

    /** Why there is no chacha20-poly1305, or empty when there is one. */
    static FString ChaCha20Poly1305Missing();

    /** Replaces the ChaCha20-Poly1305 implementation (null removes it), at startup or in tests. */
    static IBCDirectAead* GetChaCha20Poly1305Implementation();
    static void SetChaCha20Poly1305Implementation(IBCDirectAead* InImplementation);

    /** The default chacha20-poly1305 for this build, or null. */
    static IBCDirectAead* DefaultChaCha20Poly1305();
};

/** What this player sends to one peer in one epoch: the key and a rising sequence number. Thread-safe. */
class BCCLIENTPLUGIN_API FBCDirectSender
{
public:
    /** For FBCDirectSession and tests only: reusing an epoch with the same pair key reuses nonces. Null for bad input. */
    static TSharedPtr<FBCDirectSender> Create(const TArray<uint8>& InPairKey, const FString& InCipher, int32 InSender, int32 InReceiver, const TArray<uint8>& InEpoch);

    int32 GetReceiver() const { return Receiver; }

    /** The sequence number the next datagram will carry. */
    uint64 NextSequence() const;

    /** The datagram carrying InLength bytes of InPacket. False once retired or out of sequence numbers. */
    bool Seal(const uint8* InPacket, int32 InLength, TArray<uint8>& OutDatagram);
    bool Seal(const TArray<uint8>& InPacket, TArray<uint8>& OutDatagram) { return Seal(InPacket.GetData(), InPacket.Num(), OutDatagram); }

    /** Stops this sender for good, and overwrites its key. */
    void Retire();

    ~FBCDirectSender() { Retire(); }

private:
    FBCDirectSender() {}

    FString Cipher;
    int32 Sender = 0;
    int32 Receiver = 0;
    TArray<uint8> Epoch;
    TArray<uint8> Key;
    mutable FCriticalSection Lock;
    uint64 Next = 0;
    bool bRetired = false;
};

/**
 * Replay protection for one epoch from one peer, as in DTLS: the highest sequence seen plus a bit
 * for each of the 63 before it. Check IsNew before decrypting and Accept only after.
 */
class BCCLIENTPLUGIN_API FBCReplayWindow
{
public:
    static constexpr int32 SIZE = 64;

    bool IsNew(uint64 InSequence) const;
    void Accept(uint64 InSequence);

private:
    uint64 Highest = 0;
    uint64 Seen = 0;   // bit i: Highest - i has been received
    bool bAny = false;
};

/**
 * What this player receives from one peer. Accepts only datagrams from that peer to this player that
 * decrypt, each sequence once, and only moves forward: the first datagram that decrypts fixes the
 * peer's epoch prefix, and a higher count moves to it only once one of its datagrams decrypts.
 * Exactly one per peer per attempt. Thread-safe.
 */
class BCCLIENTPLUGIN_API FBCDirectReceiver
{
public:
    /** InSender is the peer's net id, InReceiver this player's. Null for bad input. */
    static TSharedPtr<FBCDirectReceiver> Create(const TArray<uint8>& InPairKey, const FString& InCipher, int32 InSender, int32 InReceiver);

    /** The packet in a received datagram; false to drop it. */
    bool Open(const TArray<uint8>& InDatagram, int32 InLength, TArray<uint8>& OutPacket);
    bool Open(const TArray<uint8>& InDatagram, TArray<uint8>& OutPacket) { return Open(InDatagram, InDatagram.Num(), OutPacket); }

    /** Overwrites this receiver's keys; it opens nothing afterwards. */
    void Wipe();

    ~FBCDirectReceiver() { Wipe(); }

private:
    FBCDirectReceiver() {}
    bool OpenLocked(const TArray<uint8>& InDatagram, const TArray<uint8>& InEpoch, uint64 InSequence, TArray<uint8>& OutPacket);

    TArray<uint8> Extracted;
    FString Cipher;
    int32 Sender = 0;
    int32 Receiver = 0;
    TArray<uint8> CurrentEpoch;
    TArray<uint8> Key;
    FBCReplayWindow Window;
    bool bWiped = false;
    FCriticalSection Lock;
};

/**
 * This player's side of one direct connect attempt: the cipher, net ids and pair keys from
 * DIRECT_CONNECT, one receiver per peer for the whole attempt, and the current sender to each.
 * Every sender gets a new epoch, and a new sender retires the one it replaces. Thread-safe.
 */
class BCCLIENTPLUGIN_API FBCDirectSession
{
public:
    /** InPairKeys maps each peer's net id to its 16-byte pairKey. Null, with OutError set, for bad input. */
    static TSharedPtr<FBCDirectSession> Create(const FString& InCipher, int32 InNetId, const TMap<int32, TArray<uint8>>& InPairKeys, FString* OutError = nullptr);
    /** For the tests: a chosen prefix. */
    static TSharedPtr<FBCDirectSession> Create(const FString& InCipher, int32 InNetId, const TMap<int32, TArray<uint8>>& InPairKeys, const TArray<uint8>& InPrefix, FString* OutError = nullptr);

    /** Wipes the pair keys. Senders and receivers still held elsewhere keep working and wipe their own keys. */
    ~FBCDirectSession();

    int32 GetNetId() const { return NetId; }
    const FString& GetCipher() const { return Cipher; }

    /** Overwrites the pair keys and every key derived from them, and forgets every peer. */
    void Clear();

    bool IsPeer(int32 InNetId) const;

    /** The receiver for InPeerNetId, the same one for the whole attempt. Null if not a peer. */
    TSharedPtr<FBCDirectReceiver> ReceiverFor(int32 InPeerNetId);
    /** The current sender to InPeerNetId, made on first use. Null if not a peer. */
    TSharedPtr<FBCDirectSender> SenderFor(int32 InPeerNetId);
    /** A new sender to InPeerNetId in a new epoch. Retires the old one. Null if not a peer. */
    TSharedPtr<FBCDirectSender> RestartSender(int32 InPeerNetId);

private:
    FBCDirectSession() {}
    TSharedPtr<FBCDirectSender> NewSenderLocked(int32 InPeerNetId);

    FString Cipher;
    int32 NetId = 0;
    TArray<uint8> Prefix;
    uint32 Count = 0;
    TMap<int32, TArray<uint8>> PairKeys;
    TMap<int32, TSharedPtr<FBCDirectSender>> Senders;
    TMap<int32, TSharedPtr<FBCDirectReceiver>> Receivers;
    mutable FCriticalSection Lock;
};
