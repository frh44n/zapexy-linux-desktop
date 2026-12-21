#pragma once

#include "gfx/VulkanRenderer.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <android/native_window.h>

#include <cstdint>
#include <string>

namespace zapexy {

struct EglCapabilities {
    bool initialized = false;
    std::string error;

    std::string eglVendor;
    std::string eglVersion;
    std::string glVendor;
    std::string glRenderer;
    std::string glVersion;
    bool isAdreno650 = false;

    bool extAndroidGetNativeClientBuffer = false;
    bool extAndroidImageNativeBuffer = false;
    bool extAndroidNativeFenceSync = false;
    bool extKhrImageBase = false;
    bool extKhrFenceSync = false;
    bool extDmaBufImport = false;
    bool extDmaBufImportModifiers = false;
    bool glExtOesEglImage = false;
    bool glExtMemoryObjectFd = false;
    bool glExtDisjointTimerQuery = false;

    int32_t surfaceWidth = 0;
    int32_t surfaceHeight = 0;
    int32_t swapInterval = 1;
};

class EglRenderer {
public:
    EglRenderer() = default;
    ~EglRenderer();

    EglRenderer(const EglRenderer&) = delete;
    EglRenderer& operator=(const EglRenderer&) = delete;

    bool initialize(ANativeWindow* window, PresentModePreference pref);
    void shutdown();

    bool updateSurfaceSize(PresentModePreference pref);

    RenderFrameResult renderFrame(float timeSec,
                                  uint32_t instanceCount,
                                  float workloadFactor);

    const EglCapabilities& capabilities() const { return caps_; }

private:
    bool createProgram();
    void loadExtensionProcs();
    void queryCapabilities();

    EGLDisplay display_ = EGL_NO_DISPLAY;
    EGLConfig config_ = nullptr;
    EGLContext context_ = EGL_NO_CONTEXT;
    EGLSurface surface_ = EGL_NO_SURFACE;
    ANativeWindow* window_ = nullptr;

    GLuint program_ = 0;
    GLuint vao_ = 0;
    GLint locResolution_ = -1;
    GLint locTimeSec_ = -1;
    GLint locWorkload_ = -1;
    GLint locInstanceCount_ = -1;

    // Double-buffered GL_EXT_disjoint_timer_query
    static constexpr size_t kQuerySlots = 3;
    GLuint timerQueries_[kQuerySlots]{0, 0, 0};
    bool queryActive_[kQuerySlots]{false, false, false};
    size_t querySlot_ = 0;

    PFNGLGENQUERIESEXTPROC pfnGenQueriesEXT_ = nullptr;
    PFNGLDELETEQUERIESEXTPROC pfnDeleteQueriesEXT_ = nullptr;
    PFNGLBEGINQUERYEXTPROC pfnBeginQueryEXT_ = nullptr;
    PFNGLENDQUERYEXTPROC pfnEndQueryEXT_ = nullptr;
    PFNGLGETQUERYOBJECTIVEXTPROC pfnGetQueryObjectivEXT_ = nullptr;
    PFNGLGETQUERYOBJECTUI64VEXTPROC pfnGetQueryObjectui64vEXT_ = nullptr;

    EglCapabilities caps_{};
};

} // namespace zapexy
