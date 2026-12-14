// Copyright 2026 bitHeads, Inc. All Rights Reserved.

#include "Direct/BCDirectPacket.h"
#include "Direct/BCSha256.h"
#include "Direct/BCChaCha20Poly1305.h"
#include "BCClientPluginPrivatePCH.h"

#if PLATFORM_WINDOWS
#include "Windows/AllowWindowsPlatformTypes.h"
#include <bcrypt.h>
#include "Windows/HideWindowsPlatformTypes.h"
#elif PLATFORM_APPLE
#include <Security/SecRandom.h>
#elif PLATFORM_UNIX || PLATFORM_ANDROID
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#endif

#if BRAINCLOUD_DIRECT_CONNECT_OPENSSL
#if PLATFORM_WINDOWS
#include "Windows/AllowWindowsPlatformTypes.h"
#endif
// OpenSSL's UI type clashes with the engine's UI namespace.
#define UI UI_ST
THIRD_PARTY_INCLUDES_START
#include <openssl/evp.h>
THIRD_PARTY_INCLUDES_END
#undef UI
#if PLATFORM_WINDOWS
#include "Windows/HideWindowsPlatformTypes.h"
#endif
#endif

const FString FBCDirectPacket::CIPHER_CHACHA20_POLY1305 = TEXT("chacha20-poly1305");
const FString FBCDirectPacket::CIPHER_HMAC_SHA256 = TEXT("hmac-sha256");

namespace
{
    const char KEY_SALT[] = "brainCloud direct connect";

    TArray<uint8> NonceFor(const uint8* InHeader)
    {
        TArray<uint8> Nonce;
        Nonce.SetNumZeroed(FBCDirectPacket::NONCE_LENGTH);
        FMemory::Memcpy(Nonce.GetData() + 4, InHeader + 11, 8);
        return Nonce;
    }

    bool ReadHeader(const uint8* D, int32& OutSender, int32& OutReceiver, TArray<uint8>& OutEpoch, uint64& OutSequence)
    {
        OutSender = D[1];
        OutReceiver = D[2];
        OutEpoch.SetNumUninitialized(FBCDirectPacket::EPOCH_LENGTH);
        FMemory::Memcpy(OutEpoch.GetData(), D + 3, FBCDirectPacket::EPOCH_LENGTH);
        OutSequence = 0;
        for (int32 I = 0; I < 8; ++I) OutSequence = (OutSequence << 8) | D[11 + I];
        return true;
    }

    bool SameBytes(const TArray<uint8>& A, const TArray<uint8>& B)
    {
        return A.Num() == B.Num() && FMemory::Memcmp(A.GetData(), B.GetData(), A.Num()) == 0;
    }

    void Wipe(TArray<uint8>& InOut)
    {
        if (InOut.Num() > 0) FPlatformMemory::Memzero(InOut.GetData(), InOut.Num());
    }

    // The datagram does not name its cipher: the whole attempt uses the one the server chose.
    IBCDirectAead* Implementation(const FString& InCipher)
    {
        IBCDirectAead* Aead = FBCDirectCipher::For(InCipher);
        if (!Aead) UE_LOG(LogBrainCloudRelayComms, Error, TEXT("Direct connect: unsupported cipher '%s'"), *InCipher);
        return Aead;
    }

    FBCHmacSha256Authentication GHmacSha256;
    std::atomic<IBCDirectAead*> GChaCha20Poly1305 { FBCDirectCipher::DefaultChaCha20Poly1305() };
}

// FBCDirectPacket

TArray<FString> FBCDirectPacket::SupportedCiphers()
{
    TArray<FString> Names;
    for (const FString* Name : { &CIPHER_CHACHA20_POLY1305, &CIPHER_HMAC_SHA256 })
    {
        if (IsSupported(*Name)) Names.Add(*Name);
    }
    return Names;
}

bool FBCDirectPacket::IsSupported(const FString& InCipher)
{
    return FBCDirectCipher::For(InCipher) != nullptr;
}

bool FBCDirectPacket::DeriveKey(const TArray<uint8>& InPairKey, const FString& InCipher, int32 InSender, int32 InReceiver, const TArray<uint8>& InEpoch, TArray<uint8>& OutKey)
{
    TArray<uint8> Extracted;
    if (!ExtractKey(InPairKey, Extracted)) return false;
    const bool bDerived = DeriveKeyFromExtracted(Extracted, InCipher, InSender, InReceiver, InEpoch, OutKey);
    Wipe(Extracted);
    return bDerived;
}

bool FBCDirectPacket::ExtractKey(const TArray<uint8>& InPairKey, TArray<uint8>& OutExtracted)
{
    if (InPairKey.Num() != PAIR_KEY_LENGTH) return false;
    TArray<uint8> Salt;
    Salt.Append((const uint8*)KEY_SALT, sizeof(KEY_SALT) - 1);
    OutExtracted = FBCHmacSha256::HkdfExtract(Salt, InPairKey);
    return true;
}

bool FBCDirectPacket::DeriveKeyFromExtracted(const TArray<uint8>& InExtracted, const FString& InCipher, int32 InSender, int32 InReceiver, const TArray<uint8>& InEpoch, TArray<uint8>& OutKey)
{
    if (!IsSupported(InCipher) || InEpoch.Num() != EPOCH_LENGTH || !IsNetId(InSender) || !IsNetId(InReceiver)) return false;
    const FTCHARToUTF8 Name(*InCipher);
    TArray<uint8> Info;
    Info.Append((const uint8*)Name.Get(), Name.Length());
    Info.Add(0);
    Info.Add((uint8)InSender);
    Info.Add((uint8)InReceiver);
    Info.Append(InEpoch);
    return FBCHmacSha256::HkdfExpand(InExtracted, Info, KEY_LENGTH, OutKey);
}

bool FBCDirectPacket::Seal(const FString& InCipher, const TArray<uint8>& InKey, int32 InSender, int32 InReceiver, const TArray<uint8>& InEpoch, uint64 InSequence,
    const uint8* InPacket, int32 InLength, TArray<uint8>& OutDatagram)
{
    if (!IsNetId(InSender) || !IsNetId(InReceiver) || InEpoch.Num() != EPOCH_LENGTH || InKey.Num() != KEY_LENGTH) return false;
    if (InLength < 0 || InLength > MAX_DATAGRAM_LENGTH - OVERHEAD || (InLength > 0 && !InPacket)) return false;
    IBCDirectAead* Aead = Implementation(InCipher);
    if (!Aead) return false;

    uint8 Header[HEADER_LENGTH];
    Header[0] = FORMAT;
    Header[1] = (uint8)InSender;
    Header[2] = (uint8)InReceiver;
    FMemory::Memcpy(Header + 3, InEpoch.GetData(), EPOCH_LENGTH);
    for (int32 I = 0; I < 8; ++I) Header[11 + I] = (uint8)(InSequence >> (56 - 8 * I));

    TArray<uint8> Sealed;
    if (!Aead->Seal(InKey.GetData(), NonceFor(Header).GetData(), Header, HEADER_LENGTH, InPacket, InLength, Sealed)) return false;
    OutDatagram.Reset(HEADER_LENGTH + Sealed.Num());
    OutDatagram.Append(Header, HEADER_LENGTH);
    OutDatagram.Append(Sealed);
    return true;
}

bool FBCDirectPacket::TryReadHeader(const TArray<uint8>& InDatagram, int32 InLength, int32& OutSender, int32& OutReceiver, TArray<uint8>& OutEpoch, uint64& OutSequence)
{
    OutSender = OutReceiver = -1;
    OutEpoch.Reset();
    OutSequence = 0;
    if (InLength < OVERHEAD || InLength > MAX_DATAGRAM_LENGTH || InLength > InDatagram.Num() || InDatagram[0] != FORMAT) return false;
    return ReadHeader(InDatagram.GetData(), OutSender, OutReceiver, OutEpoch, OutSequence);
}

bool FBCDirectPacket::Open(const FString& InCipher, const TArray<uint8>& InKey, int32 InExpectedSender, int32 InExpectedReceiver,
    const TArray<uint8>& InDatagram, int32 InLength, TArray<uint8>& OutPacket)
{
    if (!Implementation(InCipher)) return false;
    TArray<uint8> Copy;
    return CopyReceived(InDatagram, InLength, Copy) && OpenCopy(InCipher, InKey, InExpectedSender, InExpectedReceiver, Copy, OutPacket);
}

bool FBCDirectPacket::CopyReceived(const TArray<uint8>& InDatagram, int32 InLength, TArray<uint8>& OutCopy)
{
    if (InLength < OVERHEAD || InLength > MAX_DATAGRAM_LENGTH || InLength > InDatagram.Num()) return false;
    OutCopy.Reset(InLength);
    OutCopy.Append(InDatagram.GetData(), InLength);
    return true;
}

bool FBCDirectPacket::OpenCopy(const FString& InCipher, const TArray<uint8>& InKey, int32 InExpectedSender, int32 InExpectedReceiver,
    const TArray<uint8>& InDatagram, TArray<uint8>& OutPacket)
{
    int32 Sender, Receiver;
    TArray<uint8> Epoch;
    uint64 Sequence;
    if (!TryReadHeader(InDatagram, InDatagram.Num(), Sender, Receiver, Epoch, Sequence)) return false;
    if (Sender != InExpectedSender || Receiver != InExpectedReceiver) return false;
    if (InKey.Num() != KEY_LENGTH) return false;
    IBCDirectAead* Aead = Implementation(InCipher);
    if (!Aead) return false;
    const uint8* Header = InDatagram.GetData();
    return Aead->Open(InKey.GetData(), NonceFor(Header).GetData(), Header, HEADER_LENGTH,
        InDatagram.GetData() + HEADER_LENGTH, InDatagram.Num() - HEADER_LENGTH, OutPacket);
}

bool FBCDirectPacket::RandomPrefix(TArray<uint8>& OutPrefix)
{
    // A cryptographic generator, not a GUID: a guessable prefix would link a player's attempts.
    OutPrefix.SetNumZeroed(4);
#if PLATFORM_WINDOWS
    return BCRYPT_SUCCESS(BCryptGenRandom(nullptr, OutPrefix.GetData(), 4, BCRYPT_USE_SYSTEM_PREFERRED_RNG));
#elif PLATFORM_APPLE
    return SecRandomCopyBytes(kSecRandomDefault, 4, OutPrefix.GetData()) == errSecSuccess;
#elif PLATFORM_UNIX || PLATFORM_ANDROID
    const int Fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (Fd < 0) return false;
    int32 Done = 0;
    while (Done < 4)
    {
        const ssize_t N = read(Fd, OutPrefix.GetData() + Done, 4 - Done);
        if (N < 0 && errno == EINTR) continue;
        if (N <= 0) break;
        Done += (int32)N;
    }
    close(Fd);
    return Done == 4;
#else
    // No known secure generator here, so direct connect is unavailable and lobbies use the relay
    return false;
#endif
}

bool FBCDirectPacket::HasSecureRandom()
{
    return PLATFORM_WINDOWS || PLATFORM_APPLE || PLATFORM_UNIX || PLATFORM_ANDROID;
}

TArray<uint8> FBCDirectPacket::MakeEpoch(const TArray<uint8>& InPrefix, uint32 InCount)
{
    TArray<uint8> Epoch;
    Epoch.SetNumZeroed(EPOCH_LENGTH);
    FMemory::Memcpy(Epoch.GetData(), InPrefix.GetData(), FMath::Min(4, InPrefix.Num()));
    Epoch[4] = (uint8)(InCount >> 24);
    Epoch[5] = (uint8)(InCount >> 16);
    Epoch[6] = (uint8)(InCount >> 8);
    Epoch[7] = (uint8)InCount;
    return Epoch;
}

bool FBCDirectPacket::SamePrefix(const TArray<uint8>& A, const TArray<uint8>& B)
{
    return A.Num() >= 4 && B.Num() >= 4 && A[0] == B[0] && A[1] == B[1] && A[2] == B[2] && A[3] == B[3];
}

uint32 FBCDirectPacket::EpochCount(const TArray<uint8>& InEpoch)
{
    if (InEpoch.Num() < EPOCH_LENGTH) return 0;
    return ((uint32)InEpoch[4] << 24) | ((uint32)InEpoch[5] << 16) | ((uint32)InEpoch[6] << 8) | InEpoch[7];
}

// hmac-sha256

bool FBCHmacSha256Authentication::Seal(const uint8* InKey, const uint8* InNonce, const uint8* InAad, int32 InAadLength,
    const uint8* InPlaintext, int32 InLength, TArray<uint8>& OutSealed)
{
    if (!InKey || InLength < 0 || (InLength > 0 && !InPlaintext) || InAadLength < 0) return false;
    TArray<uint8> Message;
    Message.Append(InAad, InAadLength);
    Message.Append(InPlaintext, InLength);
    const TArray<uint8> Mac = FBCHmacSha256::Compute(TArray<uint8>(InKey, FBCDirectPacket::KEY_LENGTH), Message);
    OutSealed.Reset(InLength + FBCDirectPacket::TAG_LENGTH);
    OutSealed.Append(Message.GetData() + InAadLength, InLength);
    OutSealed.Append(Mac.GetData(), FBCDirectPacket::TAG_LENGTH);
    return true;
}

bool FBCHmacSha256Authentication::Open(const uint8* InKey, const uint8* InNonce, const uint8* InAad, int32 InAadLength,
    const uint8* InSealed, int32 InLength, TArray<uint8>& OutPlaintext)
{
    if (!InKey || !InSealed || InLength < FBCDirectPacket::TAG_LENGTH || InAadLength < 0) return false;
    const int32 PacketLength = InLength - FBCDirectPacket::TAG_LENGTH;
    // Check and return the same copy, so bytes changed in the caller's buffer after the check are never returned
    TArray<uint8> Message;
    Message.Append(InAad, InAadLength);
    Message.Append(InSealed, PacketLength);
    const TArray<uint8> Expected = FBCHmacSha256::Compute(TArray<uint8>(InKey, FBCDirectPacket::KEY_LENGTH), Message);
    // Constant-time compare: the timing reveals nothing about the tag
    uint8 Difference = 0;
    for (int32 I = 0; I < FBCDirectPacket::TAG_LENGTH; ++I) Difference |= Expected[I] ^ InSealed[PacketLength + I];
    if (Difference != 0) return false;
    OutPlaintext.Reset(PacketLength);
    OutPlaintext.Append(Message.GetData() + InAadLength, PacketLength);
    return true;
}

#if BRAINCLOUD_DIRECT_CONNECT_MANAGED_CIPHER
bool FBCManagedChaCha20Poly1305::Seal(const uint8* InKey, const uint8* InNonce, const uint8* InAad, int32 InAadLength,
    const uint8* InPlaintext, int32 InLength, TArray<uint8>& OutSealed)
{
    return FBCChaCha20Poly1305::Seal(InKey, InNonce, InAad, InAadLength, InPlaintext, InLength, OutSealed);
}

bool FBCManagedChaCha20Poly1305::Open(const uint8* InKey, const uint8* InNonce, const uint8* InAad, int32 InAadLength,
    const uint8* InSealed, int32 InLength, TArray<uint8>& OutPlaintext)
{
    return FBCChaCha20Poly1305::Open(InKey, InNonce, InAad, InAadLength, InSealed, InLength, OutPlaintext);
}
#endif

#if BRAINCLOUD_DIRECT_CONNECT_OPENSSL
bool FBCOpenSslChaCha20Poly1305::Seal(const uint8* InKey, const uint8* InNonce, const uint8* InAad, int32 InAadLength,
    const uint8* InPlaintext, int32 InLength, TArray<uint8>& OutSealed)
{
    if (!InKey || !InNonce || InLength < 0 || (InLength > 0 && !InPlaintext) || InAadLength < 0) return false;
    EVP_CIPHER_CTX* Ctx = EVP_CIPHER_CTX_new();
    if (!Ctx) return false;
    OutSealed.SetNumUninitialized(InLength + FBCDirectPacket::TAG_LENGTH);
    int Written = 0;
    const bool bSealed =
        EVP_EncryptInit_ex(Ctx, EVP_chacha20_poly1305(), nullptr, nullptr, nullptr) == 1 &&
        EVP_CIPHER_CTX_ctrl(Ctx, EVP_CTRL_AEAD_SET_IVLEN, FBCDirectPacket::NONCE_LENGTH, nullptr) == 1 &&
        EVP_EncryptInit_ex(Ctx, nullptr, nullptr, InKey, InNonce) == 1 &&
        (InAadLength == 0 || EVP_EncryptUpdate(Ctx, nullptr, &Written, InAad, InAadLength) == 1) &&
        (InLength == 0 || EVP_EncryptUpdate(Ctx, OutSealed.GetData(), &Written, InPlaintext, InLength) == 1) &&
        EVP_EncryptFinal_ex(Ctx, OutSealed.GetData() + InLength, &Written) == 1 &&
        EVP_CIPHER_CTX_ctrl(Ctx, EVP_CTRL_AEAD_GET_TAG, FBCDirectPacket::TAG_LENGTH, OutSealed.GetData() + InLength) == 1;
    EVP_CIPHER_CTX_free(Ctx);
    if (!bSealed) OutSealed.Reset();
    return bSealed;
}

bool FBCOpenSslChaCha20Poly1305::Open(const uint8* InKey, const uint8* InNonce, const uint8* InAad, int32 InAadLength,
    const uint8* InSealed, int32 InLength, TArray<uint8>& OutPlaintext)
{
    if (!InKey || !InNonce || !InSealed || InLength < FBCDirectPacket::TAG_LENGTH || InAadLength < 0) return false;
    const int32 CipherLength = InLength - FBCDirectPacket::TAG_LENGTH;
    EVP_CIPHER_CTX* Ctx = EVP_CIPHER_CTX_new();
    if (!Ctx) return false;
    // OpenSSL decrypts before it checks the tag, so nothing is returned unless the check passes
    TArray<uint8> Plaintext;
    Plaintext.SetNumUninitialized(CipherLength);
    uint8 Tag[FBCDirectPacket::TAG_LENGTH];
    FMemory::Memcpy(Tag, InSealed + CipherLength, FBCDirectPacket::TAG_LENGTH);
    int Written = 0;
    const bool bOpened =
        EVP_DecryptInit_ex(Ctx, EVP_chacha20_poly1305(), nullptr, nullptr, nullptr) == 1 &&
        EVP_CIPHER_CTX_ctrl(Ctx, EVP_CTRL_AEAD_SET_IVLEN, FBCDirectPacket::NONCE_LENGTH, nullptr) == 1 &&
        EVP_DecryptInit_ex(Ctx, nullptr, nullptr, InKey, InNonce) == 1 &&
        (InAadLength == 0 || EVP_DecryptUpdate(Ctx, nullptr, &Written, InAad, InAadLength) == 1) &&
        (CipherLength == 0 || EVP_DecryptUpdate(Ctx, Plaintext.GetData(), &Written, InSealed, CipherLength) == 1) &&
        EVP_CIPHER_CTX_ctrl(Ctx, EVP_CTRL_AEAD_SET_TAG, FBCDirectPacket::TAG_LENGTH, Tag) == 1 &&
        EVP_DecryptFinal_ex(Ctx, Plaintext.GetData() + CipherLength, &Written) == 1;
    EVP_CIPHER_CTX_free(Ctx);
    if (!bOpened)
    {
        Wipe(Plaintext);
        return false;
    }
    OutPlaintext = MoveTemp(Plaintext);
    return true;
}
#endif

// FBCDirectCipher

IBCDirectAead* FBCDirectCipher::DefaultChaCha20Poly1305()
{
#if BRAINCLOUD_DIRECT_CONNECT_OPENSSL
    static FBCOpenSslChaCha20Poly1305 OpenSsl;
    return &OpenSsl;
#elif BRAINCLOUD_DIRECT_CONNECT_MANAGED_CIPHER
    static FBCManagedChaCha20Poly1305 Managed;
    return &Managed;
#else
    return nullptr;
#endif
}

FString FBCDirectCipher::ChaCha20Poly1305Missing()
{
    if (GChaCha20Poly1305.load() != nullptr) return FString();
#if !BRAINCLOUD_DIRECT_CONNECT_ENCRYPTION
    return TEXT("BRAINCLOUD_DIRECT_CONNECT_ENCRYPTION is off");
#elif BRAINCLOUD_DIRECT_CONNECT_OS_ENCRYPTION_ONLY
    return TEXT("OS encryption only is set and the engine has no OpenSSL on this platform");
#else
    return TEXT("no ChaCha20-Poly1305 implementation is installed");
#endif
}

IBCDirectAead* FBCDirectCipher::For(const FString& InCipher)
{
    if (InCipher == FBCDirectPacket::CIPHER_CHACHA20_POLY1305) return GChaCha20Poly1305.load();
    if (InCipher == FBCDirectPacket::CIPHER_HMAC_SHA256) return &GHmacSha256;
    return nullptr;
}

IBCDirectAead* FBCDirectCipher::GetChaCha20Poly1305Implementation()
{
    return GChaCha20Poly1305.load();
}

void FBCDirectCipher::SetChaCha20Poly1305Implementation(IBCDirectAead* InImplementation)
{
    GChaCha20Poly1305.store(InImplementation);
}

// FBCDirectSender

TSharedPtr<FBCDirectSender> FBCDirectSender::Create(const TArray<uint8>& InPairKey, const FString& InCipher, int32 InSender, int32 InReceiver, const TArray<uint8>& InEpoch)
{
    TSharedPtr<FBCDirectSender> Result = MakeShareable(new FBCDirectSender());
    if (!FBCDirectPacket::DeriveKey(InPairKey, InCipher, InSender, InReceiver, InEpoch, Result->Key)) return nullptr;
    Result->Cipher = InCipher;
    Result->Sender = InSender;
    Result->Receiver = InReceiver;
    Result->Epoch = InEpoch;
    return Result;
}

uint64 FBCDirectSender::NextSequence() const
{
    FScopeLock ScopeLock(&Lock);
    return Next;
}

bool FBCDirectSender::Seal(const uint8* InPacket, int32 InLength, TArray<uint8>& OutDatagram)
{
    uint64 Sequence;
    TArray<uint8> KeyCopy;
    {
        FScopeLock ScopeLock(&Lock);
        // A sequence number used twice would reuse a nonce
        if (bRetired || Next == MAX_uint64) return false;
        Sequence = Next++;
        KeyCopy = Key;
    }
    const bool bSealed = FBCDirectPacket::Seal(Cipher, KeyCopy, Sender, Receiver, Epoch, Sequence, InPacket, InLength, OutDatagram);
    Wipe(KeyCopy);
    return bSealed;
}

void FBCDirectSender::Retire()
{
    FScopeLock ScopeLock(&Lock);
    bRetired = true;
    Wipe(Key);
}

// FBCReplayWindow

bool FBCReplayWindow::IsNew(uint64 InSequence) const
{
    if (!bAny || InSequence > Highest) return true;
    const uint64 Behind = Highest - InSequence;
    if (Behind >= SIZE) return false;
    return (Seen & (1ULL << Behind)) == 0;
}

void FBCReplayWindow::Accept(uint64 InSequence)
{
    if (!bAny)
    {
        bAny = true;
        Highest = InSequence;
        Seen = 1;
        return;
    }
    if (InSequence > Highest)
    {
        const uint64 Ahead = InSequence - Highest;
        // A shift of 64 or more is undefined in C++
        Seen = Ahead >= SIZE ? 0 : Seen << Ahead;
        Seen |= 1;
        Highest = InSequence;
        return;
    }
    const uint64 Behind = Highest - InSequence;
    if (Behind < SIZE) Seen |= 1ULL << Behind;
}

// FBCDirectReceiver

TSharedPtr<FBCDirectReceiver> FBCDirectReceiver::Create(const TArray<uint8>& InPairKey, const FString& InCipher, int32 InSender, int32 InReceiver)
{
    TSharedPtr<FBCDirectReceiver> Result = MakeShareable(new FBCDirectReceiver());
    if (!FBCDirectPacket::ExtractKey(InPairKey, Result->Extracted)) return nullptr;
    // Fails now, not on the first datagram, for a bad cipher or id
    TArray<uint8> Check;
    TArray<uint8> ZeroEpoch;
    ZeroEpoch.SetNumZeroed(FBCDirectPacket::EPOCH_LENGTH);
    if (!FBCDirectPacket::DeriveKeyFromExtracted(Result->Extracted, InCipher, InSender, InReceiver, ZeroEpoch, Check)) return nullptr;
    ::Wipe(Check);
    Result->Cipher = InCipher;
    Result->Sender = InSender;
    Result->Receiver = InReceiver;
    return Result;
}

bool FBCDirectReceiver::Open(const TArray<uint8>& InDatagram, int32 InLength, TArray<uint8>& OutPacket)
{
    // Copy first, so the epoch and sequence the replay window records are the ones the tag covered
    TArray<uint8> Datagram;
    if (!FBCDirectPacket::CopyReceived(InDatagram, InLength, Datagram)) return false;
    int32 DatagramSender, DatagramReceiver;
    TArray<uint8> Epoch;
    uint64 Sequence;
    if (!FBCDirectPacket::TryReadHeader(Datagram, Datagram.Num(), DatagramSender, DatagramReceiver, Epoch, Sequence)) return false;
    if (DatagramSender != Sender || DatagramReceiver != Receiver) return false;
    FScopeLock ScopeLock(&Lock);
    if (bWiped) return false;
    return OpenLocked(Datagram, Epoch, Sequence, OutPacket);
}

void FBCDirectReceiver::Wipe()
{
    FScopeLock ScopeLock(&Lock);
    bWiped = true;
    ::Wipe(Extracted);
    ::Wipe(Key);
}

bool FBCDirectReceiver::OpenLocked(const TArray<uint8>& InDatagram, const TArray<uint8>& InEpoch, uint64 InSequence, TArray<uint8>& OutPacket)
{
    if (CurrentEpoch.Num() > 0)
    {
        if (!FBCDirectPacket::SamePrefix(InEpoch, CurrentEpoch)) return false;
        const uint32 EpochCount = FBCDirectPacket::EpochCount(InEpoch);
        const uint32 Current = FBCDirectPacket::EpochCount(CurrentEpoch);
        if (EpochCount < Current) return false;
        if (EpochCount == Current)
        {
            if (!Window.IsNew(InSequence)) return false;
            if (!FBCDirectPacket::OpenCopy(Cipher, Key, Sender, Receiver, InDatagram, OutPacket)) return false;
            Window.Accept(InSequence);
            return true;
        }
    }

    // First or later epoch: move to it only if a datagram decrypts with its key
    TArray<uint8> NewKey;
    if (!FBCDirectPacket::DeriveKeyFromExtracted(Extracted, Cipher, Sender, Receiver, InEpoch, NewKey)) return false;
    if (!FBCDirectPacket::OpenCopy(Cipher, NewKey, Sender, Receiver, InDatagram, OutPacket))
    {
        ::Wipe(NewKey);
        return false;
    }
    ::Wipe(Key);
    CurrentEpoch = InEpoch;
    Key = MoveTemp(NewKey);
    Window = FBCReplayWindow();
    Window.Accept(InSequence);
    return true;
}

// FBCDirectSession

TSharedPtr<FBCDirectSession> FBCDirectSession::Create(const FString& InCipher, int32 InNetId, const TMap<int32, TArray<uint8>>& InPairKeys, FString* OutError)
{
    TArray<uint8> Prefix;
    if (!FBCDirectPacket::RandomPrefix(Prefix))
    {
        if (OutError) *OutError = TEXT("no random number generator");
        return nullptr;
    }
    return Create(InCipher, InNetId, InPairKeys, Prefix, OutError);
}

TSharedPtr<FBCDirectSession> FBCDirectSession::Create(const FString& InCipher, int32 InNetId, const TMap<int32, TArray<uint8>>& InPairKeys, const TArray<uint8>& InPrefix, FString* OutError)
{
    auto Fail = [OutError](const FString& InWhy) -> TSharedPtr<FBCDirectSession>
    {
        if (OutError) *OutError = InWhy;
        return nullptr;
    };
    if (!FBCDirectPacket::IsSupported(InCipher)) return Fail(TEXT("unsupported cipher: ") + InCipher);
    if (!FBCDirectPacket::IsNetId(InNetId)) return Fail(FString::Printf(TEXT("net id %d"), InNetId));
    if (InPairKeys.Num() == 0) return Fail(TEXT("an attempt needs at least one peer"));
    if (InPrefix.Num() != 4) return Fail(TEXT("the prefix must be 4 bytes"));

    TSharedPtr<FBCDirectSession> Result = MakeShareable(new FBCDirectSession());
    for (const TPair<int32, TArray<uint8>>& Peer : InPairKeys)
    {
        if (!FBCDirectPacket::IsNetId(Peer.Key)) return Fail(FString::Printf(TEXT("net id %d"), Peer.Key));
        if (Peer.Key == InNetId) return Fail(FString::Printf(TEXT("this player is not its own peer: net id %d"), InNetId));
        if (Peer.Value.Num() != FBCDirectPacket::PAIR_KEY_LENGTH) return Fail(TEXT("a pair key must be 16 bytes"));
        for (const TPair<int32, TArray<uint8>>& Other : Result->PairKeys)
        {
            // A key given for two peers would be shared beyond a pair
            if (SameBytes(Other.Value, Peer.Value)) return Fail(TEXT("two peers were given the same pair key"));
        }
        Result->PairKeys.Add(Peer.Key, Peer.Value);
    }
    Result->Cipher = InCipher;
    Result->NetId = InNetId;
    Result->Prefix = InPrefix;
    return Result;
}

FBCDirectSession::~FBCDirectSession()
{
    for (TPair<int32, TArray<uint8>>& Key : PairKeys) Wipe(Key.Value);
}

void FBCDirectSession::Clear()
{
    FScopeLock ScopeLock(&Lock);
    for (TPair<int32, TArray<uint8>>& Key : PairKeys) Wipe(Key.Value);
    for (TPair<int32, TSharedPtr<FBCDirectSender>>& Sender : Senders) Sender.Value->Retire();
    for (TPair<int32, TSharedPtr<FBCDirectReceiver>>& Receiver : Receivers) Receiver.Value->Wipe();
    PairKeys.Empty();
    Senders.Empty();
    Receivers.Empty();
}

bool FBCDirectSession::IsPeer(int32 InNetId) const
{
    FScopeLock ScopeLock(&Lock);
    return PairKeys.Contains(InNetId);
}

TSharedPtr<FBCDirectReceiver> FBCDirectSession::ReceiverFor(int32 InPeerNetId)
{
    FScopeLock ScopeLock(&Lock);
    if (const TSharedPtr<FBCDirectReceiver>* Existing = Receivers.Find(InPeerNetId)) return *Existing;
    const TArray<uint8>* Key = PairKeys.Find(InPeerNetId);
    if (!Key) return nullptr;
    TSharedPtr<FBCDirectReceiver> Receiver = FBCDirectReceiver::Create(*Key, Cipher, InPeerNetId, NetId);
    if (Receiver.IsValid()) Receivers.Add(InPeerNetId, Receiver);
    return Receiver;
}

TSharedPtr<FBCDirectSender> FBCDirectSession::SenderFor(int32 InPeerNetId)
{
    FScopeLock ScopeLock(&Lock);
    if (const TSharedPtr<FBCDirectSender>* Existing = Senders.Find(InPeerNetId)) return *Existing;
    TSharedPtr<FBCDirectSender> Sender = NewSenderLocked(InPeerNetId);
    if (Sender.IsValid()) Senders.Add(InPeerNetId, Sender);
    return Sender;
}

TSharedPtr<FBCDirectSender> FBCDirectSession::RestartSender(int32 InPeerNetId)
{
    FScopeLock ScopeLock(&Lock);
    TSharedPtr<FBCDirectSender> Replacement = NewSenderLocked(InPeerNetId);
    if (!Replacement.IsValid()) return nullptr;
    if (TSharedPtr<FBCDirectSender>* Old = Senders.Find(InPeerNetId)) (*Old)->Retire();
    Senders.Add(InPeerNetId, Replacement);
    return Replacement;
}

TSharedPtr<FBCDirectSender> FBCDirectSession::NewSenderLocked(int32 InPeerNetId)
{
    const TArray<uint8>* Key = PairKeys.Find(InPeerNetId);
    if (!Key || Count == MAX_uint32) return nullptr;
    ++Count;
    return FBCDirectSender::Create(*Key, Cipher, NetId, InPeerNetId, FBCDirectPacket::MakeEpoch(Prefix, Count));
}
