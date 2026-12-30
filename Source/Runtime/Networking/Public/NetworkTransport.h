#pragma once

#include "CoreMinimal.h"
#include "NetworkProtocol.h"

enum class ENetEventKind : uint8
{
    Connected = 0,
    Disconnected,
    PacketReceived
};

struct FNetEvent
{
    ENetEventKind Kind = ENetEventKind::Connected;
    uint32 PeerId = 0;
    TArray<uint8> Bytes;
};

// Transport abstraction (ENet reliable UDP default; WebSocket ready).
class INetworkTransport
{
public:
    virtual ~INetworkTransport() = default;
    virtual bool Initialize() = 0;
    virtual void Shutdown() = 0;
    virtual bool StartServer(uint16 Port, uint32 MaxClients = 16) = 0;
    virtual bool ConnectClient(const FString& Host, uint16 Port) = 0;
    virtual bool SendPacket(uint32 PeerId, const uint8* Data, size_t Size, bool bReliable = true) = 0;
    virtual void BroadcastPacket(const uint8* Data, size_t Size, bool bReliable = true) = 0;
    virtual void PollEvents(TArray<FNetEvent>& OutEvents, uint32 TimeoutMs = 0) = 0;
    virtual void DisconnectPeer(uint32 PeerId) = 0;
};

class FENetTransport final : public INetworkTransport
{
public:
    FENetTransport();
    ~FENetTransport() override;

    bool Initialize() override;
    void Shutdown() override;
    bool StartServer(uint16 Port, uint32 MaxClients = 16) override;
    bool ConnectClient(const FString& Host, uint16 Port) override;
    bool SendPacket(uint32 PeerId, const uint8* Data, size_t Size, bool bReliable = true) override;
    void BroadcastPacket(const uint8* Data, size_t Size, bool bReliable = true) override;
    void PollEvents(TArray<FNetEvent>& OutEvents, uint32 TimeoutMs = 0) override;
    void DisconnectPeer(uint32 PeerId) override;

    bool IsServer() const { return bIsServer; }
    bool IsConnected() const;

private:
    struct FImpl;
    TUniquePtr<FImpl> Impl;
    bool bInitialized = false;
    bool bIsServer = false;
};

// Stateless helper serialization for viewer-filtered snapshots
void SerializeViewerSnapshot(const FViewerMatchSnapshot& Snap, TArray<uint8>& OutPayload);
bool DeserializeViewerSnapshot(const uint8* Data, size_t Size, FViewerMatchSnapshot& OutSnap);
