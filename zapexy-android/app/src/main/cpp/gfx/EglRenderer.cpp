#include "gfx/EglRenderer.h"

#include <android/log.h>

#include <algorithm>
#include <chrono>
#include <cstring>

#define LOG_TAG "ZapexyEGL"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace zapexy {
namespace {

const char* kVertSrc = R"(#version 300 es
precision highp float;

uniform vec2 uResolution;
uniform float uTimeSec;
uniform float uWorkloadFactor;
uniform int uInstanceCount;

out vec2 vLocalUv;
out vec2 vRectSize;
flat out int vInstanceId;
out vec2 vScreenPx;

void main() {
    const vec2 corners[6] = vec2[6](
        vec2(0.0, 0.0),
        vec2(1.0, 0.0),
        vec2(1.0, 1.0),
        vec2(0.0, 0.0),
        vec2(1.0, 1.0),
        vec2(0.0, 1.0)
    );

    vec2 uv = corners[gl_VertexID];
    int id = gl_InstanceID;
    vInstanceId = id;
    vLocalUv = uv;

    vec2 posPx;
    vec2 sizePx;

    if (id == 0) {
        posPx = vec2(0.0, 0.0);
        sizePx = uResolution;
    } else {
        float fid = float(id);
        float total = max(1.0, float(uInstanceCount - 1));
        float phase = uTimeSec * (0.55 + 0.17 * mod(fid, 5.0)) + fid * 1.137;

        float normW = 0.24 + 0.14 * sin(fid * 2.17);
        float normH = 0.28 + 0.14 * cos(fid * 1.63);
        sizePx = clamp(vec2(normW, normH) * uResolution, vec2(220.0, 160.0), uResolution * 0.72);

        vec2 travel = max(vec2(16.0), uResolution - sizePx - vec2(32.0));
        float fracX = 0.5 + 0.45 * sin(phase * 0.8 + fid / total * 6.28318);
        float fracY = 0.5 + 0.45 * cos(phase * 0.65 + fid * 0.91);
        posPx = vec2(16.0) + travel * vec2(fracX, fracY);
    }

    vRectSize = sizePx;
    vScreenPx = posPx + uv * sizePx;

    vec2 ndc;
    ndc.x = (vScreenPx.x / uResolution.x) * 2.0 - 1.0;
    ndc.y = 1.0 - (vScreenPx.y / uResolution.y) * 2.0;
    gl_Position = vec4(ndc, 0.0, 1.0);
}
)";

const char* kFragSrc = R"(#version 300 es
precision highp float;

uniform vec2 uResolution;
uniform float uTimeSec;
uniform float uWorkloadFactor;

in vec2 vLocalUv;
in vec2 vRectSize;
flat in int vInstanceId;
in vec2 vScreenPx;

out vec4 outColor;

float roundedBoxSdf(vec2 p, vec2 b, float r) {
    vec2 q = abs(p) - b + vec2(r);
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}

void main() {
    if (vInstanceId == 0) {
        vec2 uv = vScreenPx / uResolution;
        float t = uTimeSec * 0.35;

        vec3 baseA = vec3(0.045, 0.068, 0.115);
        vec3 baseB = vec3(0.075, 0.155, 0.245);
        vec3 accent = vec3(0.11, 0.42, 0.62);

        float wave = 0.0;
        int octaves = clamp(int(uWorkloadFactor), 2, 16);
        vec2 p = uv * 3.5;
        for (int i = 0; i < 16; ++i) {
            if (i >= octaves) break;
            float fi = float(i + 1);
            wave += sin(p.x * fi + t * (0.7 + fi * 0.13)) * cos(p.y * fi - t * 0.5) / fi;
        }
        wave = 0.5 + 0.35 * wave;

        vec3 col = mix(baseA, baseB, uv.y * 0.8 + 0.2 * uv.x);
        col = mix(col, accent, clamp(wave * 0.45, 0.0, 0.55));

        vec2 mod64 = mod(vScreenPx, 64.0);
        vec2 mod16 = mod(vScreenPx, 16.0);
        if (mod64.x < 1.0 || mod64.y < 1.0) {
            col = mix(col, vec3(0.28, 0.62, 0.88), 0.38);
        } else if (mod16.x < 1.0 || mod16.y < 1.0) {
            col = mix(col, vec3(0.18, 0.30, 0.44), 0.20);
        }

        float edgeDist = min(min(vScreenPx.x, uResolution.x - vScreenPx.x),
                             min(vScreenPx.y, uResolution.y - vScreenPx.y));
        if (edgeDist < 3.0) {
            col = vec3(0.95, 0.65, 0.20); // Amber frame indicates OpenGL ES backend
        }

        outColor = vec4(col, 1.0);
        return;
    }

    vec2 centerPx = vLocalUv * vRectSize - 0.5 * vRectSize;
    float shadowMargin = 14.0;
    vec2 innerHalf = max(vec2(16.0), 0.5 * vRectSize - vec2(shadowMargin));
    float d = roundedBoxSdf(centerPx, innerHalf, 14.0);

    if (d > shadowMargin) {
        discard;
    }

    float fid = float(vInstanceId);
    vec3 titleTint = 0.5 + 0.45 * cos(vec3(0.0, 2.1, 4.2) + fid * 0.85 + uTimeSec * 0.2);

    if (d > 0.0) {
        float shadowAlpha = exp(-0.26 * d) * 0.55;
        outColor = vec4(0.0, 0.0, 0.0, shadowAlpha);
        return;
    }

    float localY = vLocalUv.y * vRectSize.y - shadowMargin;
    bool inTitlebar = localY < 38.0;

    vec3 bodyColor;
    if (inTitlebar) {
        bodyColor = mix(vec3(0.13, 0.16, 0.22), titleTint, 0.32);
    } else {
        vec2 clientUv = vLocalUv;
        float pattern = 0.5 + 0.5 * sin(clientUv.x * 14.0 + uTimeSec * 1.4 + fid)
                              * cos(clientUv.y * 10.0 - uTimeSec * 1.1);
        bodyColor = mix(vec3(0.09, 0.11, 0.15), titleTint * 0.45, 0.22 + 0.28 * pattern);
    }

    float border = smoothstep(-2.0, -0.3, d);
    bodyColor = mix(bodyColor, mix(titleTint, vec3(0.92), 0.35), border * 0.85);
    outColor = vec4(bodyColor, 0.90);
}
)";

bool hasExtensionToken(const char* extList, const char* target) {
    if (!extList || !target) return false;
    const size_t targetLen = std::strlen(target);
    const char* cur = extList;
    while ((cur = std::strstr(cur, target)) != nullptr) {
        const bool startOk = (cur == extList || cur[-1] == ' ');
        const bool endOk = (cur[targetLen] == '\0' || cur[targetLen] == ' ');
        if (startOk && endOk) return true;
        cur += targetLen;
    }
    return false;
}

bool containsCaseInsensitive(const std::string& haystack, const char* needle) {
    std::string lowerH = haystack;
    std::string lowerN = needle;
    std::transform(lowerH.begin(), lowerH.end(), lowerH.begin(), ::tolower);
    std::transform(lowerN.begin(), lowerN.end(), lowerN.begin(), ::tolower);
    return lowerH.find(lowerN) != std::string::npos;
}

GLuint compileShader(GLenum type, const char* src, std::string& errOut) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024]{};
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        errOut = log;
        glDeleteShader(s);
        return 0;
    }
    return s;
}

} // namespace

EglRenderer::~EglRenderer() {
    shutdown();
}

bool EglRenderer::initialize(ANativeWindow* window, PresentModePreference pref) {
    shutdown();
    caps_ = EglCapabilities{};
    window_ = window;

    if (!window_) {
        caps_.error = "ANativeWindow is null";
        return false;
    }

    display_ = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (display_ == EGL_NO_DISPLAY) {
        caps_.error = "eglGetDisplay failed";
        return false;
    }

    EGLint major = 0;
    EGLint minor = 0;
    if (!eglInitialize(display_, &major, &minor)) {
        caps_.error = "eglInitialize failed";
        return false;
    }

    const EGLint configAttribs[] = {
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_NONE
    };
    EGLint numConfigs = 0;
    if (!eglChooseConfig(display_, configAttribs, &config_, 1, &numConfigs) || numConfigs == 0) {
        caps_.error = "eglChooseConfig failed for ES3";
        return false;
    }

    const EGLint ctxAttribs[] = {
        EGL_CONTEXT_CLIENT_VERSION, 3,
        EGL_NONE
    };
    context_ = eglCreateContext(display_, config_, EGL_NO_CONTEXT, ctxAttribs);
    if (context_ == EGL_NO_CONTEXT) {
        caps_.error = "eglCreateContext failed";
        return false;
    }

    surface_ = eglCreateWindowSurface(display_, config_, window_, nullptr);
    if (surface_ == EGL_NO_SURFACE) {
        caps_.error = "eglCreateWindowSurface failed";
        return false;
    }

    if (!eglMakeCurrent(display_, surface_, surface_, context_)) {
        caps_.error = "eglMakeCurrent failed";
        return false;
    }

    const int32_t interval = (pref == PresentModePreference::Fifo) ? 1 : 0;
    eglSwapInterval(display_, interval);
    caps_.swapInterval = interval;

    eglQuerySurface(display_, surface_, EGL_WIDTH, &caps_.surfaceWidth);
    eglQuerySurface(display_, surface_, EGL_HEIGHT, &caps_.surfaceHeight);

    queryCapabilities();
    loadExtensionProcs();

    if (!createProgram()) {
        return false;
    }

    glGenVertexArrays(1, &vao_);
    if (caps_.glExtDisjointTimerQuery && pfnGenQueriesEXT_) {
        pfnGenQueriesEXT_(static_cast<GLsizei>(kQuerySlots), timerQueries_);
    }

    caps_.initialized = true;
    LOGI("EGL/GLES initialized: %s | %s (%dx%d, swapInterval=%d)",
         caps_.glRenderer.c_str(),
         caps_.glVersion.c_str(),
         caps_.surfaceWidth,
         caps_.surfaceHeight,
         caps_.swapInterval);
    return true;
}

void EglRenderer::shutdown() {
    if (display_ != EGL_NO_DISPLAY) {
        if (context_ != EGL_NO_CONTEXT && surface_ != EGL_NO_SURFACE) {
            eglMakeCurrent(display_, surface_, surface_, context_);
            if (pfnDeleteQueriesEXT_ && timerQueries_[0] != 0) {
                pfnDeleteQueriesEXT_(static_cast<GLsizei>(kQuerySlots), timerQueries_);
            }
            if (vao_ != 0) {
                glDeleteVertexArrays(1, &vao_);
                vao_ = 0;
            }
            if (program_ != 0) {
                glDeleteProgram(program_);
                program_ = 0;
            }
        }
        eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (surface_ != EGL_NO_SURFACE) {
            eglDestroySurface(display_, surface_);
            surface_ = EGL_NO_SURFACE;
        }
        if (context_ != EGL_NO_CONTEXT) {
            eglDestroyContext(display_, context_);
            context_ = EGL_NO_CONTEXT;
        }
        eglTerminate(display_);
        display_ = EGL_NO_DISPLAY;
    }

    std::memset(timerQueries_, 0, sizeof(timerQueries_));
    std::memset(queryActive_, 0, sizeof(queryActive_));
    querySlot_ = 0;
    caps_.initialized = false;
}

bool EglRenderer::updateSurfaceSize(PresentModePreference pref) {
    if (!caps_.initialized || display_ == EGL_NO_DISPLAY || surface_ == EGL_NO_SURFACE) {
        return false;
    }
    const int32_t interval = (pref == PresentModePreference::Fifo) ? 1 : 0;
    eglSwapInterval(display_, interval);
    caps_.swapInterval = interval;

    eglQuerySurface(display_, surface_, EGL_WIDTH, &caps_.surfaceWidth);
    eglQuerySurface(display_, surface_, EGL_HEIGHT, &caps_.surfaceHeight);
    return true;
}

void EglRenderer::queryCapabilities() {
    const char* eglVen = eglQueryString(display_, EGL_VENDOR);
    const char* eglVer = eglQueryString(display_, EGL_VERSION);
    const char* eglExt = eglQueryString(display_, EGL_EXTENSIONS);

    caps_.eglVendor = eglVen ? eglVen : "";
    caps_.eglVersion = eglVer ? eglVer : "";

    caps_.extAndroidGetNativeClientBuffer = hasExtensionToken(eglExt, "EGL_ANDROID_get_native_client_buffer");
    caps_.extAndroidImageNativeBuffer = hasExtensionToken(eglExt, "EGL_ANDROID_image_native_buffer");
    caps_.extAndroidNativeFenceSync = hasExtensionToken(eglExt, "EGL_ANDROID_native_fence_sync");
    caps_.extKhrImageBase = hasExtensionToken(eglExt, "EGL_KHR_image_base");
    caps_.extKhrFenceSync = hasExtensionToken(eglExt, "EGL_KHR_fence_sync");
    caps_.extDmaBufImport = hasExtensionToken(eglExt, "EGL_EXT_image_dma_buf_import");
    caps_.extDmaBufImportModifiers = hasExtensionToken(eglExt, "EGL_EXT_image_dma_buf_import_modifiers");

    const char* glVen = reinterpret_cast<const char*>(glGetString(GL_VENDOR));
    const char* glRen = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    const char* glVer = reinterpret_cast<const char*>(glGetString(GL_VERSION));
    const char* glExt = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));

    caps_.glVendor = glVen ? glVen : "";
    caps_.glRenderer = glRen ? glRen : "";
    caps_.glVersion = glVer ? glVer : "";
    caps_.isAdreno650 = containsCaseInsensitive(caps_.glRenderer, "Adreno") &&
                        containsCaseInsensitive(caps_.glRenderer, "650");

    caps_.glExtOesEglImage = hasExtensionToken(glExt, "GL_OES_EGL_image");
    caps_.glExtMemoryObjectFd = hasExtensionToken(glExt, "GL_EXT_memory_object_fd");
    caps_.glExtDisjointTimerQuery = hasExtensionToken(glExt, "GL_EXT_disjoint_timer_query");
}

void EglRenderer::loadExtensionProcs() {
    if (!caps_.glExtDisjointTimerQuery) return;
    pfnGenQueriesEXT_ = reinterpret_cast<PFNGLGENQUERIESEXTPROC>(eglGetProcAddress("glGenQueriesEXT"));
    pfnDeleteQueriesEXT_ = reinterpret_cast<PFNGLDELETEQUERIESEXTPROC>(eglGetProcAddress("glDeleteQueriesEXT"));
    pfnBeginQueryEXT_ = reinterpret_cast<PFNGLBEGINQUERYEXTPROC>(eglGetProcAddress("glBeginQueryEXT"));
    pfnEndQueryEXT_ = reinterpret_cast<PFNGLENDQUERYEXTPROC>(eglGetProcAddress("glEndQueryEXT"));
    pfnGetQueryObjectivEXT_ = reinterpret_cast<PFNGLGETQUERYOBJECTIVEXTPROC>(eglGetProcAddress("glGetQueryObjectivEXT"));
    pfnGetQueryObjectui64vEXT_ = reinterpret_cast<PFNGLGETQUERYOBJECTUI64VEXTPROC>(eglGetProcAddress("glGetQueryObjectui64vEXT"));
}

bool EglRenderer::createProgram() {
    std::string err;
    GLuint vs = compileShader(GL_VERTEX_SHADER, kVertSrc, err);
    if (!vs) {
        caps_.error = "Vertex shader compile error: " + err;
        return false;
    }
    GLuint fs = compileShader(GL_FRAGMENT_SHADER, kFragSrc, err);
    if (!fs) {
        glDeleteShader(vs);
        caps_.error = "Fragment shader compile error: " + err;
        return false;
    }

    program_ = glCreateProgram();
    glAttachShader(program_, vs);
    glAttachShader(program_, fs);
    glLinkProgram(program_);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint linked = 0;
    glGetProgramiv(program_, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[1024]{};
        glGetProgramInfoLog(program_, sizeof(log), nullptr, log);
        caps_.error = std::string("Program link error: ") + log;
        glDeleteProgram(program_);
        program_ = 0;
        return false;
    }

    locResolution_ = glGetUniformLocation(program_, "uResolution");
    locTimeSec_ = glGetUniformLocation(program_, "uTimeSec");
    locWorkload_ = glGetUniformLocation(program_, "uWorkloadFactor");
    locInstanceCount_ = glGetUniformLocation(program_, "uInstanceCount");
    return true;
}

RenderFrameResult EglRenderer::renderFrame(float timeSec,
                                          uint32_t instanceCount,
                                          float workloadFactor) {
    RenderFrameResult out{};
    if (!caps_.initialized) return out;

    const auto cpuStart = std::chrono::steady_clock::now();

    eglQuerySurface(display_, surface_, EGL_WIDTH, &caps_.surfaceWidth);
    eglQuerySurface(display_, surface_, EGL_HEIGHT, &caps_.surfaceHeight);
    const int32_t w = std::max(1, caps_.surfaceWidth);
    const int32_t h = std::max(1, caps_.surfaceHeight);

    // Harvest oldest query slot without blocking the pipeline
    const size_t readSlot = (querySlot_ + 1) % kQuerySlots;
    if (pfnGetQueryObjectivEXT_ && pfnGetQueryObjectui64vEXT_ &&
        timerQueries_[readSlot] != 0 && queryActive_[readSlot]) {
        GLint available = 0;
        pfnGetQueryObjectivEXT_(timerQueries_[readSlot], GL_QUERY_RESULT_AVAILABLE_EXT, &available);
        if (available == GL_TRUE) {
            GLint disjoint = 0;
            glGetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint);
            GLuint64 elapsedNs = 0;
            pfnGetQueryObjectui64vEXT_(timerQueries_[readSlot], GL_QUERY_RESULT_EXT, &elapsedNs);
            if (!disjoint && elapsedNs > 0) {
                out.gpuExecMs = static_cast<double>(elapsedNs) / 1'000'000.0;
                out.gpuTimingValid = true;
            }
            queryActive_[readSlot] = false;
        }
    }

    const bool startTimer = (pfnBeginQueryEXT_ && pfnEndQueryEXT_ &&
                             timerQueries_[querySlot_] != 0 && !queryActive_[querySlot_]);
    if (startTimer) {
        pfnBeginQueryEXT_(GL_TIME_ELAPSED_EXT, timerQueries_[querySlot_]);
    }

    glViewport(0, 0, w, h);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glClearColor(0.04f, 0.06f, 0.10f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    glUseProgram(program_);
    glBindVertexArray(vao_);
    glUniform2f(locResolution_, static_cast<float>(w), static_cast<float>(h));
    glUniform1f(locTimeSec_, timeSec);
    glUniform1f(locWorkload_, workloadFactor);
    glUniform1i(locInstanceCount_, static_cast<GLint>(std::max(1u, instanceCount)));

    glDrawArraysInstanced(GL_TRIANGLES, 0, 6, static_cast<GLsizei>(std::max(1u, instanceCount)));

    if (startTimer) {
        pfnEndQueryEXT_(GL_TIME_ELAPSED_EXT);
        queryActive_[querySlot_] = true;
        querySlot_ = (querySlot_ + 1) % kQuerySlots;
    }

    EGLBoolean swapped = eglSwapBuffers(display_, surface_);
    const auto cpuEnd = std::chrono::steady_clock::now();
    out.cpuSubmitMs = std::chrono::duration<double, std::milli>(cpuEnd - cpuStart).count();

    if (!swapped) {
        const EGLint err = eglGetError();
        LOGW("eglSwapBuffers failed: 0x%x", err);
        if (err == EGL_BAD_SURFACE) {
            out.swapchainOutOfDate = true;
        }
        return out;
    }

    out.ok = true;
    return out;
}

} // namespace zapexy
