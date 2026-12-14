// Copyright 2026 bitHeads, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Direct/BCDirectConnector.h"

/**
 * A direct match: looks like the relay to game code. Same sends, reliable/ordered channels and
 * CONNECT / DISCONNECT / MIGRATE_OWNER / END_MATCH events, raised locally. Times are FBCDirectClock ms.
 */
class BCCLIENTPLUGIN_API FBCDirectMeshTransport
{
public:
    using FDeliver = TFunction<void(int32, const uint8*, int32)>;
    using FSystem = TFunction<void(const TSharedRef<FJsonObject>&)>;

    FBCDirectMeshTransport(TUniquePtr<FBCDirectConnection> InConnection, const FString& InSelf, const FString& InVersion,
        FDeliver InDeliver, FSystem InSystem, FBCDirectConnector::FPost InPost);

    void Start(int64 InNow);
    void Update(int64 InNow);
    void Send(const uint8* InData, int32 InSize, uint64 InMask, bool bInReliable, bool bInOrdered, int32 InChannel, int64 InNow);
    void EndMatch(const TSharedPtr<FJsonObject>& InPayload, int64 InNow);
    bool Resume(int64 InNow);
    void Disconnect(int64 InNow);
    const FString& LobbyId() const;
    TUniquePtr<FBCDirectConnection> TakeResumeTicket(int64 InNow);
    void SetPingInterval(int32 InSeconds);
    int32 Ping() const;
    FBCDirectStatus Status(int64 InNow) const;
    bool Closed() const;

private:
    struct FPending
    {
        TArray<uint8> Packet;
        int64 FirstSent = 0;
        int64 NextSend = 0;
        int32 Interval = 0;
    };
    struct FOrdered
    {
        int32 Last = 0xfff;
        TMap<int32, TArray<uint8>> Held;
    };
    enum class EHealth { Waiting, Active, Quiet, TimedOut };
    struct FPeer
    {
        explicit FPeer(FBCDirectPeer* InConnection) : Connection(InConnection), RoundTrip(InConnection->RoundTripMs) {}
        EHealth Health(int64 InNow, int64 InStarted) const;

        FBCDirectPeer* Connection;
        int64 LastHeard = 0;
        bool bConnected = false;
        bool bLost = false;
        bool bLeftGracefully = false;
        bool bLeftTogether = false;
        bool bResumed = false;
        int64 LostAt = 0;
        uint32 EpochAtLoss = 0;
        int32 RoundTrip;
        TMap<uint64, uint16> SendIds;
        TMap<uint64, FPending> Pending;
        TMap<uint64, FOrdered> Ordered;
        TArray<uint64> UnorderedHistory;
        TSet<uint64> UnorderedSeen;
        TArray<uint16> ControlsSeen;
        int32 HeldCount = 0;
    };
    struct FControl
    {
        FPending Pending;
        TSet<uint8> Awaiting;
    };

    void Receive(int64 InNow);
    void Handle(FPeer& InPeer, TArray<uint8>& InPacket, int64 InNow);
    void OnRelay(FPeer& InPeer, const TArray<uint8>& InPacket);
    void Deliver(FPeer& InPeer, const TArray<uint8>& InPacket);
    void SendTo(FPeer& InPeer, const TArray<uint8>& InPacket);
    void PingPeers(int64 InNow);
    void EmitConnect(const FString& InCxId, uint8 InNetId, bool bInLocal);
    void Lose(FPeer& InPeer, bool bInGraceful, int64 InNow);
    void ResetPeerChannel(FPeer& InPeer);
    void ResumePeer(FPeer& InPeer);
    void KeepMappings(int64 InNow);
    void NoteSimultaneousDeparture(FPeer& InPeer, int64 InNow);
    bool AllPeersLost() const;
    void Elect(int64 InNow);
    FString LowestConnected(const FString& InExcept) const;
    void ChooseOwner(const FString& InOwner);
    void SendControl(uint8 InType, const TArray<uint8>& InBody, int64 InNow);
    void UpdateControls(int64 InNow);
    bool AcknowledgeControl(FPeer& InPeer, const TArray<uint8>& InPacket);
    void FinishMatch(const TSharedPtr<FJsonObject>& InPayload, int64 InNow, bool bInReceived);
    void RoomStopped();
    void PostLobby(const ServiceOperation& InOperation);
    void CloseSocket();

    TUniquePtr<FBCDirectConnection> Connection;
    FString Self;
    FString Version;
    FString LastNote;
    FString Owner;
    FDeliver DeliverFn;
    FSystem SystemFn;
    FBCDirectConnector::FPost PostFn;
    TArray<FPeer> Peers;
    TMap<uint16, FControl> Controls;
    uint16 ControlId = 0;
    int64 PingIntervalMs = 1000;
    int64 Started = 0;
    bool bStarted = false;
    int64 NextPing = 0;
    int64 NextKeepAlive = 0;
    int64 CloseAt = 0;
    int64 NextKeepMapping = 0;
    int64 LeftTogetherUntil = 0;
    bool bHoldingSeat = false;
    bool bClosing = false;
    bool bStopped = false;
    bool bOwnerElected = false;
    bool bOwnershipConfirmed = true;
    bool bLastLossGraceful = false;
    FString PendingEndFrom;
    TSharedPtr<FJsonObject> PendingEnd;
};
