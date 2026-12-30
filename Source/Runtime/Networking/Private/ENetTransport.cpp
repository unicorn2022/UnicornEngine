#include "NetworkTransport.h"
#include "Logging/LogMacros.h"

#include <cstring>
#include <unordered_map>

#if defined(UNICORN_HAS_ENET) && UNICORN_HAS_ENET
#include <enet/enet.h>
#endif

struct FENetTransport::FImpl
{
#if defined(UNICORN_HAS_ENET) && UNICORN_HAS_ENET
    ENetHost* Host = nullptr;
    ENetPeer* ServerPeer = nullptr; // Client mode
    uint32 NextPeerId = 1;
    std::unordered_map<uint32, ENetPeer*> PeersById;
#endif
};

FENetTransport::FENetTransport() : Impl(std::make_unique<FImpl>()) {}
FENetTransport::~FENetTransport() { Shutdown(); }

bool FENetTransport::Initialize()
{
    if (bInitialized) return true;
#if defined(UNICORN_HAS_ENET) && UNICORN_HAS_ENET
    if (enet_initialize() != 0)
    {
        UNICORN_LOG(LogTemp, Error, "enet_initialize 失败");
        return false;
    }
    bInitialized = true;
    return true;
#else
    return false;
#endif
}

void FENetTransport::Shutdown()
{
    if (!bInitialized) return;
#if defined(UNICORN_HAS_ENET) && UNICORN_HAS_ENET
    if (Impl->Host)
    {
        enet_host_destroy(Impl->Host);
        Impl->Host = nullptr;
    }
    Impl->ServerPeer = nullptr;
    Impl->PeersById.clear();
    enet_deinitialize();
#endif
    bIsServer = false;
    bInitialized = false;
}

bool FENetTransport::StartServer(uint16 Port, uint32 MaxClients)
{
    if (!bInitialized) return false;
#if defined(UNICORN_HAS_ENET) && UNICORN_HAS_ENET
    ENetAddress Addr{};
    Addr.host = ENET_HOST_ANY;
    Addr.port = Port;
    Impl->Host = enet_host_create(&Addr, MaxClients, 2, 0, 0);
    if (!Impl->Host)
    {
        UNICORN_LOG(LogTemp, Error, "ENet StartServer 绑定端口 %u 失败", static_cast<unsigned>(Port));
        return false;
    }
    bIsServer = true;
    return true;
#else
    (void)Port; (void)MaxClients;
    return false;
#endif
}

bool FENetTransport::ConnectClient(const FString& Host, uint16 Port)
{
    if (!bInitialized) return false;
#if defined(UNICORN_HAS_ENET) && UNICORN_HAS_ENET
    if (!Impl->Host)
    {
        Impl->Host = enet_host_create(nullptr, 1, 2, 0, 0);
        if (!Impl->Host) return false;
    }
    ENetAddress Addr{};
    if (enet_address_set_host(&Addr, Host.c_str()) != 0) return false;
    Addr.port = Port;
    Impl->ServerPeer = enet_host_connect(Impl->Host, &Addr, 2, 0);
    bIsServer = false;
    return Impl->ServerPeer != nullptr;
#else
    (void)Host; (void)Port;
    return false;
#endif
}

bool FENetTransport::IsConnected() const
{
#if defined(UNICORN_HAS_ENET) && UNICORN_HAS_ENET
    if (bIsServer) return Impl->Host != nullptr;
    return Impl->ServerPeer != nullptr && Impl->ServerPeer->state == ENET_PEER_STATE_CONNECTED;
#else
    return false;
#endif
}

bool FENetTransport::SendPacket(uint32 PeerId, const uint8* Data, size_t Size, bool bReliable)
{
#if defined(UNICORN_HAS_ENET) && UNICORN_HAS_ENET
    if (!Impl->Host || !Data || Size == 0) return false;
    ENetPeer* Target = nullptr;
    if (bIsServer)
    {
        auto It = Impl->PeersById.find(PeerId);
        if (It == Impl->PeersById.end()) return false;
        Target = It->second;
    }
    else
    {
        Target = Impl->ServerPeer;
    }
    if (!Target) return false;
    ENetPacket* Pkt = enet_packet_create(Data, Size, bReliable ? ENET_PACKET_FLAG_RELIABLE : 0u);
    if (!Pkt) return false;
    if (enet_peer_send(Target, 0, Pkt) != 0)
    {
        enet_packet_destroy(Pkt);
        return false;
    }
    enet_host_flush(Impl->Host);
    return true;
#else
    (void)PeerId; (void)Data; (void)Size; (void)bReliable;
    return false;
#endif
}

void FENetTransport::BroadcastPacket(const uint8* Data, size_t Size, bool bReliable)
{
#if defined(UNICORN_HAS_ENET) && UNICORN_HAS_ENET
    if (!Impl->Host || !Data || Size == 0) return;
    ENetPacket* Pkt = enet_packet_create(Data, Size, bReliable ? ENET_PACKET_FLAG_RELIABLE : 0u);
    if (!Pkt) return;
    enet_host_broadcast(Impl->Host, 0, Pkt);
    enet_host_flush(Impl->Host);
#else
    (void)Data; (void)Size; (void)bReliable;
#endif
}

void FENetTransport::PollEvents(TArray<FNetEvent>& OutEvents, uint32 TimeoutMs)
{
    OutEvents.clear();
#if defined(UNICORN_HAS_ENET) && UNICORN_HAS_ENET
    if (!Impl->Host) return;
    ENetEvent Ev{};
    uint32 WaitMs = TimeoutMs;
    while (enet_host_service(Impl->Host, &Ev, WaitMs) > 0)
    {
        WaitMs = 0; // Drain all remaining queued events immediately
        FNetEvent Out;
        if (Ev.type == ENET_EVENT_TYPE_CONNECT)
        {
            const uint32 Pid = bIsServer ? Impl->NextPeerId++ : 0u;
            Ev.peer->data = reinterpret_cast<void*>(static_cast<uintptr_t>(Pid));
            if (bIsServer) Impl->PeersById[Pid] = Ev.peer;
            Out.Kind = ENetEventKind::Connected;
            Out.PeerId = Pid;
            OutEvents.push_back(std::move(Out));
        }
        else if (Ev.type == ENET_EVENT_TYPE_DISCONNECT)
        {
            const uint32 Pid = static_cast<uint32>(reinterpret_cast<uintptr_t>(Ev.peer->data));
            if (bIsServer) Impl->PeersById.erase(Pid);
            if (!bIsServer && Ev.peer == Impl->ServerPeer) Impl->ServerPeer = nullptr;
            Ev.peer->data = nullptr;
            Out.Kind = ENetEventKind::Disconnected;
            Out.PeerId = Pid;
            OutEvents.push_back(std::move(Out));
        }
        else if (Ev.type == ENET_EVENT_TYPE_RECEIVE)
        {
            const uint32 Pid = static_cast<uint32>(reinterpret_cast<uintptr_t>(Ev.peer->data));
            Out.Kind = ENetEventKind::PacketReceived;
            Out.PeerId = Pid;
            Out.Bytes.resize(Ev.packet->dataLength);
            if (Ev.packet->dataLength > 0)
            {
                std::memcpy(Out.Bytes.data(), Ev.packet->data, Ev.packet->dataLength);
            }
            enet_packet_destroy(Ev.packet);
            OutEvents.push_back(std::move(Out));
        }
    }
#else
    (void)TimeoutMs;
#endif
}

void FENetTransport::DisconnectPeer(uint32 PeerId)
{
#if defined(UNICORN_HAS_ENET) && UNICORN_HAS_ENET
    if (!Impl->Host) return;
    if (bIsServer)
    {
        auto It = Impl->PeersById.find(PeerId);
        if (It != Impl->PeersById.end())
        {
            enet_peer_disconnect(It->second, 0);
            enet_host_flush(Impl->Host);
        }
    }
    else if (Impl->ServerPeer)
    {
        enet_peer_disconnect(Impl->ServerPeer, 0);
        enet_host_flush(Impl->Host);
    }
#else
    (void)PeerId;
#endif
}
