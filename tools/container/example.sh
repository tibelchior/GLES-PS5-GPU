#!/bin/bash
# Compiles glslang, the library and the example for the PS5, links them with RADV and writes a title to /work/dist.
source "$(dirname "$0")/common.sh"
install_crt
SDK=$PS5_SDK_DIR
RADV=$VK/.deps/native/radv-release
native=$VK/tooling/native
tool=$VK/build/host/ps5-native-tool
W=$OUT/title-work
mkdir -p "$W/stubs" "$OUT/logs"
for f in "$RADV/lib/libvulkan_radeon.ps5.a" "$tool" "$VK/runtime/libc.prx" "$VK/tools/radv-link.sh"; do
    [ -e "$f" ] || { echo "missing $f: run the toolchain steps" >&2; exit 2; }
done
cc() { PS5_PAYLOAD_SDK="$SDK" sh "$VK/tooling/prospero-clang18" "$@"; }

log "glslang (the shader compiler, linked into the title)"
GSRC=$VOL/glslang-src
[ -d "$GSRC/.git" ] || git clone -q --depth 1 --branch "$GLSLANG_TAG" "$GLSLANG_REPO" "$GSRC"
GS=$OUT/glslang
cmake -S "$GSRC" -B "$GS" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE="$SDK/toolchain/prospero.cmake" \
    -DBUILD_SHARED_LIBS=OFF -DENABLE_GLSLANG_BINARIES=OFF -DENABLE_SPVREMAPPER=OFF -DENABLE_HLSL=OFF \
    -DENABLE_OPT=OFF -DENABLE_CTEST=OFF -DBUILD_EXTERNAL=OFF -DGLSLANG_TESTS=OFF > "$OUT/logs/glslang-configure.log" 2>&1 ||
    { tail -30 "$OUT/logs/glslang-configure.log"; exit 1; }
cmake --build "$GS" > "$OUT/logs/glslang-build.log" 2>&1 || { grep -E 'error|FAILED' "$OUT/logs/glslang-build.log" | head -30; exit 1; }

log "compile"
# the Khronos GL ES headers are plain declarations: take the container's, without its other system headers
rm -rf "$W/gles-inc"; mkdir -p "$W/gles-inc"; cp -r /usr/include/GLES2 /usr/include/GLES3 /usr/include/KHR "$W/gles-inc/"
for s in src/glesvk_core src/glesvk_gl src/glesvk_xlate src/vk_trampolines src/ps5_present src/ps5_pad example/scene example/panel example/frame_graph example/main_ps5; do
    o=$W/$(basename "$s").o
    "$SDK/bin/prospero-clang++" -std=gnu++20 -O2 -g -DNDEBUG -Wall -Wno-unused-function -DGLESVK_PS5=1 \
        -I/work/include -I/work/src -I"$RADV/include" -I"$W/gles-inc" -I"$GSRC" \
        -c "/work/$s.cpp" -o "$o" > "$OUT/logs/$(basename "$s").log" 2>&1 || { cat "$OUT/logs/$(basename "$s").log"; exit 1; }
    grep "warning:" "$OUT/logs/$(basename "$s").log" || true
done
# The library goes into an archive: the link keeps an archive's symbols out of the title's exports (--exclude-libs),
# and the title converter refuses a title that exports anything, such as the gl* functions.
rm -f "$W/libglesvk.a"
"$SDK/bin/llvm-ar" rcs "$W/libglesvk.a" "$W"/{glesvk_core,glesvk_gl,glesvk_xlate,vk_trampolines,ps5_present,ps5_pad}.o
GLSLANG_LIBS=("$GS"/glslang/libglslang-default-resource-limits.a "$GS"/glslang/libglslang.a "$GS"/glslang/libMachineIndependent.a
    "$GS"/glslang/libGenericCodeGen.a "$GS"/SPIRV/libSPIRV.a "$GS"/glslang/OSDependent/Unix/libOSDependent.a)
cc -std=c++20 -O2 -fno-exceptions -fno-rtti -c "$native/app_crt.cpp" -o "$W/app_crt.o"
stub() {
    cc -std=c11 -O2 -fPIC -c "$VK/$2" -o "$W/${1}_stub.o"
    "$SDK/bin/prospero-lld" --shared -soname "${1}.prx" -o "$W/stubs/${1}.so" "$W/${1}_stub.o"
}
stub libSceAgc vendor/ps5/sdk/stubs/agc_canary_link_stub.c
stub libSceAgcDriver vendor/ps5/sdk/stubs/agc_driver_canary_link_stub.c
(cd "$W" && "$SDK/bin/llvm-ar" x "$SDK/target/lib/libc.a" _setjmp.o)
"$SDK/bin/prospero-clang" -O2 -c /work/ps5/ps5_link_compat.c -o "$W/ps5_link_compat.o"
"$SDK/bin/prospero-clang" -O2 -Wall -c /work/ps5/ps5_title_compat.c -o "$W/ps5_title_compat.o"
printf '{\n    local:\n' > "$W/compat-local.map"
for name in fnmatch isatty mkstemp readlink link symlink pathconf setsid vfork getresuid getresgid execl execlp fork gethostbyname strcasestr getpwuid strdup strndup vasprintf asprintf __wrap_pthread_mutex_lock; do
    printf '        %s;\n' "$name" >> "$W/compat-local.map"
done
printf '};\n' >> "$W/compat-local.map"

log "link"
source "$VK/tools/radv-link.sh"
radv_link_recipe "$VK" "$SDK" "$RADV/lib/libvulkan_radeon.ps5.a" || exit 2
"$SDK/bin/prospero-lld" "${radv_linker_script[@]}" --eh-frame-hdr "${radv_link_flags[@]}" \
    --wrap=fread --wrap=ftell --wrap=pthread_mutex_lock \
    --version-script "$native/app-symbols.map" --version-script "$W/compat-local.map" --exclude-libs=ALL \
    -e _start -o "$W/llvm-pie.elf" \
    "$W/app_crt.o" "$W/_setjmp.o" "$W/ps5_title_compat.o" "$W/ps5_link_compat.o" \
    "$W/scene.o" "$W/panel.o" "$W/frame_graph.o" "$W/main_ps5.o" --start-group "$W/libglesvk.a" "${GLSLANG_LIBS[@]}" --end-group \
    "$W/stubs/libSceAgc.so" "$W/stubs/libSceAgcDriver.so" \
    "${radv_link_inputs[@]}" \
    --as-needed "$SDK"/target/lib/*.so > "$OUT/logs/link-title.log" 2>&1 ||
    { grep -E 'undefined|error|duplicate' "$OUT/logs/link-title.log" | sort | uniq -c | sort -rn | head -40; echo "see $OUT/logs/link-title.log" >&2; exit 1; }

log "imports no module exports"
null_imports=$(comm -23 \
    <("$SDK/bin/llvm-nm" -D --undefined-only "$W/llvm-pie.elf" | awk '$1 == "U" { sub(/@.*/, "", $2); print $2 }' | sort -u) \
    <(for library in "$SDK"/target/lib/*.so "$W"/stubs/*.so; do
        case ${library##*/} in libkernel_sys.so | libScePosixForWebKit.so) continue ;; esac
        "$SDK/bin/llvm-nm" -D --defined-only "$library" 2>/dev/null | awk '{ print $NF }'
    done | sort -u))
if [ -n "$null_imports" ]; then
    echo "imports that no module a title loads exports (null at run time): $(echo $null_imports)" >&2
    exit 1
fi

log "convert and sign"
"$tool" link --in "$W/llvm-pie.elf" --out "$W/eboot.elf" \
    --stub-dir "$SDK/target/lib" --stub "$W/stubs/libSceAgc.so" --stub "$W/stubs/libSceAgcDriver.so" \
    --module-sdk 0x02000009 --companion-sdk 0x08050001 --file-name eboot.elf > "$OUT/logs/tool-link.log" 2>&1 ||
    { tail -20 "$OUT/logs/tool-link.log"; exit 1; }
app=$W/$TITLE_ID
rm -rf "$app"; mkdir -p "$app/sce_sys" "$app/sce_module"
"$tool" self --sign --in "$W/eboot.elf" --out "$app/eboot.bin" --magic 0x1D3D154F > "$OUT/logs/tool-sign.log" 2>&1
"$tool" self --inspect --file "$app/eboot.bin" > /dev/null
cp /work/ps5/param.json "$app/sce_sys/param.json"
# home screen artwork (art/, drawn by tools/make_art.py; replace with your own PNGs)
(cd "$VK" && bash tools/prepare-assets.sh --icon /work/art/icon.png --background /work/art/wallpaper.png \
    --output-directory "$app/sce_sys") > "$OUT/logs/art.log" 2>&1 || { tail -20 "$OUT/logs/art.log"; exit 1; }
rm -f "$app/sce_sys/background-source.png" "$app/sce_sys/launch-background-source.png"
(cd "$VK/runtime" && sha256sum --check --strict --quiet libc.prx.sha256)
cp "$VK/runtime/libc.prx" "$app/sce_module/libc.prx"
rm -rf "/work/dist/$TITLE_ID" && mkdir -p /work/dist && cp -R "$app" /work/dist/
echo "title: /work/dist/$TITLE_ID ($(stat -c %s "$app/eboot.bin") bytes)"
