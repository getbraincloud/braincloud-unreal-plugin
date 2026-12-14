// Copyright 2026 bitHeads, Inc. All Rights Reserved.

#include "Direct/BCStunClient.h"
#include "Direct/BCDirectPacket.h"
#include "Direct/BCDirectStatus.h"
#include "BCClientPluginPrivatePCH.h"

#include "Async/Async.h"
#include "IPAddress.h"
#include "Misc/OutputDeviceNull.h"
#include "SocketSubsystem.h"
#include "Sockets.h"

namespace
{
    constexpr uint32 COOKIE = 0x2112A442;
    constexpr int32 HEADER_SIZE = 20;
    constexpr int32 MAX_MESSAGE_SIZE = 1500;

    uint16 Read16(const uint8* InBytes) { return (uint16)((InBytes[0] << 8) | InBytes[1]); }
    using BCDirectWire::Read32;

    void Write16(uint8* OutBytes, uint16 InValue)
    {
        OutBytes[0] = (uint8)(InValue >> 8);
        OutBytes[1] = (uint8)InValue;
    }

    ISocketSubsystem* Sockets()
    {
        return ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
    }

    FBCStunAddress FromInternet(const FInternetAddr& InAddr)
    {
        FBCStunAddress Result;
        uint32 Ip = 0;
        InAddr.GetIp(Ip);
        Result.Family = 1;
        Result.Port = (uint16)InAddr.GetPort();
        Result.Bytes[0] = (uint8)(Ip >> 24);
        Result.Bytes[1] = (uint8)(Ip >> 16);
        Result.Bytes[2] = (uint8)(Ip >> 8);
        Result.Bytes[3] = (uint8)Ip;
        return Result;
    }

    TSharedPtr<FInternetAddr> ToInternet(const FBCStunAddress& InAddress)
    {
        ISocketSubsystem* Subsystem = Sockets();
        if (!Subsystem) return nullptr;
        TSharedRef<FInternetAddr> Addr = Subsystem->CreateInternetAddr(FNetworkProtocolTypes::IPv4);
        const uint32 Ip = ((uint32)InAddress.Bytes[0] << 24) | ((uint32)InAddress.Bytes[1] << 16) | ((uint32)InAddress.Bytes[2] << 8) | InAddress.Bytes[3];
        Addr->SetIp(Ip);
        Addr->SetPort(InAddress.Port);
        return Addr;
    }

    bool RandomTransaction(uint8* OutTransaction)
    {
        for (int32 Offset = 0; Offset < FBCStunClient::TRANSACTION_LENGTH; Offset += 4)
        {
            TArray<uint8> Bytes;
            if (!FBCDirectPacket::RandomPrefix(Bytes)) return false;
            FMemory::Memcpy(OutTransaction + Offset, Bytes.GetData(), 4);
        }
        return true;
    }

    TArray<FBCStunAddress> Resolve(const FBCStunConfiguration& InConfiguration)
    {
        TArray<FBCStunAddress> Servers;
        ISocketSubsystem* Subsystem = Sockets();
        if (!Subsystem || !InConfiguration.Port || InConfiguration.Host.IsEmpty()) return Servers;

        const FAddressInfoResult Result = Subsystem->GetAddressInfo(*InConfiguration.Host, nullptr,
            EAddressInfoFlags::Default, FNetworkProtocolTypes::IPv4, ESocketType::SOCKTYPE_Datagram);
        if (Result.ReturnCode != SE_NO_ERROR) return Servers;
        for (const FAddressInfoResultData& Item : Result.Results)
        {
            if (Servers.Num() >= 2) break;
            if (Item.Address->GetProtocolType() != FNetworkProtocolTypes::IPv4) continue;
            FBCStunAddress Server = FromInternet(*Item.Address);
            Server.Port = InConfiguration.Port;
            if (Servers.Num() == 0 || FMemory::Memcmp(Server.Bytes, Servers[0].Bytes, 4) != 0) Servers.Add(Server);
        }
        return Servers;
    }

    struct FPending
    {
        uint8 Tx[FBCStunClient::TRANSACTION_LENGTH];
        int32 ServerIndex;
    };

    TArray<FBCStunAddress> Measure(const FBCUdpSocket& InSocket, const FBCStunConfiguration& InConfiguration,
        const TArray<FBCStunAddress>& InServers, int32 InFirstTimeout, int32 InAttempts, const std::atomic<bool>& InCancelled)
    {
        TArray<FBCStunAddress> Results;
        Results.SetNum(InServers.Num());
        TArray<FPending> Pending;
        TArray<uint8> Buffer;
        Buffer.SetNumZeroed(MAX_MESSAGE_SIZE + 1);
        int32 Answered = 0;

        // One socket for both servers, otherwise port differences cannot classify the NAT
        int32 Timeout = InFirstTimeout;
        for (int32 Attempt = 0; Attempt < InAttempts && Answered < InServers.Num() && !InCancelled; ++Attempt, Timeout *= 2)
        {
            bool bSent = false;
            for (int32 I = 0; I < InServers.Num(); ++I)
            {
                if (Results[I].Family || InCancelled) continue;
                FPending Request;
                Request.ServerIndex = I;
                if (!RandomTransaction(Request.Tx)) return Results;
                const TArray<uint8> Packet = FBCStunClient::BuildRequest(Request.Tx, InConfiguration.bHasToken ? &InConfiguration.Token : nullptr);
                if (Packet.Num() == 0) continue;
                if (InSocket.Send(Packet.GetData(), Packet.Num(), InServers[I]))
                {
                    Pending.Add(Request);
                    bSent = true;
                }
            }
            if (!bSent) continue;

            const int64 Deadline = FBCDirectClock::Now() + Timeout;
            while (Answered < InServers.Num() && !InCancelled)
            {
                const int64 Remaining = Deadline - FBCDirectClock::Now();
                if (Remaining <= 0) break;
                if (!InSocket.WaitForRead((int32)FMath::Min<int64>(Remaining, 100))) continue;

                FBCStunAddress From;
                const int32 Size = InSocket.Receive(Buffer.GetData(), Buffer.Num(), From);
                if (Size < HEADER_SIZE) continue;
                for (const FPending& Request : Pending)
                {
                    const FBCStunAddress& Server = InServers[Request.ServerIndex];
                    FBCStunAddress& Mapped = Results[Request.ServerIndex];
                    if (!Mapped.Family && FMemory::Memcmp(From.Bytes, Server.Bytes, 4) == 0 && From.Port == Server.Port &&
                        FBCStunClient::ParseResponse(Buffer.GetData(), Size, Request.Tx, Mapped))
                    {
                        ++Answered;
                        break;
                    }
                }
            }
        }
        return Results;
    }

    void AppendLocal(TArray<FBCStunAddress>& InOutFound, FBCStunAddress InAddress, uint16 InPort)
    {
        const uint8* Ip = InAddress.Bytes;
        if (Ip[0] == 0 || Ip[0] == 127 || (Ip[0] == 169 && Ip[1] == 254)) return;
        InAddress.Port = InPort;
        InOutFound.AddUnique(InAddress);
    }

    void GatherLocal(TArray<FBCStunAddress>& OutFound, uint16 InPort)
    {
        ISocketSubsystem* Subsystem = Sockets();
        if (!Subsystem) return;
        TArray<TSharedPtr<FInternetAddr>> Adapters;
        if (Subsystem->GetLocalAdapterAddresses(Adapters))
        {
            for (const TSharedPtr<FInternetAddr>& Adapter : Adapters)
            {
                if (OutFound.Num() >= 16) break;
                if (Adapter.IsValid() && Adapter->GetProtocolType() == FNetworkProtocolTypes::IPv4)
                    AppendLocal(OutFound, FromInternet(*Adapter), InPort);
            }
        }
        if (OutFound.Num() > 0) return;

        FOutputDeviceNull Quiet;
        bool bCanBindAll = false;
        TSharedRef<FInternetAddr> Host = Subsystem->GetLocalHostAddr(Quiet, bCanBindAll);
        if (Host->GetProtocolType() == FNetworkProtocolTypes::IPv4) AppendLocal(OutFound, FromInternet(*Host), InPort);
    }
}

bool FBCStunAddress::operator==(const FBCStunAddress& InOther) const
{
    return Family == InOther.Family && Port == InOther.Port && FMemory::Memcmp(Bytes, InOther.Bytes, sizeof(Bytes)) == 0;
}

// FBCUdpSocket

FBCUdpSocket::FBCUdpSocket()
{
    ISocketSubsystem* Subsystem = Sockets();
    if (!Subsystem) return;
    Socket = Subsystem->CreateSocket(NAME_DGram, TEXT("brainCloud direct connect"), FNetworkProtocolTypes::IPv4);
    if (!Socket) return;
    TSharedRef<FInternetAddr> Any = Subsystem->CreateInternetAddr(FNetworkProtocolTypes::IPv4);
    Any->SetAnyAddress();
    Any->SetPort(0);
    if (Socket->SetNonBlocking(true) && Socket->Bind(*Any))
    {
        BoundPort = (uint16)Socket->GetPortNo();
    }
}

FBCUdpSocket::~FBCUdpSocket()
{
    if (Socket)
    {
        Socket->Close();
        if (ISocketSubsystem* Subsystem = Sockets()) Subsystem->DestroySocket(Socket);
        Socket = nullptr;
    }
}

bool FBCUdpSocket::Send(const uint8* InBytes, int32 InSize, const FBCStunAddress& InDestination) const
{
    if (!IsValid() || InDestination.Family != 1 || InSize > MAX_MESSAGE_SIZE) return false;
    TSharedPtr<FInternetAddr> Destination = ToInternet(InDestination);
    int32 Sent = 0;
    return Destination.IsValid() && Socket->SendTo(InBytes, InSize, Sent, *Destination) && Sent == InSize;
}

int32 FBCUdpSocket::Receive(uint8* OutBytes, int32 InCapacity, FBCStunAddress& OutFrom) const
{
    ISocketSubsystem* Subsystem = Sockets();
    if (!IsValid() || !Subsystem) return 0;
    TSharedRef<FInternetAddr> From = Subsystem->CreateInternetAddr(FNetworkProtocolTypes::IPv4);
    int32 Read = 0;
    if (!Socket->RecvFrom(OutBytes, FMath::Min(InCapacity, MAX_MESSAGE_SIZE), Read, *From))
    {
        // Windows reports an ICMP port unreachable from an earlier send as a failed receive
        return Subsystem->GetLastErrorCode() == SE_EWOULDBLOCK ? 0 : -1;
    }
    if (Read <= 0 || From->GetProtocolType() != FNetworkProtocolTypes::IPv4) return -1;
    OutFrom = FromInternet(*From);
    return Read;
}

bool FBCUdpSocket::WaitForRead(int32 InMs) const
{
    return IsValid() && Socket->Wait(ESocketWaitConditions::WaitForRead, FTimespan::FromMilliseconds(InMs));
}

FBCStunCandidates FBCUdpSocket::Gather(const FBCStunConfiguration& InConfiguration, bool bInIncludeLocal, const std::atomic<bool>& InCancelled) const
{
    FBCStunCandidates Candidates;
    if (!IsValid() || InCancelled) return Candidates;
    TArray<FBCStunAddress> Servers = Resolve(InConfiguration);
    if (Servers.Num() > 1) Servers.SetNum(1);
    const TArray<FBCStunAddress> Mapped = Measure(*this, InConfiguration, Servers, 300, 2, InCancelled);
    if (Mapped.Num() > 0) Candidates.Mapped = Mapped[0];
    if (bInIncludeLocal && !InCancelled) GatherLocal(Candidates.Local, GetPort());
    return Candidates;
}

// FBCStunReport

TSharedRef<FJsonObject> FBCStunReport::ToNatInfo() const
{
    TSharedRef<FJsonObject> Info = MakeShared<FJsonObject>();
    Info->SetNumberField(TEXT("v"), 1);
    Info->SetStringField(TEXT("mapping"), Mapping);
    Info->SetBoolField(TEXT("udp"), bUdp);
    TArray<TSharedPtr<FJsonValue>> Crypto;
    for (const FString& Cipher : FBCDirectPacket::SupportedCiphers()) Crypto.Add(MakeShared<FJsonValueString>(Cipher));
    Info->SetArrayField(TEXT("crypto"), Crypto);
    return Info;
}

// FBCStunClient

bool FBCStunClient::SupportsUdp()
{
    return FBCDirectPacket::HasSecureRandom() && Sockets() != nullptr;
}

bool FBCStunClient::DecodeBase64(const FString& InText, TArray<uint8>& OutDecoded, int32 InLimit)
{
    static const TCHAR* Alphabet = TEXT("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/");
    TArray<uint8> Output;
    uint32 Bits = 0;
    uint32 Digits = 0;
    uint32 Padding = 0;
    for (const TCHAR C : InText)
    {
        if (C == ' ' || C == '\t' || C == '\r' || C == '\n') continue;
        if (C == '=')
        {
            if (++Padding > 2) return false;
            continue;
        }
        const TCHAR* Found = FCString::Strchr(Alphabet, C);
        if (Padding || !Found || C == 0) return false;
        Bits = (Bits << 6) | (uint32)(Found - Alphabet);
        ++Digits;
        if (Digits % 4 != 1) Output.Add((uint8)(Bits >> ((Digits * 6) % 8)));
        if (Output.Num() > InLimit) return false;
    }
    if ((Digits + Padding) % 4 != 0 || Digits % 4 == 1) return false;
    OutDecoded = MoveTemp(Output);
    return true;
}

FBCStunConfiguration FBCStunClient::ReadConfiguration(const TSharedPtr<FJsonObject>& InStun)
{
    FBCStunConfiguration Result;
    if (!InStun.IsValid()) return Result;
    const FString Host = BCDirectJson::String(InStun, TEXT("host"));
    const int32 Port = BCDirectJson::Int(InStun, TEXT("port"), 0);
    if (InStun->HasTypedField<EJson::String>(TEXT("host")) && Port > 0 && Port <= 65535)
    {
        Result.Host = Host;
        Result.Port = (uint16)Port;
        if (InStun->HasTypedField<EJson::String>(TEXT("token")))
            Result.bHasToken = DecodeBase64(InStun->GetStringField(TEXT("token")), Result.Token, MAX_MESSAGE_SIZE - HEADER_SIZE - 4);
    }
    return Result;
}

TArray<uint8> FBCStunClient::BuildRequest(const uint8* InTransaction, const TArray<uint8>* InToken)
{
    if (InToken && InToken->Num() > MAX_MESSAGE_SIZE - HEADER_SIZE - 4) return TArray<uint8>();
    const int32 Body = InToken ? (4 + ((InToken->Num() + 3) & ~3)) : 0;
    TArray<uint8> Message;
    Message.SetNumZeroed(HEADER_SIZE + Body);
    Write16(Message.GetData(), 0x0001);
    Write16(Message.GetData() + 2, (uint16)Body);
    Write16(Message.GetData() + 4, (uint16)(COOKIE >> 16));
    Write16(Message.GetData() + 6, (uint16)(COOKIE & 0xffff));
    FMemory::Memcpy(Message.GetData() + 8, InTransaction, TRANSACTION_LENGTH);
    if (InToken)
    {
        Write16(Message.GetData() + 20, 0xBC01);
        Write16(Message.GetData() + 22, (uint16)InToken->Num());
        if (InToken->Num() > 0) FMemory::Memcpy(Message.GetData() + 24, InToken->GetData(), InToken->Num());
    }
    return Message;
}

uint32 FBCStunClient::Fingerprint(const uint8* InBytes, int32 InSize)
{
    uint32 Crc = 0xffffffff;
    for (int32 I = 0; I < InSize; ++I)
    {
        Crc ^= InBytes[I];
        for (int32 Bit = 0; Bit < 8; ++Bit) Crc = (Crc >> 1) ^ ((Crc & 1) ? 0xedb88320 : 0);
    }
    return ~Crc ^ 0x5354554e;
}

bool FBCStunClient::ParseResponse(const uint8* InDatagram, int32 InSize, const uint8* InTransaction, FBCStunAddress& OutMapped)
{
    if (!InDatagram || InSize < HEADER_SIZE || InSize > MAX_MESSAGE_SIZE || InSize % 4 ||
        Read16(InDatagram) != 0x0101 || Read16(InDatagram + 2) != InSize - HEADER_SIZE ||
        Read32(InDatagram + 4) != COOKIE || FMemory::Memcmp(InTransaction, InDatagram + 8, TRANSACTION_LENGTH) != 0)
        return false;

    FBCStunAddress Address;
    for (int32 Pos = HEADER_SIZE; Pos < InSize;)
    {
        const uint16 Type = Read16(InDatagram + Pos);
        const int32 Length = Read16(InDatagram + Pos + 2);
        const int32 Start = Pos + 4;
        const int32 End = Start + ((Length + 3) & ~3);
        if (End > InSize) return false;

        const uint8* Value = InDatagram + Start;
        if (Type == 0x0020)
        {
            if (Length < 4) return false;
            const uint8 Family = Value[1];
            const int32 IpSize = Family == 1 ? 4 : Family == 2 ? 16 : 0;
            if (IpSize == 0 || Length != IpSize + 4 || Address.Family) return false;
            Address.Family = Family;
            Address.Port = Read16(Value + 2) ^ (uint16)(COOKIE >> 16);
            for (int32 I = 0; I < IpSize; ++I) Address.Bytes[I] = Value[4 + I] ^ InDatagram[4 + I];
        }
        else if (Type == 0x8028)
        {
            if (Length != 4 || End != InSize || Read32(Value) != Fingerprint(InDatagram, Pos)) return false;
        }
        Pos = End;
    }
    if (!Address.Family) return false;
    OutMapped = Address;
    return true;
}

FBCStunReport FBCStunClient::Summarize(const TArray<FBCStunAddress>& InMapped)
{
    FBCStunReport Report;
    const FBCStunAddress* First = nullptr;
    for (const FBCStunAddress& Endpoint : InMapped)
    {
        if (!Endpoint.Family) continue;
        if (!First)
        {
            First = &Endpoint;
            Report.bUdp = true;
        }
        else if (Endpoint != *First)
        {
            Report.Mapping = TEXT("apdm");
            return Report;
        }
        else
        {
            Report.Mapping = TEXT("eim");
        }
    }
    return Report;
}

FBCStunAddress FBCStunClient::ParseIPv4(const FString& InIp, uint16 InPort)
{
    FBCStunAddress Result;
    TArray<FString> Parts;
    if (!InPort || InIp.ParseIntoArray(Parts, TEXT("."), false) != 4) return Result;
    for (int32 I = 0; I < 4; ++I)
    {
        const FString& Part = Parts[I];
        if (Part.IsEmpty() || Part.Len() > 3) return FBCStunAddress();
        for (const TCHAR C : Part) if (!FChar::IsDigit(C)) return FBCStunAddress();
        const int32 Octet = FCString::Atoi(*Part);
        if (Octet > 255) return FBCStunAddress();
        Result.Bytes[I] = (uint8)Octet;
    }
    Result.Family = 1;
    Result.Port = InPort;
    return Result;
}

FString FBCStunClient::FormatIPv4(const FBCStunAddress& InAddress)
{
    return FString::Printf(TEXT("%u.%u.%u.%u"), InAddress.Bytes[0], InAddress.Bytes[1], InAddress.Bytes[2], InAddress.Bytes[3]);
}

TSharedPtr<FBCStunProbe, ESPMode::ThreadSafe> FBCStunClient::StartProbe(const FBCStunConfiguration& InConfiguration)
{
    TSharedPtr<FBCStunProbe, ESPMode::ThreadSafe> Probe = MakeShared<FBCStunProbe, ESPMode::ThreadSafe>();
    if (!SupportsUdp())
    {
        Probe->bFinished = true;
        return Probe;
    }
    // DNS may finish after disconnect; the worker only touches the probe it shares
    Async(EAsyncExecution::Thread, [InConfiguration, Probe]()
    {
        FBCUdpSocket Socket;
        if (!Probe->bCancelled && Socket.IsValid())
            Probe->Report = Summarize(Measure(Socket, InConfiguration, Resolve(InConfiguration), 400, 3, Probe->bCancelled));
        Probe->bFinished = true;
    });
    return Probe;
}
