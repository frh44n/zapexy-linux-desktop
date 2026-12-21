#pragma once

#include <android/native_window.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "zapexy/compositor/CompositorTypes.h"

namespace zapexy {

enum class PresentModePreference : int32_t {
    Fifo = 0,     // VSync-locked (VK_PRESENT_MODE_FIFO_KHR / eglSwapInterval(1))
    Mailbox = 1,  // Low-latency triple buffer (fallback to FIFO if unsupported)
    Immediate = 2 // Uncapped stress benchmark (fallback to Mailbox/FIFO)
};

struct VulkanCapabilities {
    bool initialized = false;
    std::string error;

    std::string deviceName;
    uint32_t vendorId = 0;
    uint32_t deviceId = 0;
    uint32_t driverVersion = 0;
    uint32_t apiVersion = 0;
    std::string deviceType;
    bool isAdreno650 = false;
    float timestampPeriodNs = 0.0f;
    bool timestampSupported = false;

    bool extSwapchain = false;
    bool extAndroidAhb = false;
    bool extExternalMemoryFd = false;
    bool extExternalMemoryDmaBuf = false;
    bool extDrmFormatModifier = false;
    bool extExternalSemaphoreFd = false;
    bool extExternalFenceFd = false;

    std::vector<std::string> supportedPresentModes;
    std::string activePresentMode;
    uint32_t currentSurfaceTransform = 0;
    uint32_t swapchainImageCount = 0;
    uint32_t swapchainWidth = 0;
    uint32_t swapchainHeight = 0;
};

struct RenderFrameResult {
    bool ok = false;
    bool swapchainOutOfDate = false;
    double cpuSubmitMs = 0.0;
    double gpuExecMs = 0.0;
    bool gpuTimingValid = false;
};

class VulkanRenderer {
public:
    VulkanRenderer() = default;
    ~VulkanRenderer();

    VulkanRenderer(const VulkanRenderer&) = delete;
    VulkanRenderer& operator=(const VulkanRenderer&) = delete;

    bool initialize(ANativeWindow* window,
                    uint32_t width,
                    uint32_t height,
                    PresentModePreference pref);
    void shutdown();

    bool recreateSwapchain(uint32_t width, uint32_t height, PresentModePreference pref);

    RenderFrameResult renderFrame(float timeSec,
                                  uint32_t instanceCount,
                                  float workloadFactor,
                                  const compositor::CompositorSceneSnapshot* wlScene = nullptr);

    const VulkanCapabilities& capabilities() const { return caps_; }
    VkDevice device() const { return device_; }
    VkPhysicalDevice physicalDevice() const { return physicalDevice_; }
    VkInstance instance() const { return instance_; }
    uint32_t graphicsQueueFamily() const { return graphicsQueueFamily_; }

private:
    static constexpr uint32_t kMaxFramesInFlight = 2;
    static constexpr uint32_t kMaxWaylandTextures = 16;

    struct PushConstants {
        float resolution[2];
        float timeSec;
        float workloadFactor;
        uint32_t instanceCount;
        uint32_t preTransformMode;
        float reserved[2];
    };

    struct SurfacePushConstants {
        float rectNdc[4];
        uint32_t swizzleBgra;
        uint32_t hasAlpha;
        float pad[2];
    };

    struct WaylandTextureEntry {
        uint32_t width = 0;
        uint32_t height = 0;
        uint64_t lastCommitSeq = 0;
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory imageMemory = VK_NULL_HANDLE;
        VkImageView imageView = VK_NULL_HANDLE;
        VkBuffer stagingBuffer = VK_NULL_HANDLE;
        VkDeviceMemory stagingMemory = VK_NULL_HANDLE;
        size_t stagingSize = 0;
        VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
        bool initializedLayout = false;
    };

    bool createInstance();
    bool pickPhysicalDevice();
    bool createDevice();
    bool createSurface(ANativeWindow* window);
    bool createSwapchain(uint32_t width, uint32_t height, PresentModePreference pref);
    void destroySwapchain();
    bool createRenderPass();
    bool createPipeline();
    bool createWaylandPipeline();
    void destroyWaylandResources();
    uint32_t findMemoryType(uint32_t typeFilter, VkMemoryPropertyFlags properties) const;
    WaylandTextureEntry* getOrCreateWaylandTexture(uint64_t uniqueId, uint32_t w, uint32_t h);
    void destroyTextureEntry(WaylandTextureEntry& e);
    bool createFramebuffers();
    bool createCommandResources();
    bool createSyncObjects();

    VkInstance instance_ = VK_NULL_HANDLE;
    VkPhysicalDevice physicalDevice_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue graphicsQueue_ = VK_NULL_HANDLE;
    uint32_t graphicsQueueFamily_ = UINT32_MAX;

    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat swapchainFormat_ = VK_FORMAT_R8G8B8A8_UNORM;
    VkExtent2D swapchainExtent_{0, 0};

    std::vector<VkImage> swapchainImages_;
    std::vector<VkImageView> swapchainImageViews_;
    std::vector<VkFramebuffer> framebuffers_;

    VkRenderPass renderPass_ = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;

    // Stage 3 Wayland surface compositing pipeline
    VkDescriptorSetLayout wlDescLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool wlDescPool_ = VK_NULL_HANDLE;
    VkSampler wlSampler_ = VK_NULL_HANDLE;
    VkPipelineLayout wlPipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline wlPipeline_ = VK_NULL_HANDLE;
    std::unordered_map<uint64_t, WaylandTextureEntry> wlTextures_;

    VkCommandPool commandPool_ = VK_NULL_HANDLE;
    std::array<VkCommandBuffer, kMaxFramesInFlight> commandBuffers_{};
    std::array<VkSemaphore, kMaxFramesInFlight> imageAvailableSemaphores_{};
    std::array<VkSemaphore, kMaxFramesInFlight> renderFinishedSemaphores_{};
    std::array<VkFence, kMaxFramesInFlight> inFlightFences_{};
    std::array<bool, kMaxFramesInFlight> frameQuerySubmitted_{false, false};

    VkQueryPool timestampQueryPool_ = VK_NULL_HANDLE;
    uint32_t currentFrame_ = 0;
    ANativeWindow* window_ = nullptr;
    VulkanCapabilities caps_{};
};

} // namespace zapexy
