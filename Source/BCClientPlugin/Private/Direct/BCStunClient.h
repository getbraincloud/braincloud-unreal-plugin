// Copyright 2026 bitHeads, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include <atomic>

class FSocket;

struct BCCLIENTPLUGIN_API FBCStunAddress
{
    uint8 Bytes[16] = {};
    uint8 Family = 0;   // 1 = IPv4, 2 = IPv6, 0 = none
    uint16 Port = 0;

    bool operator==(const FBCStunAddress& InOther) const;
    bool operator!=(const FBCStunAddress& InOther) const { return !(*this == InOther); }
};

struct BCCLIENTPLUGIN_API FBCStunConfiguration
{
    FString Host;
    uint16 Port = 0;
    TArray<uint8> Token;
    bool bHasToken = false;
};

struct FBCStunCandidates
{
    FBCStunAddress Mapped;
    TArray<FBCStunAddress> Local;
};

/** A bound IPv4 UDP socket. Gathering and the handshake use the same source port. */
class BCCLIENTPLUGIN_API FBCUdpSocket
{
public:
    FBCUdpSocket();
    ~FBCUdpSocket();
    FBCUdpSocket(const FBCUdpSocket&) = delete;
    FBCUdpSocket& operator=(const FBCUdpSocket&) = delete;

    bool IsValid() const { return BoundPort != 0; }
    uint16 GetPort() const { return BoundPort; }
    bool Send(const uint8* InBytes, int32 InSize, const FBCStunAddress& InDestination) const;
    /** Bytes read; 0 when nothing is waiting, -1 for a datagram lost to an error (keep reading). */
    int32 Receive(uint8* OutBytes, int32 InCapacity, FBCStunAddress& OutFrom) const;
    bool WaitForRead(int32 InMs) const;
    FBCStunCandidates Gather(const FBCStunConfiguration& InConfiguration, bool bInIncludeLocal, const std::atomic<bool>& InCancelled) const;

private:
    FSocket* Socket = nullptr;
    uint16 BoundPort = 0;
};

struct BCCLIENTPLUGIN_API FBCStunReport
{
    const TCHAR* Mapping = TEXT("unknown");
    bool bUdp = false;

    /** Only capabilities are serialized. The mapped endpoint stays on this device. */
    TSharedRef<FJsonObject> ToNatInfo() const;
};

struct FBCStunProbe
{
    std::atomic<bool> bCancelled{false};
    std::atomic<bool> bFinished{false};
    FBCStunReport Report;
};

struct BCCLIENTPLUGIN_API FBCStunClient
{
    static constexpr int32 TRANSACTION_LENGTH = 12;

    static bool SupportsUdp();
    static FBCStunConfiguration ReadConfiguration(const TSharedPtr<FJsonObject>& InStun);
    static bool DecodeBase64(const FString& InText, TArray<uint8>& OutDecoded, int32 InLimit);
    static TArray<uint8> BuildRequest(const uint8* InTransaction, const TArray<uint8>* InToken);
    static bool ParseResponse(const uint8* InDatagram, int32 InSize, const uint8* InTransaction, FBCStunAddress& OutMapped);
    static uint32 Fingerprint(const uint8* InBytes, int32 InSize);
    static FBCStunReport Summarize(const TArray<FBCStunAddress>& InMapped);
    static FBCStunAddress ParseIPv4(const FString& InIp, uint16 InPort);
    static FString FormatIPv4(const FBCStunAddress& InAddress);

    /** Tests UDP on a worker thread. The worker owns its inputs and result, never the RTT client. */
    static TSharedPtr<FBCStunProbe, ESPMode::ThreadSafe> StartProbe(const FBCStunConfiguration& InConfiguration);
};
