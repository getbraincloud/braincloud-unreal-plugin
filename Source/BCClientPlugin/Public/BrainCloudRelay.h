// Copyright 2026 bitHeads, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"

enum class BCRelayConnectionType : uint8;
struct FBCRelayConnectOptions;
enum class BCRelayChannel : uint8;
class BrainCloudClient;
class BrainCloudRelayComms;
class UBCBlueprintRelayConnectCallProxyBase;
class UBCBlueprintRelayCallProxyBase;
class UBCBlueprintRelaySystemCallProxyBase;
class IRelayConnectCallback;
class IRelayCallback;
class IRelaySystemCallback;
class IServerCallback;

class BCCLIENTPLUGIN_API BrainCloudRelay
{
public:
    static const uint64 TO_ALL_PLAYERS = 0x000000FFFFFFFFFF;

    BrainCloudRelay(BrainCloudClient *in_client, BrainCloudRelayComms *in_comms);

    /**
     * Start a connection, based on connection type to
     * brainClouds Relay Servers. Connect options come in
     * from ROOM_ASSIGNED lobby callback.
     *
     * @param connectionType The connection type. WEBSOCKET, TCP, UDP
     * @param options {
     *   ssl: false,
     *   host: "168.0.1.192"
     *   port: 9000,
     *   passcode: "somePasscode",
     *   lobbyId: "55555:v5v:001"
     * }
     * @param callback The method to be invoked when the server response is received
     *
     * @note SSL option will only work with WEBSOCKET connetion type.
     */
    void connect(BCRelayConnectionType in_connectionType, const FString &host, int port, const FString &passcode, const FString &lobbyId, IRelayConnectCallback *in_callback);

    /**
     * Connects with what a ROOM_READY event offers: the direct mesh when the lobby paired its members,
     * else the relay. For a relay, uses the preferred transport where the server offers a choice,
     * secureUrl for a secure WebSocket, and WebSocket on GameLift and i3D. An unusable event fails
     * with status 403 and reason code RS_CLIENT_ERROR.
     *
     * @param in_preferredType WEBSOCKET, TCP or UDP, where the server offers a choice.
     * @param in_useSsl Use a secure WebSocket (wss) when connecting over WebSocket.
     * @param in_roomReadyJson The ROOM_READY event as the lobby callback received it, or its data object.
     * @param in_callback As for connect; also told when the event is unusable.
     */
    void connectFromRoomReady(BCRelayConnectionType in_preferredType, bool in_useSsl, const FString &in_roomReadyJson, IRelayConnectCallback *in_callback);
    void connectFromRoomReady(BCRelayConnectionType in_preferredType, bool in_useSsl, const TSharedPtr<FJsonObject> &in_roomReady, IRelayConnectCallback *in_callback);

    /**
     * What connectFromRoomReady would connect with, without connecting. Same rules as connectFromRoomReady.
     *
     * @param out_connectionType The transport to pass to connect.
     * @param out_options The options to pass to connect.
     * @param out_error Why the event is unusable, or empty.
     * @return True when the event is usable.
     */
    bool tryGetConnectOptionsFromRoomReady(BCRelayConnectionType in_preferredType, bool in_useSsl, const FString &in_roomReadyJson,
        BCRelayConnectionType &out_connectionType, FBCRelayConnectOptions &out_options, FString &out_error) const;
    bool tryGetConnectOptionsFromRoomReady(BCRelayConnectionType in_preferredType, bool in_useSsl, const TSharedPtr<FJsonObject> &in_roomReady,
        BCRelayConnectionType &out_connectionType, FBCRelayConnectOptions &out_options, FString &out_error) const;

    /**
     * Disconnects from the relay server
     */
    void disconnect();

    /**
     * Opts this player in to direct connect: players in a small relay lobby connect peer to peer
     * instead of through a relay server. Off by default.
     *
     * Lasts through RTT reconnects and logins until the client is initialized again. While on, each
     * RTT connect tests the network and reports it; a lobby tries direct connect only if every member
     * is reachable. Direct connect shares IP addresses within the lobby. Turning it off withdraws the
     * report, so the relay is used.
     */
    void enableDirectConnect(bool in_enable);
    bool isDirectConnectEnabled() const;

    /**
     * Whether direct connect offers this player's local-network addresses, so two players behind the
     * same router can connect. On by default except on iOS, where it may prompt for local network access.
     */
    void setDirectConnectLocalAddresses(bool in_include);
    bool getDirectConnectLocalAddresses() const;

    /**
     * Retries peers lost to silence with this match's keys and addresses. Peers that left aren't
     * retried. False outside a running direct match. A player that left mid-match can instead
     * connect DIRECT to the same lobby within 60 seconds, unless the match ended.
     */
    bool resumeDirect();

    /**
     * Sends DIRECT_STATUS to the system callback: direct connect progress, for a loading screen or HUD. Off by default.
     */
    void enableDirectStatus(bool in_enable);
    bool isDirectStatusEnabled() const;

    /** True while connected over the direct mesh. */
    bool isDirect() const;

    /** The current transport, or INVALID when not connected. */
    BCRelayConnectionType getConnectionType() const;

    /**
     * Terminate the match instance by the owner.
     * @param json Payload data sent in JSON format. It will be relayed to other connnected players
     */
    void endMatch(FString jsonPayload);

    /**
     * Returns whether or not we have a successful connection with
     * the relay server.
     */
    bool isConnected() const;

    /**
     * Get the current ping for our user.
     * Note: Pings are not distributed among other members. Your game will
     * have to bundle it inside a packet and distribute to other peers.
     */
    int getPing() const;

    /**
     * Get the lobby's owner profile Id.
     */
    const FString &getOwnerProfileId() const;

    /**
     * Get the lobby's owner Connection Id.
     */
    const FString &getOwnerCxId() const;

    /**
     * Returns the profileId associated with a netId.
     */
    const FString &getProfileIdForNetId(int in_netId) const;

    /**
     * Returns the netId associated with a profileId.
     */
    int getNetIdForProfileId(const FString &in_profileId) const;

    /**
     * Returns the connection Id associated with a netId.
     */
    const FString &getCxIdForNetId(int in_netId) const;

    /**
     * Returns the netId associated with a connection Id.
     */
    int getNetIdForCxId(const FString &in_cxId) const;

    /**
     * Register callback for relay messages coming from peers.
     *
     * @param callback Called whenever a relay message was received.
     */
    void registerRelayCallback(IRelayCallback *in_callback);
    void registerRelayCallback(UBCBlueprintRelayCallProxyBase *in_callback);
    void deregisterRelayCallback();

    /**
     * Register callback for RelayServer system messages.
     *
     * @param callback Called whenever a system message was received. function(json)
     *
     * # CONNECT
     * Received when a new member connects to the server.
     * {
     *   op: "CONNECT",
     *   profileId: "...",
     *   ownerId: "...",
     *   netId: #
     * }
     *
     * # NET_ID
     * Receive the Net Id assossiated with a profile Id. This is
     * sent for each already connected members once you
     * successfully connected.
     * {
     *   op: "NET_ID",
     *   profileId: "...",
     *   netId: #
     * }
     *
     * # DISCONNECT
     * Received when a member disconnects from the server.
     * {
     *   op: "DISCONNECT",
     *   profileId: "..."
     * }
     *
     * # MIGRATE_OWNER
     * If the owner left or never connected in a timely manner,
     * the relay-server will migrate the role to the next member
     * with the best ping. If no one else is currently connected
     * yet, it will be transferred to the next member in the
     * lobby members' list. This last scenario can only occur if
     * the owner connected first, then quickly disconnected.
     * Leaving only unconnected lobby members.
     * {
     *   op: "MIGRATE_OWNER",
     *   profileId: "..."
     * }
     *
     * # DIRECT_STATUS
     * Direct connect progress, only with enableDirectStatus on. Sent on register, on change, and
     * each second while timers move. No addresses.
     * stage: None, Gathering, Punching, Reached (waiting for ROOM_READY), Failed (relay used), Connected.
     * peers[].state: punching, reached; then waiting, connected, quiet (2s+ silent), left, lost.
     * Unknown or inapplicable timings are -1.
     * {
     *   op: "DIRECT_STATUS",
     *   enabled: true,
     *   networkTest: "Accepted",
     *   natMapping: "eim",
     *   udp: true,
     *   stage: "Punching",
     *   lobbyId: "...",
     *   msLeft: #,
     *   lastEvent: "reached net id 1, round trip 12 ms",
     *   peers: [ { cxId: "...", profileId: "...", netId: #, state: "reached", rttMs: #, silentMs: # } ]
     * }
     */
    void registerSystemCallback(IRelaySystemCallback *in_callback);
    void registerSystemCallback(UBCBlueprintRelaySystemCallProxyBase *in_callback);
    void deregisterSystemCallback();

    /**
     * Send a packet to peer(s)
     *
     * @param data Byte array for the data to send
     * @param size Size of data in bytes
     * @param toNetId The net id to send to, TO_ALL_PLAYERS to relay to all.
     * @param reliable Send this reliable or not.
     * @param ordered Receive this ordered or not.
     * @param channel One of: (CHANNEL_HIGH_PRIORITY_1, CHANNEL_HIGH_PRIORITY_2, CHANNEL_NORMAL_PRIORITY, CHANNEL_LOW_PRIORITY)
     */
    void send(const TArray<uint8> &in_data, uint64 toNetId, bool in_reliable, bool in_ordered, BCRelayChannel in_channel);

    /**
     * Send a packet to any players by using a mask
     *
     * @param data Byte array for the data to send
     * @param size Size of data in bytes
     * @param playerMask Mask of the players to send to. 0001 = netId 0, 0010 = netId 1, etc. If you pass ALL_PLAYER_MASK you will be included and you will get an echo for your message. Use sendToAll instead, you will be filtered out. You can manually filter out by : ALL_PLAYER_MASK &= ~(1 << myNetId)
     * @param reliable Send this reliable or not.
     * @param ordered Receive this ordered or not.
     * @param channel One of: (CHANNEL_HIGH_PRIORITY_1, CHANNEL_HIGH_PRIORITY_2, CHANNEL_NORMAL_PRIORITY, CHANNEL_LOW_PRIORITY)
     */
    void sendToPlayers(const TArray<uint8> &in_data, uint64 in_playerMask, bool in_reliable, bool in_ordered, BCRelayChannel in_channel);

    /**
     * Send a packet to all except yourself
     *
     * @param data Byte array for the data to send
     * @param size Size of data in bytes
     * @param reliable Send this reliable or not.
     * @param ordered Receive this ordered or not.
     * @param channel One of: (CHANNEL_HIGH_PRIORITY_1, CHANNEL_HIGH_PRIORITY_2, CHANNEL_NORMAL_PRIORITY, CHANNEL_LOW_PRIORITY)
     */
    void sendToAll(const TArray<uint8> &in_data, bool in_reliable, bool in_ordered, BCRelayChannel in_channel);

private:
    BrainCloudClient *_client = nullptr;
    BrainCloudRelayComms *_relayComms = nullptr;
};
