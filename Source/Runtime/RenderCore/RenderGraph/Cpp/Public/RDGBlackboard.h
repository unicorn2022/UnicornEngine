#pragma once

#include "RDGBuilder.h"
#include <typeindex>

struct FPublishedPinInfo
{
    FString Name;
    FRDGTextureHandle Texture;
    uint32 InspectMode = 0; // Cast to/from EPinInspectMode in Renderer layer
};

// Frame-scoped data blackboard decoupling RDG render stages from hardcoded pipeline locals.
// Keeps RenderCore zero-dependency on Renderer types via type-erased struct storage.
class FRDGBlackboard
{
public:
    template<typename T>
    T& Set(T Value)
    {
        auto Ptr = std::make_shared<T>(std::move(Value));
        T& Ref = *Ptr;
        TypedData[std::type_index(typeid(T))] = std::move(Ptr);
        return Ref;
    }

    template<typename T>
    T* Find()
    {
        auto It = TypedData.find(std::type_index(typeid(T)));
        return (It != TypedData.end()) ? static_cast<T*>(It->second.get()) : nullptr;
    }

    template<typename T>
    const T* Find() const
    {
        auto It = TypedData.find(std::type_index(typeid(T)));
        return (It != TypedData.end()) ? static_cast<const T*>(It->second.get()) : nullptr;
    }

    template<typename T>
    T& GetOrCreate()
    {
        if (T* Existing = Find<T>())
        {
            return *Existing;
        }
        return Set(T{});
    }

    void SetTexture(const FString& Name, FRDGTextureHandle Handle)
    {
        NamedTextures[Name] = Handle;
    }

    FRDGTextureHandle GetTexture(const FString& Name) const
    {
        auto It = NamedTextures.find(Name);
        return (It != NamedTextures.end()) ? It->second : FRDGTextureHandle{};
    }

    void SetBuffer(const FString& Name, FRDGBufferHandle Handle)
    {
        NamedBuffers[Name] = Handle;
    }

    FRDGBufferHandle GetBuffer(const FString& Name) const
    {
        auto It = NamedBuffers.find(Name);
        return (It != NamedBuffers.end()) ? It->second : FRDGBufferHandle{};
    }

    void PublishPin(const FString& Name, FRDGTextureHandle Handle, uint32 InspectMode = 0)
    {
        if (Name.empty() || !Handle.IsValid())
        {
            return;
        }
        auto It = PinIndexMap.find(Name);
        if (It != PinIndexMap.end())
        {
            PublishedPins[It->second] = { Name, Handle, InspectMode };
            return;
        }
        PinIndexMap[Name] = PublishedPins.size();
        PublishedPins.push_back({ Name, Handle, InspectMode });
    }

    const FPublishedPinInfo* FindPin(const FString& Name) const
    {
        auto It = PinIndexMap.find(Name);
        return (It != PinIndexMap.end()) ? &PublishedPins[It->second] : nullptr;
    }

    const TArray<FPublishedPinInfo>& GetPublishedPins() const
    {
        return PublishedPins;
    }

private:
    TMap<std::type_index, std::shared_ptr<void>> TypedData;
    TMap<FString, FRDGTextureHandle> NamedTextures;
    TMap<FString, FRDGBufferHandle> NamedBuffers;
    TArray<FPublishedPinInfo> PublishedPins;
    TMap<FString, size_t> PinIndexMap;
};
