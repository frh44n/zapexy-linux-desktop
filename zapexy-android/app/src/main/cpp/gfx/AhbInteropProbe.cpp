#include "gfx/AhbInteropProbe.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <android/hardware_buffer.h>
#include <android/log.h>
#include <android/surface_control.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <sstream>
#include <unistd.h>
#include <vector>

#define LOG_TAG "ZapexyProbe"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)

namespace zapexy {
namespace {

struct SurfaceTxSync {
    std::mutex mtx;
    std::condition_variable cv;
    bool completed = false;
    int64_t latchTimeNs = -1;
    int presentFenceFd = -1;
};

void onProbeTxComplete(void* ctx, ASurfaceTransactionStats* stats) {
    auto* sync = static_cast<SurfaceTxSync*>(ctx);
    if (!sync || !stats) return;
    {
        std::lock_guard<std::mutex> lock(sync->mtx);
        sync->latchTimeNs = ASurfaceTransactionStats_getLatchTime(stats);
        sync->presentFenceFd = ASurfaceTransactionStats_getPresentFenceFd(stats);
        sync->completed = true;
    }
    sync->cv.notify_all();
}

void probeEglImage(AHardwareBuffer* ahb, AhbInteropReport& report) {
    EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, nullptr, nullptr)) {
        report.eglImageDetail = "eglGetDisplay/eglInitialize failed";
        return;
    }

    const EGLint cfgAttribs[] = {
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_NONE
    };
    EGLConfig cfg = nullptr;
    EGLint n = 0;
    if (!eglChooseConfig(dpy, cfgAttribs, &cfg, 1, &n) || n == 0) {
        eglTerminate(dpy);
        report.eglImageDetail = "eglChooseConfig(PBUFFER) failed";
        return;
    }

    const EGLint pbAttribs[] = {EGL_WIDTH, 64, EGL_HEIGHT, 64, EGL_NONE};
    EGLSurface pb = eglCreatePbufferSurface(dpy, cfg, pbAttribs);
    const EGLint ctxAttribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctxAttribs);
    if (pb == EGL_NO_SURFACE || ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, pb, pb, ctx)) {
        if (pb != EGL_NO_SURFACE) eglDestroySurface(dpy, pb);
        if (ctx != EGL_NO_CONTEXT) eglDestroyContext(dpy, ctx);
        eglTerminate(dpy);
        report.eglImageDetail = "Failed to bind offscreen EGL pbuffer context";
        return;
    }

    auto pfnGetClientBuf = reinterpret_cast<PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC>(
        eglGetProcAddress("eglGetNativeClientBufferANDROID"));
    auto pfnCreateImageKHR = reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(
        eglGetProcAddress("eglCreateImageKHR"));
    auto pfnDestroyImageKHR = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(
        eglGetProcAddress("eglDestroyImageKHR"));
    auto pfnImageTargetTex2D = reinterpret_cast<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>(
        eglGetProcAddress("glEGLImageTargetTexture2DOES"));

    if (!pfnGetClientBuf || !pfnCreateImageKHR || !pfnDestroyImageKHR || !pfnImageTargetTex2D) {
        report.eglImageDetail = "Missing EGL/GLES AHB extension entrypoints";
    } else {
        EGLClientBuffer clientBuf = pfnGetClientBuf(ahb);
        if (!clientBuf) {
            report.eglImageDetail = "eglGetNativeClientBufferANDROID returned null";
        } else {
            const EGLint imgAttribs[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
            EGLImageKHR image = pfnCreateImageKHR(
                dpy, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, clientBuf, imgAttribs);
            if (image == EGL_NO_IMAGE_KHR) {
                std::ostringstream oss;
                oss << "eglCreateImageKHR(EGL_NATIVE_BUFFER_ANDROID) failed: 0x"
                    << std::hex << eglGetError();
                report.eglImageDetail = oss.str();
            } else {
                GLuint tex = 0;
                GLuint fbo = 0;
                glGenTextures(1, &tex);
                glBindTexture(GL_TEXTURE_2D, tex);
                pfnImageTargetTex2D(GL_TEXTURE_2D, image);
                const GLenum texErr = glGetError();

                glGenFramebuffers(1, &fbo);
                glBindFramebuffer(GL_FRAMEBUFFER, fbo);
                glFramebufferTexture2D(
                    GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
                const GLenum fbStatus = glCheckFramebufferStatus(GL_FRAMEBUFFER);
                if (texErr == GL_NO_ERROR && fbStatus == GL_FRAMEBUFFER_COMPLETE) {
                    glViewport(0, 0, 256, 256);
                    glClearColor(0.25f, 0.75f, 0.50f, 1.0f);
                    glClear(GL_COLOR_BUFFER_BIT);
                    glFinish();
                    report.eglImageImportOk = true;
                    report.eglImageDetail =
                        "AHardwareBuffer -> EGLClientBuffer -> EGLImageKHR -> GL_TEXTURE_2D FBO complete";
                } else {
                    std::ostringstream oss;
                    oss << "GL texture/FBO import incomplete: glErr=0x" << std::hex << texErr
                        << " fbStatus=0x" << fbStatus;
                    report.eglImageDetail = oss.str();
                }

                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                glDeleteFramebuffers(1, &fbo);
                glDeleteTextures(1, &tex);
                pfnDestroyImageKHR(dpy, image);
            }
        }
    }

    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(dpy, pb);
    eglDestroyContext(dpy, ctx);
    eglTerminate(dpy);
}

void probeVulkanAhbAndDmaBuf(AHardwareBuffer* ahb, AhbInteropReport& report) {
    uint32_t apiVer = VK_API_VERSION_1_0;
    auto pfnEnumVer = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
        vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"));
    if (pfnEnumVer) {
        pfnEnumVer(&apiVer);
    }
    VkApplicationInfo appInfo{};
    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName = "ZAPEXY Probe";
    appInfo.apiVersion = (apiVer >= VK_API_VERSION_1_1) ? VK_API_VERSION_1_1 : VK_API_VERSION_1_0;

    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &appInfo;

    VkInstance inst = VK_NULL_HANDLE;
    if (vkCreateInstance(&ici, nullptr, &inst) != VK_SUCCESS) {
        report.vulkanAhbDetail = "vkCreateInstance failed";
        report.vulkanDmaBufDetail = "vkCreateInstance failed";
        return;
    }

    uint32_t devCount = 0;
    vkEnumeratePhysicalDevices(inst, &devCount, nullptr);
    if (devCount == 0) {
        vkDestroyInstance(inst, nullptr);
        report.vulkanAhbDetail = "No Vulkan physical devices";
        report.vulkanDmaBufDetail = "No Vulkan physical devices";
        return;
    }
    std::vector<VkPhysicalDevice> devs(devCount);
    vkEnumeratePhysicalDevices(inst, &devCount, devs.data());
    VkPhysicalDevice phys = devs[0];

    // Check advertised device extensions
    uint32_t extCount = 0;
    vkEnumerateDeviceExtensionProperties(phys, nullptr, &extCount, nullptr);
    std::vector<VkExtensionProperties> exts(extCount);
    vkEnumerateDeviceExtensionProperties(phys, nullptr, &extCount, exts.data());

    bool hasAhbExt = false;
    bool hasExtMemFd = false;
    bool hasDmaBufExt = false;
    bool hasDedicatedAlloc = false;
    bool hasGetMemReqs2 = false;
    bool hasSamplerYcbcr = false;
    for (const auto& e : exts) {
        if (std::strcmp(e.extensionName, VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME) == 0) hasAhbExt = true;
        else if (std::strcmp(e.extensionName, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME) == 0) hasExtMemFd = true;
        else if (std::strcmp(e.extensionName, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME) == 0) hasDmaBufExt = true;
        else if (std::strcmp(e.extensionName, VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME) == 0) hasDedicatedAlloc = true;
        else if (std::strcmp(e.extensionName, VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME) == 0) hasGetMemReqs2 = true;
        else if (std::strcmp(e.extensionName, VK_KHR_SAMPLER_YCBCR_CONVERSION_EXTENSION_NAME) == 0) hasSamplerYcbcr = true;
    }

    // Check DMA-BUF external buffer capabilities via VK 1.1 vkGetPhysicalDeviceExternalBufferProperties
    if (appInfo.apiVersion >= VK_API_VERSION_1_1) {
        VkPhysicalDeviceExternalBufferInfo ebi{};
        ebi.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO;
        ebi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        ebi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;

        VkExternalBufferProperties ebp{};
        ebp.sType = VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES;
        vkGetPhysicalDeviceExternalBufferProperties(phys, &ebi, &ebp);

        const auto features = ebp.externalMemoryProperties.externalMemoryFeatures;
        const bool importable = (features & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT) != 0;
        report.vulkanDmaBufPropsSupported = importable;
        std::ostringstream oss;
        oss << "EXT_dma_buf advertised=" << (hasDmaBufExt ? "yes" : "no")
            << ", KHR_external_memory_fd=" << (hasExtMemFd ? "yes" : "no")
            << ", DMA_BUF_BIT_EXT importable=" << (importable ? "yes" : "no")
            << " (features=0x" << std::hex << features << ")";
        report.vulkanDmaBufDetail = oss.str();
    } else {
        report.vulkanDmaBufDetail = "Vulkan < 1.1; external buffer properties unavailable";
    }

    if (!hasAhbExt) {
        report.vulkanAhbDetail = "VK_ANDROID_external_memory_android_hardware_buffer not advertised";
        vkDestroyInstance(inst, nullptr);
        return;
    }

    std::vector<const char*> devExts = {
        VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME,
    };
    if (appInfo.apiVersion < VK_API_VERSION_1_1) {
        if (hasDedicatedAlloc) devExts.push_back(VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME);
        if (hasGetMemReqs2) devExts.push_back(VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME);
        if (hasSamplerYcbcr) devExts.push_back(VK_KHR_SAMPLER_YCBCR_CONVERSION_EXTENSION_NAME);
    }

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = 0;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;

    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = static_cast<uint32_t>(devExts.size());
    dci.ppEnabledExtensionNames = devExts.data();

    VkDevice dev = VK_NULL_HANDLE;
    if (vkCreateDevice(phys, &dci, nullptr, &dev) != VK_SUCCESS) {
        report.vulkanAhbDetail = "vkCreateDevice with AHB extension failed";
        vkDestroyInstance(inst, nullptr);
        return;
    }

    auto pfnGetAhbProps = reinterpret_cast<PFN_vkGetAndroidHardwareBufferPropertiesANDROID>(
        vkGetDeviceProcAddr(dev, "vkGetAndroidHardwareBufferPropertiesANDROID"));
    if (!pfnGetAhbProps) {
        report.vulkanAhbDetail = "vkGetAndroidHardwareBufferPropertiesANDROID proc unavailable";
    } else {
        VkAndroidHardwareBufferFormatPropertiesANDROID fmtProps{};
        fmtProps.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID;

        VkAndroidHardwareBufferPropertiesANDROID ahbProps{};
        ahbProps.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID;
        ahbProps.pNext = &fmtProps;

        VkResult propRes = pfnGetAhbProps(dev, ahb, &ahbProps);
        if (propRes != VK_SUCCESS) {
            report.vulkanAhbDetail = "vkGetAndroidHardwareBufferPropertiesANDROID failed: " + std::to_string(propRes);
        } else {
            VkExternalMemoryImageCreateInfo emici{};
            emici.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
            emici.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;

            VkImageCreateInfo imgCi{};
            imgCi.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
            imgCi.pNext = &emici;
            imgCi.imageType = VK_IMAGE_TYPE_2D;
            imgCi.format = (fmtProps.format != VK_FORMAT_UNDEFINED)
                               ? fmtProps.format
                               : VK_FORMAT_R8G8B8A8_UNORM;
            imgCi.extent = {256, 256, 1};
            imgCi.mipLevels = 1;
            imgCi.arrayLayers = 1;
            imgCi.samples = VK_SAMPLE_COUNT_1_BIT;
            imgCi.tiling = VK_IMAGE_TILING_OPTIMAL;
            imgCi.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            imgCi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

            VkImage vkImg = VK_NULL_HANDLE;
            VkResult imgRes = vkCreateImage(dev, &imgCi, nullptr, &vkImg);
            if (imgRes != VK_SUCCESS) {
                report.vulkanAhbDetail = "vkCreateImage(AHB) failed: " + std::to_string(imgRes);
            } else {
                uint32_t memTypeIndex = UINT32_MAX;
                for (uint32_t i = 0; i < 32; ++i) {
                    if ((ahbProps.memoryTypeBits & (1u << i)) != 0) {
                        memTypeIndex = i;
                        break;
                    }
                }
                if (memTypeIndex == UINT32_MAX) {
                    report.vulkanAhbDetail = "No compatible Vulkan memoryTypeBits for AHB";
                } else {
                    VkImportAndroidHardwareBufferInfoANDROID importInfo{};
                    importInfo.sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID;
                    importInfo.buffer = ahb;

                    VkMemoryDedicatedAllocateInfo dedInfo{};
                    dedInfo.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
                    dedInfo.pNext = &importInfo;
                    dedInfo.image = vkImg;

                    VkMemoryAllocateInfo mai{};
                    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
                    mai.pNext = &dedInfo;
                    mai.allocationSize = ahbProps.allocationSize;
                    mai.memoryTypeIndex = memTypeIndex;

                    VkDeviceMemory mem = VK_NULL_HANDLE;
                    VkResult memRes = vkAllocateMemory(dev, &mai, nullptr, &mem);
                    if (memRes == VK_SUCCESS && vkBindImageMemory(dev, vkImg, mem, 0) == VK_SUCCESS) {
                        report.vulkanAhbImportOk = true;
                        std::ostringstream oss;
                        oss << "AHardwareBuffer -> VkImage bound (allocSize=" << ahbProps.allocationSize
                            << ", vkFormat=" << imgCi.format << ")";
                        report.vulkanAhbDetail = oss.str();
                    } else {
                        report.vulkanAhbDetail = "vkAllocateMemory/Bind(AHB) failed: " + std::to_string(memRes);
                    }
                    if (mem != VK_NULL_HANDLE) {
                        vkFreeMemory(dev, mem, nullptr);
                    }
                }
                vkDestroyImage(dev, vkImg, nullptr);
            }
        }
    }

    vkDestroyDevice(dev, nullptr);
    vkDestroyInstance(inst, nullptr);
}

void probeSurfaceControl(ANativeWindow* window, AHardwareBuffer* ahb, AhbInteropReport& report) {
    if (!window) {
        report.surfaceControlDetail = "No active ANativeWindow to attach probe layer";
        return;
    }

    ASurfaceControl* ctrl = ASurfaceControl_createFromWindow(window, "zapexy_stage0_probe");
    if (!ctrl) {
        report.surfaceControlDetail = "ASurfaceControl_createFromWindow returned null";
        return;
    }

    SurfaceTxSync sync{};
    const auto t0 = std::chrono::steady_clock::now();

    ASurfaceTransaction* tx = ASurfaceTransaction_create();
    ASurfaceTransaction_setVisibility(tx, ctrl, ASURFACE_TRANSACTION_VISIBILITY_SHOW);
    ASurfaceTransaction_setZOrder(tx, ctrl, -1); // Behind or non-intrusive probe
    ASurfaceTransaction_setBuffer(tx, ctrl, ahb, -1);
    ARect src{0, 0, 256, 256};
    ARect dst{0, 0, 64, 64};
    ASurfaceTransaction_setGeometry(tx, ctrl, src, dst, 0);
    ASurfaceTransaction_setOnComplete(tx, &sync, onProbeTxComplete);
    ASurfaceTransaction_apply(tx);
    ASurfaceTransaction_delete(tx);

    {
        std::unique_lock<std::mutex> lock(sync.mtx);
        sync.cv.wait_for(lock, std::chrono::milliseconds(300), [&] { return sync.completed; });
    }

    const auto t1 = std::chrono::steady_clock::now();
    if (sync.presentFenceFd >= 0) {
        close(sync.presentFenceFd);
        sync.presentFenceFd = -1;
    }

    // Detach probe layer cleanly
    ASurfaceTransaction* detachTx = ASurfaceTransaction_create();
    ASurfaceTransaction_setVisibility(detachTx, ctrl, ASURFACE_TRANSACTION_VISIBILITY_HIDE);
    ASurfaceTransaction_reparent(detachTx, ctrl, nullptr);
    ASurfaceTransaction_apply(detachTx);
    ASurfaceTransaction_delete(detachTx);
    ASurfaceControl_release(ctrl);

    if (sync.completed) {
        report.surfaceControlTxOk = true;
        report.surfaceControlLatencyNs =
            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count();
        std::ostringstream oss;
        oss << "ASurfaceControl transaction presented (roundtrip="
            << (static_cast<double>(report.surfaceControlLatencyNs) / 1e6)
            << " ms, latchNs=" << sync.latchTimeNs << ")";
        report.surfaceControlDetail = oss.str();
    } else {
        report.surfaceControlDetail = "ASurfaceTransaction OnComplete callback timed out (300ms)";
    }
}

} // namespace

AhbInteropReport runAhbInteropProbe(ANativeWindow* window) {
    AhbInteropReport report{};

    AHardwareBuffer_Desc desc{};
    desc.width = 256;
    desc.height = 256;
    desc.layers = 1;
    desc.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
    desc.usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
                 AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT |
                 AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY;

    AHardwareBuffer* ahb = nullptr;
    const int allocRes = AHardwareBuffer_allocate(&desc, &ahb);
    if (allocRes != 0 || !ahb) {
        report.ahbDetail = "AHardwareBuffer_allocate failed: " + std::to_string(allocRes);
        return report;
    }

    AHardwareBuffer_Desc actual{};
    AHardwareBuffer_describe(ahb, &actual);
    report.ahbAllocateOk = true;
    {
        std::ostringstream oss;
        oss << "Allocated 256x256 RGBA_8888 AHB (stride=" << actual.stride
            << ", usage=0x" << std::hex << actual.usage << ")";
        report.ahbDetail = oss.str();
    }

    probeEglImage(ahb, report);
    probeVulkanAhbAndDmaBuf(ahb, report);
    probeSurfaceControl(window, ahb, report);

    AHardwareBuffer_release(ahb);
    LOGI("AHB Probe complete: alloc=%d egl=%d vkAhb=%d dmaBuf=%d sc=%d",
         report.ahbAllocateOk,
         report.eglImageImportOk,
         report.vulkanAhbImportOk,
         report.vulkanDmaBufPropsSupported,
         report.surfaceControlTxOk);
    return report;
}

} // namespace zapexy
