#pragma once

#include "glass_state.h"

#define VK_USE_PLATFORM_WAYLAND_KHR
#include <vulkan/vulkan.h>
#include <wayland-client.h>

#include <cstdint>
#include <vector>

namespace liquiddock {

struct GlassPillDraw {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    float radius = 22.0f;
    float opacity = 1.0f;
    float snowAmount = 0.0f; // > 0 renders procedural winter snowdrifts along top edge
};

struct GlassUiDraw {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    float opacity = 1.0f;
};

class GlassRenderer {
public:
    GlassRenderer() = default;
    ~GlassRenderer();

    bool init(wl_display *wlDisplay, wl_surface *wlSurface, int width, int height);
    void shutdown();

    void resize(int width, int height);
    void uploadBackdropRgba(const uint8_t *rgba, int width, int height);
    void uploadUiBgraPremul(const uint8_t *bgra, int width, int height);

    // Renders real-time Liquid Glass pills (Vulkan SPIR-V port of almazium glass.glsl) + UI overlay.
    // Optional uiRect scales/positions/fades the cached UI texture entirely on the GPU at 240Hz!
    [[nodiscard]] bool renderFrame(const GlassStateSnapshot &optics,
                     const GlassPillDraw *pills, int pillCount,
                     bool drawGlass,
                     const GlassUiDraw *uiRect = nullptr);

    bool isReady() const { return m_ready; }
    bool hasBackdrop() const { return m_hasBackdrop; }

private:
    struct VkTex {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkFramebuffer fbo = VK_NULL_HANDLE;
        VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
        int w = 0;
        int h = 0;
    };

    struct VkStaging {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        void *mapped = nullptr;
        VkDeviceSize size = 0;
    };

    bool createSwapchain();
    void destroySwapchain();
    bool ensureTexture(VkTex &tex, int w, int h, VkFormat fmt, VkImageUsageFlags usage, bool withFbo);
    void destroyTexture(VkTex &tex);
    bool ensureStaging(VkStaging &st, VkDeviceSize bytes);
    void destroyStaging(VkStaging &st);
    void updateDescriptors();

    VkSurfaceKHR m_vkSurface = VK_NULL_HANDLE;
    VkSwapchainKHR m_swapchain = VK_NULL_HANDLE;
    VkFormat m_swapFormat = VK_FORMAT_B8G8R8A8_UNORM;
    VkExtent2D m_swapExtent{0, 0};
    std::vector<VkImage> m_swapImages;
    std::vector<VkImageView> m_swapViews;
    std::vector<VkFramebuffer> m_swapFramebuffers;

    VkCommandBuffer m_cmdBuf = VK_NULL_HANDLE;
    VkSemaphore m_imgAvailSem = VK_NULL_HANDLE;
    VkSemaphore m_renderDoneSem = VK_NULL_HANDLE;
    VkFence m_inFlightFence = VK_NULL_HANDLE;

    VkDescriptorPool m_descPool = VK_NULL_HANDLE;
    VkDescriptorSet m_dsBlurH = VK_NULL_HANDLE;
    VkDescriptorSet m_dsBlurV = VK_NULL_HANDLE;
    VkDescriptorSet m_dsGlass = VK_NULL_HANDLE;
    VkDescriptorSet m_dsGlassSharp = VK_NULL_HANDLE;
    VkDescriptorSet m_dsUi = VK_NULL_HANDLE;
    bool m_descDirty = true;

    VkTex m_sceneTex;
    VkTex m_uiTex;
    VkTex m_blurTexA;
    VkTex m_blurTexB;
    float m_cachedBlurRadius = -1.0f;

    VkStaging m_sceneStaging;
    VkStaging m_uiStaging;

    std::vector<uint8_t> m_pendingScene;
    int m_pendingSceneW = 0, m_pendingSceneH = 0;
    bool m_sceneDirty = false;

    std::vector<uint8_t> m_pendingUi;
    int m_pendingUiW = 0, m_pendingUiH = 0;
    bool m_uiDirty = false;

    int m_width = 0;
    int m_height = 0;
    bool m_needsSwapRecreate = false;
    bool m_ready = false;
    bool m_hasBackdrop = false;
};

} // namespace liquiddock
