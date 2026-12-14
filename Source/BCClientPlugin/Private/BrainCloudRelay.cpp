// Copyright 2026 bitHeads, Inc. All Rights Reserved.

#include "BrainCloudRelay.h"
#include "BCClientPluginPrivatePCH.h"
#include "BrainCloudClient.h"
#include "BrainCloudRelayComms.h"
#include "BrainCloudRTTComms.h"
#include "IRelayConnectCallback.h"
#include "ReasonCodes.h"
#include "Direct/BCDirectStatus.h"

namespace
{
    const TCHAR *ROOM_READY_ERROR_PREFIX = TEXT("Relay: cannot connect from ROOM_READY: ");
    const TCHAR *ROOM_READY_NOT_AN_OBJECT = TEXT("no ROOM_READY event was given, or it is not a JSON object");
    const TCHAR *ROOM_READY_WRONG_EVENT = TEXT("expected a ROOM_READY event, not ");
    const TCHAR *ROOM_READY_NO_CONNECT_DATA = TEXT("the event has no connectData");
    const TCHAR *ROOM_READY_NO_ADDRESS = TEXT("connectData has no address or ports");
    const TCHAR *ROOM_READY_NO_SECURE_WEBSOCKET = TEXT("a secure WebSocket was asked for, but this server offers none (secure relay connections are not enabled for this app, or not available from this host)");
    const TCHAR *ROOM_READY_BAD_TYPE = TEXT("the preferred connection type must be WEBSOCKET, TCP or UDP, not ");
    const TCHAR *ROOM_READY_NO_PASSCODE = TEXT("the event has no passcode");
    const TCHAR *ROOM_READY_NO_LOBBY_ID = TEXT("the event has no lobbyId");

    bool tryPort(const TSharedPtr<FJsonObject> &in_ports, const TCHAR *in_key, int32 &out_port)
    {
        out_port = 0;
        const TSharedPtr<FJsonValue> value = in_ports.IsValid() ? in_ports->TryGetField(in_key) : nullptr;
        if (!value.IsValid()) return false;
        double number = 0;
        if (value->Type == EJson::Number)
        {
            number = value->AsNumber();
        }
        else if (value->Type == EJson::String)
        {
            const FString text = value->AsString();
            if (text.IsEmpty() || !text.IsNumeric()) return false;
            number = FCString::Atod(*text);
        }
        else
        {
            return false;
        }
        if (number != FMath::FloorToDouble(number) || number <= 0 || number > 65535) return false;
        out_port = (int32)number;
        return true;
    }

    FString typeName(BCRelayConnectionType in_type)
    {
        return StaticEnum<BCRelayConnectionType>()->GetNameStringByValue((int64)in_type);
    }

    // Empty when the event is usable, else why not
    FString resolveRoomReady(BCRelayConnectionType in_preferredType, bool in_useSsl, const TSharedPtr<FJsonObject> &in_roomReady,
        BCRelayConnectionType &out_connectionType, FBCRelayConnectOptions &out_options)
    {
        out_connectionType = in_preferredType;
        out_options = FBCRelayConnectOptions();
        if (!in_roomReady.IsValid()) return ROOM_READY_NOT_AN_OBJECT;

        if (in_roomReady->HasTypedField<EJson::String>(TEXT("operation")))
        {
            const FString operation = in_roomReady->GetStringField(TEXT("operation"));
            if (operation != TEXT("ROOM_READY")) return ROOM_READY_WRONG_EVENT + operation;
        }
        TSharedPtr<FJsonObject> data = BCDirectJson::Object(in_roomReady, TEXT("data"));
        if (!data.IsValid()) data = in_roomReady;

        const TSharedPtr<FJsonObject> connectData = BCDirectJson::Object(data, TEXT("connectData"));
        if (!connectData.IsValid()) return ROOM_READY_NO_CONNECT_DATA;
        if (BCDirectJson::String(connectData, TEXT("type")) == TEXT("direct"))
        {
            // Peer to peer: no server, address or passcode, only the lobby id
            out_connectionType = BCRelayConnectionType::DIRECT;
            out_options.lobbyId = BCDirectJson::String(data, TEXT("lobbyId"));
            if (out_options.lobbyId.IsEmpty()) return ROOM_READY_NO_LOBBY_ID;
            return FString();
        }

        const FString address = BCDirectJson::String(connectData, TEXT("address"));
        const FString secureUrl = BCDirectJson::String(connectData, TEXT("secureUrl"));
        TSharedPtr<FJsonObject> ports = BCDirectJson::Object(connectData, TEXT("ports"));
        const bool wantsWss = in_useSsl && in_preferredType == BCRelayConnectionType::WEBSOCKET;
        if (address.IsEmpty() || !ports.IsValid())
        {
            // WSS only needs secureUrl; the server may omit address/ports
            if (!wantsWss || secureUrl.IsEmpty()) return ROOM_READY_NO_ADDRESS;
            ports = MakeShared<FJsonObject>();
        }

        int32 port = 0;
        if (tryPort(ports, TEXT("gamelift"), port) || tryPort(ports, TEXT("i3d"), port))
        {
            // These hosts offer the relay on one port, over WebSocket without SSL
            if (in_useSsl) return ROOM_READY_NO_SECURE_WEBSOCKET;
            out_connectionType = BCRelayConnectionType::WEBSOCKET;
            out_options.host = address;
            out_options.port = port;
        }
        else if (wantsWss)
        {
            // A complete wss:// URL, used as given with port 0
            if (!secureUrl.StartsWith(TEXT("wss://")) || secureUrl.Len() == 6) return ROOM_READY_NO_SECURE_WEBSOCKET;
            out_options.host = secureUrl;
            out_options.port = 0;
            out_options.ssl = true;
        }
        else
        {
            const TCHAR *key = nullptr;
            switch (in_preferredType)
            {
            case BCRelayConnectionType::WEBSOCKET: key = TEXT("ws"); break;
            case BCRelayConnectionType::TCP: key = TEXT("tcp"); break;
            case BCRelayConnectionType::UDP: key = TEXT("udp"); break;
            default: return ROOM_READY_BAD_TYPE + typeName(in_preferredType);
            }
            if (!tryPort(ports, key, port))
            {
                TArray<FString> offered;
                ports->Values.GetKeys(offered);
                return FString::Printf(TEXT("the server offers no %s port (it offers %s)"), key, *FString::Join(offered, TEXT(", ")));
            }
            out_options.host = address;
            out_options.port = port;
        }

        out_options.passcode = BCDirectJson::String(data, TEXT("passcode"));
        out_options.lobbyId = BCDirectJson::String(data, TEXT("lobbyId"));
        // The relay checks both when it accepts the connection
        if (out_options.passcode.IsEmpty()) return ROOM_READY_NO_PASSCODE;
        if (out_options.lobbyId.IsEmpty()) return ROOM_READY_NO_LOBBY_ID;
        return FString();
    }
}

BrainCloudRelay::BrainCloudRelay(BrainCloudClient *in_client, BrainCloudRelayComms *in_comms)
	: _client(in_client)
	, _relayComms(in_comms)
{
}

void BrainCloudRelay::connect(BCRelayConnectionType in_connectionType, const FString &host, int port, const FString &passcode, const FString &lobbyId, IRelayConnectCallback *in_callback)
{
    _relayComms->connect(in_connectionType, host, port, passcode, lobbyId, in_callback);
}

void BrainCloudRelay::connectFromRoomReady(BCRelayConnectionType in_preferredType, bool in_useSsl, const FString &in_roomReadyJson, IRelayConnectCallback *in_callback)
{
    connectFromRoomReady(in_preferredType, in_useSsl, BCDirectJson::Read(in_roomReadyJson), in_callback);
}

void BrainCloudRelay::connectFromRoomReady(BCRelayConnectionType in_preferredType, bool in_useSsl, const TSharedPtr<FJsonObject> &in_roomReady, IRelayConnectCallback *in_callback)
{
    BCRelayConnectionType type;
    FBCRelayConnectOptions options;
    FString error;
    if (tryGetConnectOptionsFromRoomReady(in_preferredType, in_useSsl, in_roomReady, type, options, error))
    {
        connect(type, options.host, options.port, options.passcode, options.lobbyId, in_callback);
        return;
    }
    if (_client->isLoggingEnabled())
    {
        UE_LOG(LogBrainCloudRelayComms, Log, TEXT("%s%s"), ROOM_READY_ERROR_PREFIX, *error);
    }
    // Same status, reason and shape as the relay's own client-side errors
    TSharedRef<FJsonObject> reply = MakeShared<FJsonObject>();
    reply->SetNumberField(TEXT("status"), 403);
    reply->SetNumberField(TEXT("reason_code"), ReasonCodes::RS_CLIENT_ERROR);
    reply->SetStringField(TEXT("status_message"), ROOM_READY_ERROR_PREFIX + error);
    reply->SetStringField(TEXT("severity"), TEXT("ERROR"));
    // Queued, so a Blueprint node has bound its delegates before it fires
    _relayComms->failConnect(in_callback, BCDirectJson::Write(reply));
}

bool BrainCloudRelay::tryGetConnectOptionsFromRoomReady(BCRelayConnectionType in_preferredType, bool in_useSsl, const FString &in_roomReadyJson,
    BCRelayConnectionType &out_connectionType, FBCRelayConnectOptions &out_options, FString &out_error) const
{
    return tryGetConnectOptionsFromRoomReady(in_preferredType, in_useSsl, BCDirectJson::Read(in_roomReadyJson), out_connectionType, out_options, out_error);
}

bool BrainCloudRelay::tryGetConnectOptionsFromRoomReady(BCRelayConnectionType in_preferredType, bool in_useSsl, const TSharedPtr<FJsonObject> &in_roomReady,
    BCRelayConnectionType &out_connectionType, FBCRelayConnectOptions &out_options, FString &out_error) const
{
    out_error = resolveRoomReady(in_preferredType, in_useSsl, in_roomReady, out_connectionType, out_options);
    return out_error.IsEmpty();
}

void BrainCloudRelay::disconnect()
{
    _relayComms->disconnect();
}

void BrainCloudRelay::enableDirectConnect(bool in_enable)
{
    _client->getRTTComms()->enableDirectConnect(in_enable);
}

bool BrainCloudRelay::isDirectConnectEnabled() const
{
    return _client->getRTTComms()->isDirectConnectEnabled();
}

void BrainCloudRelay::setDirectConnectLocalAddresses(bool in_include)
{
    _client->getRTTComms()->setDirectConnectLocalAddresses(in_include);
}

bool BrainCloudRelay::getDirectConnectLocalAddresses() const
{
    return _client->getRTTComms()->getDirectConnectLocalAddresses();
}

bool BrainCloudRelay::resumeDirect()
{
    return _relayComms->resumeDirect();
}

void BrainCloudRelay::enableDirectStatus(bool in_enable)
{
    _relayComms->enableDirectStatus(in_enable);
}

bool BrainCloudRelay::isDirectStatusEnabled() const
{
    return _relayComms->isDirectStatusEnabled();
}

bool BrainCloudRelay::isDirect() const
{
    return isConnected() && getConnectionType() == BCRelayConnectionType::DIRECT;
}

BCRelayConnectionType BrainCloudRelay::getConnectionType() const
{
    return _relayComms->getConnectionType();
}

void BrainCloudRelay::endMatch(FString jsonPayload)
{
	_relayComms->endMatch(jsonPayload);
}

bool BrainCloudRelay::isConnected() const
{
    return _relayComms->isConnected();
}

int BrainCloudRelay::getPing() const
{
    return _relayComms->getPing();
}

const FString &BrainCloudRelay::getOwnerProfileId() const
{
	return _relayComms->getOwnerProfileId();
}

const FString &BrainCloudRelay::getOwnerCxId() const
{
	return _relayComms->getOwnerCxId();
}

const FString &BrainCloudRelay::getProfileIdForNetId(int in_netId) const
{
	return _relayComms->getProfileIdForNetId(in_netId);
}

int BrainCloudRelay::getNetIdForProfileId(const FString &in_profileId) const
{
	return _relayComms->getNetIdForProfileId(in_profileId);
}

const FString &BrainCloudRelay::getCxIdForNetId(int in_netId) const
{
	return _relayComms->getCxIdForNetId(in_netId);
}

int BrainCloudRelay::getNetIdForCxId(const FString &in_cxId) const
{
	return _relayComms->getNetIdForCxId(in_cxId);
}

void BrainCloudRelay::registerRelayCallback(IRelayCallback *callback)
{
    _relayComms->registerRelayCallback(callback);
}

void BrainCloudRelay::registerRelayCallback(UBCBlueprintRelayCallProxyBase *callback)
{
    _relayComms->registerRelayCallback(callback);
}

void BrainCloudRelay::deregisterRelayCallback()
{
    _relayComms->deregisterRelayCallback();
}

void BrainCloudRelay::registerSystemCallback(IRelaySystemCallback *callback)
{
    _relayComms->registerSystemCallback(callback);
}

void BrainCloudRelay::registerSystemCallback(UBCBlueprintRelaySystemCallProxyBase *callback)
{
    _relayComms->registerSystemCallback(callback);
}

void BrainCloudRelay::deregisterSystemCallback()
{
    _relayComms->deregisterSystemCallback();
}

void BrainCloudRelay::send(const TArray<uint8> &in_data, uint64 toNetId, bool in_reliable, bool in_ordered, BCRelayChannel in_channel)
{
	if (toNetId == BrainCloudRelay::TO_ALL_PLAYERS)
	{
		sendToAll(in_data, in_reliable, in_ordered, in_channel);
	}
	else if (toNetId < 40)
	{
		uint64 playerMask = (uint64)1 << toNetId;
    	_relayComms->send(in_data, playerMask, in_reliable, in_ordered, in_channel);
	}
}

void BrainCloudRelay::sendToPlayers(const TArray<uint8> &in_data, uint64 in_playerMask, bool in_reliable, bool in_ordered, BCRelayChannel in_channel)
{
    _relayComms->send(in_data, in_playerMask, in_reliable, in_ordered, in_channel);
}

void BrainCloudRelay::sendToAll(const TArray<uint8> &in_data, bool in_reliable, bool in_ordered, BCRelayChannel in_channel)
{
	const auto& myProfileId = _client->getAuthenticationService()->getProfileId();
	auto myNetId = _relayComms->getNetIdForProfileId(myProfileId);

	const uint64 myBit = myNetId >= 0 && myNetId < 40 ? (uint64)1 << (uint64)myNetId : 0;
	uint64 myInvertedBits = ~myBit;
	uint64 playerMask = BrainCloudRelay::TO_ALL_PLAYERS & myInvertedBits;
    _relayComms->send(in_data, playerMask, in_reliable, in_ordered, in_channel);
}
