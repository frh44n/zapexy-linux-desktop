# ZAPEXY Linux environment profile for Xiaomi Pad 6 (pipa / Adreno 650v3)
# Verified Stage 0 hardware facts:
#   - 3D GPU node: /dev/kgsl-3d0 (Qualcomm KGSL; /dev/dri/* is msm_drm SDE display only)
#   - Memory allocator: /dev/ion (/dev/dma_heap/system absent)
#   - Host compositor: ZapexyCompositor (Vulkan + Android AHardwareBuffer + ASurfaceControl)

export ZAPEXY_TARGET="pipa"
export ZAPEXY_GPU_NODE="/dev/kgsl-3d0"
export ZAPEXY_ALLOCATOR_NODE="/dev/ion"

# Direct KGSL acceleration for Mesa Freedreno / Turnip builds (Stage 3/4)
export MESA_LOADER_DRIVER_OVERRIDE="kgsl"
export FD_KGSL_ENABLE_DMABUF="1"

# Wayland session defaults (socket bind-mounted by zapexy-rootd in Stage 2/3)
export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/1000}"
export WAYLAND_DISPLAY="${WAYLAND_DISPLAY:-wayland-zapexy}"
export QT_QPA_PLATFORM="wayland"
export GDK_BACKEND="wayland"
export MOZ_ENABLE_WAYLAND="1"
