// Copyright 2026 bitHeads, Inc. All Rights Reserved.

#include "Direct/BCDirectMeshTransport.h"
#include "Direct/BCDirectPacket.h"
#include "BCClientPluginPrivatePCH.h"

namespace
{
    using BCDirectWire::PUNCH;
    using BCDirectWire::PUNCH_ACK;
    using BCDirectWire::KEEP_MAPPING_INTERVAL_MS;
    constexpr uint8 RELAY = 2, ACK = 3;
    constexpr uint8 PING = 20, PONG = 21, DISCONNECT = 22, END_MATCH = 23, OWNER = 24, CONTROL_ACK = 25;
    constexpr uint16 RELIABLE = 0x8000, ORDERED = 0x4000, PACKET_ID = 0x0fff;
    constexpr int32 RELAY_HEADER = 9;
    constexpr int32 MAX_RELAY_PAYLOAD = 1024;
    constexpr int32 HISTORY = 600;
    constexpr int64 RESUME_WINDOW_MS = 60000;
    constexpr int64 PEER_TIMEOUT_MS = 10000;
    constexpr int64 PEER_QUIET_THRESHOLD_MS = 2000;
    constexpr int64 RELIABLE_PACKET_TIMEOUT_MS = 10000;
    constexpr int64 CONTROL_TIMEOUT_MS = 5000;
    constexpr int64 CONTROL_RESEND_INTERVAL_MS = 200;
    constexpr int64 END_MATCH_RECEIVE_GRACE_MS = 1000;
    constexpr int64 END_MATCH_SEND_GRACE_MS = 5000;
    constexpr int64 SIMULTANEOUS_LEAVE_WINDOW_MS = 1000;
    constexpr int32 RESEND_INTERVALS[] = {50, 50, 150, 250};

    uint64 AckKey(const TArray<uint8>& InPacket)
    {
        uint64 Value = 0;
        for (int32 I = 1; I < RELAY_HEADER; ++I) Value = (Value << 8) | InPacket[I];
        return Value;
    }

    uint16 ControlIdOf(const TArray<uint8>& InPacket)
    {
        return (uint16)((InPacket[1] << 8) | InPacket[2]);
    }

    bool PacketBeforeOrEqual(int32 A, int32 B)
    {
        if (A > 3071 && B <= 1023) return true;
        if (B > 3071 && A <= 1023) return false;
        return A <= B;
    }

    bool ValidPacket(const TArray<uint8>& InPacket)
    {
        if (InPacket.Num() == 0) return false;
        switch (InPacket[0])
        {
        case PUNCH: case PUNCH_ACK: case PING: case PONG: return InPacket.Num() == 5;
        case RELAY: return InPacket.Num() >= RELAY_HEADER && InPacket.Num() <= RELAY_HEADER + MAX_RELAY_PAYLOAD;
        case ACK: return InPacket.Num() == RELAY_HEADER;
        case DISCONNECT: return InPacket.Num() == 1;
        case OWNER: return InPacket.Num() == 4;
        case CONTROL_ACK: return InPacket.Num() == 3;
        case END_MATCH: return InPacket.Num() >= 3;
        default: return false;
        }
    }

    // Only a well-formed appId:profileId:connection cxId names a profile
    void ProfileField(const TSharedRef<FJsonObject>& InOutMessage, const TCHAR* InField, const FString& InCxId)
    {
        TArray<FString> Parts;
        InCxId.ParseIntoArray(Parts, TEXT(":"), false);
        if (Parts.Num() == 3 && !Parts[1].IsEmpty()) InOutMessage->SetStringField(InField, Parts[1]);
    }

    TArray<uint8> Bytes(std::initializer_list<uint8> InBytes)
    {
        TArray<uint8> Result;
        Result.Append(InBytes.begin(), (int32)InBytes.size());
        return Result;
    }
}

FBCDirectMeshTransport::FBCDirectMeshTransport(TUniquePtr<FBCDirectConnection> InConnection, const FString& InSelf, const FString& InVersion,
    FDeliver InDeliver, FSystem InSystem, FBCDirectConnector::FPost InPost)
    : Connection(MoveTemp(InConnection)), Self(InSelf), Version(InVersion), Owner(Connection->OwnerCxId),
      DeliverFn(MoveTemp(InDeliver)), SystemFn(MoveTemp(InSystem)), PostFn(MoveTemp(InPost))
{
    for (TUniquePtr<FBCDirectPeer>& Peer : Connection->Peers)
    {
        FPeer& Added = Peers.Emplace_GetRef(Peer.Get());
        if (Connection->bResumed)
        {
            Added.bResumed = Peer->RestartSender();
            Added.bLost = !Added.bResumed;
        }
    }
    bOwnerElected = Connection->bResumed;
}

void FBCDirectMeshTransport::Start(int64 InNow)
{
    Started = InNow;
    bStarted = true;
    if (Connection->bResumed)
    {
        // Discard a bounded backlog of moves and acknowledgements queued while away
        uint8 Discard[FBCDirectPacket::MAX_DATAGRAM_LENGTH + 1];
        FBCStunAddress From;
        for (int32 I = 0; I < 4096 && Connection->Socket->Receive(Discard, sizeof(Discard), From) != 0; ++I) {}
    }
    NextKeepMapping = InNow + KEEP_MAPPING_INTERVAL_MS;
    NextPing = InNow;
    NextKeepAlive = InNow;
    LastNote = Connection->bResumed ? TEXT("rejoined direct match") : TEXT("direct match started");
    EmitConnect(Self, Connection->NetId, true);
    Update(InNow);
}

void FBCDirectMeshTransport::EmitConnect(const FString& InCxId, uint8 InNetId, bool bInLocal)
{
    TSharedRef<FJsonObject> Event = MakeShared<FJsonObject>();
    Event->SetStringField(TEXT("op"), TEXT("CONNECT"));
    Event->SetStringField(TEXT("cxId"), InCxId);
    Event->SetNumberField(TEXT("netId"), InNetId);
    Event->SetStringField(TEXT("ownerCxId"), Owner);
    ProfileField(Event, TEXT("profileId"), InCxId);
    ProfileField(Event, TEXT("ownerId"), Owner);
    if (bInLocal && !Version.IsEmpty()) Event->SetStringField(TEXT("version"), Version);
    SystemFn(Event);
}

void FBCDirectMeshTransport::SetPingInterval(int32 InSeconds)
{
    PingIntervalMs = (int64)FMath::Max(1, InSeconds) * 1000;
}

int32 FBCDirectMeshTransport::Ping() const
{
    int32 Longest = -1;
    for (const FPeer& Peer : Peers)
    {
        if (Peer.bConnected && !Peer.bLost) Longest = FMath::Max(Longest, Peer.RoundTrip);
    }
    return Longest;
}

FBCDirectStatus FBCDirectMeshTransport::Status(int64 InNow) const
{
    FBCDirectStatus Result;
    Result.Stage = TEXT("Connected");
    Result.LobbyId = Connection.IsValid() ? Connection->LobbyId : FString();
    Result.LastEvent = LastNote;
    for (const FPeer& Peer : Peers)
    {
        FBCDirectPeerStatus PeerStatus;
        PeerStatus.CxId = Peer.Connection->CxId;
        PeerStatus.NetId = Peer.Connection->NetId;
        PeerStatus.State = TEXT("waiting");
        if (Peer.bLost)
        {
            PeerStatus.State = Peer.bLeftGracefully ? TEXT("left") : TEXT("lost");
        }
        else if (Peer.bConnected)
        {
            PeerStatus.SilentMs = (int32)FMath::Clamp<int64>(InNow - Peer.LastHeard, 0, MAX_int32);
            PeerStatus.State = Peer.Health(InNow, Started) == EHealth::Active ? TEXT("connected") : TEXT("quiet");
        }
        PeerStatus.RttMs = Peer.bConnected ? Peer.RoundTrip : -1;
        Result.Peers.Add(PeerStatus);
    }
    return Result;
}

bool FBCDirectMeshTransport::Closed() const
{
    return !Connection.IsValid() || !Connection->Socket.IsValid();
}

void FBCDirectMeshTransport::CloseSocket()
{
    if (Connection.IsValid()) Connection->Socket.Reset();
}

FBCDirectMeshTransport::EHealth FBCDirectMeshTransport::FPeer::Health(int64 InNow, int64 InStarted) const
{
    if (!bConnected) return InNow - InStarted >= RESUME_WINDOW_MS ? EHealth::TimedOut : EHealth::Waiting;
    const int64 Silent = InNow - LastHeard;
    if (Silent >= PEER_TIMEOUT_MS) return EHealth::TimedOut;
    return Silent >= PEER_QUIET_THRESHOLD_MS ? EHealth::Quiet : EHealth::Active;
}

void FBCDirectMeshTransport::SendTo(FPeer& InPeer, const TArray<uint8>& InPacket)
{
    if (Closed()) return;
    // The retry and peer timeout paths handle a datagram that could not be sealed or sent
    TArray<uint8> Datagram;
    if (InPeer.Connection->Seal(InPacket.GetData(), InPacket.Num(), Datagram))
        Connection->Socket->Send(Datagram.GetData(), Datagram.Num(), InPeer.Connection->Address);
}

void FBCDirectMeshTransport::Send(const uint8* InData, int32 InSize, uint64 InMask, bool bInReliable, bool bInOrdered, int32 InChannel, int64 InNow)
{
    if (bClosing || Closed() || InSize < 0 || InSize > MAX_RELAY_PAYLOAD || (!InData && InSize) || InChannel < 0 || InChannel > 3) return;
    uint64 Encoded = 0;
    for (uint32 I = 0; I < 40; ++I) Encoded |= ((InMask >> I) & 1) << (47 - I);
    Encoded |= Connection->NetId;

    const uint16 Flags = (bInReliable ? RELIABLE : 0) | (bInOrdered ? ORDERED : 0) | (uint16)(InChannel << 12);
    const uint64 Stream = ((uint64)Flags << 48) | Encoded;
    TArray<uint8> Packet;
    Packet.SetNumZeroed(RELAY_HEADER + InSize);
    Packet[0] = RELAY;
    for (int32 I = 0; I < 6; ++I) Packet[3 + I] = (uint8)(Encoded >> (40 - 8 * I));
    if (InSize) FMemory::Memcpy(Packet.GetData() + RELAY_HEADER, InData, InSize);

    for (FPeer& Peer : Peers)
    {
        if (!Peer.bConnected || Peer.bLost || !(InMask & (1ULL << Peer.Connection->NetId))) continue;
        uint16& Next = Peer.SendIds.FindOrAdd(Stream);
        const uint16 Header = Flags | Next;
        Next = (Next + 1) & PACKET_ID;
        Packet[1] = (uint8)(Header >> 8);
        Packet[2] = (uint8)Header;
        SendTo(Peer, Packet);
        if (bInReliable)
        {
            const int32 Interval = RESEND_INTERVALS[InChannel];
            FPending& Pending = Peer.Pending.Add(AckKey(Packet));
            Pending.Packet = Packet;
            Pending.FirstSent = InNow;
            Pending.NextSend = InNow + Interval;
            Pending.Interval = Interval;
        }
    }
    if (InMask & (1ULL << Connection->NetId)) DeliverFn(Connection->NetId, InData, InSize);
}

void FBCDirectMeshTransport::PingPeers(int64 InNow)
{
    const uint32 Time = (uint32)InNow;
    const TArray<uint8> Packet = Bytes({PING, (uint8)(Time >> 24), (uint8)(Time >> 16), (uint8)(Time >> 8), (uint8)Time});
    for (FPeer& Peer : Peers)
    {
        if (!Peer.bLost) SendTo(Peer, Packet);
    }
}

void FBCDirectMeshTransport::Update(int64 InNow)
{
    if (Closed()) return;
    if (bHoldingSeat && InNow >= CloseAt)
    {
        bHoldingSeat = false;
        CloseSocket();
        return;
    }
    Receive(InNow);
    if (Closed()) return;
    UpdateControls(InNow);
    KeepMappings(InNow);
    if (bClosing)
    {
        if (InNow >= CloseAt) CloseSocket();
        return;
    }

    for (FPeer& Peer : Peers)
    {
        if (bClosing) break;
        if (Peer.bLost) continue;
        if (Peer.Health(InNow, Started) == EHealth::TimedOut)
        {
            Lose(Peer, false, InNow);
            continue;
        }
        bool bExpired = false;
        for (const TPair<uint64, FPending>& Item : Peer.Pending)
        {
            if (InNow - Item.Value.FirstSent >= RELIABLE_PACKET_TIMEOUT_MS)
            {
                bExpired = true;
                break;
            }
        }
        if (bExpired)
        {
            Lose(Peer, false, InNow);
            continue;
        }
        for (TPair<uint64, FPending>& Item : Peer.Pending)
        {
            FPending& Pending = Item.Value;
            if (InNow < Pending.NextSend) continue;
            SendTo(Peer, Pending.Packet);
            Pending.Interval = FMath::Min(500, Pending.Interval * 5 / 4);
            Pending.NextSend = InNow + Pending.Interval;
        }
    }
    if (bClosing) return;
    if (InNow >= NextPing)
    {
        PingPeers(InNow);
        NextPing = InNow + PingIntervalMs;
    }
    if (!bStopped && Connection->KeepAliveRateSecs > 0 && InNow >= NextKeepAlive &&
        (Owner == Self || *Connection->LobbyOwnerCxId == Self))
    {
        PostLobby(ServiceOperation::RoomKeepAlive);
        NextKeepAlive = InNow + (int64)Connection->KeepAliveRateSecs * 1000;
    }
}

void FBCDirectMeshTransport::Receive(int64 InNow)
{
    TArray<uint8> Datagram;
    Datagram.SetNumZeroed(FBCDirectPacket::MAX_DATAGRAM_LENGTH + 1);
    for (int32 I = 0; I < 256; ++I)
    {
        FBCStunAddress From;
        const int32 Size = Connection->Socket->Receive(Datagram.GetData(), Datagram.Num(), From);
        if (Size == 0) return;
        if (Size < 0) continue;
        FBCDirectHeader Header;
        if (!FBCDirectPacket::TryReadHeader(Datagram, Size, Header.Sender, Header.Receiver, Header.Epoch, Header.Sequence) ||
            Header.Receiver != Connection->NetId)
            continue;
        FPeer* Peer = Peers.FindByPredicate([&](const FPeer& P) { return P.Connection->NetId == Header.Sender; });
        if (!Peer) continue;
        const uint32 Epoch = Header.EpochCount();
        const bool bSeatEndAck = bClosing && !bHoldingSeat && Peer->bLost && Peer->bLeftGracefully && InNow - Peer->LostAt < RESUME_WINDOW_MS;
        if (Peer->bLost && !bSeatEndAck && ((bClosing && !bHoldingSeat) || Epoch <= Peer->EpochAtLoss ||
            (Peer->bLeftGracefully && InNow - Peer->LostAt >= RESUME_WINDOW_MS)))
            continue;
        TArray<uint8> Packet;
        if (!Peer->Connection->Open(Datagram, Size, Header, Packet) || !ValidPacket(Packet)) continue;
        if (bSeatEndAck)
        {
            if (Packet[0] == CONTROL_ACK) Handle(*Peer, Packet, InNow);
            continue;
        }
        const bool bRestarted = Peer->bConnected && Peer->Connection->HasAddressEpoch() && Epoch > Peer->Connection->AddressEpoch();
        if (Peer->bLost || bRestarted)
        {
            if (Packet[0] == DISCONNECT) continue;
            if (!bClosing) ResumePeer(*Peer);
            else if (Peer->bLost) continue;
        }
        Peer->Connection->MoveAddress(From, Header);
        Peer->LastHeard = InNow;
        Handle(*Peer, Packet, InNow);
        if (Closed()) return;
    }
}

void FBCDirectMeshTransport::Handle(FPeer& InPeer, TArray<uint8>& InPacket, int64 InNow)
{
    const uint8 Type = InPacket[0];
    if (Type == CONTROL_ACK)
    {
        if (FControl* Control = Controls.Find(ControlIdOf(InPacket))) Control->Awaiting.Remove(InPeer.Connection->NetId);
    }
    if (bClosing)
    {
        if (Type == END_MATCH)
        {
            AcknowledgeControl(InPeer, InPacket);
            if (bHoldingSeat && InPeer.Connection->CxId == Owner)
            {
                bHoldingSeat = false;
                CloseSocket();
            }
        }
        else if (Type == DISCONNECT && bHoldingSeat && InNow <= LeftTogetherUntil)
        {
            NoteSimultaneousDeparture(InPeer, InNow);
        }
        return;
    }
    if (Type == PUNCH || Type == PUNCH_ACK)
    {
        if (Type == PUNCH)
        {
            InPacket[0] = PUNCH_ACK;
            SendTo(InPeer, InPacket);
        }
        return;
    }
    if (Type == DISCONNECT)
    {
        Lose(InPeer, true, InNow);
        return;
    }
    if (!InPeer.bConnected)
    {
        InPeer.bConnected = true;
        LastNote = FString::Printf(TEXT("net id %d connected"), InPeer.Connection->NetId);
        EmitConnect(InPeer.Connection->CxId, InPeer.Connection->NetId, false);
        if (InPeer.bResumed)
        {
            if (Owner == Self) SendControl(OWNER, Bytes({Connection->NetId}), InNow);
        }
        else if (bOwnerElected && LowestConnected(FString()) != Owner)
        {
            Elect(InNow);
        }
    }

    switch (Type)
    {
    case RELAY:
        OnRelay(InPeer, InPacket);
        break;
    case ACK:
        InPeer.Pending.Remove(AckKey(InPacket));
        break;
    case PING:
        InPacket[0] = PONG;
        SendTo(InPeer, InPacket);
        break;
    case PONG:
    {
        uint32 Sent = 0;
        for (int32 I = 1; I < InPacket.Num(); ++I) Sent = (Sent << 8) | InPacket[I];
        const uint32 Elapsed = (uint32)InNow - Sent;
        if (Elapsed <= 10000) InPeer.RoundTrip = (int32)Elapsed;
        break;
    }
    case OWNER:
    {
        if (!AcknowledgeControl(InPeer, InPacket) || InPacket[3] != InPeer.Connection->NetId) break;
        const FPeer* Current = Peers.FindByPredicate([&](const FPeer& Item) { return Item.Connection->CxId == Owner; });
        if (InPeer.bResumed)
        {
            const bool bWins = Owner == Self ? InPeer.Connection->NetId < Connection->NetId
                : !Current || Current->bLost || !Current->bConnected || InPeer.Connection->NetId <= Current->Connection->NetId;
            if (bWins)
            {
                InPeer.bResumed = false;
                ChooseOwner(InPeer.Connection->CxId);
                break;
            }
        }
        if (Current && Current->bLost && LowestConnected(FString()) == InPeer.Connection->CxId) ChooseOwner(InPeer.Connection->CxId);
        break;
    }
    case END_MATCH:
    {
        if (!AcknowledgeControl(InPeer, InPacket)) break;
        const FUTF8ToTCHAR Text((const ANSICHAR*)InPacket.GetData() + 3, InPacket.Num() - 3);
        TSharedPtr<FJsonObject> Payload = BCDirectJson::Read(FString(Text.Length(), Text.Get()));
        if (!Payload.IsValid()) Payload = MakeShared<FJsonObject>();
        const FString& From = InPeer.Connection->CxId;
        if (From == Owner)
        {
            FinishMatch(Payload, InNow, true);
        }
        else if (From == LowestConnected(Owner))
        {
            PendingEndFrom = From;
            PendingEnd = Payload;
        }
        break;
    }
    default:
        break;
    }
}

void FBCDirectMeshTransport::OnRelay(FPeer& InPeer, const TArray<uint8>& InPacket)
{
    const uint64 Key = AckKey(InPacket);
    if (InPacket[8] != InPeer.Connection->NetId || !(Key & (1ULL << (47 - Connection->NetId)))) return;

    const uint16 Flags = (uint16)(Key >> 48);
    const bool bReliable = (Flags & RELIABLE) != 0;
    if (bReliable)
    {
        TArray<uint8> Ack(InPacket.GetData(), RELAY_HEADER);
        Ack[0] = ACK;
        SendTo(InPeer, Ack);
    }

    if (Flags & ORDERED)
    {
        const uint64 StreamId = Key & 0xf000ffffffffffffULL;
        if (!InPeer.Ordered.Contains(StreamId) && InPeer.Ordered.Num() >= 4096)
        {
            Lose(InPeer, false, InPeer.LastHeard);
            return;
        }
        FOrdered& Stream = InPeer.Ordered.FindOrAdd(StreamId);
        const int32 Id = Flags & PACKET_ID;
        if (PacketBeforeOrEqual(Id, Stream.Last)) return;
        if (bReliable && Id != ((Stream.Last + 1) & PACKET_ID))
        {
            if (Stream.Held.Contains(Id)) return;
            if (Stream.Held.Num() >= HISTORY || InPeer.HeldCount >= 2 * HISTORY)
            {
                SendTo(InPeer, Bytes({DISCONNECT}));
                Lose(InPeer, false, InPeer.LastHeard);
                return;
            }
            Stream.Held.Add(Id, InPacket);
            ++InPeer.HeldCount;
            return;
        }
        Stream.Last = Id;
        Deliver(InPeer, InPacket);
        for (TArray<uint8>* Next = Stream.Held.Find((Stream.Last + 1) & PACKET_ID); Next; Next = Stream.Held.Find((Stream.Last + 1) & PACKET_ID))
        {
            const int32 NextId = (Stream.Last + 1) & PACKET_ID;
            Deliver(InPeer, *Next);
            Stream.Last = NextId;
            Stream.Held.Remove(NextId);
            --InPeer.HeldCount;
        }
        return;
    }
    if (bReliable)
    {
        bool bAlreadySeen = false;
        InPeer.UnorderedSeen.Add(Key, &bAlreadySeen);
        if (bAlreadySeen) return;
        InPeer.UnorderedHistory.Add(Key);
        if (InPeer.UnorderedHistory.Num() > HISTORY)
        {
            InPeer.UnorderedSeen.Remove(InPeer.UnorderedHistory[0]);
            InPeer.UnorderedHistory.RemoveAt(0);
        }
    }
    Deliver(InPeer, InPacket);
}

void FBCDirectMeshTransport::Deliver(FPeer& InPeer, const TArray<uint8>& InPacket)
{
    DeliverFn(InPeer.Connection->NetId, InPacket.GetData() + RELAY_HEADER, InPacket.Num() - RELAY_HEADER);
}

void FBCDirectMeshTransport::Lose(FPeer& InPeer, bool bInGraceful, int64 InNow)
{
    if (InPeer.bLost) return;
    InPeer.bLost = true;
    InPeer.bLeftGracefully = bInGraceful;
    InPeer.LostAt = InNow;
    InPeer.EpochAtLoss = InPeer.Connection->AddressEpoch();
    ResetPeerChannel(InPeer);
    bLastLossGraceful = bInGraceful;
    LastNote = FString::Printf(TEXT("net id %d %s"), InPeer.Connection->NetId, bInGraceful ? TEXT("left") : TEXT("lost"));
    if (InPeer.bConnected)
    {
        TSharedRef<FJsonObject> Event = MakeShared<FJsonObject>();
        Event->SetStringField(TEXT("op"), TEXT("DISCONNECT"));
        Event->SetStringField(TEXT("cxId"), InPeer.Connection->CxId);
        ProfileField(Event, TEXT("profileId"), InPeer.Connection->CxId);
        SystemFn(Event);
    }
    if (InPeer.Connection->CxId == Owner)
    {
        bOwnershipConfirmed = bInGraceful;
        Elect(InNow);
    }
}

FString FBCDirectMeshTransport::LowestConnected(const FString& InExcept) const
{
    int32 Lowest = Self == InExcept ? 256 : Connection->NetId;
    FString Elected = Self == InExcept ? FString() : Self;
    for (const FPeer& Peer : Peers)
    {
        if (Peer.bConnected && !Peer.bLost && Peer.Connection->NetId < Lowest && Peer.Connection->CxId != InExcept)
        {
            Elected = Peer.Connection->CxId;
            Lowest = Peer.Connection->NetId;
        }
    }
    return Elected;
}

void FBCDirectMeshTransport::ChooseOwner(const FString& InOwner)
{
    if (InOwner == Owner) return;
    Owner = InOwner;
    LastNote = TEXT("match owner changed");
    TSharedRef<FJsonObject> Event = MakeShared<FJsonObject>();
    Event->SetStringField(TEXT("op"), TEXT("MIGRATE_OWNER"));
    Event->SetStringField(TEXT("cxId"), InOwner);
    ProfileField(Event, TEXT("profileId"), InOwner);
    SystemFn(Event);
}

void FBCDirectMeshTransport::Elect(int64 InNow)
{
    bOwnerElected = true;
    ChooseOwner(LowestConnected(FString()));
    if (!PendingEndFrom.IsEmpty())
    {
        if (PendingEndFrom == Owner) FinishMatch(PendingEnd, InNow, true);
        PendingEndFrom.Reset();
        PendingEnd.Reset();
    }
    if (!bClosing && Owner == Self)
    {
        SendControl(OWNER, Bytes({Connection->NetId}), InNow);
        NextKeepAlive = InNow;
    }
}

void FBCDirectMeshTransport::SendControl(uint8 InType, const TArray<uint8>& InBody, int64 InNow)
{
    const uint16 Id = ++ControlId;
    FControl Control;
    Control.Pending.Packet = Bytes({InType, (uint8)(Id >> 8), (uint8)Id});
    Control.Pending.Packet.Append(InBody);
    Control.Pending.FirstSent = InNow;
    Control.Pending.NextSend = InNow + CONTROL_RESEND_INTERVAL_MS;
    Control.Pending.Interval = (int32)CONTROL_RESEND_INTERVAL_MS;
    for (FPeer& Peer : Peers)
    {
        // Let a player holding a seat learn that the match ended while it was away
        const bool bHeldSeat = InType == END_MATCH && Peer.bLeftGracefully && InNow - Peer.LostAt < RESUME_WINDOW_MS;
        if ((Peer.bLost && !bHeldSeat) || (!Peer.bConnected && InType != END_MATCH)) continue;
        Control.Awaiting.Add(Peer.Connection->NetId);
        SendTo(Peer, Control.Pending.Packet);
    }
    if (Control.Awaiting.Num() > 0 && !Controls.Contains(Id)) Controls.Add(Id, MoveTemp(Control));
}

void FBCDirectMeshTransport::UpdateControls(int64 InNow)
{
    for (auto It = Controls.CreateIterator(); It; ++It)
    {
        FControl& Control = It.Value();
        FPending& Pending = Control.Pending;
        for (const FPeer& Peer : Peers)
        {
            const bool bHeldSeat = Pending.Packet[0] == END_MATCH && Peer.bLeftGracefully && InNow - Peer.LostAt < RESUME_WINDOW_MS;
            if (Peer.bLost && !bHeldSeat) Control.Awaiting.Remove(Peer.Connection->NetId);
        }
        if (Control.Awaiting.Num() == 0 || InNow - Pending.FirstSent >= CONTROL_TIMEOUT_MS)
        {
            It.RemoveCurrent();
            continue;
        }
        if (InNow >= Pending.NextSend)
        {
            for (FPeer& Peer : Peers)
            {
                if (Control.Awaiting.Contains(Peer.Connection->NetId)) SendTo(Peer, Pending.Packet);
            }
            Pending.NextSend = InNow + CONTROL_RESEND_INTERVAL_MS;
        }
    }
}

bool FBCDirectMeshTransport::AcknowledgeControl(FPeer& InPeer, const TArray<uint8>& InPacket)
{
    SendTo(InPeer, Bytes({CONTROL_ACK, InPacket[1], InPacket[2]}));
    const uint16 Id = ControlIdOf(InPacket);
    if (InPeer.ControlsSeen.Contains(Id)) return false;
    InPeer.ControlsSeen.Add(Id);
    if (InPeer.ControlsSeen.Num() > 32) InPeer.ControlsSeen.RemoveAt(0);
    return true;
}

void FBCDirectMeshTransport::EndMatch(const TSharedPtr<FJsonObject>& InPayload, int64 InNow)
{
    if (Closed() || bClosing || Owner != Self) return;
    const TSharedRef<FJsonObject> Payload = InPayload.IsValid() ? InPayload.ToSharedRef() : MakeShared<FJsonObject>();
    const FTCHARToUTF8 Serialized(*BCDirectJson::Write(Payload));
    if (Serialized.Length() + 3 > FBCDirectPacket::MAX_DATAGRAM_LENGTH - FBCDirectPacket::OVERHEAD) return;
    TArray<uint8> Body;
    Body.Append((const uint8*)Serialized.Get(), Serialized.Length());
    SendControl(END_MATCH, Body, InNow);
    bool bAnyPeer = false;
    for (const FPeer& Peer : Peers) bAnyPeer |= !Peer.bLost;
    if (bOwnershipConfirmed && (bLastLossGraceful || bAnyPeer)) RoomStopped();
    FinishMatch(Payload, InNow, false);
}

void FBCDirectMeshTransport::FinishMatch(const TSharedPtr<FJsonObject>& InPayload, int64 InNow, bool bInReceived)
{
    if (bClosing) return;
    if (bInReceived && *Connection->LobbyOwnerCxId == Self) RoomStopped();
    bClosing = true;
    CloseAt = InNow + (bInReceived ? END_MATCH_RECEIVE_GRACE_MS : END_MATCH_SEND_GRACE_MS);
    TSharedRef<FJsonObject> Event = MakeShared<FJsonObject>();
    Event->SetStringField(TEXT("op"), TEXT("END_MATCH"));
    Event->SetObjectField(TEXT("data"), InPayload.IsValid() ? InPayload : MakeShared<FJsonObject>());
    SystemFn(Event);
}

void FBCDirectMeshTransport::ResetPeerChannel(FPeer& InPeer)
{
    InPeer.Pending.Reset();
    InPeer.SendIds.Reset();
    InPeer.Ordered.Reset();
    InPeer.HeldCount = 0;
    InPeer.UnorderedHistory.Reset();
    InPeer.UnorderedSeen.Reset();
    InPeer.ControlsSeen.Reset();
    for (TPair<uint16, FControl>& Control : Controls) Control.Value.Awaiting.Remove(InPeer.Connection->NetId);
}

void FBCDirectMeshTransport::ResumePeer(FPeer& InPeer)
{
    ResetPeerChannel(InPeer);
    InPeer.bLost = false;
    InPeer.bConnected = false;
    InPeer.bLeftGracefully = false;
    InPeer.bLeftTogether = false;
    InPeer.bResumed = true;
    InPeer.RoundTrip = -1;
}

bool FBCDirectMeshTransport::Resume(int64 InNow)
{
    if (Closed() || bClosing || !bStarted) return false;

    bool bRestarted = false;
    for (FPeer& Peer : Peers)
    {
        const EHealth Health = Peer.Health(InNow, Started);
        if (!Peer.bLost && Peer.bConnected && (Health == EHealth::Quiet || Health == EHealth::TimedOut)) Lose(Peer, false, InNow);
        if (bClosing) break;
        if (!Peer.bLost || Peer.bLeftGracefully || !Peer.Connection->Address.Family) continue;
        if (!Peer.Connection->RestartSender()) continue;
        ResumePeer(Peer);
        bRestarted = true;
    }
    if (!bRestarted || bClosing) return false;
    Started = InNow;
    bOwnerElected = true;
    LastNote = TEXT("retrying silent peers");
    PingPeers(InNow);
    NextPing = InNow + PingIntervalMs;
    return true;
}

bool FBCDirectMeshTransport::AllPeersLost() const
{
    for (const FPeer& Peer : Peers)
    {
        if (!Peer.bLost) return false;
    }
    return true;
}

void FBCDirectMeshTransport::KeepMappings(int64 InNow)
{
    if ((bClosing && !bHoldingSeat) || InNow < NextKeepMapping || Closed()) return;
    NextKeepMapping = InNow + KEEP_MAPPING_INTERVAL_MS;
    const uint8 KeepMapping = 0;
    for (const FPeer& Peer : Peers)
    {
        if (Peer.Connection->Address.Family &&
            (bHoldingSeat || (Peer.bLost && Peer.bConnected && InNow - Peer.LostAt < RESUME_WINDOW_MS)))
            Connection->Socket->Send(&KeepMapping, 1, Peer.Connection->Address);
    }
}

void FBCDirectMeshTransport::NoteSimultaneousDeparture(FPeer& InPeer, int64 InNow)
{
    InPeer.bLost = true;
    InPeer.bLeftGracefully = true;
    InPeer.bLeftTogether = true;
    InPeer.LostAt = InNow;
    InPeer.EpochAtLoss = InPeer.Connection->AddressEpoch();
    bLastLossGraceful = true;
    if (!AllPeersLost()) return;
    bool bLowerLeftToo = false;
    for (const FPeer& Other : Peers) bLowerLeftToo |= Other.bLeftTogether && Other.Connection->NetId < Connection->NetId;
    if (!bLowerLeftToo) RoomStopped();
    // Even if another player stops the room, nobody is left to return to
    bHoldingSeat = false;
    CloseSocket();
}

void FBCDirectMeshTransport::Disconnect(int64 InNow)
{
    if (bClosing || Closed()) return;
    for (FPeer& Peer : Peers)
    {
        if (Peer.bLost) continue;
        for (int32 Copy = 0; Copy < 3; ++Copy) SendTo(Peer, Bytes({DISCONNECT}));
    }
    if (bLastLossGraceful && AllPeersLost()) RoomStopped();

    Controls.Reset();
    bClosing = true;
    if (bStopped || !bStarted)
    {
        CloseSocket();
        return;
    }
    if (Owner == Self)
    {
        const FString Successor = LowestConnected(Self);
        if (!Successor.IsEmpty()) Owner = Successor;
    }
    bHoldingSeat = true;
    CloseAt = InNow + RESUME_WINDOW_MS;
    LeftTogetherUntil = InNow + SIMULTANEOUS_LEAVE_WINDOW_MS;
    NextKeepMapping = InNow + KEEP_MAPPING_INTERVAL_MS;
}

const FString& FBCDirectMeshTransport::LobbyId() const
{
    static const FString Empty;
    return Connection.IsValid() ? Connection->LobbyId : Empty;
}

TUniquePtr<FBCDirectConnection> FBCDirectMeshTransport::TakeResumeTicket(int64 InNow)
{
    if (!bHoldingSeat || !Connection.IsValid()) return nullptr;
    Update(InNow);
    if (!bHoldingSeat || Closed()) return nullptr;
    bHoldingSeat = false;
    Connection->bResumed = true;
    Connection->OwnerCxId = Owner;
    return MoveTemp(Connection);
}

void FBCDirectMeshTransport::RoomStopped()
{
    if (bStopped || Connection->KeepAliveRateSecs <= 0) return;
    bStopped = true;
    PostLobby(ServiceOperation::RoomStopped);
}

void FBCDirectMeshTransport::PostLobby(const ServiceOperation& InOperation)
{
    if (!PostFn || Connection->LobbyId.IsEmpty()) return;
    TSharedRef<FJsonObject> Data = MakeShared<FJsonObject>();
    Data->SetStringField(TEXT("lobbyId"), Connection->LobbyId);
    PostFn(InOperation, Data);
}
