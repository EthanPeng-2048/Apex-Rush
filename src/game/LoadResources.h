#pragma once

#include <algorithm>
#include <utility>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>

import rush.engine.render;
import rush.engine.core;

namespace apex {

// Single producer rendezvous. The loader keeps CPU buffers alive until the
// graphics thread has copied them. No second copy of the whole scene, and
// no frame calls on the worker. Texture transfers may use a shared context;
// VAOs and scene submission always stay on the primary context.
class LoadResources final : public IRenderResources {
public:
    void BeginTextures() {
        IRenderer* target = nullptr;
        Submit([&](IRenderer& r) {
            if (r.PrepareTextureContext()) target = &r;
        });
        if (target && target->BindTextureContext()) textureRenderer_ = target;
    }
    void EndTextures() {
        if (textureRenderer_) textureRenderer_->ReleaseTextureContext();
        textureRenderer_ = nullptr;
    }
    void SetEnvironment(const Environment& env) override {
        Submit([&](IRenderer& r) { r.SetEnvironment(env); });
    }
    MeshHandle CreateMesh(const MeshData& data) override {
        MeshHandle handle = kInvalidMesh;
        Submit([&](IRenderer& r) { handle = r.CreateMesh(data); });
        return handle;
    }
    TextureHandle CreateTexture(const TextureData& data) override {
        TextureHandle handle = kInvalidTexture;
        TexturePyramid scratch;
        const auto prepared = scratch.Prepare(data);
        if (textureRenderer_) return textureRenderer_->CreateTexture(prepared);
        Submit([&](IRenderer& r) { handle = r.CreateTexture(prepared); });
        return handle;
    }
    void DestroyMesh(MeshHandle handle) override {
        Submit([&](IRenderer& r) { r.DestroyMesh(handle); });
    }
    void DestroyTexture(TextureHandle handle) override {
        Submit([&](IRenderer& r) { r.DestroyTexture(handle); });
    }

    // Drain a burst, never wait for CPU work. A single driver call is atomic.
    void Pump(IRenderer& renderer) {
        using namespace std::chrono;
        const auto deadline = steady_clock::now() + milliseconds(3);
        std::unique_lock lock(mutex_);
        while (request_) {
            request_(renderer);
            request_ = {};
            ready_.notify_one();
            if (steady_clock::now() >= deadline) break;
            ready_.wait_until(lock, std::min(deadline, steady_clock::now() + microseconds(100)),
                              [&] { return !!request_; });
        }
    }

private:
    using Request = std::function<void(IRenderer&)>;
    void Submit(Request request) {
        std::unique_lock lock(mutex_);
        request_ = std::move(request);
        ready_.notify_one();
        ready_.wait(lock, [&] { return !request_; });
    }
    IRenderer* textureRenderer_ = nullptr;  // worker only
    Request request_;
    std::mutex mutex_;
    std::condition_variable ready_;
};

}  // namespace apex
