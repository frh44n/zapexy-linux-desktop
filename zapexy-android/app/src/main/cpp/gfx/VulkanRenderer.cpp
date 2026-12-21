#include "gfx/VulkanRenderer.h"

#include "compositor_scene_frag.h"
#include "compositor_scene_vert.h"

#include <android/log.h>

#include <algorithm>
#include <chrono>
#include <cstring>

#define LOG_TAG "ZapexyVulkan"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace zapexy {
namespace {

const char* physicalDeviceTypeStr(VkPhysicalDeviceType type) {
    switch (type) {
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return "Integrated GPU";
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return "Discrete GPU";
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return "Virtual GPU";
        case VK_PHYSICAL_DEVICE_TYPE_CPU: return "CPU";
        default: return "Other";
    }
}

const char* presentModeStr(VkPresentModeKHR mode) {
    switch (mode) {
        case VK_PRESENT_MODE_IMMEDIATE_KHR: return "IMMEDIATE";
        case VK_PRESENT_MODE_MAILBOX_KHR: return "MAILBOX";
        case VK_PRESENT_MODE_FIFO_KHR: return "FIFO";
        case VK_PRESENT_MODE_FIFO_RELAXED_KHR: return "FIFO_RELAXED";
        default: return "OTHER";
    }
}

bool containsCaseInsensitive(const std::string& haystack, const char* needle) {
    std::string lowerH = haystack;
    std::string lowerN = needle;
    std::transform(lowerH.begin(), lowerH.end(), lowerH.begin(), ::tolower);
    std::transform(lowerN.begin(), lowerN.end(), lowerN.begin(), ::tolower);
    return lowerH.find(lowerN) != std::string::npos;
}

} // namespace

VulkanRenderer::~VulkanRenderer() {
    shutdown();
}

bool VulkanRenderer::initialize(ANativeWindow* window,
                                uint32_t width,
                                uint32_t height,
                                PresentModePreference pref) {
    shutdown();
    caps_ = VulkanCapabilities{};
    window_ = window;

    if (!window_) {
        caps_.error = "ANativeWindow is null";
        return false;
    }

    if (!createInstance()) return false;
    if (!createSurface(window_)) return false;
    if (!pickPhysicalDevice()) return false;
    if (!createDevice()) return false;
    if (!createSwapchain(width, height, pref)) return false;
    if (!createRenderPass()) return false;
    if (!createPipeline()) return false;
    if (!createFramebuffers()) return false;
    if (!createCommandResources()) return false;
    if (!createSyncObjects()) return false;

    caps_.initialized = true;
    LOGI("Vulkan initialized: %s (vendor=0x%04x, device=0x%04x, api=%u.%u.%u, mode=%s)",
         caps_.deviceName.c_str(),
         caps_.vendorId,
         caps_.deviceId,
         VK_API_VERSION_MAJOR(caps_.apiVersion),
         VK_API_VERSION_MINOR(caps_.apiVersion),
         VK_API_VERSION_PATCH(caps_.apiVersion),
         caps_.activePresentMode.c_str());
    return true;
}

void VulkanRenderer::shutdown() {
    if (device_ != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(device_);
    }

    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        if (inFlightFences_[i] != VK_NULL_HANDLE) {
            vkDestroyFence(device_, inFlightFences_[i], nullptr);
            inFlightFences_[i] = VK_NULL_HANDLE;
        }
        if (renderFinishedSemaphores_[i] != VK_NULL_HANDLE) {
            vkDestroySemaphore(device_, renderFinishedSemaphores_[i], nullptr);
            renderFinishedSemaphores_[i] = VK_NULL_HANDLE;
        }
        if (imageAvailableSemaphores_[i] != VK_NULL_HANDLE) {
            vkDestroySemaphore(device_, imageAvailableSemaphores_[i], nullptr);
            imageAvailableSemaphores_[i] = VK_NULL_HANDLE;
        }
        frameQuerySubmitted_[i] = false;
    }

    if (timestampQueryPool_ != VK_NULL_HANDLE) {
        vkDestroyQueryPool(device_, timestampQueryPool_, nullptr);
        timestampQueryPool_ = VK_NULL_HANDLE;
    }

    if (commandPool_ != VK_NULL_HANDLE) {
        vkDestroyCommandPool(device_, commandPool_, nullptr);
        commandPool_ = VK_NULL_HANDLE;
    }

    destroySwapchain();

    if (pipeline_ != VK_NULL_HANDLE) {
        vkDestroyPipeline(device_, pipeline_, nullptr);
        pipeline_ = VK_NULL_HANDLE;
    }
    if (pipelineLayout_ != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(device_, pipelineLayout_, nullptr);
        pipelineLayout_ = VK_NULL_HANDLE;
    }
    if (renderPass_ != VK_NULL_HANDLE) {
        vkDestroyRenderPass(device_, renderPass_, nullptr);
        renderPass_ = VK_NULL_HANDLE;
    }
    if (device_ != VK_NULL_HANDLE) {
        vkDestroyDevice(device_, nullptr);
        device_ = VK_NULL_HANDLE;
    }
    if (surface_ != VK_NULL_HANDLE && instance_ != VK_NULL_HANDLE) {
        vkDestroySurfaceKHR(instance_, surface_, nullptr);
        surface_ = VK_NULL_HANDLE;
    }
    if (instance_ != VK_NULL_HANDLE) {
        vkDestroyInstance(instance_, nullptr);
        instance_ = VK_NULL_HANDLE;
    }

    physicalDevice_ = VK_NULL_HANDLE;
    graphicsQueue_ = VK_NULL_HANDLE;
    graphicsQueueFamily_ = UINT32_MAX;
    currentFrame_ = 0;
    caps_.initialized = false;
}

bool VulkanRenderer::createInstance() {
    uint32_t apiVer = VK_API_VERSION_1_0;
    auto pfnEnumVer = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
        vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"));
    if (pfnEnumVer) {
        pfnEnumVer(&apiVer);
    }

    VkApplicationInfo appInfo{};
    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName = "ZAPEXY Graphics Core";
    appInfo.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
    appInfo.pEngineName = "ZAPEXY Native Display Engine";
    appInfo.engineVersion = VK_MAKE_VERSION(0, 1, 0);
    appInfo.apiVersion = (apiVer >= VK_API_VERSION_1_1) ? VK_API_VERSION_1_1 : VK_API_VERSION_1_0;

    const char* extensions[] = {
        VK_KHR_SURFACE_EXTENSION_NAME,
        VK_KHR_ANDROID_SURFACE_EXTENSION_NAME,
    };

    VkInstanceCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci.pApplicationInfo = &appInfo;
    ci.enabledExtensionCount = 2;
    ci.ppEnabledExtensionNames = extensions;

    VkResult res = vkCreateInstance(&ci, nullptr, &instance_);
    if (res != VK_SUCCESS) {
        caps_.error = "vkCreateInstance failed: " + std::to_string(res);
        LOGE("%s", caps_.error.c_str());
        return false;
    }
    return true;
}

bool VulkanRenderer::createSurface(ANativeWindow* window) {
    VkAndroidSurfaceCreateInfoKHR ci{};
    ci.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR;
    ci.window = window;

    VkResult res = vkCreateAndroidSurfaceKHR(instance_, &ci, nullptr, &surface_);
    if (res != VK_SUCCESS) {
        caps_.error = "vkCreateAndroidSurfaceKHR failed: " + std::to_string(res);
        LOGE("%s", caps_.error.c_str());
        return false;
    }
    return true;
}

bool VulkanRenderer::pickPhysicalDevice() {
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance_, &count, nullptr);
    if (count == 0) {
        caps_.error = "No Vulkan physical devices found";
        LOGE("%s", caps_.error.c_str());
        return false;
    }

    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(instance_, &count, devices.data());

    int bestScore = -1;
    for (VkPhysicalDevice dev : devices) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(dev, &props);

        uint32_t qCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(dev, &qCount, nullptr);
        std::vector<VkQueueFamilyProperties> qProps(qCount);
        vkGetPhysicalDeviceQueueFamilyProperties(dev, &qCount, qProps.data());

        uint32_t candidateQueue = UINT32_MAX;
        for (uint32_t i = 0; i < qCount; ++i) {
            if ((qProps[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0) continue;
            VkBool32 presentSupport = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(dev, i, surface_, &presentSupport);
            if (presentSupport == VK_TRUE) {
                candidateQueue = i;
                break;
            }
        }
        if (candidateQueue == UINT32_MAX) continue;

        int score = 0;
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) score += 1000;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) score += 500;
        if (props.vendorID == 0x5143) score += 200; // Qualcomm

        if (score > bestScore) {
            bestScore = score;
            physicalDevice_ = dev;
            graphicsQueueFamily_ = candidateQueue;
        }
    }

    if (physicalDevice_ == VK_NULL_HANDLE) {
        caps_.error = "No Vulkan device supports graphics + Android surface presentation";
        LOGE("%s", caps_.error.c_str());
        return false;
    }

    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(physicalDevice_, &props);
    caps_.deviceName = props.deviceName;
    caps_.vendorId = props.vendorID;
    caps_.deviceId = props.deviceID;
    caps_.driverVersion = props.driverVersion;
    caps_.apiVersion = props.apiVersion;
    caps_.deviceType = physicalDeviceTypeStr(props.deviceType);
    caps_.timestampPeriodNs = props.limits.timestampPeriod;
    caps_.isAdreno650 = containsCaseInsensitive(caps_.deviceName, "Adreno") &&
                        containsCaseInsensitive(caps_.deviceName, "650");

    uint32_t qCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice_, &qCount, nullptr);
    std::vector<VkQueueFamilyProperties> qProps(qCount);
    vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice_, &qCount, qProps.data());
    caps_.timestampSupported = (qProps[graphicsQueueFamily_].timestampValidBits > 0 &&
                                props.limits.timestampPeriod > 0.0f);

    uint32_t extCount = 0;
    vkEnumerateDeviceExtensionProperties(physicalDevice_, nullptr, &extCount, nullptr);
    std::vector<VkExtensionProperties> exts(extCount);
    vkEnumerateDeviceExtensionProperties(physicalDevice_, nullptr, &extCount, exts.data());

    for (const auto& ext : exts) {
        const std::string name(ext.extensionName);
        if (name == VK_KHR_SWAPCHAIN_EXTENSION_NAME) caps_.extSwapchain = true;
        else if (name == VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME) caps_.extAndroidAhb = true;
        else if (name == VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME) caps_.extExternalMemoryFd = true;
        else if (name == VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME) caps_.extExternalMemoryDmaBuf = true;
        else if (name == VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME) caps_.extDrmFormatModifier = true;
        else if (name == VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME) caps_.extExternalSemaphoreFd = true;
        else if (name == VK_KHR_EXTERNAL_FENCE_FD_EXTENSION_NAME) caps_.extExternalFenceFd = true;
    }

    if (!caps_.extSwapchain) {
        caps_.error = "VK_KHR_swapchain not supported by selected GPU";
        LOGE("%s", caps_.error.c_str());
        return false;
    }
    return true;
}

bool VulkanRenderer::createDevice() {
    float priority = 1.0f;
    VkDeviceQueueCreateInfo qci{};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = graphicsQueueFamily_;
    qci.queueCount = 1;
    qci.pQueuePriorities = &priority;

    const char* deviceExtensions[] = {
        VK_KHR_SWAPCHAIN_EXTENSION_NAME,
    };

    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 1;
    dci.ppEnabledExtensionNames = deviceExtensions;

    VkResult res = vkCreateDevice(physicalDevice_, &dci, nullptr, &device_);
    if (res != VK_SUCCESS) {
        caps_.error = "vkCreateDevice failed: " + std::to_string(res);
        LOGE("%s", caps_.error.c_str());
        return false;
    }

    vkGetDeviceQueue(device_, graphicsQueueFamily_, 0, &graphicsQueue_);
    return true;
}

bool VulkanRenderer::createSwapchain(uint32_t width, uint32_t height, PresentModePreference pref) {
    VkSurfaceCapabilitiesKHR surfaceCaps{};
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physicalDevice_, surface_, &surfaceCaps);
    caps_.currentSurfaceTransform = static_cast<uint32_t>(surfaceCaps.currentTransform);

    uint32_t fmtCount = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice_, surface_, &fmtCount, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(fmtCount);
    if (fmtCount > 0) {
        vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice_, surface_, &fmtCount, formats.data());
    }

    VkSurfaceFormatKHR chosenFmt{VK_FORMAT_R8G8B8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    for (const auto& f : formats) {
        if (f.format == VK_FORMAT_R8G8B8A8_UNORM &&
            f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            chosenFmt = f;
            break;
        }
    }
    if (fmtCount > 0 && chosenFmt.format != formats[0].format) {
        bool foundR8 = false;
        for (const auto& f : formats) {
            if (f.format == VK_FORMAT_R8G8B8A8_UNORM) {
                chosenFmt = f;
                foundR8 = true;
                break;
            }
        }
        if (!foundR8) {
            chosenFmt = formats[0];
        }
    }
    swapchainFormat_ = chosenFmt.format;

    if (surfaceCaps.currentExtent.width != UINT32_MAX &&
        surfaceCaps.currentExtent.width > 0 &&
        surfaceCaps.currentExtent.height > 0) {
        swapchainExtent_ = surfaceCaps.currentExtent;
    } else {
        swapchainExtent_.width = std::clamp(width,
                                            surfaceCaps.minImageExtent.width,
                                            surfaceCaps.maxImageExtent.width);
        swapchainExtent_.height = std::clamp(height,
                                             surfaceCaps.minImageExtent.height,
                                             surfaceCaps.maxImageExtent.height);
    }

    uint32_t pmCount = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(physicalDevice_, surface_, &pmCount, nullptr);
    std::vector<VkPresentModeKHR> modes(pmCount);
    if (pmCount > 0) {
        vkGetPhysicalDeviceSurfacePresentModesKHR(physicalDevice_, surface_, &pmCount, modes.data());
    }

    caps_.supportedPresentModes.clear();
    auto hasMode = [&](VkPresentModeKHR target) {
        return std::find(modes.begin(), modes.end(), target) != modes.end();
    };
    for (auto m : modes) {
        caps_.supportedPresentModes.emplace_back(presentModeStr(m));
    }

    VkPresentModeKHR chosenMode = VK_PRESENT_MODE_FIFO_KHR;
    if (pref == PresentModePreference::Mailbox && hasMode(VK_PRESENT_MODE_MAILBOX_KHR)) {
        chosenMode = VK_PRESENT_MODE_MAILBOX_KHR;
    } else if (pref == PresentModePreference::Immediate) {
        if (hasMode(VK_PRESENT_MODE_IMMEDIATE_KHR)) {
            chosenMode = VK_PRESENT_MODE_IMMEDIATE_KHR;
        } else if (hasMode(VK_PRESENT_MODE_MAILBOX_KHR)) {
            chosenMode = VK_PRESENT_MODE_MAILBOX_KHR;
        }
    }
    caps_.activePresentMode = presentModeStr(chosenMode);

    uint32_t imageCount = std::max(3u, surfaceCaps.minImageCount);
    if (surfaceCaps.maxImageCount > 0 && imageCount > surfaceCaps.maxImageCount) {
        imageCount = surfaceCaps.maxImageCount;
    }

    // Prefer IDENTITY when supported so Android HWC handles panel orientation cleanly
    VkSurfaceTransformFlagBitsKHR preTransform =
        (surfaceCaps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)
            ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
            : surfaceCaps.currentTransform;

    VkCompositeAlphaFlagBitsKHR compositeAlpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    if (surfaceCaps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) {
        compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    } else if (surfaceCaps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) {
        compositeAlpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    }

    VkSwapchainCreateInfoKHR sci{};
    sci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    sci.surface = surface_;
    sci.minImageCount = imageCount;
    sci.imageFormat = chosenFmt.format;
    sci.imageColorSpace = chosenFmt.colorSpace;
    sci.imageExtent = swapchainExtent_;
    sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = preTransform;
    sci.compositeAlpha = compositeAlpha;
    sci.presentMode = chosenMode;
    sci.clipped = VK_TRUE;

    VkResult res = vkCreateSwapchainKHR(device_, &sci, nullptr, &swapchain_);
    if (res != VK_SUCCESS) {
        caps_.error = "vkCreateSwapchainKHR failed: " + std::to_string(res);
        LOGE("%s", caps_.error.c_str());
        return false;
    }

    uint32_t actualImages = 0;
    vkGetSwapchainImagesKHR(device_, swapchain_, &actualImages, nullptr);
    swapchainImages_.resize(actualImages);
    vkGetSwapchainImagesKHR(device_, swapchain_, &actualImages, swapchainImages_.data());

    caps_.swapchainImageCount = actualImages;
    caps_.swapchainWidth = swapchainExtent_.width;
    caps_.swapchainHeight = swapchainExtent_.height;

    swapchainImageViews_.resize(actualImages);
    for (uint32_t i = 0; i < actualImages; ++i) {
        VkImageViewCreateInfo ivci{};
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = swapchainImages_[i];
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = swapchainFormat_;
        ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ivci.subresourceRange.baseMipLevel = 0;
        ivci.subresourceRange.levelCount = 1;
        ivci.subresourceRange.baseArrayLayer = 0;
        ivci.subresourceRange.layerCount = 1;

        res = vkCreateImageView(device_, &ivci, nullptr, &swapchainImageViews_[i]);
        if (res != VK_SUCCESS) {
            caps_.error = "vkCreateImageView failed: " + std::to_string(res);
            LOGE("%s", caps_.error.c_str());
            return false;
        }
    }
    return true;
}

void VulkanRenderer::destroySwapchain() {
    for (VkFramebuffer fb : framebuffers_) {
        if (fb != VK_NULL_HANDLE) {
            vkDestroyFramebuffer(device_, fb, nullptr);
        }
    }
    framebuffers_.clear();

    for (VkImageView iv : swapchainImageViews_) {
        if (iv != VK_NULL_HANDLE) {
            vkDestroyImageView(device_, iv, nullptr);
        }
    }
    swapchainImageViews_.clear();
    swapchainImages_.clear();

    if (swapchain_ != VK_NULL_HANDLE && device_ != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(device_, swapchain_, nullptr);
        swapchain_ = VK_NULL_HANDLE;
    }
}

bool VulkanRenderer::recreateSwapchain(uint32_t width, uint32_t height, PresentModePreference pref) {
    if (!device_ || !surface_) return false;
    vkDeviceWaitIdle(device_);
    destroySwapchain();
    if (!createSwapchain(width, height, pref)) return false;
    if (!createFramebuffers()) return false;
    return true;
}

bool VulkanRenderer::createRenderPass() {
    VkAttachmentDescription colorAtt{};
    colorAtt.format = swapchainFormat_;
    colorAtt.samples = VK_SAMPLE_COUNT_1_BIT;
    colorAtt.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    colorAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    colorAtt.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    colorAtt.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    colorAtt.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    colorAtt.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    VkAttachmentReference colorRef{};
    colorRef.attachment = 0;
    colorRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colorRef;

    VkSubpassDependency dep{};
    dep.srcSubpass = VK_SUBPASS_EXTERNAL;
    dep.dstSubpass = 0;
    dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.srcAccessMask = 0;
    dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

    VkRenderPassCreateInfo rpci{};
    rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpci.attachmentCount = 1;
    rpci.pAttachments = &colorAtt;
    rpci.subpassCount = 1;
    rpci.pSubpasses = &subpass;
    rpci.dependencyCount = 1;
    rpci.pDependencies = &dep;

    VkResult res = vkCreateRenderPass(device_, &rpci, nullptr, &renderPass_);
    if (res != VK_SUCCESS) {
        caps_.error = "vkCreateRenderPass failed: " + std::to_string(res);
        LOGE("%s", caps_.error.c_str());
        return false;
    }
    return true;
}

bool VulkanRenderer::createPipeline() {
    auto makeShaderModule = [&](const uint32_t* words, size_t wordCount) -> VkShaderModule {
        VkShaderModuleCreateInfo smci{};
        smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        smci.codeSize = wordCount * sizeof(uint32_t);
        smci.pCode = words;
        VkShaderModule mod = VK_NULL_HANDLE;
        if (vkCreateShaderModule(device_, &smci, nullptr, &mod) != VK_SUCCESS) {
            return VK_NULL_HANDLE;
        }
        return mod;
    };

    VkShaderModule vertMod = makeShaderModule(
        shaders::kCompositorSceneVertSpv.data(),
        shaders::kCompositorSceneVertSpv.size());
    VkShaderModule fragMod = makeShaderModule(
        shaders::kCompositorSceneFragSpv.data(),
        shaders::kCompositorSceneFragSpv.size());

    if (vertMod == VK_NULL_HANDLE || fragMod == VK_NULL_HANDLE) {
        if (vertMod != VK_NULL_HANDLE) vkDestroyShaderModule(device_, vertMod, nullptr);
        if (fragMod != VK_NULL_HANDLE) vkDestroyShaderModule(device_, fragMod, nullptr);
        caps_.error = "vkCreateShaderModule failed";
        return false;
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertMod;
    stages[0].pName = "main";

    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragMod;
    stages[1].pName = "main";

    VkPipelineVertexInputStateCreateInfo vertexInput{};
    vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

    VkPipelineInputAssemblyStateCreateInfo inputAsm{};
    inputAsm.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    inputAsm.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo viewportState{};
    viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewportState.viewportCount = 1;
    viewportState.scissorCount = 1;

    VkDynamicState dynStates[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynInfo{};
    dynInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynInfo.dynamicStateCount = 2;
    dynInfo.pDynamicStates = dynStates;

    VkPipelineRasterizationStateCreateInfo raster{};
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo msaa{};
    msaa.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    msaa.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState blendAtt{};
    blendAtt.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                              VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    blendAtt.blendEnable = VK_TRUE;
    blendAtt.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    blendAtt.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blendAtt.colorBlendOp = VK_BLEND_OP_ADD;
    blendAtt.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    blendAtt.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blendAtt.alphaBlendOp = VK_BLEND_OP_ADD;

    VkPipelineColorBlendStateCreateInfo blend{};
    blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.attachmentCount = 1;
    blend.pAttachments = &blendAtt;

    VkPushConstantRange pcr{};
    pcr.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    pcr.offset = 0;
    pcr.size = sizeof(PushConstants);

    VkPipelineLayoutCreateInfo plci{};
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pcr;

    VkResult res = vkCreatePipelineLayout(device_, &plci, nullptr, &pipelineLayout_);
    if (res != VK_SUCCESS) {
        vkDestroyShaderModule(device_, vertMod, nullptr);
        vkDestroyShaderModule(device_, fragMod, nullptr);
        caps_.error = "vkCreatePipelineLayout failed: " + std::to_string(res);
        return false;
    }

    VkGraphicsPipelineCreateInfo gpci{};
    gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gpci.stageCount = 2;
    gpci.pStages = stages;
    gpci.pVertexInputState = &vertexInput;
    gpci.pInputAssemblyState = &inputAsm;
    gpci.pViewportState = &viewportState;
    gpci.pRasterizationState = &raster;
    gpci.pMultisampleState = &msaa;
    gpci.pColorBlendState = &blend;
    gpci.pDynamicState = &dynInfo;
    gpci.layout = pipelineLayout_;
    gpci.renderPass = renderPass_;
    gpci.subpass = 0;

    res = vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &gpci, nullptr, &pipeline_);
    vkDestroyShaderModule(device_, vertMod, nullptr);
    vkDestroyShaderModule(device_, fragMod, nullptr);

    if (res != VK_SUCCESS) {
        caps_.error = "vkCreateGraphicsPipelines failed: " + std::to_string(res);
        LOGE("%s", caps_.error.c_str());
        return false;
    }
    return true;
}

bool VulkanRenderer::createFramebuffers() {
    framebuffers_.resize(swapchainImageViews_.size());
    for (size_t i = 0; i < swapchainImageViews_.size(); ++i) {
        VkImageView attachments[] = {swapchainImageViews_[i]};
        VkFramebufferCreateInfo fbci{};
        fbci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fbci.renderPass = renderPass_;
        fbci.attachmentCount = 1;
        fbci.pAttachments = attachments;
        fbci.width = swapchainExtent_.width;
        fbci.height = swapchainExtent_.height;
        fbci.layers = 1;

        VkResult res = vkCreateFramebuffer(device_, &fbci, nullptr, &framebuffers_[i]);
        if (res != VK_SUCCESS) {
            caps_.error = "vkCreateFramebuffer failed: " + std::to_string(res);
            return false;
        }
    }
    return true;
}

bool VulkanRenderer::createCommandResources() {
    VkCommandPoolCreateInfo cpci{};
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = graphicsQueueFamily_;

    VkResult res = vkCreateCommandPool(device_, &cpci, nullptr, &commandPool_);
    if (res != VK_SUCCESS) {
        caps_.error = "vkCreateCommandPool failed: " + std::to_string(res);
        return false;
    }

    VkCommandBufferAllocateInfo cbai{};
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = commandPool_;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = kMaxFramesInFlight;

    res = vkAllocateCommandBuffers(device_, &cbai, commandBuffers_.data());
    if (res != VK_SUCCESS) {
        caps_.error = "vkAllocateCommandBuffers failed: " + std::to_string(res);
        return false;
    }

    if (caps_.timestampSupported) {
        VkQueryPoolCreateInfo qpci{};
        qpci.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        qpci.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qpci.queryCount = kMaxFramesInFlight * 2;
        if (vkCreateQueryPool(device_, &qpci, nullptr, &timestampQueryPool_) != VK_SUCCESS) {
            timestampQueryPool_ = VK_NULL_HANDLE;
            caps_.timestampSupported = false;
        }
    }
    return true;
}

bool VulkanRenderer::createSyncObjects() {
    VkSemaphoreCreateInfo sci{};
    sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

    VkFenceCreateInfo fci{};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;

    for (uint32_t i = 0; i < kMaxFramesInFlight; ++i) {
        if (vkCreateSemaphore(device_, &sci, nullptr, &imageAvailableSemaphores_[i]) != VK_SUCCESS ||
            vkCreateSemaphore(device_, &sci, nullptr, &renderFinishedSemaphores_[i]) != VK_SUCCESS ||
            vkCreateFence(device_, &fci, nullptr, &inFlightFences_[i]) != VK_SUCCESS) {
            caps_.error = "Failed to create Vulkan synchronization objects";
            return false;
        }
    }
    return true;
}

RenderFrameResult VulkanRenderer::renderFrame(float timeSec,
                                              uint32_t instanceCount,
                                              float workloadFactor) {
    RenderFrameResult out{};
    if (!caps_.initialized || swapchain_ == VK_NULL_HANDLE) {
        return out;
    }

    const auto cpuStart = std::chrono::steady_clock::now();
    const uint32_t slot = currentFrame_;

    vkWaitForFences(device_, 1, &inFlightFences_[slot], VK_TRUE, UINT64_MAX);

    if (timestampQueryPool_ != VK_NULL_HANDLE && frameQuerySubmitted_[slot]) {
        uint64_t timestamps[2]{0, 0};
        VkResult qRes = vkGetQueryPoolResults(
            device_,
            timestampQueryPool_,
            slot * 2,
            2,
            sizeof(timestamps),
            timestamps,
            sizeof(uint64_t),
            VK_QUERY_RESULT_64_BIT);
        if (qRes == VK_SUCCESS && timestamps[1] >= timestamps[0]) {
            const double deltaNs = static_cast<double>(timestamps[1] - timestamps[0]) *
                                   static_cast<double>(caps_.timestampPeriodNs);
            out.gpuExecMs = deltaNs / 1'000'000.0;
            out.gpuTimingValid = true;
        }
    }

    uint32_t imageIndex = 0;
    VkResult acqRes = vkAcquireNextImageKHR(
        device_,
        swapchain_,
        UINT64_MAX,
        imageAvailableSemaphores_[slot],
        VK_NULL_HANDLE,
        &imageIndex);

    if (acqRes == VK_ERROR_OUT_OF_DATE_KHR) {
        out.swapchainOutOfDate = true;
        return out;
    }
    if (acqRes != VK_SUCCESS && acqRes != VK_SUBOPTIMAL_KHR) {
        LOGW("vkAcquireNextImageKHR returned %d", acqRes);
        return out;
    }

    vkResetFences(device_, 1, &inFlightFences_[slot]);
    VkCommandBuffer cmd = commandBuffers_[slot];
    vkResetCommandBuffer(cmd, 0);

    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &beginInfo);

    if (timestampQueryPool_ != VK_NULL_HANDLE) {
        vkCmdResetQueryPool(cmd, timestampQueryPool_, slot * 2, 2);
        vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, timestampQueryPool_, slot * 2);
    }

    VkClearValue clearColor{};
    clearColor.color = {{0.04f, 0.06f, 0.10f, 1.0f}};

    VkRenderPassBeginInfo rpbi{};
    rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rpbi.renderPass = renderPass_;
    rpbi.framebuffer = framebuffers_[imageIndex];
    rpbi.renderArea.offset = {0, 0};
    rpbi.renderArea.extent = swapchainExtent_;
    rpbi.clearValueCount = 1;
    rpbi.pClearValues = &clearColor;

    vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);

    VkViewport vp{};
    vp.x = 0.0f;
    vp.y = 0.0f;
    vp.width = static_cast<float>(swapchainExtent_.width);
    vp.height = static_cast<float>(swapchainExtent_.height);
    vp.minDepth = 0.0f;
    vp.maxDepth = 1.0f;
    vkCmdSetViewport(cmd, 0, 1, &vp);

    VkRect2D scissor{{0, 0}, swapchainExtent_};
    vkCmdSetScissor(cmd, 0, 1, &scissor);

    PushConstants pc{};
    pc.resolution[0] = static_cast<float>(swapchainExtent_.width);
    pc.resolution[1] = static_cast<float>(swapchainExtent_.height);
    pc.timeSec = timeSec;
    pc.workloadFactor = workloadFactor;
    pc.instanceCount = std::max(1u, instanceCount);
    pc.preTransformMode = 0u;
    vkCmdPushConstants(
        cmd,
        pipelineLayout_,
        VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
        0,
        sizeof(pc),
        &pc);

    vkCmdDraw(cmd, 6, pc.instanceCount, 0, 0);
    vkCmdEndRenderPass(cmd);

    if (timestampQueryPool_ != VK_NULL_HANDLE) {
        vkCmdWriteTimestamp(
            cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timestampQueryPool_, slot * 2 + 1);
        frameQuerySubmitted_[slot] = true;
    }

    vkEndCommandBuffer(cmd);

    VkPipelineStageFlags waitStages[] = {VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT};
    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.waitSemaphoreCount = 1;
    submitInfo.pWaitSemaphores = &imageAvailableSemaphores_[slot];
    submitInfo.pWaitDstStageMask = waitStages;
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &cmd;
    submitInfo.signalSemaphoreCount = 1;
    submitInfo.pSignalSemaphores = &renderFinishedSemaphores_[slot];

    VkResult subRes = vkQueueSubmit(graphicsQueue_, 1, &submitInfo, inFlightFences_[slot]);
    if (subRes != VK_SUCCESS) {
        LOGE("vkQueueSubmit failed: %d", subRes);
        return out;
    }

    VkPresentInfoKHR presentInfo{};
    presentInfo.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    presentInfo.waitSemaphoreCount = 1;
    presentInfo.pWaitSemaphores = &renderFinishedSemaphores_[slot];
    presentInfo.swapchainCount = 1;
    presentInfo.pSwapchains = &swapchain_;
    presentInfo.pImageIndices = &imageIndex;

    VkResult presRes = vkQueuePresentKHR(graphicsQueue_, &presentInfo);
    const auto cpuEnd = std::chrono::steady_clock::now();
    out.cpuSubmitMs = std::chrono::duration<double, std::milli>(cpuEnd - cpuStart).count();

    if (presRes == VK_ERROR_OUT_OF_DATE_KHR || presRes == VK_SUBOPTIMAL_KHR ||
        acqRes == VK_SUBOPTIMAL_KHR) {
        out.swapchainOutOfDate = true;
    } else if (presRes != VK_SUCCESS) {
        LOGW("vkQueuePresentKHR returned %d", presRes);
        return out;
    }

    currentFrame_ = (currentFrame_ + 1) % kMaxFramesInFlight;
    out.ok = true;
    return out;
}

} // namespace zapexy
