# wgpu-native, the C library of wgpu (https://github.com/gfx-rs/wgpu-native), which the GPU backend of libslic3r's
# compute ops is built on. Included when ORCA_ENABLE_GPU_COMPUTE is ON; defines the target WgpuNative::wgpu_native,
# which links the static library and what that needs from the system.
#
# The library comes from WGPU_NATIVE_DIR, the folder of an unpacked release that holds include/ and lib/. Left
# empty, the release pinned below is downloaded and verified. To upgrade, bump ORCA_WGPU_NATIVE_VERSION and
# refresh every hash from the release's assets: sha256sum wgpu-<system>-<processor>-release.zip

set(WGPU_NATIVE_DIR "" CACHE PATH "Folder of an unpacked wgpu-native release (include/ and lib/). Leave empty to download the pinned release.")

set(ORCA_WGPU_NATIVE_VERSION "v29.0.1.1")
set(ORCA_WGPU_NATIVE_SHA256_linux-x86_64         "95a4d90c071005a98d03eab348beaa6b07e16eb00d1dcdb9f8348f75eb97ec5a")
set(ORCA_WGPU_NATIVE_SHA256_linux-aarch64        "015fcdf1dbae82e614a783cc38017e5399ae0927a889fe9b69c9b664bc61b47a")
set(ORCA_WGPU_NATIVE_SHA256_macos-x86_64         "8e2f7378548ddd0e2cf21e7d864dda46e953f0af724855a33778b85ead206d41")
set(ORCA_WGPU_NATIVE_SHA256_macos-aarch64        "a5797a37b1adf720bcd5dcffb291edbbd5b7b14be0a3874c28e6393a655a7a3e")
set(ORCA_WGPU_NATIVE_SHA256_windows-x86_64-msvc  "7e67d7445c42aeb85e30f88930fd8d7d83ee769e3390aeb1ada75ebf3cf78132")
set(ORCA_WGPU_NATIVE_SHA256_windows-aarch64-msvc "4a876421a8c1e5fe72f849b3722214280fe485cb1c56f77f8b0c82414be5b29f")

if (NOT WGPU_NATIVE_DIR)
    # A universal macOS build names both processors; a release holds one, so that build needs WGPU_NATIVE_DIR.
    if (APPLE AND CMAKE_OSX_ARCHITECTURES)
        set(_wgpu_processor "${CMAKE_OSX_ARCHITECTURES}")
    else ()
        set(_wgpu_processor "${CMAKE_SYSTEM_PROCESSOR}")
    endif ()
    if (_wgpu_processor MATCHES "^(aarch64|arm64|ARM64)$")
        set(_wgpu_processor "aarch64")
    elseif (_wgpu_processor MATCHES "^(x86_64|amd64|AMD64)$")
        set(_wgpu_processor "x86_64")
    endif ()
    if (APPLE)
        set(_wgpu_release "macos-${_wgpu_processor}")
    elseif (MSVC)
        set(_wgpu_release "windows-${_wgpu_processor}-msvc")
    elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux")
        set(_wgpu_release "linux-${_wgpu_processor}")
    endif ()
    if (NOT DEFINED ORCA_WGPU_NATIVE_SHA256_${_wgpu_release})
        message(FATAL_ERROR "ORCA_ENABLE_GPU_COMPUTE: no wgpu-native release is pinned for this system "
                            "(${CMAKE_SYSTEM_NAME}, ${_wgpu_processor}). Set WGPU_NATIVE_DIR to an unpacked release.")
    endif ()

    # Version-scoped, so a version bump leaves the older download behind.
    set(_wgpu_dir "${CMAKE_BINARY_DIR}/.wgpu-native/${ORCA_WGPU_NATIVE_VERSION}/${_wgpu_release}")
    if (NOT EXISTS "${_wgpu_dir}/include/webgpu/wgpu.h")
        set(_wgpu_zip "${_wgpu_dir}.zip")
        message(STATUS "Downloading wgpu-native ${ORCA_WGPU_NATIVE_VERSION} (${_wgpu_release})")
        file(DOWNLOAD
            "https://github.com/gfx-rs/wgpu-native/releases/download/${ORCA_WGPU_NATIVE_VERSION}/wgpu-${_wgpu_release}-release.zip"
            "${_wgpu_zip}"
            EXPECTED_HASH SHA256=${ORCA_WGPU_NATIVE_SHA256_${_wgpu_release}}
            TLS_VERIFY ON
            STATUS _wgpu_status)
        list(GET _wgpu_status 0 _wgpu_code)
        if (NOT _wgpu_code EQUAL 0)
            file(REMOVE "${_wgpu_zip}")
            message(FATAL_ERROR "ORCA_ENABLE_GPU_COMPUTE: downloading wgpu-native failed (${_wgpu_status}). "
                                "Set WGPU_NATIVE_DIR to an unpacked release.")
        endif ()
        file(ARCHIVE_EXTRACT INPUT "${_wgpu_zip}" DESTINATION "${_wgpu_dir}")
        file(REMOVE "${_wgpu_zip}")
    endif ()
    set(_wgpu_root "${_wgpu_dir}")
else ()
    set(_wgpu_root "${WGPU_NATIVE_DIR}")
endif ()

# The static library, so that the application ships no further file.
if (MSVC)
    set(_wgpu_library "${_wgpu_root}/lib/wgpu_native.lib")
else ()
    set(_wgpu_library "${_wgpu_root}/lib/libwgpu_native.a")
endif ()
if (NOT EXISTS "${_wgpu_root}/include/webgpu/wgpu.h" OR NOT EXISTS "${_wgpu_library}")
    message(FATAL_ERROR "ORCA_ENABLE_GPU_COMPUTE: ${_wgpu_root} does not hold include/webgpu/wgpu.h and ${_wgpu_library}.")
endif ()

# What the static library needs from the system: the libraries its shared build is linked to.
if (APPLE)
    set(_wgpu_system "-framework Metal" "-framework QuartzCore" "-framework Foundation" "-framework CoreFoundation" objc iconv)
elseif (WIN32)
    set(_wgpu_system d3dcompiler ws2_32 userenv bcrypt ntdll opengl32 propsys runtimeobject oleaut32 ole32 user32 gdi32)
else ()
    set(_wgpu_system ${CMAKE_DL_LIBS} m pthread)
endif ()

# Global, as libslic3r is a static library and hands the link on to every program that links it.
add_library(WgpuNative::wgpu_native STATIC IMPORTED GLOBAL)
set_target_properties(WgpuNative::wgpu_native PROPERTIES
    IMPORTED_LOCATION "${_wgpu_library}"
    INTERFACE_INCLUDE_DIRECTORIES "${_wgpu_root}/include"
    INTERFACE_LINK_LIBRARIES "${_wgpu_system}")
message(STATUS "wgpu-native: ${_wgpu_library}")
