#include "BattleSimulation.h"
#include "UtilityAI.h"
#include "NetworkTransport.h"
#include "Logging/LogMacros.h"

#include <chrono>
#include <cstring>
#include <unordered_map>

int main(int Argc, char** Argv)
{
    uint16 Port = 27777;
    uint64 Seed = 20261230ull;
    uint32 SmokeTicks = 0;

    for (int i = 1; i < Argc; ++i)
    {
        if (i + 1 >= Argc) break;
        if (std::strcmp(Argv[i], "--port") == 0) Port = static_cast<uint16>(std::atoi(Argv[++i]));
        else if (std::strcmp(Argv[i], "--seed") == 0) Seed = static_cast<uint64>(std::strtoull(Argv[++i], nullptr, 10));
        else if (std::strcmp(Argv[i], "--smoke-ticks") == 0) SmokeTicks = static_cast<uint32>(std::atoi(Argv[++i]));
    }

    FENetTransport Transport;
    if (!Transport.Initialize() || !Transport.StartServer(Port, 16))
    {
        UNICORN_LOG(LogTemp, Error, "FourTiersServer 启动失败 (Port=%u)", static_cast<unsigned>(Port));
        return 1;
    }
    UNICORN_LOG(LogTemp, Display, "FourTiersServer 已启动 (无头权威服务端, Port=%u, Seed=%llu)",
        static_cast<unsigned>(Port), static_cast<unsigned long long>(Seed));

    FBattleSimulation Sim;
    Sim.ResetMatch(Seed, /*bBossMode=*/false);

    std::unordered_map<uint32, uint32> PeerToPlayer;
    std::unordered_map<uint32, uint32> PlayerToPeer;
    uint32 Seq = 1;

    auto SendSnapshotTo = [&](uint32 PlayerId) {
        auto It = PlayerToPeer.find(PlayerId);
        if (It == PlayerToPeer.end()) return;
        const FViewerMatchSnapshot Snap = Sim.BuildViewSnapshotForPlayer(PlayerId);
        TArray<uint8> Payload, Packet;
        SerializeViewerSnapshot(Snap, Payload);
        EncodeNetPacket(ENetMsgType::FullSnapshot, Seq++, Payload.data(), static_cast<uint32>(Payload.size()), Packet);
        Transport.SendPacket(It->second, Packet.data(), Packet.size(), true);
    };

    auto BroadcastSnapshots = [&]() {
        for (const auto& [Pid, PeerId] : PlayerToPeer)
        {
            (void)PeerId;
            SendSnapshotTo(Pid);
        }
    };

    auto LastActionTime = std::chrono::steady_clock::now();
    uint32 Tick = 0;
    TArray<FNetEvent> Events;
    while (SmokeTicks == 0 || Tick < SmokeTicks)
    {
        ++Tick;
        Transport.PollEvents(Events, 16);
        for (const auto& Ev : Events)
        {
            if (Ev.Kind == ENetEventKind::Disconnected)
            {
                auto It = PeerToPlayer.find(Ev.PeerId);
                if (It != PeerToPlayer.end())
                {
                    PlayerToPeer.erase(It->second);
                    PeerToPlayer.erase(It);
                }
                continue;
            }
            if (Ev.Kind != ENetEventKind::PacketReceived) continue;

            FNetMessageHeader Hdr{};
            const uint8* Payload = nullptr;
            if (!DecodeNetPacket(Ev.Bytes.data(), Ev.Bytes.size(), Hdr, Payload)) continue;

            const auto Msg = static_cast<ENetMsgType>(Hdr.MsgType);
            if (Msg == ENetMsgType::Ping)
            {
                TArray<uint8> Pong;
                EncodeNetPacket(ENetMsgType::Pong, Hdr.Seq, nullptr, 0, Pong);
                Transport.SendPacket(Ev.PeerId, Pong.data(), Pong.size(), false);
            }
            else if (Msg == ENetMsgType::JoinRoom || Msg == ENetMsgType::Reconnect)
            {
                if (Hdr.PayloadLen >= sizeof(FNetJoinPayload))
                {
                    FNetJoinPayload J{};
                    std::memcpy(&J, Payload, sizeof(J));
                    PeerToPlayer[Ev.PeerId] = J.PlayerId;
                    PlayerToPeer[J.PlayerId] = Ev.PeerId;
                    if (!Sim.FindUnit(J.PlayerId))
                    {
                        Sim.AddPlayer(J.PlayerId, J.TeamId, "vanguard", 0);
                    }
                    SendSnapshotTo(J.PlayerId);
                }
            }
            else if (Msg == ENetMsgType::SubmitRPS && Hdr.PayloadLen >= sizeof(FNetRpsPayload))
            {
                FNetRpsPayload R{};
                std::memcpy(&R, Payload, sizeof(R));
                auto It = PeerToPlayer.find(Ev.PeerId);
                if (It != PeerToPlayer.end() && It->second == R.PlayerId)
                {
                    Sim.SubmitBlindRps(R.PlayerId, static_cast<ERpsChoice>(R.Choice));
                    LastActionTime = std::chrono::steady_clock::now();
                    BroadcastSnapshots();
                }
            }
            else if (Msg == ENetMsgType::SelectAction && Hdr.PayloadLen >= sizeof(FNetActionPayload))
            {
                FNetActionPayload A{};
                std::memcpy(&A, Payload, sizeof(A));
                auto It = PeerToPlayer.find(Ev.PeerId);
                if (It != PeerToPlayer.end() && It->second == A.PlayerId)
                {
                    A.SkillId[sizeof(A.SkillId) - 1] = '\0';
                    Sim.SubmitAction({ A.PlayerId, static_cast<EActionType>(A.ActionType), A.TargetPlayerId, FString(A.SkillId), -1 });
                    LastActionTime = std::chrono::steady_clock::now();
                    BroadcastSnapshots();
                }
            }
        }

        // Timeout auto-act safety (30s default in live matches)
        const auto Now = std::chrono::steady_clock::now();
        if (Sim.GetAllUnits().size() >= 2 &&
            std::chrono::duration<double>(Now - LastActionTime).count() >= 30.0 &&
            Sim.GetPhase() != EGamePhase::MatchOver)
        {
            Sim.AutoActMissingPlayers();
            LastActionTime = Now;
            BroadcastSnapshots();
        }
    }

    Transport.Shutdown();
    UNICORN_LOG(LogTemp, Display, "FourTiersServer 已安全退出 (Ticks=%u, StateHash=0x%016llx)",
        Tick, static_cast<unsigned long long>(Sim.ComputeStateHash()));
    return 0;
}
