#include "engine/EngineController.h"

#include <android/native_window_jni.h>
#include <jni.h>

#include <cstdio>
#include <memory>
#include <sstream>

namespace {
zapexy::EngineController* fromHandle(jlong handle) {
    return reinterpret_cast<zapexy::EngineController*>(handle);
}
} // namespace

extern "C" {

JNIEXPORT jlong JNICALL
Java_org_zapexy_core_nativebridge_NativeDisplayEngine_nativeCreate(JNIEnv*, jobject) {
    auto* engine = new zapexy::EngineController();
    engine->start();
    return reinterpret_cast<jlong>(engine);
}

JNIEXPORT void JNICALL
Java_org_zapexy_core_nativebridge_NativeDisplayEngine_nativeDestroy(JNIEnv*, jobject, jlong handle) {
    auto* engine = fromHandle(handle);
    if (engine) {
        engine->stop();
        delete engine;
    }
}

JNIEXPORT void JNICALL
Java_org_zapexy_core_nativebridge_NativeDisplayEngine_nativeOnSurfaceCreated(
    JNIEnv* env, jobject, jlong handle, jobject surface, jint width, jint height) {
    auto* engine = fromHandle(handle);
    if (!engine || !surface) return;
    ANativeWindow* win = ANativeWindow_fromSurface(env, surface);
    if (win) {
        engine->onSurfaceCreated(win,
                                 static_cast<uint32_t>(width > 0 ? width : 0),
                                 static_cast<uint32_t>(height > 0 ? height : 0));
        ANativeWindow_release(win);
    }
}

JNIEXPORT void JNICALL
Java_org_zapexy_core_nativebridge_NativeDisplayEngine_nativeOnSurfaceChanged(
    JNIEnv*, jobject, jlong handle, jint width, jint height) {
    auto* engine = fromHandle(handle);
    if (!engine) return;
    engine->onSurfaceChanged(static_cast<uint32_t>(width > 0 ? width : 0),
                             static_cast<uint32_t>(height > 0 ? height : 0));
}

JNIEXPORT void JNICALL
Java_org_zapexy_core_nativebridge_NativeDisplayEngine_nativeOnSurfaceDestroyed(
    JNIEnv*, jobject, jlong handle) {
    auto* engine = fromHandle(handle);
    if (engine) {
        engine->onSurfaceDestroyed();
    }
}

JNIEXPORT void JNICALL
Java_org_zapexy_core_nativebridge_NativeDisplayEngine_nativeSetPaused(
    JNIEnv*, jobject, jlong handle, jboolean paused) {
    auto* engine = fromHandle(handle);
    if (engine) {
        engine->setPaused(paused == JNI_TRUE);
    }
}

JNIEXPORT void JNICALL
Java_org_zapexy_core_nativebridge_NativeDisplayEngine_nativeSetBackend(
    JNIEnv*, jobject, jlong handle, jint backendId) {
    auto* engine = fromHandle(handle);
    if (engine) {
        const auto backend = (backendId == 1)
                                 ? zapexy::GraphicsBackend::OpenGLES
                                 : zapexy::GraphicsBackend::Vulkan;
        engine->setBackend(backend);
    }
}

JNIEXPORT void JNICALL
Java_org_zapexy_core_nativebridge_NativeDisplayEngine_nativeSetPresentMode(
    JNIEnv*, jobject, jlong handle, jint presentModeId) {
    auto* engine = fromHandle(handle);
    if (engine) {
        zapexy::PresentModePreference pref = zapexy::PresentModePreference::Fifo;
        if (presentModeId == 1) pref = zapexy::PresentModePreference::Mailbox;
        else if (presentModeId == 2) pref = zapexy::PresentModePreference::Immediate;
        engine->setPresentMode(pref);
    }
}

JNIEXPORT void JNICALL
Java_org_zapexy_core_nativebridge_NativeDisplayEngine_nativeSetWorkloadConfig(
    JNIEnv*, jobject, jlong handle, jint windowCount, jfloat shaderOctaves, jfloat targetHz) {
    auto* engine = fromHandle(handle);
    if (engine) {
        engine->setWorkloadConfig(
            static_cast<uint32_t>(windowCount > 0 ? windowCount : 1),
            shaderOctaves,
            targetHz);
    }
}

JNIEXPORT void JNICALL
Java_org_zapexy_core_nativebridge_NativeDisplayEngine_nativeRunAhbProbe(
    JNIEnv*, jobject, jlong handle) {
    auto* engine = fromHandle(handle);
    if (engine) {
        engine->requestAhbProbe();
    }
}

JNIEXPORT jstring JNICALL
Java_org_zapexy_core_nativebridge_NativeDisplayEngine_nativeGetHudSummary(
    JNIEnv* env, jobject, jlong handle) {
    auto* engine = fromHandle(handle);
    if (!engine) {
        return env->NewStringUTF("{}");
    }
    const auto s = engine->getHudState();
    auto esc = [](const std::string& in) {
        std::string out;
        out.reserve(in.size());
        for (char c : in) {
            if (c == '"') out += "\\\"";
            else if (c == '\\') out += "\\\\";
            else if (c == '\n' || c == '\r') out += ' ';
            else out += c;
        }
        return out;
    };
    std::ostringstream o;
    o << "{"
      << "\"backend\":\"" << esc(s.backendName) << "\","
      << "\"gpu\":\"" << esc(s.gpuName) << "\","
      << "\"adreno650\":" << (s.isAdreno650 ? "true" : "false") << ","
      << "\"presentMode\":\"" << esc(s.activePresentMode) << "\","
      << "\"width\":" << s.surfaceWidth << ","
      << "\"height\":" << s.surfaceHeight << ","
      << "\"running\":" << (s.running ? "true" : "false") << ","
      << "\"totalFrames\":" << s.metrics.totalFrames << ","
      << "\"fps\":" << s.metrics.fps << ","
      << "\"avgIntervalMs\":" << s.metrics.avgFrameIntervalMs << ","
      << "\"p95Ms\":" << s.metrics.p95FrameIntervalMs << ","
      << "\"p99Ms\":" << s.metrics.p99FrameIntervalMs << ","
      << "\"jitterMs\":" << s.metrics.jitterStdDevMs << ","
      << "\"cpuMs\":" << s.metrics.avgCpuSubmitMs << ","
      << "\"gpuMs\":" << s.metrics.avgGpuExecMs << ","
      << "\"gpuTiming\":" << (s.metrics.gpuTimingSupported ? "true" : "false") << ","
      << "\"missed\":" << s.metrics.missedTargetFrames << ","
      << "\"error\":\"" << esc(s.lastError) << "\""
      << "}";
    return env->NewStringUTF(o.str().c_str());
}

JNIEXPORT jstring JNICALL
Java_org_zapexy_core_nativebridge_NativeDisplayEngine_nativeGetDiagnosticsJson(
    JNIEnv* env, jobject, jlong handle) {
    auto* engine = fromHandle(handle);
    if (!engine) {
        return env->NewStringUTF("{}");
    }
    return env->NewStringUTF(engine->buildDiagnosticsJson().c_str());
}

JNIEXPORT jboolean JNICALL
Java_org_zapexy_core_nativebridge_NativeDisplayEngine_nativeStartCompositor(
    JNIEnv* env, jobject, jlong handle, jstring ipcDir) {
    auto* engine = fromHandle(handle);
    if (!engine || !ipcDir) return JNI_FALSE;
    const char* path = env->GetStringUTFChars(ipcDir, nullptr);
    const bool ok = path ? engine->startCompositor(path) : false;
    if (path) env->ReleaseStringUTFChars(ipcDir, path);
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_org_zapexy_core_nativebridge_NativeDisplayEngine_nativeStopCompositor(
    JNIEnv*, jobject, jlong handle) {
    auto* engine = fromHandle(handle);
    if (engine) engine->stopCompositor();
}

JNIEXPORT void JNICALL
Java_org_zapexy_core_nativebridge_NativeDisplayEngine_nativeSetCompositorMode(
    JNIEnv*, jobject, jlong handle, jboolean enabled) {
    auto* engine = fromHandle(handle);
    if (engine) engine->setCompositorMode(enabled == JNI_TRUE);
}

JNIEXPORT void JNICALL
Java_org_zapexy_core_nativebridge_NativeDisplayEngine_nativeSetDemoClientEnabled(
    JNIEnv*, jobject, jlong handle, jboolean enabled) {
    auto* engine = fromHandle(handle);
    if (engine) engine->setDemoClientEnabled(enabled == JNI_TRUE);
}

JNIEXPORT void JNICALL
Java_org_zapexy_core_nativebridge_NativeDisplayEngine_nativeSetOutputFullscreen(
    JNIEnv*, jobject, jlong handle, jboolean fullscreen) {
    auto* engine = fromHandle(handle);
    if (engine) engine->setOutputFullscreen(fullscreen == JNI_TRUE);
}

JNIEXPORT void JNICALL
Java_org_zapexy_core_nativebridge_NativeDisplayEngine_nativeOnTouchEvent(
    JNIEnv*, jobject, jlong handle, jint action, jint pointerId, jfloat x, jfloat y, jlong timeMs) {
    auto* engine = fromHandle(handle);
    if (engine) engine->onTouchEvent(action, pointerId, x, y, static_cast<uint32_t>(timeMs));
}

JNIEXPORT void JNICALL
Java_org_zapexy_core_nativebridge_NativeDisplayEngine_nativeOnPointerEvent(
    JNIEnv*, jobject, jlong handle, jint action, jfloat x, jfloat y, jint button, jlong timeMs, jfloat scrollY) {
    auto* engine = fromHandle(handle);
    if (engine) {
        engine->onPointerEvent(action, x, y, static_cast<uint32_t>(button), static_cast<uint32_t>(timeMs), scrollY);
    }
}

JNIEXPORT void JNICALL
Java_org_zapexy_core_nativebridge_NativeDisplayEngine_nativeOnKeyEvent(
    JNIEnv*, jobject, jlong handle, jint action, jint keycode, jlong timeMs) {
    auto* engine = fromHandle(handle);
    if (engine) engine->onKeyEvent(action, static_cast<uint32_t>(keycode), static_cast<uint32_t>(timeMs));
}

JNIEXPORT jstring JNICALL
Java_org_zapexy_core_nativebridge_NativeDisplayEngine_nativeGetCompositorStatsJson(
    JNIEnv* env, jobject, jlong handle) {
    auto* engine = fromHandle(handle);
    if (!engine) return env->NewStringUTF("{}");
    return env->NewStringUTF(engine->getCompositorStatsJson().c_str());
}

} // extern "C"
