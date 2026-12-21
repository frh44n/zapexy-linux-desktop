#!/usr/bin/env bash
set -euo pipefail

# ZAPEXY Linux PC Build Environment Setup (Ubuntu 24.04 LTS x86_64)
# Prepares Stage 0 Android/NDK toolchain and host prerequisites for Stages 1-3.

echo "==> Updating apt package index and installing base dependencies"
sudo apt-get update
sudo apt-get install -y \
    openjdk-21-jdk \
    git \
    curl \
    unzip \
    zip \
    python3 \
    cmake \
    ninja-build \
    pkg-config \
    zstd \
    qemu-user-static \
    binfmt-support \
    android-sdk-platform-tools-common

ANDROID_SDK_ROOT="${ANDROID_HOME:-$HOME/Android/Sdk}"
if [[ ! -d "${ANDROID_SDK_ROOT}/cmdline-tools/latest" ]]; then
    echo "==> Android SDK cmdline-tools not found at ${ANDROID_SDK_ROOT}."
    echo "    Download commandlinetools-linux-*.zip from developer.android.com/studio"
    echo "    and unpack to ${ANDROID_SDK_ROOT}/cmdline-tools/latest before running sdkmanager."
    exit 1
fi

export ANDROID_HOME="${ANDROID_SDK_ROOT}"
export PATH="${ANDROID_HOME}/cmdline-tools/latest/bin:${ANDROID_HOME}/platform-tools:${PATH}"

echo "==> Accepting Android SDK licenses and installing Stage 0 packages"
yes | sdkmanager --licenses >/dev/null || true
sdkmanager \
    "platforms;android-35" \
    "build-tools;35.0.0" \
    "platform-tools" \
    "ndk;27.3.13750724" \
    "cmake;3.31.6"

echo "==> Environment ready. Export these variables in ~/.bashrc:"
echo "    export JAVA_HOME=/usr/lib/jvm/java-21-openjdk-amd64"
echo "    export ANDROID_HOME=${ANDROID_HOME}"
echo "    export PATH=\"\$ANDROID_HOME/cmdline-tools/latest/bin:\$ANDROID_HOME/platform-tools:\$PATH\""
