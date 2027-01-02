#include "ParallelObjImporter.h"
#include "MeshProcessor.h"
#include "HAL/TaskGraph.h"

#include <charconv>
#include <cstdio>
#include <cstring>
#include <unordered_map>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#elif defined(__linux__) || defined(__unix__)
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace
{
    std::wstring Utf8ToWidePath(const FString& Utf8)
    {
#ifdef _WIN32
        if (Utf8.empty()) return {};
        const int Len = MultiByteToWideChar(CP_UTF8, 0, Utf8.c_str(), static_cast<int>(Utf8.size()), nullptr, 0);
        if (Len <= 0) return {};
        std::wstring Wide(static_cast<size_t>(Len), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, Utf8.c_str(), static_cast<int>(Utf8.size()), Wide.data(), Len);
        return Wide;
#else
        return {};
#endif
    }

    FString FormatSizeMB(uint64 Bytes)
    {
        char Buf[32]{};
        std::snprintf(Buf, sizeof(Buf), "%.1f MB", static_cast<double>(Bytes) / (1024.0 * 1024.0));
        return FString(Buf);
    }

    FString FormatCountW(uint64 Count)
    {
        char Buf[32]{};
        if (Count >= 10000)
        {
            std::snprintf(Buf, sizeof(Buf), "%.1f万", static_cast<double>(Count) / 10000.0);
        }
        else
        {
            std::snprintf(Buf, sizeof(Buf), "%llu", static_cast<unsigned long long>(Count));
        }
        return FString(Buf);
    }

    FString ToLowerExtObj(FStringView Path)
    {
        FString Ext = std::filesystem::path(Path).extension().string();
        std::transform(Ext.begin(), Ext.end(), Ext.begin(), [](unsigned char C) {
            return static_cast<char>(std::tolower(C));
        });
        return Ext;
    }

    // RAII zero-copy file mapping with ifstream fallback
    class FMappedFileView
    {
    public:
        ~FMappedFileView() { Close(); }

        bool Open(const FString& FilePath)
        {
            Close();
#ifdef _WIN32
            const std::wstring WPath = Utf8ToWidePath(FilePath);
            hFile = CreateFileW(
                WPath.empty() ? std::filesystem::path(FilePath).wstring().c_str() : WPath.c_str(),
                GENERIC_READ,
                FILE_SHARE_READ,
                nullptr,
                OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
                nullptr);
            if (hFile != INVALID_HANDLE_VALUE)
            {
                LARGE_INTEGER Size{};
                if (GetFileSizeEx(hFile, &Size) && Size.QuadPart > 0)
                {
                    FileSize = static_cast<uint64>(Size.QuadPart);
                    hMapping = CreateFileMappingW(hFile, nullptr, PAGE_READONLY, 0, 0, nullptr);
                    if (hMapping)
                    {
                        MappedPtr = static_cast<const char*>(MapViewOfFile(hMapping, FILE_MAP_READ, 0, 0, 0));
                        if (MappedPtr)
                        {
                            return true;
                        }
                    }
                }
                Close();
            }
#elif defined(__linux__) || defined(__unix__)
            PosixFd = ::open(FilePath.c_str(), O_RDONLY);
            if (PosixFd >= 0)
            {
                struct stat St{};
                if (::fstat(PosixFd, &St) == 0 && St.st_size > 0)
                {
                    FileSize = static_cast<uint64>(St.st_size);
                    void* Ptr = ::mmap(nullptr, static_cast<size_t>(FileSize), PROT_READ, MAP_PRIVATE, PosixFd, 0);
                    if (Ptr != MAP_FAILED)
                    {
                        ::madvise(Ptr, static_cast<size_t>(FileSize), MADV_SEQUENTIAL);
                        MappedPtr = static_cast<const char*>(Ptr);
                        return true;
                    }
                }
                Close();
            }
#endif
            // Fallback: read entire file into memory buffer
            std::ifstream In(std::filesystem::path(FilePath), std::ios::binary | std::ios::ate);
            if (!In.is_open()) return false;
            const std::streampos EndPos = In.tellg();
            if (EndPos <= 0) return false;
            FileSize = static_cast<uint64>(EndPos);
            FallbackBuf.resize(FileSize);
            In.seekg(0, std::ios::beg);
            if (!In.read(FallbackBuf.data(), static_cast<std::streamsize>(FileSize)))
            {
                FallbackBuf.clear();
                FileSize = 0;
                return false;
            }
            MappedPtr = FallbackBuf.data();
            return true;
        }

        void Close()
        {
#ifdef _WIN32
            if (MappedPtr && FallbackBuf.empty())
            {
                UnmapViewOfFile(MappedPtr);
            }
            if (hMapping)
            {
                CloseHandle(hMapping);
                hMapping = nullptr;
            }
            if (hFile != INVALID_HANDLE_VALUE)
            {
                CloseHandle(hFile);
                hFile = INVALID_HANDLE_VALUE;
            }
#elif defined(__linux__) || defined(__unix__)
            if (MappedPtr && FallbackBuf.empty() && FileSize > 0)
            {
                ::munmap(const_cast<char*>(MappedPtr), static_cast<size_t>(FileSize));
            }
            if (PosixFd >= 0)
            {
                ::close(PosixFd);
                PosixFd = -1;
            }
#endif
            MappedPtr = nullptr;
            FileSize = 0;
            FallbackBuf.clear();
            FallbackBuf.shrink_to_fit();
        }

        const char* Data() const { return MappedPtr; }
        uint64 Size() const { return FileSize; }

    private:
#ifdef _WIN32
        HANDLE hFile = INVALID_HANDLE_VALUE;
        HANDLE hMapping = nullptr;
#elif defined(__linux__) || defined(__unix__)
        int PosixFd = -1;
#endif
        const char* MappedPtr = nullptr;
        uint64 FileSize = 0;
        TArray<char> FallbackBuf;
    };

    inline bool IsObjSpace(char C)
    {
        return C == ' ' || C == '\t';
    }

    inline const char* SkipSpaces(const char* P, const char* End)
    {
        while (P < End && IsObjSpace(*P)) ++P;
        return P;
    }

    inline const char* FindLineEnd(const char* P, const char* End)
    {
        const void* Nl = std::memchr(P, '\n', static_cast<size_t>(End - P));
        return Nl ? static_cast<const char*>(Nl) : End;
    }

    inline const char* TrimLineRight(const char* Start, const char* End)
    {
        while (End > Start && (End[-1] == '\r' || End[-1] == ' ' || End[-1] == '\t'))
        {
            --End;
        }
        return End;
    }

    // Fast zero-allocation floating-point parser (handles sign, integer, fraction, exponent)
    inline bool ParseFastFloat(const char*& P, const char* End, float& OutVal)
    {
        P = SkipSpaces(P, End);
        if (P >= End) return false;

        double Sign = 1.0;
        if (*P == '-') { Sign = -1.0; ++P; }
        else if (*P == '+') { ++P; }

        double IntPart = 0.0;
        bool bHasDigit = false;
        while (P < End && static_cast<unsigned>(*P - '0') < 10u)
        {
            IntPart = IntPart * 10.0 + static_cast<double>(*P - '0');
            ++P;
            bHasDigit = true;
        }

        double FracPart = 0.0;
        double FracScale = 1.0;
        if (P < End && *P == '.')
        {
            ++P;
            while (P < End && static_cast<unsigned>(*P - '0') < 10u)
            {
                FracPart = FracPart * 10.0 + static_cast<double>(*P - '0');
                FracScale *= 10.0;
                ++P;
                bHasDigit = true;
            }
        }

        if (!bHasDigit) return false;
        double Value = IntPart + (FracPart / FracScale);

        if (P < End && (*P == 'e' || *P == 'E'))
        {
            const char* ExpStart = P;
            ++P;
            int ExpSign = 1;
            if (P < End && *P == '-') { ExpSign = -1; ++P; }
            else if (P < End && *P == '+') { ++P; }
            int ExpVal = 0;
            bool bExpDigit = false;
            while (P < End && static_cast<unsigned>(*P - '0') < 10u)
            {
                if (ExpVal < 308) ExpVal = ExpVal * 10 + (*P - '0');
                ++P;
                bExpDigit = true;
            }
            if (bExpDigit)
            {
                static constexpr double Pow10Small[16] = {
                    1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7,
                    1e8, 1e9, 1e10, 1e11, 1e12, 1e13, 1e14, 1e15
                };
                if (ExpVal < 16)
                {
                    Value = (ExpSign > 0) ? (Value * Pow10Small[ExpVal]) : (Value / Pow10Small[ExpVal]);
                }
                else
                {
                    Value *= std::pow(10.0, static_cast<double>(ExpSign * ExpVal));
                }
            }
            else
            {
                P = ExpStart;
            }
        }

        OutVal = static_cast<float>(Sign * Value);
        return true;
    }

    inline bool ParseFastInt(const char*& P, const char* End, int32& OutVal)
    {
        if (P >= End) return false;
        int32 Sign = 1;
        if (*P == '-') { Sign = -1; ++P; }
        else if (*P == '+') { ++P; }
        int32 Val = 0;
        bool bHasDigit = false;
        while (P < End && static_cast<unsigned>(*P - '0') < 10u)
        {
            Val = Val * 10 + (*P - '0');
            ++P;
            bHasDigit = true;
        }
        if (!bHasDigit) return false;
        OutVal = Sign * Val;
        return true;
    }

    // Parse an OBJ face token: v | v/vt | v//vn | v/vt/vn
    // Returns 1-based positive indices directly, or negative relative indices as negative numbers;
    // INT32_MIN means "attribute not specified".
    inline bool ParseFaceVertex(const char*& P, const char* End, int32& OutV, int32& OutVT, int32& OutVN)
    {
        OutV = 0;
        OutVT = INT32_MIN;
        OutVN = INT32_MIN;
        P = SkipSpaces(P, End);
        if (P >= End) return false;

        if (!ParseFastInt(P, End, OutV) || OutV == 0)
        {
            return false;
        }

        if (P < End && *P == '/')
        {
            ++P;
            if (P < End && *P != '/' && !IsObjSpace(*P))
            {
                int32 VT = 0;
                if (ParseFastInt(P, End, VT) && VT != 0)
                {
                    OutVT = VT;
                }
            }
            if (P < End && *P == '/')
            {
                ++P;
                if (P < End && !IsObjSpace(*P))
                {
                    int32 VN = 0;
                    if (ParseFastInt(P, End, VN) && VN != 0)
                    {
                        OutVN = VN;
                    }
                }
            }
        }

        // Advance past any trailing non-space characters in this token
        while (P < End && !IsObjSpace(*P)) ++P;
        return true;
    }

    struct FRawObjTri
    {
        int32 V[3]{};
        int32 VT[3]{ INT32_MIN, INT32_MIN, INT32_MIN };
        int32 VN[3]{ INT32_MIN, INT32_MIN, INT32_MIN };
        uint32 LocalMatId = 0;
    };

    struct FNegIndexFixup
    {
        uint32 TriIdx = 0;
        uint8 Corner = 0;
        uint8 Attr = 0; // 0=V, 1=VT, 2=VN
        int32 LocalRel = 0; // local count at face time + negative index
    };

    struct FObjChunkData
    {
        TArray<float> Pos;
        TArray<float> UV;
        TArray<float> Norm;
        TArray<FRawObjTri> Tris;
        TArray<FNegIndexFixup> NegFixups;
        TArray<FString> LocalMatNames; // [0] = "" (inherit from previous chunk)
        std::unordered_map<FString, uint32> LocalMatLookup;
        TArray<FString> MtlLibs;
        TArray<uint32> GlobalMatIds;
        uint32 LastLocalMatId = 0;
        bool bUnsupportedSyntax = false;

        uint32 PosOffset = 0;
        uint32 UVOffset = 0;
        uint32 NormOffset = 0;

        FObjChunkData()
        {
            LocalMatNames.emplace_back("");
        }

        uint32 GetOrAddLocalMaterial(const FString& Name)
        {
            auto It = LocalMatLookup.find(Name);
            if (It != LocalMatLookup.end())
            {
                return It->second;
            }
            const uint32 Id = static_cast<uint32>(LocalMatNames.size());
            LocalMatNames.push_back(Name);
            LocalMatLookup.emplace(Name, Id);
            return Id;
        }
    };

    // Strip MTL texture option flags (-bm 1.0, -s 1 1 1, -o 0 0 0, -t 0 0 0, -clamp on, etc.)
    FString ExtractMtlTexturePath(const FString& RawLine, const std::filesystem::path& BaseDir)
    {
        size_t Pos = 0;
        const size_t Len = RawLine.size();
        auto SkipWs = [&]() { while (Pos < Len && (RawLine[Pos] == ' ' || RawLine[Pos] == '\t')) ++Pos; };
        auto ReadTok = [&]() -> FString
        {
            SkipWs();
            const size_t S = Pos;
            while (Pos < Len && RawLine[Pos] != ' ' && RawLine[Pos] != '\t') ++Pos;
            return RawLine.substr(S, Pos - S);
        };

        while (Pos < Len)
        {
            SkipWs();
            if (Pos >= Len) break;
            if (RawLine[Pos] != '-')
            {
                FString Rel = RawLine.substr(Pos);
                while (!Rel.empty() && (Rel.back() == ' ' || Rel.back() == '\t' || Rel.back() == '\r'))
                {
                    Rel.pop_back();
                }
                if (Rel.empty()) return {};
                std::replace(Rel.begin(), Rel.end(), '\\', '/');
                std::filesystem::path TexP = std::filesystem::path(Rel);
                return (TexP.is_absolute() ? TexP : (BaseDir / TexP)).generic_string();
            }
            const FString Opt = ReadTok();
            if (Opt == "-o" || Opt == "-s" || Opt == "-t")
            {
                // Up to 3 optional floats
                for (int k = 0; k < 3; ++k)
                {
                    const size_t Saved = Pos;
                    const FString T = ReadTok();
                    char* EndPtr = nullptr;
                    std::strtod(T.c_str(), &EndPtr);
                    if (T.empty() || EndPtr == T.c_str() || *EndPtr != '\0')
                    {
                        Pos = Saved;
                        break;
                    }
                }
            }
            else if (Opt == "-mm")
            {
                ReadTok(); ReadTok();
            }
            else if (Opt == "-bm" || Opt == "-boost" || Opt == "-texres" || Opt == "-imfchan" ||
                     Opt == "-clamp" || Opt == "-blendu" || Opt == "-blendv" || Opt == "-cc")
            {
                ReadTok();
            }
            else
            {
                // Unknown option flag, assume single argument if next looks like value
                const size_t Saved = Pos;
                const FString Next = ReadTok();
                if (!Next.empty() && Next[0] == '-') Pos = Saved;
            }
        }
        return {};
    }

    void ParseMtlFile(
        const std::filesystem::path& MtlPath,
        const std::filesystem::path& BaseDir,
        TArray<FMaterialAssetData>& OutMaterials,
        std::unordered_map<FString, uint32>& OutMatLookup)
    {
        std::ifstream In(MtlPath, std::ios::binary);
        if (!In.is_open())
        {
            return;
        }

        int32 CurMatIdx = -1;
        std::unordered_map<uint32, bool> HasExplicitRoughness;
        std::unordered_map<uint32, bool> HasNs;
        std::unordered_map<uint32, float> ParsedNs;
        std::unordered_map<uint32, bool> HasExplicitKs;
        std::unordered_map<uint32, float> KsMax;

        FString Line;
        while (std::getline(In, Line))
        {
            if (!Line.empty() && Line.back() == '\r') Line.pop_back();
            const size_t First = Line.find_first_not_of(" \t");
            if (First == FString::npos || Line[First] == '#') continue;

            const size_t Space = Line.find_first_of(" \t", First);
            const FString Key = (Space == FString::npos) ? Line.substr(First) : Line.substr(First, Space - First);
            const FString Rest = (Space == FString::npos) ? FString() : Line.substr(Space + 1);
            const size_t ValStart = Rest.find_first_not_of(" \t");
            const FString Val = (ValStart == FString::npos) ? FString() : Rest.substr(ValStart);

            if (Key == "newmtl" && !Val.empty())
            {
                auto It = OutMatLookup.find(Val);
                if (It != OutMatLookup.end())
                {
                    CurMatIdx = static_cast<int32>(It->second);
                }
                else
                {
                    CurMatIdx = static_cast<int32>(OutMaterials.size());
                    FMaterialAssetData Mat;
                    Mat.Name = Val;
                    OutMaterials.push_back(std::move(Mat));
                    OutMatLookup.emplace(Val, static_cast<uint32>(CurMatIdx));
                }
                continue;
            }
            if (CurMatIdx < 0) continue;

            auto& Mat = OutMaterials[static_cast<size_t>(CurMatIdx)];
            if (Key == "Kd")
            {
                float R = 1.0f, G = 1.0f, B = 1.0f;
                if (std::sscanf(Val.c_str(), "%f %f %f", &R, &G, &B) >= 3)
                {
                    Mat.BaseColor[0] = R;
                    Mat.BaseColor[1] = G;
                    Mat.BaseColor[2] = B;
                }
            }
            else if (Key == "d")
            {
                float Alpha = 1.0f;
                if (std::sscanf(Val.c_str(), "%f", &Alpha) == 1)
                {
                    Mat.BaseColor[3] = std::clamp(Alpha, 0.0f, 1.0f);
                }
            }
            else if (Key == "Tr")
            {
                float Transp = 0.0f;
                if (std::sscanf(Val.c_str(), "%f", &Transp) == 1)
                {
                    Mat.BaseColor[3] = std::clamp(1.0f - Transp, 0.0f, 1.0f);
                }
            }
            else if (Key == "Ke")
            {
                float R = 0.0f, G = 0.0f, B = 0.0f;
                if (std::sscanf(Val.c_str(), "%f %f %f", &R, &G, &B) >= 3)
                {
                    Mat.EmissiveColor[0] = std::max(0.0f, R);
                    Mat.EmissiveColor[1] = std::max(0.0f, G);
                    Mat.EmissiveColor[2] = std::max(0.0f, B);
                }
            }
            else if (Key == "Pm")
            {
                float M = 0.0f;
                if (std::sscanf(Val.c_str(), "%f", &M) == 1)
                {
                    Mat.Metallic = std::clamp(M, 0.0f, 1.0f);
                }
            }
            else if (Key == "Pr")
            {
                float R = 0.55f;
                if (std::sscanf(Val.c_str(), "%f", &R) == 1)
                {
                    Mat.Roughness = std::clamp(R, 0.05f, 1.0f);
                    HasExplicitRoughness[static_cast<uint32>(CurMatIdx)] = true;
                }
            }
            else if (Key == "Ks")
            {
                float R = 0.0f, G = 0.0f, B = 0.0f;
                if (std::sscanf(Val.c_str(), "%f %f %f", &R, &G, &B) >= 3)
                {
                    HasExplicitKs[static_cast<uint32>(CurMatIdx)] = true;
                    KsMax[static_cast<uint32>(CurMatIdx)] = std::max({ R, G, B });
                }
            }
            else if (Key == "Ns")
            {
                float Ns = 100.0f;
                if (std::sscanf(Val.c_str(), "%f", &Ns) == 1)
                {
                    HasNs[static_cast<uint32>(CurMatIdx)] = true;
                    ParsedNs[static_cast<uint32>(CurMatIdx)] = Ns;
                }
            }
            else if (Key == "map_Kd")
            {
                const FString TexPath = ExtractMtlTexturePath(Val, BaseDir);
                if (!TexPath.empty()) Mat.AlbedoTexturePath = TexPath;
            }
            else if (Key == "map_Ke")
            {
                const FString TexPath = ExtractMtlTexturePath(Val, BaseDir);
                if (!TexPath.empty())
                {
                    Mat.EmissiveTexturePath = TexPath;
                    const float MaxEm = std::max({ Mat.EmissiveColor[0], Mat.EmissiveColor[1], Mat.EmissiveColor[2] });
                    if (MaxEm <= 1e-5f)
                    {
                        Mat.EmissiveColor[0] = 1.0f;
                        Mat.EmissiveColor[1] = 1.0f;
                        Mat.EmissiveColor[2] = 1.0f;
                    }
                }
            }
            else if (Key == "map_Pr" || Key == "map_Pm" || Key == "map_metallic" || Key == "map_roughness")
            {
                if (Mat.MetallicRoughnessTexturePath.empty())
                {
                    const FString TexPath = ExtractMtlTexturePath(Val, BaseDir);
                    if (!TexPath.empty()) Mat.MetallicRoughnessTexturePath = TexPath;
                }
            }
            else if (Key == "map_d")
            {
                const FString TexPath = ExtractMtlTexturePath(Val, BaseDir);
                if (!TexPath.empty())
                {
                    Mat.OpacityTexturePath = TexPath;
                }
                Mat.bAlphaMasked = true;
                Mat.bDoubleSided = true;
                Mat.AlphaCutoff = 0.5f;
            }
        }

        // Order-independent post-pass: explicitly zero-specular (Ks 0 0 0) diffuse materials are matte,
        // even if a legacy exporter emitted a default Ns (e.g., CornellBox-Original.mtl Ns 10.0).
        for (size_t i = 0; i < OutMaterials.size(); ++i)
        {
            const uint32 Idx = static_cast<uint32>(i);
            auto& Mat = OutMaterials[i];
            if (!HasExplicitRoughness[Idx] && Mat.MetallicRoughnessTexturePath.empty())
            {
                if (HasExplicitKs[Idx] && KsMax[Idx] <= 1e-4f)
                {
                    Mat.Roughness = 0.95f;
                }
                else if (HasNs[Idx])
                {
                    Mat.Roughness = std::clamp(std::sqrt(2.0f / (std::max(ParsedNs[Idx], 0.0f) + 2.0f)), 0.08f, 0.98f);
                }
            }
        }
    }

    inline FVector ConvertPosToUE(float X, float Y, float Z, float Scale, bool bConvert)
    {
        if (!bConvert)
        {
            return FVector(X * Scale, Y * Scale, Z * Scale);
        }
        return FVector(-Z * Scale, X * Scale, Y * Scale);
    }

    inline FVector ConvertNormToUE(float X, float Y, float Z, bool bConvert)
    {
        if (!bConvert)
        {
            return FVector(X, Y, Z).GetSafeNormal();
        }
        return FVector(-Z, X, Y).GetSafeNormal();
    }

    struct FVertexKey
    {
        int32 V = 0;
        int32 VT = -1;
        int32 VN = -1;

        bool operator==(const FVertexKey& Other) const
        {
            return V == Other.V && VT == Other.VT && VN == Other.VN;
        }
    };

    // Fast open-addressing hash map for (V, VT, VN) -> local vertex index
    class FVertexDedupTable
    {
    public:
        explicit FVertexDedupTable(size_t ExpectedCount)
        {
            size_t Cap = 64;
            while (Cap < ExpectedCount * 2) Cap <<= 1;
            Keys.resize(Cap);
            Values.assign(Cap, UINT32_MAX);
            Mask = Cap - 1;
        }

        uint32 FindOrInsert(const FVertexKey& K, uint32 NextIdx, bool& bInserted)
        {
            size_t H = HashKey(K) & Mask;
            while (true)
            {
                const uint32 Existing = Values[H];
                if (Existing == UINT32_MAX)
                {
                    Keys[H] = K;
                    Values[H] = NextIdx;
                    bInserted = true;
                    return NextIdx;
                }
                if (Keys[H] == K)
                {
                    bInserted = false;
                    return Existing;
                }
                H = (H + 1) & Mask;
            }
        }

    private:
        static size_t HashKey(const FVertexKey& K)
        {
            uint64 H = static_cast<uint64>(static_cast<uint32>(K.V)) * 0x9e3779b97f4a7c15ull;
            H ^= static_cast<uint64>(static_cast<uint32>(K.VT)) * 0xbf58476d1ce4e5b9ull;
            H ^= static_cast<uint64>(static_cast<uint32>(K.VN)) * 0x94d049bb133111ebull;
            H ^= (H >> 30);
            H *= 0xbf58476d1ce4e5b9ull;
            H ^= (H >> 27);
            return static_cast<size_t>(H);
        }

        TArray<FVertexKey> Keys;
        TArray<uint32> Values;
        size_t Mask = 0;
    };

    void ComputeBucketNormalsAndTangents(
        TArray<FStaticMeshVertex>& Vertices,
        const TArray<uint32>& Indices,
        bool bNeedNormals)
    {
        const size_t VertCount = Vertices.size();
        const size_t TriCount = Indices.size() / 3;
        if (VertCount == 0 || TriCount == 0) return;

        if (bNeedNormals)
        {
            TArray<FVector> NormAccum(VertCount, FVector(0.0f, 0.0f, 0.0f));
            for (size_t t = 0; t < TriCount; ++t)
            {
                const uint32 I0 = Indices[t * 3 + 0];
                const uint32 I1 = Indices[t * 3 + 1];
                const uint32 I2 = Indices[t * 3 + 2];
                const FVector P0(Vertices[I0].Position[0], Vertices[I0].Position[1], Vertices[I0].Position[2]);
                const FVector P1(Vertices[I1].Position[0], Vertices[I1].Position[1], Vertices[I1].Position[2]);
                const FVector P2(Vertices[I2].Position[0], Vertices[I2].Position[1], Vertices[I2].Position[2]);
                const FVector FN = FVector::CrossProduct(P1 - P0, P2 - P0);
                NormAccum[I0] = NormAccum[I0] + FN;
                NormAccum[I1] = NormAccum[I1] + FN;
                NormAccum[I2] = NormAccum[I2] + FN;
            }
            for (size_t v = 0; v < VertCount; ++v)
            {
                const float LenSq = NormAccum[v].SizeSquared();
                if (LenSq > 1e-12f)
                {
                    const FVector N = NormAccum[v] * (1.0f / std::sqrt(LenSq));
                    Vertices[v].Normal[0] = N.X;
                    Vertices[v].Normal[1] = N.Y;
                    Vertices[v].Normal[2] = N.Z;
                }
                else
                {
                    Vertices[v].Normal[0] = 0.0f;
                    Vertices[v].Normal[1] = 0.0f;
                    Vertices[v].Normal[2] = 1.0f;
                }
            }
        }

        // Compute MikkTSpace-style Gram-Schmidt tangents per vertex
        TArray<FVector> TanAccum(VertCount, FVector(0.0f, 0.0f, 0.0f));
        TArray<FVector> BitanAccum(VertCount, FVector(0.0f, 0.0f, 0.0f));
        for (size_t t = 0; t < TriCount; ++t)
        {
            const uint32 I0 = Indices[t * 3 + 0];
            const uint32 I1 = Indices[t * 3 + 1];
            const uint32 I2 = Indices[t * 3 + 2];
            const auto& V0 = Vertices[I0];
            const auto& V1 = Vertices[I1];
            const auto& V2 = Vertices[I2];

            const float E1x = V1.Position[0] - V0.Position[0];
            const float E1y = V1.Position[1] - V0.Position[1];
            const float E1z = V1.Position[2] - V0.Position[2];
            const float E2x = V2.Position[0] - V0.Position[0];
            const float E2y = V2.Position[1] - V0.Position[1];
            const float E2z = V2.Position[2] - V0.Position[2];

            const float DU1 = V1.UV[0] - V0.UV[0];
            const float DV1 = V1.UV[1] - V0.UV[1];
            const float DU2 = V2.UV[0] - V0.UV[0];
            const float DV2 = V2.UV[1] - V0.UV[1];

            const float Det = DU1 * DV2 - DU2 * DV1;
            if (std::abs(Det) < 1e-10f) continue;
            const float InvDet = 1.0f / Det;

            const FVector T((DV2 * E1x - DV1 * E2x) * InvDet, (DV2 * E1y - DV1 * E2y) * InvDet, (DV2 * E1z - DV1 * E2z) * InvDet);
            const FVector B((-DU2 * E1x + DU1 * E2x) * InvDet, (-DU2 * E1y + DU1 * E2y) * InvDet, (-DU2 * E1z + DU1 * E2z) * InvDet);

            TanAccum[I0] = TanAccum[I0] + T;
            TanAccum[I1] = TanAccum[I1] + T;
            TanAccum[I2] = TanAccum[I2] + T;
            BitanAccum[I0] = BitanAccum[I0] + B;
            BitanAccum[I1] = BitanAccum[I1] + B;
            BitanAccum[I2] = BitanAccum[I2] + B;
        }

        for (size_t v = 0; v < VertCount; ++v)
        {
            const FVector N(Vertices[v].Normal[0], Vertices[v].Normal[1], Vertices[v].Normal[2]);
            FVector T = TanAccum[v] - N * FVector::DotProduct(N, TanAccum[v]);
            const float LenSq = T.SizeSquared();
            if (LenSq > 1e-10f)
            {
                T = T * (1.0f / std::sqrt(LenSq));
                const float W = (FVector::DotProduct(FVector::CrossProduct(N, T), BitanAccum[v]) < 0.0f) ? -1.0f : 1.0f;
                Vertices[v].Tangent[0] = T.X;
                Vertices[v].Tangent[1] = T.Y;
                Vertices[v].Tangent[2] = T.Z;
                Vertices[v].Tangent[3] = W;
            }
            else
            {
                const FVector Up = (std::abs(N.Z) < 0.999f) ? FVector(0.0f, 0.0f, 1.0f) : FVector(1.0f, 0.0f, 0.0f);
                const FVector FallbackT = FVector::CrossProduct(Up, N).GetSafeNormal();
                Vertices[v].Tangent[0] = FallbackT.X;
                Vertices[v].Tangent[1] = FallbackT.Y;
                Vertices[v].Tangent[2] = FallbackT.Z;
                Vertices[v].Tangent[3] = 1.0f;
            }
        }
    }
}

bool FParallelObjImporter::CanImport(FStringView FilePath) const
{
    return ToLowerExtObj(FilePath) == ".obj";
}

TSharedPtr<UStaticMesh> FParallelObjImporter::ImportStaticMesh(const FString& FilePath, const FAssetImportOptions& Options)
{
    const auto TotalStart = std::chrono::steady_clock::now();
    const std::filesystem::path ObjPath(FilePath);
    const std::filesystem::path BaseDir = ObjPath.parent_path();
    const FString FileName = ObjPath.filename().string();

    FMappedFileView Mapped;
    if (!Mapped.Open(FilePath))
    {
        UNICORN_LOG(LogAssetCore, Error, "FParallelObjImporter 无法打开文件: %s", FilePath.c_str());
        return nullptr;
    }

    const uint64 FileSize = Mapped.Size();
    const uint64 TotalMB = std::max<uint64>(1u, (FileSize + (1024ull * 1024ull - 1)) / (1024ull * 1024ull));
    const uint32 Workers = std::max<uint32>(1u, FTaskGraph::Get().GetNumWorkers());

    if (Options.Progress)
    {
        Options.Progress->SetSourceInfo(FileName + " · " + FormatSizeMB(FileSize));
        Options.Progress->BeginStage(ESceneImportStage::ParsingGeometry, TotalMB, "MB", FileName + " (并行分块解析)");
    }

    // Determine newline-aligned chunk boundaries
    constexpr uint64 TargetChunkBytes = 4ull * 1024ull * 1024ull;
    uint32 NumChunks = 1;
    if (FileSize > 2ull * 1024ull * 1024ull)
    {
        const uint64 RawChunks = (FileSize + TargetChunkBytes - 1) / TargetChunkBytes;
        NumChunks = static_cast<uint32>(std::clamp<uint64>(RawChunks, Workers, Workers * 4u));
    }

    struct FByteRange { uint64 Start = 0; uint64 End = 0; };
    TArray<FByteRange> Ranges;
    Ranges.reserve(NumChunks);
    const char* BasePtr = Mapped.Data();
    uint64 PrevEnd = 0;
    for (uint32 c = 0; c < NumChunks; ++c)
    {
        if (PrevEnd >= FileSize) break;
        uint64 End = (c + 1 == NumChunks) ? FileSize : ((FileSize * (c + 1)) / NumChunks);
        if (End < PrevEnd) End = PrevEnd;
        if (End < FileSize)
        {
            const char* Nl = FindLineEnd(BasePtr + End, BasePtr + FileSize);
            End = (Nl < BasePtr + FileSize) ? static_cast<uint64>((Nl - BasePtr) + 1) : FileSize;
        }
        Ranges.push_back({ PrevEnd, End });
        PrevEnd = End;
    }
    NumChunks = static_cast<uint32>(Ranges.size());

    TArray<FObjChunkData> Chunks(NumChunks);
    std::atomic<uint64> BytesParsed{ 0 };
    std::atomic<bool> bAnyUnsupported{ false };

    FTaskGraph::Get().ParallelFor(NumChunks, [&](uint32 ChunkIdx)
    {
        if (Options.Progress && Options.Progress->IsCancelled()) return;

        const FByteRange R = Ranges[ChunkIdx];
        const uint64 ChunkLen = R.End - R.Start;
        FObjChunkData& Dst = Chunks[ChunkIdx];

        // Rough reserve heuristics to minimize reallocations
        Dst.Pos.reserve(static_cast<size_t>(ChunkLen / 48u) * 3u);
        Dst.UV.reserve(static_cast<size_t>(ChunkLen / 96u) * 2u);
        Dst.Norm.reserve(static_cast<size_t>(ChunkLen / 64u) * 3u);
        Dst.Tris.reserve(static_cast<size_t>(ChunkLen / 96u));

        const char* Cur = BasePtr + R.Start;
        const char* ChunkEnd = BasePtr + R.End;
        uint32 LineCounter = 0;
        TArray<int32> PolyV;
        TArray<int32> PolyVT;
        TArray<int32> PolyVN;
        PolyV.reserve(8);
        PolyVT.reserve(8);
        PolyVN.reserve(8);

        while (Cur < ChunkEnd)
        {
            if ((++LineCounter & 0xFFFu) == 0u)
            {
                if (Options.Progress && Options.Progress->IsCancelled()) return;
                if (bAnyUnsupported.load(std::memory_order_relaxed)) return;
            }

            const char* LineEnd = FindLineEnd(Cur, ChunkEnd);
            const char* P = SkipSpaces(Cur, LineEnd);
            const char* TrimEnd = TrimLineRight(P, LineEnd);
            Cur = (LineEnd < ChunkEnd) ? (LineEnd + 1) : ChunkEnd;

            if (P >= TrimEnd || *P == '#') continue;

            const char C0 = P[0];
            if (C0 == 'v')
            {
                if (P + 1 < TrimEnd && IsObjSpace(P[1]))
                {
                    P += 2;
                    float X = 0.0f, Y = 0.0f, Z = 0.0f;
                    if (ParseFastFloat(P, TrimEnd, X) &&
                        ParseFastFloat(P, TrimEnd, Y) &&
                        ParseFastFloat(P, TrimEnd, Z))
                    {
                        Dst.Pos.push_back(X);
                        Dst.Pos.push_back(Y);
                        Dst.Pos.push_back(Z);
                    }
                }
                else if (P + 2 < TrimEnd && P[1] == 't' && IsObjSpace(P[2]))
                {
                    P += 3;
                    float U = 0.0f, V = 0.0f;
                    if (ParseFastFloat(P, TrimEnd, U))
                    {
                        ParseFastFloat(P, TrimEnd, V);
                        Dst.UV.push_back(U);
                        Dst.UV.push_back(V);
                    }
                }
                else if (P + 2 < TrimEnd && P[1] == 'n' && IsObjSpace(P[2]))
                {
                    P += 3;
                    float X = 0.0f, Y = 0.0f, Z = 0.0f;
                    if (ParseFastFloat(P, TrimEnd, X) &&
                        ParseFastFloat(P, TrimEnd, Y) &&
                        ParseFastFloat(P, TrimEnd, Z))
                    {
                        Dst.Norm.push_back(X);
                        Dst.Norm.push_back(Y);
                        Dst.Norm.push_back(Z);
                    }
                }
                else if (P + 2 < TrimEnd && P[1] == 'p' && IsObjSpace(P[2]))
                {
                    Dst.bUnsupportedSyntax = true;
                    bAnyUnsupported.store(true, std::memory_order_release);
                    return;
                }
            }
            else if (C0 == 'f' && P + 1 < TrimEnd && IsObjSpace(P[1]))
            {
                P += 2;
                PolyV.clear();
                PolyVT.clear();
                PolyVN.clear();
                int32 V = 0, VT = INT32_MIN, VN = INT32_MIN;
                while (ParseFaceVertex(P, TrimEnd, V, VT, VN))
                {
                    PolyV.push_back(V);
                    PolyVT.push_back(VT);
                    PolyVN.push_back(VN);
                }
                const size_t N = PolyV.size();
                if (N < 3) continue;

                const int32 LocalVCount = static_cast<int32>(Dst.Pos.size() / 3);
                const int32 LocalVTCount = static_cast<int32>(Dst.UV.size() / 2);
                const int32 LocalVNCount = static_cast<int32>(Dst.Norm.size() / 3);

                for (size_t i = 1; i + 1 < N; ++i)
                {
                    const uint32 TriIdx = static_cast<uint32>(Dst.Tris.size());
                    const size_t Corners[3] = { 0, i, i + 1 };
                    FRawObjTri Tri;
                    Tri.LocalMatId = Dst.LastLocalMatId;
                    for (uint8 k = 0; k < 3; ++k)
                    {
                        const int32 cv = PolyV[Corners[k]];
                        const int32 cvt = PolyVT[Corners[k]];
                        const int32 cvn = PolyVN[Corners[k]];
                        if (cv > 0) Tri.V[k] = cv - 1;
                        else { Tri.V[k] = -1; Dst.NegFixups.push_back({ TriIdx, k, 0, LocalVCount + cv }); }

                        if (cvt > 0) Tri.VT[k] = cvt - 1;
                        else if (cvt != INT32_MIN && cvt < 0) { Tri.VT[k] = -1; Dst.NegFixups.push_back({ TriIdx, k, 1, LocalVTCount + cvt }); }
                        else Tri.VT[k] = -1;

                        if (cvn > 0) Tri.VN[k] = cvn - 1;
                        else if (cvn != INT32_MIN && cvn < 0) { Tri.VN[k] = -1; Dst.NegFixups.push_back({ TriIdx, k, 2, LocalVNCount + cvn }); }
                        else Tri.VN[k] = -1;
                    }
                    Dst.Tris.push_back(Tri);
                }
            }
            else if (C0 == 'u' && (TrimEnd - P) > 7 && std::memcmp(P, "usemtl", 6) == 0 && IsObjSpace(P[6]))
            {
                const char* NameStart = SkipSpaces(P + 7, TrimEnd);
                if (NameStart < TrimEnd)
                {
                    Dst.LastLocalMatId = Dst.GetOrAddLocalMaterial(FString(NameStart, static_cast<size_t>(TrimEnd - NameStart)));
                }
            }
            else if (C0 == 'm' && (TrimEnd - P) > 7 && std::memcmp(P, "mtllib", 6) == 0 && IsObjSpace(P[6]))
            {
                const char* LibStart = SkipSpaces(P + 7, TrimEnd);
                if (LibStart < TrimEnd)
                {
                    Dst.MtlLibs.emplace_back(LibStart, static_cast<size_t>(TrimEnd - LibStart));
                }
            }
            else if ((C0 == 'c' && (TrimEnd - P) > 7 && (std::memcmp(P, "cstype", 6) == 0 || std::memcmp(P, "curv ", 5) == 0)) ||
                     (C0 == 's' && (TrimEnd - P) > 5 && std::memcmp(P, "surf ", 5) == 0))
            {
                Dst.bUnsupportedSyntax = true;
                bAnyUnsupported.store(true, std::memory_order_release);
                return;
            }
        }

        const uint64 DoneBytes = BytesParsed.fetch_add(ChunkLen, std::memory_order_relaxed) + ChunkLen;
        if (Options.Progress)
        {
            const uint64 DoneMB = std::min<uint64>(TotalMB, static_cast<uint64>(DoneBytes) / (1024ull * 1024ull));
            Options.Progress->UpdateStage(
                ESceneImportStage::ParsingGeometry,
                DoneMB,
                TotalMB,
                FileName + " · " + FormatSizeMB(DoneBytes) + " / " + FormatSizeMB(FileSize));
        }
    });

    Mapped.Close();

    if (Options.Progress && Options.Progress->IsCancelled())
    {
        return nullptr;
    }
    if (bAnyUnsupported.load(std::memory_order_acquire))
    {
        UNICORN_LOG(LogAssetCore, Warning, "OBJ 含自由曲面/控制点语法，回退 Assimp 导入: %s", FilePath.c_str());
        return nullptr;
    }

    // Parse all referenced .mtl files
    auto Mesh = std::make_shared<UStaticMesh>();
    Mesh->SourcePath = FilePath;
    Mesh->Name = ObjPath.stem().string();
    std::unordered_map<FString, uint32> GlobalMatLookup;
    TArray<FString> SeenMtl;
    for (const auto& Ch : Chunks)
    {
        for (const auto& Lib : Ch.MtlLibs)
        {
            if (std::find(SeenMtl.begin(), SeenMtl.end(), Lib) != SeenMtl.end()) continue;
            SeenMtl.push_back(Lib);
            std::filesystem::path MtlPath = std::filesystem::path(Lib);
            if (!MtlPath.is_absolute()) MtlPath = BaseDir / MtlPath;
            ParseMtlFile(MtlPath, BaseDir, Mesh->RenderData.Materials, GlobalMatLookup);
        }
    }

    auto GetOrCreateGlobalMat = [&](const FString& Name) -> uint32
    {
        auto It = GlobalMatLookup.find(Name);
        if (It != GlobalMatLookup.end()) return It->second;
        const uint32 Idx = static_cast<uint32>(Mesh->RenderData.Materials.size());
        FMaterialAssetData Mat;
        Mat.Name = Name.empty() ? "DefaultMaterial" : Name;
        Mesh->RenderData.Materials.push_back(std::move(Mat));
        GlobalMatLookup.emplace(Mat.Name, Idx);
        return Idx;
    };

    if (Mesh->RenderData.Materials.empty())
    {
        GetOrCreateGlobalMat("DefaultMaterial");
    }

    // Resolve chunk-local material IDs to global material indices, carrying state across chunks
    uint32 CarriedGlobalMat = 0;
    for (auto& Ch : Chunks)
    {
        Ch.GlobalMatIds.resize(Ch.LocalMatNames.size(), CarriedGlobalMat);
        Ch.GlobalMatIds[0] = CarriedGlobalMat;
        for (size_t i = 1; i < Ch.LocalMatNames.size(); ++i)
        {
            Ch.GlobalMatIds[i] = GetOrCreateGlobalMat(Ch.LocalMatNames[i]);
        }
        if (Ch.LastLocalMatId > 0)
        {
            CarriedGlobalMat = Ch.GlobalMatIds[Ch.LastLocalMatId];
        }
    }

    // Compute prefix sums of global attribute counts
    uint32 TotalVerts = 0, TotalUVs = 0, TotalNorms = 0;
    uint64 TotalTris = 0;
    for (auto& Ch : Chunks)
    {
        Ch.PosOffset = TotalVerts;
        Ch.UVOffset = TotalUVs;
        Ch.NormOffset = TotalNorms;
        TotalVerts += static_cast<uint32>(Ch.Pos.size() / 3);
        TotalUVs += static_cast<uint32>(Ch.UV.size() / 2);
        TotalNorms += static_cast<uint32>(Ch.Norm.size() / 3);
        TotalTris += static_cast<uint64>(Ch.Tris.size());
    }

    if (TotalVerts == 0 || TotalTris == 0)
    {
        UNICORN_LOG(LogAssetCore, Error, "OBJ 文件不含有效三角网格: %s", FilePath.c_str());
        return nullptr;
    }

    if (Options.Progress)
    {
        Options.Progress->CompleteStage(
            ESceneImportStage::ParsingGeometry,
            FormatSizeMB(FileSize) + " · " + FormatCountW(TotalTris) + "面 · " +
            std::to_string(Mesh->RenderData.Materials.size()) + "材质");
    }

    // Stage: BuildingGeometry (parallel merge, material bucketing, vertex dedup, normals & tangents)
    const uint32 MatCount = static_cast<uint32>(Mesh->RenderData.Materials.size());
    if (Options.Progress)
    {
        Options.Progress->BeginStage(ESceneImportStage::BuildingGeometry, MatCount, "材质段", "合并属性与按材质归并...");
    }

    TArray<float> GlobalPos(static_cast<size_t>(TotalVerts) * 3u);
    TArray<float> GlobalUV(static_cast<size_t>(TotalUVs) * 2u);
    TArray<float> GlobalNorm(static_cast<size_t>(TotalNorms) * 3u);

    // Parallel copy of v/vt/vn into global flat arrays + fix negative indices + remap LocalMatId -> GlobalMatId
    FTaskGraph::Get().ParallelFor(NumChunks, [&](uint32 ChunkIdx)
    {
        auto& Ch = Chunks[ChunkIdx];
        if (!Ch.Pos.empty())
        {
            std::memcpy(GlobalPos.data() + static_cast<size_t>(Ch.PosOffset) * 3u, Ch.Pos.data(), Ch.Pos.size() * sizeof(float));
        }
        if (!Ch.UV.empty())
        {
            std::memcpy(GlobalUV.data() + static_cast<size_t>(Ch.UVOffset) * 2u, Ch.UV.data(), Ch.UV.size() * sizeof(float));
        }
        if (!Ch.Norm.empty())
        {
            std::memcpy(GlobalNorm.data() + static_cast<size_t>(Ch.NormOffset) * 3u, Ch.Norm.data(), Ch.Norm.size() * sizeof(float));
        }
        for (const auto& Fix : Ch.NegFixups)
        {
            auto& Tri = Ch.Tris[Fix.TriIdx];
            if (Fix.Attr == 0) Tri.V[Fix.Corner] = static_cast<int32>(Ch.PosOffset) + Fix.LocalRel;
            else if (Fix.Attr == 1) Tri.VT[Fix.Corner] = static_cast<int32>(Ch.UVOffset) + Fix.LocalRel;
            else if (Fix.Attr == 2) Tri.VN[Fix.Corner] = static_cast<int32>(Ch.NormOffset) + Fix.LocalRel;
        }
        for (auto& Tri : Ch.Tris)
        {
            Tri.LocalMatId = Ch.GlobalMatIds[Tri.LocalMatId];
        }
        // Release chunk attribute vectors early to keep peak RAM low
        Ch.Pos.clear(); Ch.Pos.shrink_to_fit();
        Ch.UV.clear(); Ch.UV.shrink_to_fit();
        Ch.Norm.clear(); Ch.Norm.shrink_to_fit();
        Ch.NegFixups.clear(); Ch.NegFixups.shrink_to_fit();
    });

    if (Options.Progress && Options.Progress->IsCancelled()) return nullptr;

    // Count triangles per material (sequential pass over chunk arrays is fast and avoids lock contention)
    TArray<uint64> MatTriCounts(MatCount, 0);
    for (const auto& Ch : Chunks)
    {
        for (const auto& Tri : Ch.Tris)
        {
            if (Tri.LocalMatId < MatCount)
            {
                ++MatTriCounts[Tri.LocalMatId];
            }
        }
    }

    // Build per-material bucket list (only non-empty materials)
    TArray<uint32> ActiveMatIds;
    TArray<int32> MatToBucket(MatCount, -1);
    for (uint32 m = 0; m < MatCount; ++m)
    {
        if (MatTriCounts[m] > 0)
        {
            MatToBucket[m] = static_cast<int32>(ActiveMatIds.size());
            ActiveMatIds.push_back(m);
        }
    }
    const uint32 ActiveBucketCount = static_cast<uint32>(ActiveMatIds.size());
    if (Options.Progress)
    {
        Options.Progress->UpdateStage(ESceneImportStage::BuildingGeometry, 0, ActiveBucketCount, "并行顶点去重与切线计算...");
    }

    // Partition each chunk's triangles by material via counting -> prefix-sum -> scatter into flat per-material slices
    struct FFlatTriRange { uint64 Begin = 0; uint64 End = 0; };
    TArray<FFlatTriRange> BucketRanges(ActiveBucketCount);
    uint64 RunningTriOffset = 0;
    TArray<uint64> BucketWriteCursor(ActiveBucketCount, 0);
    for (uint32 b = 0; b < ActiveBucketCount; ++b)
    {
        BucketRanges[b].Begin = RunningTriOffset;
        BucketWriteCursor[b] = RunningTriOffset;
        RunningTriOffset += MatTriCounts[ActiveMatIds[b]];
        BucketRanges[b].End = RunningTriOffset;
    }

    TArray<FRawObjTri> BucketedTris(RunningTriOffset);
    for (auto& Ch : Chunks)
    {
        for (const auto& Tri : Ch.Tris)
        {
            const int32 B = (Tri.LocalMatId < MatCount) ? MatToBucket[Tri.LocalMatId] : -1;
            if (B >= 0)
            {
                BucketedTris[BucketWriteCursor[static_cast<size_t>(B)]++] = Tri;
            }
        }
        Ch.Tris.clear();
        Ch.Tris.shrink_to_fit();
    }
    Chunks.clear();
    Chunks.shrink_to_fit();

    struct FBuiltBucket
    {
        uint32 MaterialIndex = 0;
        TArray<FStaticMeshVertex> Vertices;
        TArray<uint32> Indices;
    };
    TArray<FBuiltBucket> BuiltBuckets(ActiveBucketCount);
    std::atomic<uint32> CompletedBuckets{ 0 };

    FTaskGraph::Get().ParallelFor(ActiveBucketCount, [&](uint32 BucketIdx)
    {
        if (Options.Progress && Options.Progress->IsCancelled()) return;

        const FFlatTriRange Range = BucketRanges[BucketIdx];
        const uint64 TriCount = Range.End - Range.Begin;
        auto& Out = BuiltBuckets[BucketIdx];
        Out.MaterialIndex = ActiveMatIds[BucketIdx];
        if (TriCount == 0) return;

        Out.Indices.reserve(static_cast<size_t>(TriCount) * 3u);
        Out.Vertices.reserve(static_cast<size_t>(TriCount) + 16u);
        FVertexDedupTable Dedup(std::min<size_t>(static_cast<size_t>(TriCount) * 2u, 2000000u));

        bool bMissingNormal = false;
        const int32 MaxV = static_cast<int32>(TotalVerts);
        const int32 MaxVT = static_cast<int32>(TotalUVs);
        const int32 MaxVN = static_cast<int32>(TotalNorms);

        for (uint64 t = Range.Begin; t < Range.End; ++t)
        {
            const FRawObjTri& Tri = BucketedTris[t];
            uint32 TriIdxOut[3]{};
            bool bValidTri = true;
            for (int k = 0; k < 3; ++k)
            {
                if (Tri.V[k] < 0 || Tri.V[k] >= MaxV)
                {
                    bValidTri = false;
                    break;
                }
                const int32 VTI = (Tri.VT[k] >= 0 && Tri.VT[k] < MaxVT) ? Tri.VT[k] : -1;
                const int32 VNI = (Tri.VN[k] >= 0 && Tri.VN[k] < MaxVN) ? Tri.VN[k] : -1;
                if (VNI < 0) bMissingNormal = true;

                FVertexKey Key{ Tri.V[k], VTI, VNI };
                bool bInserted = false;
                const uint32 NextIdx = static_cast<uint32>(Out.Vertices.size());
                const uint32 LocalIdx = Dedup.FindOrInsert(Key, NextIdx, bInserted);
                if (bInserted)
                {
                    const size_t PO = static_cast<size_t>(Key.V) * 3u;
                    const FVector UEPos = ConvertPosToUE(GlobalPos[PO], GlobalPos[PO + 1], GlobalPos[PO + 2],
                        Options.UniformScale, Options.bConvertToUECoords);

                    FStaticMeshVertex Vert;
                    Vert.Position[0] = UEPos.X;
                    Vert.Position[1] = UEPos.Y;
                    Vert.Position[2] = UEPos.Z;

                    if (VNI >= 0)
                    {
                        const size_t NO = static_cast<size_t>(VNI) * 3u;
                        const FVector UEN = ConvertNormToUE(GlobalNorm[NO], GlobalNorm[NO + 1], GlobalNorm[NO + 2],
                            Options.bConvertToUECoords);
                        Vert.Normal[0] = UEN.X;
                        Vert.Normal[1] = UEN.Y;
                        Vert.Normal[2] = UEN.Z;
                    }
                    else
                    {
                        Vert.Normal[0] = 0.0f;
                        Vert.Normal[1] = 0.0f;
                        Vert.Normal[2] = 1.0f;
                    }

                    if (VTI >= 0)
                    {
                        const size_t UO = static_cast<size_t>(VTI) * 2u;
                        Vert.UV[0] = GlobalUV[UO];
                        Vert.UV[1] = 1.0f - GlobalUV[UO + 1]; // Match aiProcess_FlipUVs
                    }
                    Out.Vertices.push_back(Vert);
                }
                TriIdxOut[k] = LocalIdx;
            }

            if (bValidTri)
            {
                // ConvertPosToUE (x,y,z)->(-z,x,y) is a reflection (det = -1); swap (1, 2) to keep outward winding
                Out.Indices.push_back(TriIdxOut[0]);
                if (Options.bConvertToUECoords)
                {
                    Out.Indices.push_back(TriIdxOut[2]);
                    Out.Indices.push_back(TriIdxOut[1]);
                }
                else
                {
                    Out.Indices.push_back(TriIdxOut[1]);
                    Out.Indices.push_back(TriIdxOut[2]);
                }
            }
        }

        ComputeBucketNormalsAndTangents(Out.Vertices, Out.Indices, bMissingNormal);

        const uint32 Done = CompletedBuckets.fetch_add(1, std::memory_order_relaxed) + 1;
        if (Options.Progress)
        {
            Options.Progress->UpdateStage(
                ESceneImportStage::BuildingGeometry,
                Done,
                ActiveBucketCount,
                Mesh->RenderData.Materials[Out.MaterialIndex].Name);
        }
    });

    if (Options.Progress && Options.Progress->IsCancelled()) return nullptr;

    // Release raw global attribute buffers immediately
    GlobalPos.clear(); GlobalPos.shrink_to_fit();
    GlobalUV.clear(); GlobalUV.shrink_to_fit();
    GlobalNorm.clear(); GlobalNorm.shrink_to_fit();
    BucketedTris.clear(); BucketedTris.shrink_to_fit();

    // Merge built buckets into final LOD0 with one clean section per active material
    FStaticMeshLOD LOD0;
    TArray<uint32> BucketVertOffsets(ActiveBucketCount, 0);
    TArray<uint32> BucketIdxOffsets(ActiveBucketCount, 0);
    uint32 FinalVertCount = 0;
    uint32 FinalIdxCount = 0;
    for (uint32 b = 0; b < ActiveBucketCount; ++b)
    {
        BucketVertOffsets[b] = FinalVertCount;
        BucketIdxOffsets[b] = FinalIdxCount;
        FinalVertCount += static_cast<uint32>(BuiltBuckets[b].Vertices.size());
        FinalIdxCount += static_cast<uint32>(BuiltBuckets[b].Indices.size());
        if (!BuiltBuckets[b].Indices.empty())
        {
            LOD0.Sections.push_back({
                BuiltBuckets[b].MaterialIndex,
                BucketIdxOffsets[b],
                static_cast<uint32>(BuiltBuckets[b].Indices.size())
            });
        }
    }

    if (FinalVertCount == 0 || FinalIdxCount == 0)
    {
        UNICORN_LOG(LogAssetCore, Error, "OBJ 网格构建后无有效几何: %s", FilePath.c_str());
        return nullptr;
    }

    LOD0.Vertices.resize(FinalVertCount);
    LOD0.Indices.resize(FinalIdxCount);

    FTaskGraph::Get().ParallelFor(ActiveBucketCount, [&](uint32 b)
    {
        const auto& Src = BuiltBuckets[b];
        if (!Src.Vertices.empty())
        {
            std::memcpy(LOD0.Vertices.data() + BucketVertOffsets[b], Src.Vertices.data(),
                Src.Vertices.size() * sizeof(FStaticMeshVertex));
        }
        const uint32 VBase = BucketVertOffsets[b];
        const uint32 IBase = BucketIdxOffsets[b];
        for (size_t i = 0; i < Src.Indices.size(); ++i)
        {
            LOD0.Indices[IBase + i] = VBase + Src.Indices[i];
        }
    });
    BuiltBuckets.clear();
    BuiltBuckets.shrink_to_fit();

    if (Options.Progress)
    {
        Options.Progress->CompleteStage(
            ESceneImportStage::BuildingGeometry,
            FormatCountW(LOD0.Vertices.size()) + "顶点 · " + std::to_string(LOD0.Sections.size()) + "材质段");
    }

    // Stage: OptimizingMeshlets (LOD0 Vertex Cache + Overdraw + Meshlet clustering)
    if (Options.Progress)
    {
        Options.Progress->BeginStage(ESceneImportStage::OptimizingMeshlets, static_cast<uint64>(LOD0.Sections.size()) * 2u, "段", "LOD0 优化与 Meshlet 聚类...");
    }
    const auto OptStart = std::chrono::steady_clock::now();
    FMeshProcessor::OptimizeLOD(LOD0, Options.Progress);
    const float OptimizeSec = std::chrono::duration<float>(std::chrono::steady_clock::now() - OptStart).count();
    if (Options.Progress && Options.Progress->IsCancelled()) return nullptr;

    float BuildMeshletsSec = 0.0f;
    if (Options.bBuildMeshlets)
    {
        const auto MLStart = std::chrono::steady_clock::now();
        FMeshProcessor::BuildMeshlets(LOD0, Options.Progress, ESceneImportStage::OptimizingMeshlets, 0.5f, 0.5f);
        BuildMeshletsSec = std::chrono::duration<float>(std::chrono::steady_clock::now() - MLStart).count();
        if (Options.Progress && Options.Progress->IsCancelled()) return nullptr;
    }
    if (Options.Progress)
    {
        Options.Progress->CompleteStage(
            ESceneImportStage::OptimizingMeshlets,
            FormatCountW(LOD0.Meshlets.size()) + " Meshlets");
    }

    Mesh->RenderData.LocalBounds = FMeshProcessor::ComputeBounds(LOD0);
    Mesh->RenderData.LODs.push_back(std::move(LOD0));

    // Stage: GeneratingLODs (Nanite-style multi-level Cluster DAG down to 1 root cluster)
    float BuildDAGSec = 0.0f;
    if (Options.bGenerateLODs && Options.bBuildMeshlets && !Mesh->RenderData.LODs[0].Meshlets.empty())
    {
        if (Options.Progress)
        {
            Options.Progress->BeginStage(ESceneImportStage::GeneratingLODs, 12u, "级", "并行简化构建多级 Cluster DAG...");
        }
        const auto DAGStart = std::chrono::steady_clock::now();
        FMeshProcessor::BuildClusterDAG(Mesh->RenderData, Options.Progress);
        BuildDAGSec = std::chrono::duration<float>(std::chrono::steady_clock::now() - DAGStart).count();
        if (Options.Progress && Options.Progress->IsCancelled()) return nullptr;

        if (Options.Progress)
        {
            Options.Progress->CompleteStage(
                ESceneImportStage::GeneratingLODs,
                "LOD 0.." + std::to_string(Mesh->RenderData.ClusterDAG.MaxLODLevel) + " · " +
                FormatCountW(static_cast<uint32>(Mesh->RenderData.ClusterDAG.Clusters.size())) + " 簇");
        }
    }
    else if (Options.Progress)
    {
        Options.Progress->SkipStage(ESceneImportStage::GeneratingLODs, "网格较小，跳过 LOD1");
    }

    const float ElapsedSec = std::chrono::duration<float>(std::chrono::steady_clock::now() - TotalStart).count();
    const auto& FinalLOD0 = Mesh->RenderData.LODs[0];
    UNICORN_LOG(LogAssetCore, Display,
        "并行 OBJ 导入成功 [%s] (耗时 %.2fs: Optimize=%.2fs, BuildMeshlets=%.2fs, BuildClusterDAG=%.2fs, %u 线程): LOD=%zu, 顶点=%zu, 三角形=%zu, 材质=%zu, 合并段=%zu, Meshlets=%zu",
        Mesh->Name.c_str(),
        ElapsedSec,
        OptimizeSec,
        BuildMeshletsSec,
        BuildDAGSec,
        Workers,
        Mesh->RenderData.LODs.size(),
        FinalLOD0.Vertices.size(),
        FinalLOD0.Indices.size() / 3,
        Mesh->RenderData.Materials.size(),
        FinalLOD0.Sections.size(),
        FinalLOD0.Meshlets.size());

    return Mesh;
}
