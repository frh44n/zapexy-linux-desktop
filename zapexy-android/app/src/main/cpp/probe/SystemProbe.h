#pragma once

#include <cstdint>
#include <string>

namespace zapexy {

struct DeviceNodeStatus {
    std::string path;
    bool exists = false;
    bool readable = false;
    bool writable = false;
    int errnoCode = 0;
    std::string modeString;
};

struct SystemHardwareProbe {
    std::string kernelSysname;
    std::string kernelRelease;
    std::string kernelVersion;
    std::string machineArch;

    uint32_t cpuOnlineCores = 0;
    uint32_t cpuMaxFreqMhz = 0;

    std::string kgslModel;
    std::string kgslMaxClockHz;
    std::string kgslCurClockHz;

    DeviceNodeStatus kgslNode;
    DeviceNodeStatus ionNode;
    DeviceNodeStatus dmaHeapSystemNode;
    DeviceNodeStatus ashmemNode;
    DeviceNodeStatus driRenderNode;

    std::string selinuxEnforceReadable;
    std::string notes;
};

SystemHardwareProbe runSystemProbe();

} // namespace zapexy
