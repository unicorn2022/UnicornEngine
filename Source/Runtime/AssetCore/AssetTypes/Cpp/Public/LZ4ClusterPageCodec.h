#pragma once

#include "CoreMinimal.h"
#include <cstring>
#include <fstream>
#if defined(__linux__) || defined(__APPLE__)
#include <fcntl.h>
#include <unistd.h>
#endif

// ============================================================================
// Self-Contained Byte-Exact RFC LZ4 Raw Block Codec + Thread-Safe Disk pread()
// Shared across AssetCore (.uasset cooked LZ4 page tail) & Renderer (FNaniteAsyncPageStreamer)
// ============================================================================
class FLZ4ClusterPageCodec
{
public:
    static uint32 ReadLE32(const uint8* P)
    {
        return static_cast<uint32>(P[0]) |
               (static_cast<uint32>(P[1]) << 8u) |
               (static_cast<uint32>(P[2]) << 16u) |
               (static_cast<uint32>(P[3]) << 24u);
    }

    static TArray<uint8> CompressBlock(const uint8* Src, size_t SrcSize)
    {
        TArray<uint8> Out;
        if (!Src || SrcSize == 0)
        {
            return Out;
        }
        Out.reserve(SrcSize + (SrcSize / 255u) + 32u);

        auto EmitLen = [&](size_t Rem)
        {
            while (Rem >= 255u)
            {
                Out.push_back(255u);
                Rem -= 255u;
            }
            Out.push_back(static_cast<uint8>(Rem));
        };

        if (SrcSize < 16u)
        {
            const uint8 Token = static_cast<uint8>(std::min<size_t>(SrcSize, 15u) << 4u);
            Out.push_back(Token);
            if (SrcSize >= 15u)
            {
                EmitLen(SrcSize - 15u);
            }
            Out.insert(Out.end(), Src, Src + SrcSize);
            return Out;
        }

        constexpr uint32 kHashBits = 14u;
        constexpr uint32 kHashSize = 1u << kHashBits;
        TArray<int32> HashTable(kHashSize, -1);

        auto Hash4 = [](uint32 V) -> uint32
        {
            return (V * 2654435761u) >> (32u - kHashBits);
        };

        size_t Anchor = 0;
        size_t Ip = 0;
        const size_t MatchLimit = SrcSize - 5u;
        const size_t Mflimit = SrcSize - 12u;

        while (Ip <= Mflimit)
        {
            const uint32 Seq = ReadLE32(Src + Ip);
            const uint32 H = Hash4(Seq);
            const int32 Ref = HashTable[H];
            HashTable[H] = static_cast<int32>(Ip);

            if (Ref < 0 || (Ip - static_cast<size_t>(Ref)) > 65535u || ReadLE32(Src + Ref) != Seq)
            {
                Ip += 1u + ((Ip - Anchor) >> 5u);
                continue;
            }

            size_t MatchRef = static_cast<size_t>(Ref);
            while (Ip > Anchor && MatchRef > 0u && Src[Ip - 1u] == Src[MatchRef - 1u])
            {
                --Ip;
                --MatchRef;
            }

            const size_t LitLen = Ip - Anchor;
            size_t MatchLen = 4u;
            while ((Ip + MatchLen) < MatchLimit && Src[Ip + MatchLen] == Src[MatchRef + MatchLen])
            {
                ++MatchLen;
            }

            const size_t MLCode = MatchLen - 4u;
            const uint8 Token = static_cast<uint8>(
                (std::min<size_t>(LitLen, 15u) << 4u) | std::min<size_t>(MLCode, 15u));
            Out.push_back(Token);
            if (LitLen >= 15u)
            {
                EmitLen(LitLen - 15u);
            }
            if (LitLen > 0u)
            {
                Out.insert(Out.end(), Src + Anchor, Src + Anchor + LitLen);
            }

            const uint16 Offset = static_cast<uint16>(Ip - MatchRef);
            Out.push_back(static_cast<uint8>(Offset & 0xFFu));
            Out.push_back(static_cast<uint8>((Offset >> 8u) & 0xFFu));

            if (MLCode >= 15u)
            {
                EmitLen(MLCode - 15u);
            }

            Ip += MatchLen;
            Anchor = Ip;
            if (Ip <= Mflimit)
            {
                HashTable[Hash4(ReadLE32(Src + Ip - 2u))] = static_cast<int32>(Ip - 2u);
            }
        }

        const size_t LastLit = SrcSize - Anchor;
        const uint8 LastToken = static_cast<uint8>(std::min<size_t>(LastLit, 15u) << 4u);
        Out.push_back(LastToken);
        if (LastLit >= 15u)
        {
            EmitLen(LastLit - 15u);
        }
        if (LastLit > 0u)
        {
            Out.insert(Out.end(), Src + Anchor, Src + SrcSize);
        }
        return Out;
    }

    static bool DecompressBlock(
        const uint8* Src,
        size_t SrcSize,
        uint8* Dst,
        size_t ExpectedUncompressedSize)
    {
        if (ExpectedUncompressedSize == 0u)
        {
            return SrcSize == 0u;
        }
        if (!Src || !Dst || SrcSize == 0u)
        {
            return false;
        }

        size_t Ip = 0;
        size_t Op = 0;
        while (Ip < SrcSize)
        {
            const uint8 Token = Src[Ip++];
            size_t LitLen = static_cast<size_t>(Token >> 4u);
            if (LitLen == 15u)
            {
                uint8 S = 0u;
                do
                {
                    if (Ip >= SrcSize) return false;
                    S = Src[Ip++];
                    LitLen += S;
                } while (S == 255u);
            }

            if ((Ip + LitLen) > SrcSize || (Op + LitLen) > ExpectedUncompressedSize)
            {
                return false;
            }
            if (LitLen > 0u)
            {
                std::memcpy(Dst + Op, Src + Ip, LitLen);
                Ip += LitLen;
                Op += LitLen;
            }

            if (Ip == SrcSize)
            {
                break;
            }

            if ((Ip + 2u) > SrcSize)
            {
                return false;
            }
            const uint16 Offset = static_cast<uint16>(Src[Ip]) | (static_cast<uint16>(Src[Ip + 1u]) << 8u);
            Ip += 2u;
            if (Offset == 0u || Offset > Op)
            {
                return false;
            }

            size_t MatchLen = static_cast<size_t>(Token & 0x0Fu) + 4u;
            if ((Token & 0x0Fu) == 15u)
            {
                uint8 S = 0u;
                do
                {
                    if (Ip >= SrcSize) return false;
                    S = Src[Ip++];
                    MatchLen += S;
                } while (S == 255u);
            }

            if ((Op + MatchLen) > ExpectedUncompressedSize)
            {
                return false;
            }

            const size_t MatchSrc = Op - Offset;
            if (Offset >= MatchLen)
            {
                std::memcpy(Dst + Op, Dst + MatchSrc, MatchLen);
                Op += MatchLen;
            }
            else
            {
                for (size_t k = 0; k < MatchLen; ++k)
                {
                    Dst[Op + k] = Dst[MatchSrc + k];
                }
                Op += MatchLen;
            }
        }
        return Op == ExpectedUncompressedSize;
    }

    // Thread-safe lock-free random-access slice read via POSIX pread() (with portable ifstream fallback)
    static bool PReadFileSlice(const FString& FilePath, uint64 ByteOffset, uint32 ByteLength, TArray<uint8>& OutBytes)
    {
        OutBytes.clear();
        if (FilePath.empty() || ByteLength == 0u)
        {
            return false;
        }
        OutBytes.resize(ByteLength);
#if defined(__linux__) || defined(__APPLE__)
        const int Fd = ::open(FilePath.c_str(), O_RDONLY);
        if (Fd < 0)
        {
            OutBytes.clear();
            return false;
        }
        size_t TotalRead = 0u;
        while (TotalRead < ByteLength)
        {
            const ssize_t R = ::pread(
                Fd,
                OutBytes.data() + TotalRead,
                ByteLength - TotalRead,
                static_cast<off_t>(ByteOffset + TotalRead));
            if (R <= 0)
            {
                ::close(Fd);
                OutBytes.clear();
                return false;
            }
            TotalRead += static_cast<size_t>(R);
        }
        ::close(Fd);
        return true;
#else
        std::ifstream In(FilePath, std::ios::binary);
        if (!In.is_open())
        {
            OutBytes.clear();
            return false;
        }
        In.seekg(static_cast<std::streamoff>(ByteOffset), std::ios::beg);
        if (!In.read(reinterpret_cast<char*>(OutBytes.data()), static_cast<std::streamsize>(ByteLength)))
        {
            OutBytes.clear();
            return false;
        }
        return true;
#endif
    }
};
