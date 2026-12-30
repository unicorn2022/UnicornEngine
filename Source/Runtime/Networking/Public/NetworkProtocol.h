#pragma once

#include "CoreMinimal.h"

#include <cstring>

constexpr uint32 GNetProtocolMagic = 0x554E4554u; // 'UNET'

enum class ENetMsgType : uint16
{
    Ping = 1,
    Pong = 2,
    Error = 3,
    // Game submodules allocate custom message IDs starting from UserBase.
    UserBase = 100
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

inline void EncodeNetPacket(uint16 MsgType, uint32 Seq, const void* Payload, uint32 PayloadLen, TArray<uint8>& OutBytes)
{
    FNetMessageHeader Hdr;
    Hdr.Magic = GNetProtocolMagic;
    Hdr.MsgType = MsgType;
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

inline void EncodeNetPacket(ENetMsgType Type, uint32 Seq, const void* Payload, uint32 PayloadLen, TArray<uint8>& OutBytes)
{
    EncodeNetPacket(static_cast<uint16>(Type), Seq, Payload, PayloadLen, OutBytes);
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
