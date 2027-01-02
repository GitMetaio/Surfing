#!/bin/sh

isAlpha="${isAlpha:-false}"

CORE_DST="box_bll/bin/clash"
CORE_TMP="clash_core.gz"
MIHOMO_API="https://api.github.com/repos/MetaCubeX/mihomo/releases/latest"
MIHOMO_BASE="https://github.com/MetaCubeX/mihomo/releases/download"
MIHOMO_NAME="mihomo-android-arm64-v8"

CURL_DST="box_bll/bin/curl"
CURL_TMP="curl_tmp"
CURL_URL="https://raw.githubusercontent.com/Zackptg5/Cross-Compiled-Binaries-Android/master/curl/curl-arm64"

ZASH_API="https://api.github.com/repos/Zephyruso/zashboard/releases/latest"
ZASH_DST="box_bll/clash/webroot/Zash"
ZASH_TMP="zash_dist.zip"

BUSYBOX_DST="box_bll/bin/busybox"
BUSYBOX_TMP="busybox_tmp"
BUSYBOX_REPO="Magisk-Modules-Repo/busybox-ndk"
BUSYBOX_FILE="busybox-arm64-selinux"

MONITOR_SRC_DIR="box_bll/src/box_monitor"
THAW_SRC="${MONITOR_SRC_DIR}/thaw.c"
ADDR_SRC="${MONITOR_SRC_DIR}/addr.c"
EVENTS_SRC="${MONITOR_SRC_DIR}/events.c"
NET_SYNC_SRC="${MONITOR_SRC_DIR}/net_sync.c"
DISPATCH_SRC="${MONITOR_SRC_DIR}/main.c"
MONITOR_DST="box_bll/bin/box_monitor"

CONNTRACK_DST="box_bll/bin/conntrack"

get_latest_tag() {
    curl -fsSL --retry 5 --retry-delay 5 \
        -H "Authorization: token $GITHUB_TOKEN" "$1" \
        | grep '"tag_name":' | head -n 1 \
        | sed -E 's/.*"tag_name": *"([^"]+)".*/\1/'
}

resolve_busybox_commit() {
    api_url="https://api.github.com/repos/${BUSYBOX_REPO}/commits?per_page=1"
    if [ -n "${GITHUB_TOKEN:-}" ]; then
        response="$(curl -fsSL --retry 5 --retry-delay 5 \
            -H "Authorization: token $GITHUB_TOKEN" "$api_url")" || return 1
    else
        response="$(curl -fsSL --retry 5 --retry-delay 5 "$api_url")" || return 1
    fi
    printf '%s\n' "$response" \
        | sed -n 's/^[[:space:]]*"sha": *"\([^"]*\)".*/\1/p' \
        | head -n 1
}

resolve_ndk() {
    for dir in \
        "${ANDROID_NDK_HOME:-}" \
        "${ANDROID_NDK:-}" \
        "${ANDROID_NDK_LATEST_HOME:-}"; do
        [ -n "$dir" ] || continue
        [ -x "$dir/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android26-clang" ] || continue
        printf '%s\n' "$dir"
        return 0
    done

    ndk_dirs=""
    for sdk in \
        "${ANDROID_HOME:-}" \
        "${ANDROID_SDK_ROOT:-}" \
        "${HOME:+${HOME}/android-sdk}" \
        "/usr/local/lib/android/sdk"; do
        [ -n "$sdk" ] || continue
        [ -d "$sdk/ndk" ] || continue
        for dir in "$sdk"/ndk/*; do
            [ -x "$dir/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android26-clang" ] || continue
            ndk_dirs="${ndk_dirs}${dir}
"
        done
    done
    [ -n "$ndk_dirs" ] || return 1
    printf '%s' "$ndk_dirs" | sort -Vr | head -n 1
}

resolve_conntrack_source() {
    project="$1"
    curl -fsSL --retry 5 --retry-delay 5 "https://www.netfilter.org/pub/${project}/" \
        | grep -oE "href=\"${project}-[0-9]+(\.[0-9]+)+\.tar\.(xz|bz2|gz)\"" \
        | sed -E 's/^href="//; s/"$//' \
        | sort -V | tail -n 1
}

download_conntrack_source() {
    project="$1"
    tarball="$(resolve_conntrack_source "$project")"
    if [ -z "$tarball" ]; then
        echo "Error: failed to resolve latest ${project} source." >&2
        return 1
    fi
    echo "Using ${project}: ${tarball}" >&2
    if ! curl -fsSL --retry 5 --retry-delay 5 "https://www.netfilter.org/pub/${project}/${tarball}" \
        -o "${CONNTRACK_BUILD_DIR}/${tarball}"; then
        echo "Error: failed to download ${tarball}." >&2
        return 1
    fi
    sha256sum "${CONNTRACK_BUILD_DIR}/${tarball}" >&2
    printf '%s\n' "$tarball"
}

build_conntrack() {
    CONNTRACK_BUILD_DIR="${TMPDIR:-/tmp}/conntrack_build.$$"
    CONNTRACK_PREFIX="${CONNTRACK_BUILD_DIR}/prefix"
    CONNTRACK_LOG="${CONNTRACK_BUILD_DIR}/build.log"
    rm -rf "$CONNTRACK_BUILD_DIR"
    mkdir -p "$CONNTRACK_PREFIX" "$CONNTRACK_BUILD_DIR/stub/rpc" || return 1
    : > "$CONNTRACK_BUILD_DIR/stub/rpc/rpc_msg.h"

    echo "Building conntrack-tools with NDK: $WAKE_NDK"
    CT_CC="$WAKE_CC"
    CT_AR="${WAKE_CC%/*}/llvm-ar"
    CT_RANLIB="${WAKE_CC%/*}/llvm-ranlib"
    CT_STRIP="${WAKE_CC%/*}/llvm-strip"

    LIBMNL_TAR="$(download_conntrack_source libmnl)" || return 1
    LIBNFNETLINK_TAR="$(download_conntrack_source libnfnetlink)" || return 1
    LIBNETFILTER_CONNTRACK_TAR="$(download_conntrack_source libnetfilter_conntrack)" || return 1
    CONNTRACK_TOOLS_TAR="$(download_conntrack_source conntrack-tools)" || return 1

    for tarball in "$LIBMNL_TAR" "$LIBNFNETLINK_TAR" "$LIBNETFILTER_CONNTRACK_TAR"; do
        tar -xf "$CONNTRACK_BUILD_DIR/$tarball" -C "$CONNTRACK_BUILD_DIR" || return 1
        dir="${tarball%.tar.*}"
        if ! (
            cd "$CONNTRACK_BUILD_DIR/$dir" &&
            CC="$CT_CC" AR="$CT_AR" RANLIB="$CT_RANLIB" STRIP="$CT_STRIP" \
            CFLAGS="-Os -fPIC" LDFLAGS="-static" \
            PKG_CONFIG_LIBDIR="$CONNTRACK_PREFIX/lib/pkgconfig" \
            ./configure --host=aarch64-linux-android --prefix="$CONNTRACK_PREFIX" \
                --enable-static --disable-shared &&
            make -j4 &&
            make install
        ) >>"$CONNTRACK_LOG" 2>&1; then
            tail -n 80 "$CONNTRACK_LOG"
            return 1
        fi
    done

    tar -xf "$CONNTRACK_BUILD_DIR/$CONNTRACK_TOOLS_TAR" -C "$CONNTRACK_BUILD_DIR" || return 1
    dir="${CONNTRACK_TOOLS_TAR%.tar.*}"
    if ! (
        cd "$CONNTRACK_BUILD_DIR/$dir" &&
        CC="$CT_CC" AR="$CT_AR" RANLIB="$CT_RANLIB" STRIP="$CT_STRIP" \
        CFLAGS="-Os -fPIC -I$CONNTRACK_PREFIX/include -I$CONNTRACK_BUILD_DIR/stub" \
        PKG_CONFIG_LIBDIR="$CONNTRACK_PREFIX/lib/pkgconfig" \
        ./configure --host=aarch64-linux-android --prefix="$CONNTRACK_PREFIX" \
            --enable-static --disable-shared \
            --disable-cthelper --disable-cttimeout --disable-systemd &&
        make -C extensions -j4 &&
        make -C src -j4 conntrack LDFLAGS="-all-static -L$CONNTRACK_PREFIX/lib"
    ) >>"$CONNTRACK_LOG" 2>&1; then
        tail -n 80 "$CONNTRACK_LOG"
        return 1
    fi

    "$CT_STRIP" --strip-all "$CONNTRACK_BUILD_DIR/$dir/src/conntrack" || return 1
    cp -f "$CONNTRACK_BUILD_DIR/$dir/src/conntrack" "$CONNTRACK_DST" || return 1
    chmod +x "$CONNTRACK_DST" || return 1
    echo "conntrack sha256:"
    sha256sum "$CONNTRACK_DST"
}

BUSYBOX_COMMIT="$(resolve_busybox_commit || true)"
if [ -z "$BUSYBOX_COMMIT" ]; then
    echo "Error: failed to resolve latest busybox-ndk commit."
    exit 1
fi
BUSYBOX_URL="https://raw.githubusercontent.com/${BUSYBOX_REPO}/${BUSYBOX_COMMIT}/${BUSYBOX_FILE}"
echo "Using busybox-ndk commit: $BUSYBOX_COMMIT"
echo "Downloading busybox..."
if curl -fL --retry 5 --retry-delay 5 "$BUSYBOX_URL" -o "$BUSYBOX_TMP"; then
    mv -f "$BUSYBOX_TMP" "$BUSYBOX_DST"
    chmod +x "$BUSYBOX_DST"
    echo "busybox sha256:"
    sha256sum "$BUSYBOX_DST"
else
    echo "Error: busybox download failed."
    rm -f "$BUSYBOX_TMP"
    exit 1
fi

WAKE_NDK="$(resolve_ndk || true)"
if [ -z "$WAKE_NDK" ]; then
    echo "Error: Android NDK not found."
    exit 1
fi
WAKE_CC="${WAKE_NDK}/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android26-clang"
echo "Building box_monitor with NDK: $WAKE_NDK"
MONITOR_OBJ_DIR="${TMPDIR:-/tmp}/box_monitor_obj.$$"
rm -rf "$MONITOR_OBJ_DIR"
mkdir -p "$MONITOR_OBJ_DIR" || {
    echo "Error: failed to create object directory."
    exit 1
}
MONITOR_CFLAGS="-Os -std=c11 -Wall -Wextra -Werror -Wno-format-truncation"
if ! "$WAKE_CC" $MONITOR_CFLAGS -c \
        -o "$MONITOR_OBJ_DIR/thaw.o" "$THAW_SRC" ||
   ! "$WAKE_CC" $MONITOR_CFLAGS -c \
        -o "$MONITOR_OBJ_DIR/addr.o" "$ADDR_SRC" ||
   ! "$WAKE_CC" $MONITOR_CFLAGS -c \
        -o "$MONITOR_OBJ_DIR/events.o" "$EVENTS_SRC" ||
   ! "$WAKE_CC" $MONITOR_CFLAGS -c \
        -o "$MONITOR_OBJ_DIR/net_sync.o" "$NET_SYNC_SRC"; then
    rm -rf "$MONITOR_OBJ_DIR"
    echo "Error: box_monitor build failed."
    exit 1
fi
if ! "$WAKE_CC" -Os -s -static -std=c11 -Wno-format-truncation \
        -o "$MONITOR_DST" "$DISPATCH_SRC" \
        "$MONITOR_OBJ_DIR/thaw.o" "$MONITOR_OBJ_DIR/addr.o" \
        "$MONITOR_OBJ_DIR/events.o" "$MONITOR_OBJ_DIR/net_sync.o"; then
    rm -rf "$MONITOR_OBJ_DIR"
    echo "Error: box_monitor link failed."
    exit 1
fi
rm -rf "$MONITOR_OBJ_DIR"
chmod +x "$MONITOR_DST"
echo "box_monitor sha256:"
sha256sum "$MONITOR_DST"

if ! build_conntrack; then
    rm -rf "${CONNTRACK_BUILD_DIR:-${TMPDIR:-/tmp}/conntrack_build.$$}"
    echo "Error: conntrack build failed."
    exit 1
fi
rm -rf "$CONNTRACK_BUILD_DIR"

latest_version=$(get_latest_tag "$MIHOMO_API")

if [ -z "$latest_version" ]; then
    echo "Error: Failed to fetch Mihomo version."
    exit 1
fi

echo "Latest Mihomo version: $latest_version"

download_url="${MIHOMO_BASE}/${latest_version}/${MIHOMO_NAME}-${latest_version}.gz"

echo "Downloading Mihomo core..."
if curl -fL --retry 5 --retry-delay 5 "$download_url" -o "$CORE_TMP"; then
    gunzip -c "$CORE_TMP" > "$CORE_DST"
    rm -f "$CORE_TMP"
    chmod +x "$CORE_DST"
else
    echo "Error: Mihomo download failed."
    exit 1
fi

echo "Downloading curl..."
if curl -fL --retry 5 --retry-delay 5 "$CURL_URL" -o "$CURL_TMP"; then
    mv -f "$CURL_TMP" "$CURL_DST"
    chmod +x "$CURL_DST"
else
    echo "Error: curl download failed."
    exit 1
fi

zash_latest_version=$(get_latest_tag "$ZASH_API")
if [ -n "$zash_latest_version" ]; then
    echo "Latest Zashboard version: $zash_latest_version"
    zash_url="https://github.com/Zephyruso/zashboard/releases/download/${zash_latest_version}/dist.zip"
    echo "Downloading Zashboard..."
    if curl -fL --retry 5 --retry-delay 5 "$zash_url" -o "$ZASH_TMP"; then
        rm -rf dist Zash "$ZASH_DST"
        mkdir -p "$(dirname "$ZASH_DST")"
        unzip -q "$ZASH_TMP" -d "./zash_temp"
        if [ -d "./zash_temp/dist" ]; then
            mv "./zash_temp/dist" "$ZASH_DST"
            echo "Zashboard deployed to $ZASH_DST"
        else
            echo "Error: Unexpected ZIP structure in Zashboard."
        fi
        rm -rf zash_temp "$ZASH_TMP"
    else
        echo "Error: Zashboard download failed."
    fi
else
    echo "Error: Failed to fetch Zashboard version."
fi

APK_DIR="app/version/com.github.surfing"
TILE_ZIP="SurfingTile.zip"
TILE_STAGE=".tile_stage"

rm -rf "$TILE_STAGE" "$TILE_ZIP"
mkdir -p "$TILE_STAGE"
latest_apk=$(find "$APK_DIR" -maxdepth 1 -name "SurfingTile_*_release.apk" 2>/dev/null | sort -V | tail -n 1)
if [ -f "$latest_apk" ]; then
    cp -f "$latest_apk" "$TILE_STAGE/com.github.surfing.apk"
    TILE_CODE=$(awk -F: '/versionCode/ {gsub(/[^0-9]/, "", $2); print $2; exit}' "$APK_DIR/release.json" 2>/dev/null)
    TILE_NAME=$(awk -F'"' '/versionName/ {print $4; exit}' "$APK_DIR/release.json" 2>/dev/null)
    printf 'versionCode=%s\nversionName=%s\n' "$TILE_CODE" "$TILE_NAME" > "$TILE_STAGE/version"
    (cd "$TILE_STAGE" && zip -r -o -X "../$TILE_ZIP" ./*)
fi
rm -rf "$TILE_STAGE"

version=$(grep '^version=' module.prop | awk -F '=' '{print $2}' | sed 's/ (.*//')
short_hash=${SHORT_HASH:-$(git rev-parse --short=7 HEAD)}

if [ "$isAlpha" = "true" ]; then
    new_version="${version} (alpha-${short_hash})"
    filename="Surfing_alpha_${short_hash}.zip"
else
    new_version="${version} (release-${short_hash})"
    filename="Surfing_${version}_release.zip"
fi

sed -i "s/^version=.*/version=${new_version}/" module.prop

zip -r -o -X "$filename" ./ \
    -x 'app/*' \
    -x '.git/*' \
    -x '.gitignore' \
    -x '.github/*' \
    -x 'folder/*' \
    -x 'box_bll/src/*' \
    -x 'box_bll/src/box_monitor/*' \
    -x 'box_bll/bin/.gitkeep' \
    -x 'build.sh' \
    -x 'Surfing.json' \

echo "Build Completed: $filename"