# Android Build and Device Validation

This document describes how to build the current Stage 4E source as an Android application. A successful host CTest run does **not** prove that the Android NDK/JNI binary or graphics backends work on a physical device; the Android build and device checks below are separate gates.

## Pinned toolchain

| Component | Version |
|---|---:|
| Android Gradle Plugin | 9.4.0 |
| Gradle | 9.6.1 |
| JDK | 17 |
| Android SDK Platform | 37 |
| Android Build Tools | 36.0.0 |
| Android NDK | 30.0.16248370 (r30 LTS) |
| CMake | 3.22.1 |
| Packaged ABI | arm64-v8a |

AGP 9.4 requires Gradle 9.6.0 or newer. The project pins Gradle 9.6.1 and verifies the published binary distribution SHA-256 before installing it. NDK r30 is the pinned LTS release. Do not change one toolchain version without updating `app/build.gradle`, `gradle/wrapper/gradle-wrapper.properties`, both launchers and `.github/workflows/main.yml` together.

## Android Studio build

1. Install Android Studio that supports Android Gradle Plugin 9.4.0, plus JDK 17.
2. Install SDK Platform 37, Build-Tools 36.0.0, NDK 30.0.16248370 and CMake 3.22.1 from SDK Manager.
3. Open the extracted project root (the folder containing `settings.gradle`). Let Android Studio create `local.properties`; this file is intentionally ignored by Git.
4. Run **Sync Project with Gradle Files**.
5. Select the `app` debug variant and run **Build > Build Bundle(s) / APK(s) > Build APK(s)**.
6. Expected output: `app/build/outputs/apk/debug/app-debug.apk`.

The first Gradle invocation requires internet access to retrieve the pinned Gradle distribution and dependencies. The `gradlew` launcher is a small project bootstrap script (the project does not ship a `gradle-wrapper.jar`); the script downloads Gradle 9.6.1, validates SHA-256, then invokes the installed distribution. Windows uses `gradlew.bat` with the same checksum.

## Command-line build

Linux/macOS/Termux shell:

```sh
python3 ci/validate_android_project.py
./gradlew --version
./gradlew --no-daemon --max-workers=2 :app:assembleDebug
```

Windows PowerShell/CMD:

```bat
python ci\validate_android_project.py
gradlew.bat --version
gradlew.bat --no-daemon --max-workers=2 :app:assembleDebug
```

Build output is an unsigned debug APK, intended for testing. It is not a release-signed APK.

## CI build

Push the project to a GitHub repository and run **Actions → OGX Mobile Android Build and Native Regression**. `.github/workflows/main.yml` performs two jobs:

- Host regression: builds the portable CMake tests and runs CTest, then executes the synthetic XISO smoke test.
- Android debug APK: installs the pinned Android SDK/NDK/CMake packages, runs the static project preflight, invokes Gradle `:app:assembleDebug`, checks that `lib/arm64-v8a/libogx_native.so` and both `assets/shaders/*.spv` files exist in the APK, then uploads the APK artifact.

A green workflow is the first full build proof for the Android packaging pipeline. This environment could not run that workflow or the Android Gradle build because the SDK/NDK are not installed here and outbound DNS access to Gradle's distribution host is unavailable.

## Trigger the APK build from an Android-only phone

The phone does not need to run the Android NDK build locally. The included GitHub Actions workflow builds the APK on a hosted Linux runner:

1. Install Termux from a trusted Termux distribution source, then run `pkg update` and `pkg install git unzip python`.
2. Run `termux-setup-storage` and extract the project ZIP from Downloads into Termux home, for example `unzip /sdcard/Download/OGXMobile-Stage4E-Android-Buildable.zip -d ~/ogxmobile`.
3. Enter the extracted project directory and run `python ci/validate_android_project.py`. It must report `PASS (32 checks)`.
4. Create an empty GitHub repository in the GitHub app/browser. Initialize and push the extracted project from Termux:

```sh
cd ~/ogxmobile
# If unzip created a nested project directory, cd into the folder containing settings.gradle.
git init -b main
git add .
git commit -m "Import OGX Mobile Stage 4E buildable source"
git remote add origin https://github.com/USERNAME/REPOSITORY.git
git push -u origin main
```

5. When GitHub asks for HTTPS credentials, use a GitHub personal access token with access to that repository as the password. Keep the token private; never paste it into chat or commit it into the project.
6. Open the repository's **Actions** tab. The `OGX Mobile Android Build and Native Regression` workflow runs after the push. Wait for both jobs to finish green.
7. Open the successful workflow run, download artifact `ogxmobile-debug-arm64-apk`, extract `app-debug.apk` on the phone and install it. Android may ask to allow installation from the file manager/browser used to open the APK.

The workflow is configured to trigger on pushes to `main`/`master`, pull requests and manual dispatch. A failed workflow run contains the actual compiler/Gradle diagnostic in its failed step; do not treat a red workflow as a produced APK.

## Install and smoke-test on an Android device

The package is ARM64-only. Check that the device supports it:

```sh
adb shell getprop ro.product.cpu.abi
```

Expected primary ABI: `arm64-v8a`.

Install the debug APK:

```sh
adb install -r app/build/outputs/apk/debug/app-debug.apk
adb shell monkey -p com.ogx.mobile.debug 1
```

Test in this order:

1. Confirm the dashboard opens and reports that `libogx_native.so` loaded.
2. Open Settings and run the native CPU and Stage 4E diagnostic buttons. Each should show its native test result rather than an unavailable JNI entry point.
3. Open the graphics test, try **OpenGL ES** first, then Vulkan separately. Vulkan is optional at runtime; if unsupported or surface creation fails, choose OpenGL ES.
4. In the Library, import `samples/OGX_DIAGNOSTIC_ONLY.xiso` (copy it to the phone first), use **MOUNT / SCAN XISO**, and verify the root `default.xbe` is found.
5. Run **TRY XBE BOOTSTRAP** only as a diagnostic. The sample executes a tiny marker program and is not a retail game.
6. Rotate/recreate the graphics surface, pause/resume the app, and check that the dashboard remains usable after renderer failure.

## Resource-conscious settings

Gradle is configured with a 2 GiB daemon heap, at most two Gradle workers and no parallel project execution to reduce memory spikes on constrained build machines. The emulator target remains ARM64 only. These build settings do not imply that Original Xbox retail games are playable on a Helio G70; NV2A/Direct3D, complete kernel startup, transparent paging, MCPX audio and retail compatibility are still missing.


## Validation performed for this build-preparation pass

- Static Android/JNI preflight: 32 checks passed. This checks all 26 Java native declarations against native JNI exports, all CMake source references, launcher manifest, toolchain pins, shader inputs/runtime asset paths and the sample XISO fixture.
- GCC 14.2 Release: all 20 host CTest suites passed.
- Clang Release: all 20 host CTest suites passed.
- GCC AddressSanitizer + UndefinedBehaviorSanitizer: focused Stage 4E target passed (56 checks).
- Synthetic XISO smoke test: mounted the included diagnostic image, extracted `default.xbe`, and reached the expected interpreter HLT marker (`EAX=0x004F4758`). This image is a test fixture, not a game.
- Android APK build: **not run in this workspace**. Android SDK/NDK are absent, and the Gradle distribution download was blocked by DNS resolution for `services.gradle.org`. The CI workflow is configured to perform the actual ARM64 APK build on a GitHub-hosted runner; a green workflow run is still required before calling the APK build verified.

