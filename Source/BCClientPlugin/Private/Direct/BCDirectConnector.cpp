// Copyright 2026 bitHeads, Inc. All Rights Reserved.

#include "Direct/BCDirectConnector.h"
#include "Direct/BCDirectPacket.h"
#include "BCClientPluginPrivatePCH.h"

#include "Async/Async.h"

namespace
{
    using BCDirectWire::PUNCH;
    using BCDirectWire::PUNCH_ACK;
    using BCDirectWire::KEEP_MAPPING_INTERVAL_MS;
    using BCDirectWire::Read32;
    constexpr int32 PUNCH_LENGTH = 5;
    constexpr int32 MAX_PEERS = 40;
    constexpr int32 MAX_CANDIDATES = 16;
    constexpr int32 MAX_EARLY = 64;
    constexpr int64 RESUME_TIMEOUT_MS = 60000;
    constexpr int64 PUNCH_ACK_TIMEOUT_MS = 5000;
    constexpr int64 PUNCH_INTERVAL_MS = 100;

    FString Operation(const TSharedPtr<FJsonObject>& InEvent)
    {
        return BCDirectJson::String(InEvent, TEXT("operation")).ToUpper();
    }

    void EraseSecret(TArray<uint8>& InOut)
    {
        if (InOut.Num() > 0) FPlatformMemory::Memzero(InOut.GetData(), InOut.Num());
    }
}

uint32 FBCDirectHeader::EpochCount() const
{
    return FBCDirectPacket::EpochCount(Epoch);
}

// FBCDirectPeer

TUniquePtr<FBCDirectPeer> FBCDirectPeer::Create(const FString& InCxId, uint8 InNetId, uint8 InSelf, const FString& InCipher,
    const TArray<uint8>& InPairKey, const TArray<uint8>& InEpoch)
{
    TUniquePtr<FBCDirectPeer> Peer(new FBCDirectPeer(InCxId, InNetId));
    Peer->Cipher = InCipher;
    Peer->Self = InSelf;
    Peer->PairKey = InPairKey;
    Peer->SendEpoch = InEpoch;
    Peer->Sender = FBCDirectSender::Create(InPairKey, InCipher, InSelf, InNetId, InEpoch);
    Peer->Receiver = FBCDirectReceiver::Create(InPairKey, InCipher, InNetId, InSelf);
    if (!Peer->Sender.IsValid() || !Peer->Receiver.IsValid()) return nullptr;
    return Peer;
}

FBCDirectPeer::~FBCDirectPeer()
{
    EraseSecret(PairKey);
    if (Sender.IsValid()) Sender->Retire();
    if (Receiver.IsValid()) Receiver->Wipe();
}

bool FBCDirectPeer::Seal(const uint8* InPacket, int32 InLength, TArray<uint8>& OutDatagram)
{
    return Sender.IsValid() && Sender->Seal(InPacket, InLength, OutDatagram);
}

bool FBCDirectPeer::Open(const TArray<uint8>& InDatagram, int32 InLength, FBCDirectHeader& OutHeader, TArray<uint8>& OutPacket)
{
    if (!FBCDirectPacket::TryReadHeader(InDatagram, InLength, OutHeader.Sender, OutHeader.Receiver, OutHeader.Epoch, OutHeader.Sequence) ||
        OutHeader.Sender != NetId || OutHeader.Receiver != Self)
        return false;
    return Receiver.IsValid() && Receiver->Open(InDatagram, InLength, OutPacket);
}

bool FBCDirectPeer::RestartSender()
{
    const uint32 Count = FBCDirectPacket::EpochCount(SendEpoch);
    if (Count == MAX_uint32 || PairKey.Num() == 0) return false;
    TArray<uint8> Next = FBCDirectPacket::MakeEpoch(SendEpoch, Count + 1);
    TSharedPtr<FBCDirectSender> Replacement = FBCDirectSender::Create(PairKey, Cipher, Self, NetId, Next);
    if (!Replacement.IsValid()) return false;
    if (Sender.IsValid()) Sender->Retire();
    Sender = Replacement;
    SendEpoch = MoveTemp(Next);
    return true;
}

void FBCDirectPeer::MoveAddress(const FBCStunAddress& InFrom, const FBCDirectHeader& InHeader)
{
    const uint32 Count = InHeader.EpochCount();
    const uint32 Previous = AddressEpoch();
    if (bHasAddressEpoch && (Count < Previous || (Count == Previous && InHeader.Sequence <= AddressHeader.Sequence)))
        return;
    Address = InFrom;
    AddressHeader = InHeader;
    bHasAddressEpoch = true;
}

// FBCDirectConnector

struct FBCDirectConnector::FGatherJob
{
    std::atomic<bool> bCancelled{false};
    std::atomic<bool> bFinished{false};
    FBCStunCandidates Candidates;
};

FBCDirectConnector::FBCDirectConnector(FPost InPost) : Post(MoveTemp(InPost)) {}

FBCDirectConnector::~FBCDirectConnector()
{
    ClearAttempt();
}

bool FBCDirectConnector::IsPrivateEvent(const TSharedPtr<FJsonObject>& InEvent)
{
    return BCDirectJson::String(InEvent, TEXT("service")) == TEXT("lobby") && Operation(InEvent).StartsWith(TEXT("DIRECT_CONNECT"), ESearchCase::CaseSensitive);
}

bool FBCDirectConnector::FilterEvent(const TSharedPtr<FJsonObject>& InOutEvent, bool bInEnabled, const FBCStunConfiguration& InStun, bool bInIncludeLocal)
{
    if (BCDirectJson::String(InOutEvent, TEXT("service")) != TEXT("lobby")) return false;
    const FString Name = Operation(InOutEvent);
    const TSharedPtr<FJsonObject> Data = BCDirectJson::Object(InOutEvent, TEXT("data"));
    if (Name == TEXT("DIRECT_CONNECT_CANDIDATES"))
    {
        if (bInEnabled) Candidates(Data);
        return true;
    }
    if (Name == TEXT("DIRECT_CONNECT"))
    {
        Begin(Data, bInEnabled, InStun, bInIncludeLocal);
        if (const TArray<TSharedPtr<FJsonValue>>* Peers = BCDirectJson::Array(Data, TEXT("peers")))
        {
            for (const TSharedPtr<FJsonValue>& Peer : *Peers)
            {
                if (Peer.IsValid() && Peer->Type == EJson::Object) Peer->AsObject()->RemoveField(TEXT("pairKey"));
            }
        }
    }
    else if (Name == TEXT("ROOM_READY"))
    {
        RoomReady(Data);
    }
    else if (Name == TEXT("DIRECT_CONNECT_FAILED"))
    {
        const FString LobbyId = BCDirectJson::String(Data, TEXT("lobbyId"));
        if (Connection.IsValid() && LobbyId == Connection->LobbyId) FailAttempt(TEXT("server fell back to the relay"));
        Early.RemoveAll([&LobbyId](const FEarlyCandidates& Item) { return Item.LobbyId == LobbyId; });
    }
    else
    {
        const FString LobbyId = BCDirectJson::String(Data, TEXT("lobbyId"));
        const FString Owner = BCDirectJson::String(BCDirectJson::Object(Data, TEXT("lobby")), TEXT("ownerCxId"));
        if (!Owner.IsEmpty())
        {
            if (Connection.IsValid() && LobbyId == Connection->LobbyId) *Connection->LobbyOwnerCxId = Owner;
            if (LobbyId == HandedOverLobbyId)
            {
                if (TSharedPtr<FString> HandedOver = HandedOverOwner.Pin()) *HandedOver = Owner;
            }
        }
    }
    return false;
}

void FBCDirectConnector::Begin(const TSharedPtr<FJsonObject>& InData, bool bInEnabled, const FBCStunConfiguration& InStun, bool bInIncludeLocal)
{
    ClearAttempt();
    FailedStatus = FBCDirectStatus();
    Connection = MakeUnique<FBCDirectConnection>();
    Connection->LobbyId = BCDirectJson::String(InData, TEXT("lobbyId"));
    Connection->OwnerCxId = BCDirectJson::String(InData, TEXT("ownerCxId"));
    *Connection->LobbyOwnerCxId = Connection->OwnerCxId;
    Results = MakeShared<FJsonObject>();

    const FString Cipher = BCDirectJson::String(InData, TEXT("cipher"));
    const int32 Self = BCDirectJson::Int(InData, TEXT("netId"), -1);
    const TArray<TSharedPtr<FJsonValue>>* Entries = BCDirectJson::Array(InData, TEXT("peers"));
    bool bValid = bInEnabled && !Connection->LobbyId.IsEmpty() && Self >= 0 && Self < MAX_PEERS &&
        Entries && Entries->Num() > 0 && Entries->Num() < MAX_PEERS &&
        (Cipher == FBCDirectPacket::CIPHER_HMAC_SHA256 || Cipher == FBCDirectPacket::CIPHER_CHACHA20_POLY1305) &&
        FBCDirectPacket::IsSupported(Cipher);

    bool Used[MAX_PEERS] = {};
    TArray<uint8> Prefix;
    if (bValid) bValid = FBCDirectPacket::RandomPrefix(Prefix);
    TArray<TArray<uint8>> Secrets;
    Connection->NetId = (uint8)FMath::Max(Self, 0);
    if (Entries)
    {
        for (const TSharedPtr<FJsonValue>& EntryValue : *Entries)
        {
            const TSharedPtr<FJsonObject> Entry = EntryValue.IsValid() && EntryValue->Type == EJson::Object ? EntryValue->AsObject() : nullptr;
            const FString CxId = BCDirectJson::String(Entry, TEXT("cxId"));
            const int32 Peer = BCDirectJson::Int(Entry, TEXT("netId"), -1);
            const bool bDuplicate = Results->HasField(CxId);
            if (!CxId.IsEmpty()) Results->SetBoolField(CxId, false);
            if (!bValid || bDuplicate || CxId.IsEmpty() || Peer < 0 || Peer >= MAX_PEERS || Peer == Self || Used[Peer])
            {
                bValid = false;
                continue;
            }

            TArray<uint8> Key;
            if (!FBCStunClient::DecodeBase64(BCDirectJson::String(Entry, TEXT("pairKey")), Key, FBCDirectPacket::PAIR_KEY_LENGTH) ||
                Key.Num() != FBCDirectPacket::PAIR_KEY_LENGTH)
            {
                EraseSecret(Key);
                bValid = false;
                continue;
            }
            // A key given for two peers would be shared beyond a pair
            for (const TArray<uint8>& Other : Secrets)
            {
                if (FMemory::Memcmp(Other.GetData(), Key.GetData(), Key.Num()) == 0) bValid = false;
            }
            Secrets.Add(Key);
            if (!bValid)
            {
                EraseSecret(Key);
                continue;
            }

            Used[Peer] = true;
            const TArray<uint8> Epoch = FBCDirectPacket::MakeEpoch(Prefix, (uint32)Connection->Peers.Num() + 1);
            TUniquePtr<FBCDirectPeer> Created = FBCDirectPeer::Create(CxId, (uint8)Peer, Connection->NetId, Cipher, Key, Epoch);
            EraseSecret(Key);
            if (!Created.IsValid())
            {
                bValid = false;
                continue;
            }
            Connection->Peers.Add(MoveTemp(Created));
        }
    }
    for (TArray<uint8>& Secret : Secrets) EraseSecret(Secret);

    if (bValid)
    {
        Connection->Socket = MakeShared<FBCUdpSocket, ESPMode::ThreadSafe>();
        bValid = Connection->Socket->IsValid();
    }
    if (!bValid)
    {
        Report();
        FailAttempt(TEXT("direct attempt could not start"));
        return;
    }

    const int32 Timeout = BCDirectJson::Int(InData, TEXT("timeoutSecs"), 0);
    const int64 Budget = FMath::Max<int64>(1000, (int64)Timeout * 1000 - 1000);
    Deadline = FBCDirectClock::Now() + Budget;
    State = EState::Gathering;
    LastNote = TEXT("gathering candidates");
    Job = MakeShared<FGatherJob, ESPMode::ThreadSafe>();
    TSharedPtr<FGatherJob, ESPMode::ThreadSafe> GatherJob = Job;
    TSharedPtr<FBCUdpSocket, ESPMode::ThreadSafe> Socket = Connection->Socket;
    const FBCStunConfiguration Stun = InStun;
    Async(EAsyncExecution::Thread, [GatherJob, Socket, Stun, bInIncludeLocal]()
    {
        // An empty candidate set selects the relay
        GatherJob->Candidates = Socket->Gather(Stun, bInIncludeLocal, GatherJob->bCancelled);
        GatherJob->bFinished = true;
    });
}

void FBCDirectConnector::Candidates(const TSharedPtr<FJsonObject>& InData)
{
    const FString LobbyId = BCDirectJson::String(InData, TEXT("lobbyId"));
    const FString CxId = BCDirectJson::String(InData, TEXT("cxId"));
    const TArray<TSharedPtr<FJsonValue>>* Entries = BCDirectJson::Array(InData, TEXT("candidates"));
    if (LobbyId.IsEmpty() || CxId.IsEmpty() || !Entries) return;
    TArray<FBCStunAddress> Addresses;
    for (const TSharedPtr<FJsonValue>& EntryValue : *Entries)
    {
        const TSharedPtr<FJsonObject> Entry = EntryValue.IsValid() && EntryValue->Type == EJson::Object ? EntryValue->AsObject() : nullptr;
        const int32 Port = BCDirectJson::Int(Entry, TEXT("port"), 0);
        if (Port <= 0 || Port > 65535) continue;
        const FBCStunAddress Address = FBCStunClient::ParseIPv4(BCDirectJson::String(Entry, TEXT("ip")), (uint16)Port);
        if (Address.Family) Addresses.Add(Address);
        if (Addresses.Num() == MAX_CANDIDATES) break;
    }
    if (Connection.IsValid() && LobbyId == Connection->LobbyId && State != EState::Gathering)
    {
        if (State == EState::Punching)
        {
            if (FBCDirectPeer* Peer = FindPeer(CxId)) AddCandidates(*Peer, Addresses);
        }
        return;
    }
    FEarlyCandidates* Existing = Early.FindByPredicate([&](const FEarlyCandidates& Item) { return Item.LobbyId == LobbyId && Item.CxId == CxId; });
    if (Existing)
    {
        Existing->Addresses = MoveTemp(Addresses);
    }
    else if (Early.Num() < MAX_EARLY)
    {
        Early.Add({LobbyId, CxId, MoveTemp(Addresses)});
    }
}

FBCDirectPeer* FBCDirectConnector::FindPeer(const FString& InCxId)
{
    for (TUniquePtr<FBCDirectPeer>& Peer : Connection->Peers)
    {
        if (Peer->CxId == InCxId) return Peer.Get();
    }
    return nullptr;
}

void FBCDirectConnector::AddCandidates(FBCDirectPeer& InPeer, const TArray<FBCStunAddress>& InAddresses)
{
    for (const FBCStunAddress& Address : InAddresses)
    {
        if (InPeer.Candidates.Num() == MAX_CANDIDATES) break;
        InPeer.Candidates.AddUnique(Address);
    }
}

void FBCDirectConnector::FinishGathering()
{
    if (!Job->bFinished) return;
    const FBCStunCandidates& Gathered = Job->Candidates;
    TArray<TSharedPtr<FJsonValue>> Offered;
    auto Offer = [&Offered](const FBCStunAddress& InAddress, const TCHAR* InType)
    {
        if (InAddress.Family != 1 || !InAddress.Port) return;
        TSharedRef<FJsonObject> Entry = MakeShared<FJsonObject>();
        Entry->SetStringField(TEXT("type"), InType);
        Entry->SetStringField(TEXT("ip"), FBCStunClient::FormatIPv4(InAddress));
        Entry->SetNumberField(TEXT("port"), InAddress.Port);
        Offered.Add(MakeShared<FJsonValueObject>(Entry));
    };
    Offer(Gathered.Mapped, TEXT("srflx"));
    for (const FBCStunAddress& Address : Gathered.Local)
    {
        if (Offered.Num() == MAX_CANDIDATES) break;
        if (Address != Gathered.Mapped) Offer(Address, TEXT("host"));
    }
    Job.Reset();
    if (Offered.Num() == 0)
    {
        Report();
        FailAttempt(TEXT("no usable candidates"));
        return;
    }

    TSharedRef<FJsonObject> Data = MakeShared<FJsonObject>();
    Data->SetStringField(TEXT("lobbyId"), Connection->LobbyId);
    Data->SetArrayField(TEXT("candidates"), Offered);
    Post(ServiceOperation::SendDirectConnectCandidates, Data);
    for (const FEarlyCandidates& Item : Early)
    {
        if (Item.LobbyId == Connection->LobbyId)
        {
            if (FBCDirectPeer* Peer = FindPeer(Item.CxId)) AddCandidates(*Peer, Item.Addresses);
        }
    }
    Early.Reset();
    State = EState::Punching;
    LastNote = TEXT("candidates sent; punching peers");
    NextPunch = FBCDirectClock::Now();
}

void FBCDirectConnector::RoomReady(const TSharedPtr<FJsonObject>& InData)
{
    if (!Connection.IsValid() || BCDirectJson::String(InData, TEXT("lobbyId")) != Connection->LobbyId) return;
    const TSharedPtr<FJsonObject> Connect = BCDirectJson::Object(InData, TEXT("connectData"));
    if (BCDirectJson::String(Connect, TEXT("type")) != TEXT("direct"))
    {
        FailAttempt(TEXT("ROOM_READY selected a relay server"));
        return;
    }
    if (State != EState::Connected) return;
    bRoomReady = true;
    Connection->KeepAliveRateSecs = FMath::Max(0, BCDirectJson::Int(Connect, TEXT("keepAliveRateSecs"), 0));
    Deadline = FBCDirectClock::Now() + RESUME_TIMEOUT_MS;
}

void FBCDirectConnector::Update(bool bInEnabled)
{
    if (State == EState::Idle) return;
    const int64 Now = FBCDirectClock::Now();
    if (!bInEnabled || Now >= Deadline)
    {
        if (State != EState::Connected) Report();
        FailAttempt(bInEnabled ? TEXT("direct attempt timed out") : TEXT("direct connect was disabled"));
        return;
    }
    if (State == EState::Gathering)
    {
        FinishGathering();
        return;
    }

    PumpPackets();
    if (Now >= NextPunch) Punch(Now);
    if (State == EState::Punching && Connection->Peers.FindByPredicate([](const TUniquePtr<FBCDirectPeer>& Peer) { return !Peer->bReached; }) == nullptr)
    {
        Report();
        State = EState::Connected;
        LastNote = TEXT("all peers reached");
        Deadline = Now + RESUME_TIMEOUT_MS;
        NextPunch = Now + KEEP_MAPPING_INTERVAL_MS;
    }
}

void FBCDirectConnector::PumpPackets()
{
    TArray<uint8> Datagram;
    Datagram.SetNumZeroed(FBCDirectPacket::MAX_DATAGRAM_LENGTH + 1);
    for (int32 I = 0; I < 256; ++I)
    {
        FBCStunAddress From;
        const int32 Size = Connection->Socket->Receive(Datagram.GetData(), Datagram.Num(), From);
        if (Size == 0) break;
        if (Size == FBCDirectPacket::OVERHEAD + PUNCH_LENGTH) HandlePacket(Datagram, Size, From);
    }
}

void FBCDirectConnector::HandlePacket(const TArray<uint8>& InDatagram, int32 InSize, const FBCStunAddress& InFrom)
{
    FBCDirectHeader Header;
    if (!FBCDirectPacket::TryReadHeader(InDatagram, InSize, Header.Sender, Header.Receiver, Header.Epoch, Header.Sequence) ||
        Header.Receiver != Connection->NetId)
        return;
    TUniquePtr<FBCDirectPeer>* Found = Connection->Peers.FindByPredicate([&](const TUniquePtr<FBCDirectPeer>& Peer) { return Peer->NetId == Header.Sender; });
    if (!Found) return;
    FBCDirectPeer& Peer = **Found;
    TArray<uint8> Packet;
    if (!Peer.Open(InDatagram, InSize, Header, Packet) || Packet.Num() != PUNCH_LENGTH || (Packet[0] != PUNCH && Packet[0] != PUNCH_ACK)) return;
    const uint32 Id = Read32(Packet.GetData() + 1);
    const int64 Now = FBCDirectClock::Now();
    if (Packet[0] == PUNCH_ACK)
    {
        const FPunch* Sent = Punches.Find(Id);
        if (!Sent || Sent->Peer != &Peer || Now - Sent->Sent > PUNCH_ACK_TIMEOUT_MS) return;
        Peer.MoveAddress(InFrom, Header);
        if (!Peer.bReached)
        {
            Peer.bReached = true;
            Peer.RoundTripMs = (int32)(Now - Sent->Sent);
            Results->SetBoolField(Peer.CxId, true);
            LastNote = FString::Printf(TEXT("reached net id %d, round trip %d ms"), Peer.NetId, Peer.RoundTripMs);
        }
        Punches.Remove(Id);
        return;
    }

    Peer.MoveAddress(InFrom, Header);
    SendPacket(Peer, InFrom, PUNCH_ACK, Id);
    if (Peer.bReached || Peer.Candidates.Contains(InFrom)) return;
    TPair<FBCStunAddress, int32>* Trigger = Peer.Triggered.FindByPredicate([&](const TPair<FBCStunAddress, int32>& Item) { return Item.Key == InFrom; });
    if (Trigger)
    {
        Trigger->Value = 4;
    }
    else if (Peer.Triggered.Num() < MAX_CANDIDATES)
    {
        Peer.Triggered.Add(TPair<FBCStunAddress, int32>(InFrom, 4));
        SendPunch(Peer, InFrom, Now);
    }
}

void FBCDirectConnector::Punch(int64 InNow)
{
    for (auto It = Punches.CreateIterator(); It; ++It)
    {
        if (InNow - It.Value().Sent > PUNCH_ACK_TIMEOUT_MS) It.RemoveCurrent();
    }

    const bool bConnected = State == EState::Connected;
    NextPunch = InNow + (bConnected ? KEEP_MAPPING_INTERVAL_MS : PUNCH_INTERVAL_MS);
    for (TUniquePtr<FBCDirectPeer>& Peer : Connection->Peers)
    {
        if (bConnected)
        {
            if (Peer->Address.Family) SendPunch(*Peer, Peer->Address, InNow);
            continue;
        }
        if (Peer->bReached) continue;
        for (const FBCStunAddress& Address : Peer->Candidates) SendPunch(*Peer, Address, InNow);
        for (int32 I = 0; I < Peer->Triggered.Num();)
        {
            TPair<FBCStunAddress, int32>& Item = Peer->Triggered[I];
            if (Peer->Candidates.Contains(Item.Key))
            {
                Peer->Triggered.RemoveAt(I);
                continue;
            }
            SendPunch(*Peer, Item.Key, InNow);
            if (--Item.Value == 0) Peer->Triggered.RemoveAt(I);
            else ++I;
        }
    }
}

void FBCDirectConnector::SendPunch(FBCDirectPeer& InPeer, const FBCStunAddress& InAddress, int64 InNow)
{
    const uint32 Id = ++NextPunchId;
    Punches.Add(Id, FPunch{&InPeer, InNow});
    SendPacket(InPeer, InAddress, PUNCH, Id);
}

void FBCDirectConnector::SendPacket(FBCDirectPeer& InPeer, const FBCStunAddress& InAddress, uint8 InType, uint32 InId)
{
    const uint8 Packet[PUNCH_LENGTH] = {InType, (uint8)(InId >> 24), (uint8)(InId >> 16), (uint8)(InId >> 8), (uint8)InId};
    TArray<uint8> Datagram;
    if (InPeer.Seal(Packet, PUNCH_LENGTH, Datagram)) Connection->Socket->Send(Datagram.GetData(), Datagram.Num(), InAddress);
}

void FBCDirectConnector::Report()
{
    if (!Connection.IsValid() || Connection->LobbyId.IsEmpty() || !Results.IsValid() || Results->Values.Num() == 0) return;
    TSharedRef<FJsonObject> Data = MakeShared<FJsonObject>();
    Data->SetStringField(TEXT("lobbyId"), Connection->LobbyId);
    Data->SetObjectField(TEXT("peers"), Results);
    Results.Reset();
    Post(ServiceOperation::DirectConnectResult, Data);
}

FBCDirectStatus FBCDirectConnector::Status(int64 InNow) const
{
    if (!Connection.IsValid()) return FailedStatus;
    FBCDirectStatus Result;
    switch (State)
    {
    case EState::Gathering: Result.Stage = TEXT("Gathering"); break;
    case EState::Punching: Result.Stage = TEXT("Punching"); break;
    case EState::Connected: Result.Stage = TEXT("Reached"); break;
    case EState::Idle: break;
    }
    Result.LobbyId = Connection->LobbyId;
    Result.LastEvent = LastNote;
    if (State == EState::Gathering || State == EState::Punching)
        Result.MsLeft = (int32)FMath::Clamp<int64>(Deadline - InNow, 0, MAX_int32);
    for (const TUniquePtr<FBCDirectPeer>& Peer : Connection->Peers)
    {
        FBCDirectPeerStatus PeerStatus;
        PeerStatus.CxId = Peer->CxId;
        PeerStatus.NetId = Peer->NetId;
        PeerStatus.State = Peer->bReached ? TEXT("reached") : TEXT("punching");
        PeerStatus.RttMs = Peer->bReached ? Peer->RoundTripMs : -1;
        PeerStatus.SilentMs = -1;
        Result.Peers.Add(PeerStatus);
    }
    return Result;
}

void FBCDirectConnector::FailAttempt(const FString& InNote)
{
    FailedStatus = Status(FBCDirectClock::Now());
    FailedStatus.Stage = TEXT("Failed");
    FailedStatus.MsLeft = -1;
    FailedStatus.LastEvent = InNote;
    ClearAttempt();
}

void FBCDirectConnector::ClearAttempt()
{
    if (Job.IsValid()) Job->bCancelled = true;
    Job.Reset();
    Connection.Reset();
    Results.Reset();
    Punches.Reset();
    LastNote.Reset();
    bRoomReady = false;
    State = EState::Idle;
}

void FBCDirectConnector::Disconnect()
{
    if (Connection.IsValid()) FailAttempt(TEXT("RTT disconnected"));
    else ClearAttempt();
    Early.Reset();
}

TUniquePtr<FBCDirectConnection> FBCDirectConnector::TakeConnection(const FString& InLobbyId)
{
    if (State != EState::Connected || !bRoomReady || !Connection.IsValid() || InLobbyId != Connection->LobbyId) return nullptr;
    TUniquePtr<FBCDirectConnection> Taken = MoveTemp(Connection);
    HandedOverLobbyId = InLobbyId;
    HandedOverOwner = Taken->LobbyOwnerCxId;
    ClearAttempt();
    return Taken;
}
