#!/usr/bin/env python3
"""Static preflight checks for the OGX Android/ARM64 build wiring."""
from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
APP_GRADLE = (ROOT / "app/build.gradle").read_text(encoding="utf-8")
ROOT_GRADLE = (ROOT / "build.gradle").read_text(encoding="utf-8")
WRAPPER_PROPS = (ROOT / "gradle/wrapper/gradle-wrapper.properties").read_text(encoding="utf-8")
GRADLEW = (ROOT / "gradlew").read_text(encoding="utf-8")
GRADLEW_BAT = (ROOT / "gradlew.bat").read_text(encoding="utf-8")
MANIFEST = (ROOT / "app/src/main/AndroidManifest.xml").read_text(encoding="utf-8")
NATIVE_BRIDGE_JAVA = (ROOT / "app/src/main/java/com/ogx/mobile/NativeBridge.java").read_text(encoding="utf-8")
NATIVE_BRIDGE_CPP = (ROOT / "app/src/main/cpp/native_bridge.cpp").read_text(encoding="utf-8")
CMAKE = (ROOT / "app/src/main/cpp/CMakeLists.txt").read_text(encoding="utf-8")

errors: list[str] = []
checks = 0


def require(condition: bool, message: str) -> None:
    global checks
    checks += 1
    if not condition:
        errors.append(message)


# Toolchain compatibility. AGP 9.4.x requires Gradle >= 9.6.0 and JDK 17.
agp_match = re.search(r"com\.android\.application' version '([^']+)'", ROOT_GRADLE)
require(agp_match is not None, "Android Gradle Plugin version is missing from root build.gradle")
agp_version = tuple(int(x) for x in (agp_match.group(1).split(".")[:2] if agp_match else ["0", "0"]))
require(agp_version >= (9, 4), "Expected AGP 9.4.x or newer for compileSdk 37")

version_match = re.search(r"GRADLE_VERSION=\"([^\"]+)\"", GRADLEW)
url_match = re.search(r"distributionUrl=(.+)", WRAPPER_PROPS)
prop_version_match = re.search(r"gradle-([0-9.]+)-bin\.zip", url_match.group(1) if url_match else "")
sha_match = re.search(r"distributionSha256Sum=([0-9a-f]{64})", WRAPPER_PROPS)
sha_shell = re.search(r"GRADLE_SHA256=\"([0-9a-f]{64})\"", GRADLEW)
sha_bat = re.search(r"GRADLE_SHA256=([0-9a-f]{64})", GRADLEW_BAT)
require(version_match is not None, "Pinned Gradle version missing from gradlew")
require(prop_version_match is not None, "Gradle distribution URL missing from wrapper properties")
if version_match and prop_version_match:
    require(version_match.group(1) == prop_version_match.group(1), "gradlew and gradle-wrapper.properties use different Gradle versions")
    require(tuple(int(x) for x in version_match.group(1).split(".")) >= (9, 6, 0), "Gradle version is too old for AGP 9.4")
require(sha_match is not None and sha_shell is not None and sha_bat is not None,
        "Gradle SHA-256 must be pinned in properties, Unix and Windows launchers")
if sha_match and sha_shell and sha_bat:
    require(sha_match.group(1) == sha_shell.group(1) == sha_bat.group(1), "Gradle checksum differs between launchers/properties")

# Android build configuration.
require("compileSdk 37" in APP_GRADLE, "compileSdk must be 37")
require("buildToolsVersion '36.0.0'" in APP_GRADLE, "Build Tools 36.0.0 must be pinned")
require("ndkVersion '30.0.16248370'" in APP_GRADLE, "NDK r30 LTS must be pinned")
require("version '3.22.1'" in APP_GRADLE, "CMake 3.22.1 must be pinned in externalNativeBuild")
require("abiFilters 'arm64-v8a'" in APP_GRADLE, "Android package must contain arm64-v8a")
require("shaders true" in APP_GRADLE, "AGP shader compilation must be explicitly enabled")
require("path file('src/main/cpp/CMakeLists.txt')" in APP_GRADLE, "CMakeLists path is not configured")
require("targetSdk 35" in APP_GRADLE and "minSdk 29" in APP_GRADLE, "Expected minSdk 29 / targetSdk 35")
require("id 'com.android.application'" in APP_GRADLE, "Android application plugin missing")
require("target_link_libraries(ogx_native" in CMAKE, "Native shared library link section missing")
require(re.search(r"add_library\(ogx_native SHARED", CMAKE) is not None, "CMake target ogx_native is missing")
require("find_library(vulkan-lib vulkan REQUIRED)" in CMAKE, "Vulkan loader link missing")
require("find_library(gles3-lib GLESv3 REQUIRED)" in CMAKE, "OpenGL ES 3 link missing")

# Launcher and resources.
require("android:name=\".MainActivity\"" in MANIFEST, "MainActivity missing from manifest")
require("android.intent.action.MAIN" in MANIFEST and "android.intent.category.LAUNCHER" in MANIFEST,
        "MainActivity launcher intent-filter missing")
require((ROOT / "app/src/main/shaders/triangle.vert").is_file(), "Vulkan vertex shader missing")
require((ROOT / "app/src/main/shaders/triangle.frag").is_file(), "Vulkan fragment shader missing")
require('"shaders/triangle.vert.spv"' in NATIVE_BRIDGE_CPP, "Native Vulkan vertex shader asset path missing")
require('"shaders/triangle.frag.spv"' in NATIVE_BRIDGE_CPP, "Native Vulkan fragment shader asset path missing")
require("System.loadLibrary(\"ogx_native\")" in NATIVE_BRIDGE_JAVA, "Java library load name does not match native library")

# Verify every Java native declaration has a matching exported JNI function.
java_methods = set(re.findall(r"private\s+static\s+native\s+[^;\n]+?\s+(native\w+)\s*\(", NATIVE_BRIDGE_JAVA))
cpp_methods = set(re.findall(r"Java_com_ogx_mobile_NativeBridge_(native\w+)\s*\(", NATIVE_BRIDGE_CPP))
require(bool(java_methods), "No Java native declarations were detected")
require(java_methods == cpp_methods,
        "JNI declaration/export mismatch; missing C++: " + ", ".join(sorted(java_methods - cpp_methods))
        + "; extra C++: " + ", ".join(sorted(cpp_methods - java_methods)))

# CMake native source references must exist.
source_references = re.findall(r"^\s+((?:graphics|emulator)/[A-Za-z0-9_./+-]+\.cpp)\s*$", CMAKE, re.MULTILINE)
missing_sources = [name for name in source_references if not (ROOT / "app/src/main/cpp" / name).is_file()]
require(not missing_sources, "CMake references missing source files: " + ", ".join(missing_sources))

# The sample disc image is an expected deterministic diagnostic fixture.
sample = ROOT / "samples/OGX_DIAGNOSTIC_ONLY.xiso"
require(sample.is_file() and sample.stat().st_size == 1024 * 1024,
        "The 1 MiB diagnostic XISO fixture is missing or has the wrong size")

if errors:
    print(f"ANDROID PROJECT PREFLIGHT: FAIL ({checks} checks)")
    for item in errors:
        print(f" - {item}")
    sys.exit(1)

print(f"ANDROID PROJECT PREFLIGHT: PASS ({checks} checks)")
print(f" AGP: {agp_match.group(1) if agp_match else 'unknown'}")
print(f" Gradle: {version_match.group(1) if version_match else 'unknown'}")
print(" SDK: API 37 / Build Tools 36.0.0")
print(" NDK: 30.0.16248370 / ABI: arm64-v8a")
print(" CMake: 3.22.1")
print(f" JNI methods: {len(java_methods)} matched")
print(f" CMake source references: {len(source_references)} found")
