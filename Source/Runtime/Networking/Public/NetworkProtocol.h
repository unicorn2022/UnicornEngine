#pragma once

#include "CoreMinimal.h"
#include "GameplayTypes.h"

#include <cstring>

constexpr uint32 GNetProtocolMagic = 0x554E4554u; // 'UNET'

enum class ENetMsgType : uint16
{
    Ping = 1,
    Pong,
    JoinRoom,
    SelectCharacter,
    SubmitRPS,
    ProfileHint,
    RPSResult,
    SelectAction,
    ActionEvents,
    Reconnect,
    FullSnapshot,
    Error
};

#pragma pack(push, 1)
struct FNetMessageHeader
{
    uint32 Magic = GNetProtocolMagic;
    uint16 MsgType = 0;
    uint16 Flags = 0;
    uint32 Seq = 0;
    uint32 PayloadLen = 0;
    uint32 CheckSum = 0; // FNV-1a 32-bit over payload bytes
};
#pragma pack(pop)
static_assert(sizeof(FNetMessageHeader) == 20, "FNetMessageHeader must be 20 bytes");

inline uint32 ComputeNetCheckSum(const void* Data, size_t Len)
{
    uint32 H = 2166136261u;
    const uint8* P = static_cast<const uint8*>(Data);
    for (size_t i = 0; i < Len; ++i)
    {
        H ^= static_cast<uint32>(P[i]);
        H *= 16777619u;
    }
    return H;
}

inline void EncodeNetPacket(ENetMsgType Type, uint32 Seq, const void* Payload, uint32 PayloadLen, TArray<uint8>& OutBytes)
{
    FNetMessageHeader Hdr;
    Hdr.Magic = GNetProtocolMagic;
    Hdr.MsgType = static_cast<uint16>(Type);
    Hdr.Seq = Seq;
    Hdr.PayloadLen = PayloadLen;
    Hdr.CheckSum = (Payload && PayloadLen > 0) ? ComputeNetCheckSum(Payload, PayloadLen) : 0u;

    OutBytes.resize(sizeof(FNetMessageHeader) + PayloadLen);
    std::memcpy(OutBytes.data(), &Hdr, sizeof(FNetMessageHeader));
    if (Payload && PayloadLen > 0)
    {
        std::memcpy(OutBytes.data() + sizeof(FNetMessageHeader), Payload, PayloadLen);
    }
}

inline bool DecodeNetPacket(const uint8* Bytes, size_t Size, FNetMessageHeader& OutHeader, const uint8*& OutPayload)
{
    if (!Bytes || Size < sizeof(FNetMessageHeader)) return false;
    std::memcpy(&OutHeader, Bytes, sizeof(FNetMessageHeader));
    if (OutHeader.Magic != GNetProtocolMagic) return false;
    if (sizeof(FNetMessageHeader) + OutHeader.PayloadLen != Size) return false;
    OutPayload = Bytes + sizeof(FNetMessageHeader);
    const uint32 Expected = (OutHeader.PayloadLen > 0) ? ComputeNetCheckSum(OutPayload, OutHeader.PayloadLen) : 0u;
    return Expected == OutHeader.CheckSum;
}

// Compact POD payloads for fixed-size authoritative exchange
#pragma pack(push, 1)
struct FNetJoinPayload
{
    uint32 PlayerId = 0;
    uint32 TeamId = 0;
    char RoomCode[16]{};
};

struct FNetRpsPayload
{
    uint32 PlayerId = 0;
    uint8 Choice = 0;
};

struct FNetActionPayload
{
    uint32 PlayerId = 0;
    uint8 ActionType = 0;
    uint32 TargetPlayerId = 0;
    char SkillId[24]{};
};

struct FNetUnitSnapshotPOD
{
    uint32 PlayerId = 0;
    uint32 TeamId = 0;
    int32 HP = 0;
    int32 MaxHP = 0;
    int32 SP = 0;
    int32 Shield = 0;
    int32 Tier = 0; // -1 if enemy stealthed (anti-cheat masked)
    uint8 bAlive = 1;
    uint8 bStealthed = 0;
    uint8 PendingRps = 0; // Always 0 for rivals!
    uint8 Pad0 = 0;
};

struct FNetSnapshotHeaderPOD
{
    uint32 ViewerPlayerId = 0;
    uint32 Round = 1;
    uint8 Phase = 0;
    uint8 UnitCount = 0;
    uint16 Pad0 = 0;
    uint32 WinnerTeamId = UINT32_MAX;
    uint64 StateHash = 0;
};
#pragma pack(pop)
