#include "CoreMinimal.h"
#include "Logging/LogMacros.h"
#include "BattleSimulation.h"
#include "UtilityAI.h"
#include "NetworkTransport.h"

#include <cstring>
#include <thread>
#include <chrono>

int main()
{
    SetCurrentThreadName("GameplayTestThread");
    UNICORN_LOG(LogTemp, Display, "开始运行 GameplayTests (M31 零 GPU 确定性仿真 + Fuzz + ENet 联机验收)...");

    // 1. 1,000-game deterministic Fuzz test + replay hash verification
    {
        FDeterministicRng DriverRng(1337ull);
        for (uint32 g = 0; g < 1000; ++g)
        {
            const uint64 Seed = 100000ull + g * 97ull;
            const bool bBoss = (g % 5 == 0);
            FBattleSimulation Sim;
            FUtilityAI Bot0, Bot1;
            Bot0.Reset(Seed ^ 0xA5A5ull);
            Bot1.Reset(Seed ^ 0x5A5Aull);
            Sim.ResetMatch(Seed, bBoss);
            Sim.AddPlayer(1, 0, "vanguard", 0);
            Sim.AddPlayer(2, 1, bBoss ? "black_king" : "shadow", static_cast<int32>(g % 4));

            uint32 Guard = 0;
            while (Sim.GetPhase() != EGamePhase::MatchOver && Guard++ < 250)
            {
                if (Sim.GetPhase() == EGamePhase::BlindRPS)
                {
                    const ERpsChoice C1 = Bot0.ChooseRps();
                    const ERpsChoice C2 = Bot1.ChooseRps();
                    Sim.SubmitBlindRps(1, C1);
                    Sim.SubmitBlindRps(2, C2);
                    Bot0.ObserveRivalRps(C2);
                    Bot1.ObserveRivalRps(C1);
                }
                else if (Sim.GetPhase() == EGamePhase::SelectAction)
                {
                    Sim.SubmitAction(Bot0.ChooseAction(Sim, 1));
                    Sim.SubmitAction(Bot1.ChooseAction(Sim, 2));
                }
                else
                {
                    Sim.AutoActMissingPlayers();
                }

                for (const auto& U : Sim.GetAllUnits())
                {
                    check(U.Tier >= 0 && U.Tier < FBattleSimulation::NumTiers);
                    check(U.HP >= 0 && U.HP <= U.MaxHP);
                    check(U.SP >= 0 && U.SP <= U.MaxSP);
                }
            }
            check(Sim.GetPhase() == EGamePhase::MatchOver);
            const uint64 FinalHash = Sim.ComputeStateHash();
            const uint64 ReplayHash = FBattleSimulation::ReplayAndHash(
                Seed, bBoss,
                {
                    { 1, 0, "vanguard", 0 },
                    { 2, 1, bBoss ? "black_king" : "shadow", static_cast<int32>(g % 4) }
                },
                Sim.GetInputLog());
            check(FinalHash == ReplayHash);
        }
        UNICORN_LOG(LogTemp, Display, "[PASS] M31-1 1,000 局确定性 Fuzz + Seed/InputLog 逐比特回放校验");
    }

    // 2. Anti-cheat visibility masking & JSON config loading
    {
        FBattleSimulation Sim;
        check(Sim.LoadCharacterDefsFromJson(R"([{"id":"hero","name":"Hero","maxHP":25,"maxSP":4,"attack":5}])"));
        Sim.ResetMatch(999ull, false);
        Sim.AddPlayer(10, 0, "hero", 0);
        Sim.AddPlayer(20, 1, "hero", 2);
        Sim.SubmitBlindRps(20, ERpsChoice::Scissors);
        if (auto* U20 = Sim.FindUnit(20))
        {
            U20->bStealthed = true;
            U20->PrivateProfileHint = "SECRET_INTEL";
        }

        const FViewerMatchSnapshot SnapFor10 = Sim.BuildViewSnapshotForPlayer(10);
        for (const auto& U : SnapFor10.VisibleUnits)
        {
            if (U.PlayerId == 20)
            {
                check(U.PendingRps == ERpsChoice::None);
                check(U.Tier == -1);
                check(U.PrivateProfileHint.empty());
            }
        }
        // Serialization round-trip preserves masking
        TArray<uint8> Bytes;
        SerializeViewerSnapshot(SnapFor10, Bytes);
        FViewerMatchSnapshot Decoded;
        check(DeserializeViewerSnapshot(Bytes.data(), Bytes.size(), Decoded));
        check(Decoded.StateHash == SnapFor10.StateHash);
        UNICORN_LOG(LogTemp, Display, "[PASS] M31-2 防作弊视野裁剪(暗选/隐身/私密情报)与 JSON 配表加载测试");
    }

    // 3. Binary protocol checksum tamper rejection
    {
        TArray<uint8> Pkt;
        const char Msg[] = "Hello";
        EncodeNetPacket(ENetMsgType::Ping, 7u, Msg, 5u, Pkt);
        FNetMessageHeader Hdr{};
        const uint8* Payload = nullptr;
        check(DecodeNetPacket(Pkt.data(), Pkt.size(), Hdr, Payload));
        check(Hdr.Seq == 7u && Hdr.MsgType == static_cast<uint16>(ENetMsgType::Ping));
        Pkt.back() ^= 0xFFu; // Corrupt payload byte
        check(!DecodeNetPacket(Pkt.data(), Pkt.size(), Hdr, Payload));
        UNICORN_LOG(LogTemp, Display, "[PASS] M31-2 二进制协议帧头编码与校验和篡改拦截测试");
    }

    // 4. Real ENet loopback authoritative 1v1 match + reconnect snapshot recovery
#if defined(UNICORN_HAS_ENET) && UNICORN_HAS_ENET
    {
        constexpr uint16 TestPort = 27881;
        FENetTransport Server, C1, C2;
        check(Server.Initialize() && Server.StartServer(TestPort, 4));
        check(C1.Initialize() && C1.ConnectClient("127.0.0.1", TestPort));
        check(C2.Initialize() && C2.ConnectClient("127.0.0.1", TestPort));

        FBattleSimulation AuthSim;
        AuthSim.ResetMatch(4242ull, false);
        TMap<uint32, uint32> PeerToPid;
        TMap<uint32, uint32> PidToPeer;

        bool C1Conn = false, C2Conn = false;
        uint32 Seq = 1;
        auto SendSnap = [&](uint32 Pid) {
            auto It = PidToPeer.find(Pid);
            if (It == PidToPeer.end()) return;
            TArray<uint8> Pay, Pkt;
            SerializeViewerSnapshot(AuthSim.BuildViewSnapshotForPlayer(Pid), Pay);
            EncodeNetPacket(ENetMsgType::FullSnapshot, Seq++, Pay.data(), static_cast<uint32>(Pay.size()), Pkt);
            Server.SendPacket(It->second, Pkt.data(), Pkt.size(), true);
        };

        auto Pump = [&](int Iters) {
            TArray<FNetEvent> S, E1, E2;
            for (int k = 0; k < Iters; ++k)
            {
                Server.PollEvents(S, 5);
                for (const auto& Ev : S)
                {
                    if (Ev.Kind == ENetEventKind::PacketReceived)
                    {
                        FNetMessageHeader H{}; const uint8* Pay = nullptr;
                        if (!DecodeNetPacket(Ev.Bytes.data(), Ev.Bytes.size(), H, Pay)) continue;
                        if (H.MsgType == static_cast<uint16>(ENetMsgType::JoinRoom) ||
                            H.MsgType == static_cast<uint16>(ENetMsgType::Reconnect))
                        {
                            FNetJoinPayload J{}; std::memcpy(&J, Pay, sizeof(J));
                            PeerToPid[Ev.PeerId] = J.PlayerId;
                            PidToPeer[J.PlayerId] = Ev.PeerId;
                            if (!AuthSim.FindUnit(J.PlayerId)) AuthSim.AddPlayer(J.PlayerId, J.TeamId, "vanguard", 0);
                            SendSnap(J.PlayerId);
                        }
                        else if (H.MsgType == static_cast<uint16>(ENetMsgType::SubmitRPS))
                        {
                            FNetRpsPayload R{}; std::memcpy(&R, Pay, sizeof(R));
                            AuthSim.SubmitBlindRps(R.PlayerId, static_cast<ERpsChoice>(R.Choice));
                            SendSnap(1); SendSnap(2);
                        }
                        else if (H.MsgType == static_cast<uint16>(ENetMsgType::SelectAction))
                        {
                            FNetActionPayload A{}; std::memcpy(&A, Pay, sizeof(A));
                            AuthSim.SubmitAction({ A.PlayerId, static_cast<EActionType>(A.ActionType), A.TargetPlayerId, "", -1 });
                            SendSnap(1); SendSnap(2);
                        }
                    }
                }
                C1.PollEvents(E1, 2);
                for (const auto& Ev : E1) if (Ev.Kind == ENetEventKind::Connected) C1Conn = true;
                C2.PollEvents(E2, 2);
                for (const auto& Ev : E2) if (Ev.Kind == ENetEventKind::Connected) C2Conn = true;
            }
        };

        Pump(20);
        check(C1Conn && C2Conn);

        FNetJoinPayload J1{ 1, 0, "ROOM01" };
        FNetJoinPayload J2{ 2, 1, "ROOM01" };
        TArray<uint8> P1, P2;
        EncodeNetPacket(ENetMsgType::JoinRoom, 1, &J1, sizeof(J1), P1);
        EncodeNetPacket(ENetMsgType::JoinRoom, 1, &J2, sizeof(J2), P2);
        C1.SendPacket(0, P1.data(), P1.size(), true);
        C2.SendPacket(0, P2.data(), P2.size(), true);
        Pump(10);

        FNetRpsPayload R1{ 1, static_cast<uint8>(ERpsChoice::Rock) };
        FNetRpsPayload R2{ 2, static_cast<uint8>(ERpsChoice::Scissors) };
        EncodeNetPacket(ENetMsgType::SubmitRPS, 2, &R1, sizeof(R1), P1);
        EncodeNetPacket(ENetMsgType::SubmitRPS, 2, &R2, sizeof(R2), P2);
        C1.SendPacket(0, P1.data(), P1.size(), true);
        C2.SendPacket(0, P2.data(), P2.size(), true);
        Pump(10);
        check(AuthSim.GetPhase() == EGamePhase::SelectAction);

        // Simulate client 2 disconnect & reconnect snapshot recovery
        C2.DisconnectPeer(0);
        Pump(10);
        FENetTransport C2Re;
        check(C2Re.Initialize() && C2Re.ConnectClient("127.0.0.1", TestPort));
        bool bReConn = false, bGotSnap = false;
        FViewerMatchSnapshot ReSnap{};
        TArray<FNetEvent> ReEv;
        for (int k = 0; k < 20 && !bReConn; ++k)
        {
            Pump(1);
            C2Re.PollEvents(ReEv, 5);
            for (const auto& E : ReEv) if (E.Kind == ENetEventKind::Connected) bReConn = true;
        }
        check(bReConn);
        EncodeNetPacket(ENetMsgType::Reconnect, 3, &J2, sizeof(J2), P2);
        C2Re.SendPacket(0, P2.data(), P2.size(), true);
        for (int k = 0; k < 20 && !bGotSnap; ++k)
        {
            Pump(1);
            C2Re.PollEvents(ReEv, 5);
            for (const auto& E : ReEv)
            {
                if (E.Kind == ENetEventKind::PacketReceived)
                {
                    FNetMessageHeader H{}; const uint8* Pay = nullptr;
                    if (DecodeNetPacket(E.Bytes.data(), E.Bytes.size(), H, Pay) &&
                        H.MsgType == static_cast<uint16>(ENetMsgType::FullSnapshot))
                    {
                        bGotSnap = DeserializeViewerSnapshot(Pay, H.PayloadLen, ReSnap);
                    }
                }
            }
        }
        check(bGotSnap && ReSnap.StateHash == AuthSim.ComputeStateHash() && ReSnap.Phase == EGamePhase::SelectAction);
        C2Re.Shutdown(); C2.Shutdown(); C1.Shutdown(); Server.Shutdown();
        UNICORN_LOG(LogTemp, Display, "[PASS] M31-2/3 ENet 权威双客户端回环联机 + 断线重连快照一致性测试");
    }
#endif

    UNICORN_LOG(LogTemp, Display, "GameplayTests 全部通过！");
    return 0;
}
