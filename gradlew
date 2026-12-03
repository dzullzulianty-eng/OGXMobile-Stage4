#!/usr/bin/env sh
# Pinned Gradle bootstrap for OGX Mobile.
# The project intentionally uses this small launcher instead of requiring gradle-wrapper.jar.
set -eu

GRADLE_VERSION="9.6.1"
GRADLE_SHA256="9c0f7faeeb306cb14e4279a3e084ca6b596894089a0638e68a07c945a32c9e14"
GRADLE_HOME_BASE="${GRADLE_USER_HOME:-$HOME/.gradle}/ogx-bootstrap"
GRADLE_DIR="$GRADLE_HOME_BASE/gradle-$GRADLE_VERSION"
GRADLE_BIN="$GRADLE_DIR/bin/gradle"
GRADLE_URL="https://services.gradle.org/distributions/gradle-$GRADLE_VERSION-bin.zip"

if [ -x "$GRADLE_BIN" ]; then
    exec "$GRADLE_BIN" "$@"
fi

mkdir -p "$GRADLE_HOME_BASE"
ARCHIVE="$GRADLE_HOME_BASE/gradle-$GRADLE_VERSION-bin.zip"
PARTIAL="$ARCHIVE.part"

verify_sha256() {
    file="$1"
    if command -v sha256sum >/dev/null 2>&1; then
        actual=$(sha256sum "$file" | awk '{print $1}')
    elif command -v shasum >/dev/null 2>&1; then
        actual=$(shasum -a 256 "$file" | awk '{print $1}')
    elif command -v openssl >/dev/null 2>&1; then
        actual=$(openssl dgst -sha256 "$file" | awk '{print $NF}')
    else
        echo "sha256sum, shasum, or openssl is required to verify Gradle." >&2
        exit 1
    fi
    if [ "$actual" != "$GRADLE_SHA256" ]; then
        echo "Gradle distribution checksum mismatch; refusing to install." >&2
        echo "Expected: $GRADLE_SHA256" >&2
        echo "Actual:   $actual" >&2
        return 1
    fi
}

if [ -f "$ARCHIVE" ]; then
    if ! verify_sha256 "$ARCHIVE"; then
        rm -f "$ARCHIVE"
    fi
fi

if [ ! -f "$ARCHIVE" ]; then
    rm -f "$PARTIAL"
    echo "Downloading Gradle $GRADLE_VERSION..."
    if command -v curl >/dev/null 2>&1; then
        curl --fail --location --retry 3 --retry-delay 2 --connect-timeout 30 \
            "$GRADLE_URL" --output "$PARTIAL"
    elif command -v wget >/dev/null 2>&1; then
        wget --tries=3 --timeout=30 --output-document="$PARTIAL" "$GRADLE_URL"
    else
        echo "curl or wget is required to download Gradle." >&2
        exit 1
    fi
    if ! verify_sha256 "$PARTIAL"; then
        rm -f "$PARTIAL"
        exit 1
    fi
    mv "$PARTIAL" "$ARCHIVE"
fi

if ! command -v unzip >/dev/null 2>&1; then
    echo "unzip is required. On Termux run: pkg install unzip" >&2
    exit 1
fi
unzip -tq "$ARCHIVE" >/dev/null
TEMP_DIR="$GRADLE_HOME_BASE/.install-$GRADLE_VERSION-$$"
rm -rf "$TEMP_DIR"
mkdir -p "$TEMP_DIR"
unzip -q "$ARCHIVE" -d "$TEMP_DIR"
if [ ! -x "$TEMP_DIR/gradle-$GRADLE_VERSION/bin/gradle" ]; then
    rm -rf "$TEMP_DIR"
    echo "Gradle archive did not contain the expected executable." >&2
    exit 1
fi
rm -rf "$GRADLE_DIR"
mv "$TEMP_DIR/gradle-$GRADLE_VERSION" "$GRADLE_DIR"
rm -rf "$TEMP_DIR"
rm -f "$ARCHIVE"

exec "$GRADLE_BIN" "$@"
