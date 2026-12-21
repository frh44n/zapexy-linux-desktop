#pragma once

#include <android/native_window.h>
#include <string>

namespace zapexy {

struct AhbInteropReport {
    bool ahbAllocateOk = false;
    std::string ahbDetail;

    bool eglImageImportOk = false;
    std::string eglImageDetail;

    bool vulkanAhbImportOk = false;
    std::string vulkanAhbDetail;

    bool vulkanDmaBufPropsSupported = false;
    std::string vulkanDmaBufDetail;

    bool surfaceControlTxOk = false;
    int64_t surfaceControlLatencyNs = -1;
    std::string surfaceControlDetail;
};

AhbInteropReport runAhbInteropProbe(ANativeWindow* window);

} // namespace zapexy
