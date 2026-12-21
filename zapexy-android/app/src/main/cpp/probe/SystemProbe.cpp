#include "probe/SystemProbe.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

namespace zapexy {
namespace {

std::string readTrimmedFile(const char* path) {
    std::ifstream ifs(path);
    if (!ifs.is_open()) {
        return "";
    }
    std::string line;
    std::getline(ifs, line);
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r' || line.back() == ' ')) {
        line.pop_back();
    }
    return line;
}

DeviceNodeStatus inspectNode(const char* path) {
    DeviceNodeStatus status;
    status.path = path;
    struct stat st{};
    if (stat(path, &st) == 0) {
        status.exists = true;
        status.readable = (access(path, R_OK) == 0);
        status.writable = (access(path, W_OK) == 0);
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%04o (uid=%u gid=%u)",
                      static_cast<unsigned>(st.st_mode & 07777),
                      static_cast<unsigned>(st.st_uid),
                      static_cast<unsigned>(st.st_gid));
        status.modeString = buf;
    } else {
        status.exists = false;
        status.errnoCode = errno;
        status.modeString = std::strerror(errno);
    }
    return status;
}

} // namespace

SystemHardwareProbe runSystemProbe() {
    SystemHardwareProbe info;

    struct utsname uts{};
    if (uname(&uts) == 0) {
        info.kernelSysname = uts.sysname;
        info.kernelRelease = uts.release;
        info.kernelVersion = uts.version;
        info.machineArch = uts.machine;
    }

    const long online = sysconf(_SC_NPROCESSORS_ONLN);
    info.cpuOnlineCores = (online > 0) ? static_cast<uint32_t>(online) : 0u;

    uint32_t maxKhz = 0;
    for (uint32_t cpu = 0; cpu < 16; ++cpu) {
        char freqPath[128];
        std::snprintf(freqPath, sizeof(freqPath),
                      "/sys/devices/system/cpu/cpu%u/cpufreq/cpuinfo_max_freq", cpu);
        const std::string val = readTrimmedFile(freqPath);
        if (!val.empty()) {
            const uint32_t khz = static_cast<uint32_t>(std::strtoul(val.c_str(), nullptr, 10));
            if (khz > maxKhz) {
                maxKhz = khz;
            }
        }
    }
    info.cpuMaxFreqMhz = maxKhz / 1000u;

    info.kgslModel = readTrimmedFile("/sys/class/kgsl/kgsl-3d0/gpu_model");
    info.kgslMaxClockHz = readTrimmedFile("/sys/class/kgsl/kgsl-3d0/max_gpuclk");
    info.kgslCurClockHz = readTrimmedFile("/sys/class/kgsl/kgsl-3d0/gpuclk");

    info.kgslNode = inspectNode("/dev/kgsl-3d0");
    info.ionNode = inspectNode("/dev/ion");
    info.dmaHeapSystemNode = inspectNode("/dev/dma_heap/system");
    info.ashmemNode = inspectNode("/dev/ashmem");
    info.driRenderNode = inspectNode("/dev/dri/renderD128");

    const std::string enf = readTrimmedFile("/sys/fs/selinux/enforce");
    if (enf == "1") {
        info.selinuxEnforceReadable = "Enforcing (1)";
    } else if (enf == "0") {
        info.selinuxEnforceReadable = "Permissive (0)";
    } else {
        info.selinuxEnforceReadable = "Restricted in untrusted_app SELinux domain";
    }

    std::ostringstream notes;
    if (!info.dmaHeapSystemNode.exists && info.ionNode.exists) {
        notes << "Kernel uses /dev/ion (no /dev/dma_heap/system present). ";
    }
    if (info.kgslNode.exists) {
        notes << "Qualcomm KGSL (/dev/kgsl-3d0) present. ";
    }
    if (!info.driRenderNode.exists && info.driRenderNode.errnoCode == EACCES) {
        notes << "/dev/dri/renderD128 denied to untrusted_app (use Root Probe to inspect). ";
    } else if (!info.driRenderNode.exists) {
        notes << "Mainline DRM render node absent. ";
    }
    info.notes = notes.str();
    return info;
}

} // namespace zapexy
