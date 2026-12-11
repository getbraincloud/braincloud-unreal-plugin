// Copyright 2026 bitHeads, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Direct/BCDirectStatus.h"
#include "Direct/BCStunClient.h"
#include "ServiceOperation.h"

class FBCDirectSender;
class FBCDirectReceiver;

/** A datagram header, read before the datagram is authenticated. */
struct FBCDirectHeader
{
    int32 Sender = -1;
    int32 Receiver = -1;
    TArray<uint8> Epoch;
    uint64 Sequence = 0;

    uint32 EpochCount() const;
};

/** One peer of a direct attempt: its pair key, the sender to it and the receiver from it. */
class BCCLIENTPLUGIN_API FBCDirectPeer
{
public:
    /** Null if the cipher, ids, key or epoch are unusable. */
    static TUniquePtr<FBCDirectPeer> Create(const FString& InCxId, uint8 InNetId, uint8 InSelf, const FString& InCipher,
        const TArray<uint8>& InPairKey, const TArray<uint8>& InEpoch);
    ~FBCDirectPeer();

    bool Seal(const uint8* InPacket, int32 InLength, TArray<uint8>& OutDatagram);
    bool Open(const TArray<uint8>& InDatagram, int32 InLength, FBCDirectHeader& OutHeader, TArray<uint8>& OutPacket);
    /** Sends in the next epoch from now on. False once the epoch count is exhausted. */
    bool RestartSender();
    bool HasAddressEpoch() const { return bHasAddressEpoch; }
    uint32 AddressEpoch() const { return AddressHeader.EpochCount(); }
    /** Follows the peer to a new address, only for a datagram newer than the one that set the current one. */
    void MoveAddress(const FBCStunAddress& InFrom, const FBCDirectHeader& InHeader);

    const FString CxId;
    const uint8 NetId;
    FBCStunAddress Address;
    bool bReached = false;
    int32 RoundTripMs = 0;

private:
    friend class FBCDirectConnector;
    FBCDirectPeer(const FString& InCxId, uint8 InNetId) : CxId(InCxId), NetId(InNetId) {}

    FString Cipher;
    uint8 Self = 0;
    TArray<uint8> PairKey;
    TArray<uint8> SendEpoch;
    TSharedPtr<FBCDirectSender> Sender;
    TSharedPtr<FBCDirectReceiver> Receiver;
    TArray<FBCStunAddress> Candidates;
    TArray<TPair<FBCStunAddress, int32>> Triggered;
    FBCDirectHeader AddressHeader;
    bool bHasAddressEpoch = false;
};

/** A paired attempt, handed from the connector to the mesh transport. */
struct BCCLIENTPLUGIN_API FBCDirectConnection
{
    FBCDirectConnection() = default;
    UE_NONCOPYABLE(FBCDirectConnection);

    FString LobbyId;
    FString OwnerCxId;
    TSharedPtr<FString> LobbyOwnerCxId = MakeShared<FString>();
    uint8 NetId = 0;
    bool bResumed = false;
    int32 KeepAliveRateSecs = 0;
    TSharedPtr<FBCUdpSocket, ESPMode::ThreadSafe> Socket;
    TArray<TUniquePtr<FBCDirectPeer>> Peers;
};

/**
 * The lobby side of direct connect, driven from the RTT callbacks: pairs with every peer, reports the
 * result, and holds the connection until ROOM_READY selects it. The gathering worker owns its socket
 * reference until it finishes and never touches the connector or the client.
 */
class BCCLIENTPLUGIN_API FBCDirectConnector
{
public:
    using FPost = TFunction<void(const ServiceOperation&, const TSharedRef<FJsonObject>&)>;

    explicit FBCDirectConnector(FPost InPost);
    ~FBCDirectConnector();

    /** True to suppress the lobby event. DIRECT_CONNECT goes on without its pair keys. */
    bool FilterEvent(const TSharedPtr<FJsonObject>& InOutEvent, bool bInEnabled, const FBCStunConfiguration& InStun, bool bInIncludeLocal);
    static bool IsPrivateEvent(const TSharedPtr<FJsonObject>& InEvent);
    void Update(bool bInEnabled);
    void Disconnect();
    FBCDirectStatus Status(int64 InNow) const;
    TUniquePtr<FBCDirectConnection> TakeConnection(const FString& InLobbyId);

private:
    struct FGatherJob;
    struct FEarlyCandidates
    {
        FString LobbyId;
        FString CxId;
        TArray<FBCStunAddress> Addresses;
    };
    struct FPunch
    {
        FBCDirectPeer* Peer;
        int64 Sent;
    };
    enum class EState { Idle, Gathering, Punching, Connected };

    void Begin(const TSharedPtr<FJsonObject>& InData, bool bInEnabled, const FBCStunConfiguration& InStun, bool bInIncludeLocal);
    void Candidates(const TSharedPtr<FJsonObject>& InData);
    void RoomReady(const TSharedPtr<FJsonObject>& InData);
    void FinishGathering();
    void PumpPackets();
    void HandlePacket(const TArray<uint8>& InDatagram, int32 InSize, const FBCStunAddress& InFrom);
    void SendPunch(FBCDirectPeer& InPeer, const FBCStunAddress& InAddress, int64 InNow);
    void SendPacket(FBCDirectPeer& InPeer, const FBCStunAddress& InAddress, uint8 InType, uint32 InId);
    void Punch(int64 InNow);
    void Report();
    void ClearAttempt();
    void FailAttempt(const FString& InNote);
    FBCDirectPeer* FindPeer(const FString& InCxId);
    void AddCandidates(FBCDirectPeer& InPeer, const TArray<FBCStunAddress>& InAddresses);

    FPost Post;
    FBCDirectStatus FailedStatus;
    FString LastNote;
    EState State = EState::Idle;
    TUniquePtr<FBCDirectConnection> Connection;
    TSharedPtr<FGatherJob, ESPMode::ThreadSafe> Job;
    TArray<FEarlyCandidates> Early;
    FString HandedOverLobbyId;
    TWeakPtr<FString> HandedOverOwner;
    TMap<uint32, FPunch> Punches;
    TSharedPtr<FJsonObject> Results;
    uint32 NextPunchId = 0;
    bool bRoomReady = false;
    int64 Deadline = 0;
    int64 NextPunch = 0;
};
