# SPDX-License-Identifier: Apache-2.0
# CPack packaging configuration for Endo Shell.

# Common metadata
set(CPACK_PACKAGE_NAME "${ENDO_PRODUCT_NAME}")
set(CPACK_PACKAGE_VENDOR "${ENDO_PRODUCT_VENDOR}")
set(CPACK_PACKAGE_CONTACT "${ENDO_PRODUCT_CONTACT}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "${ENDO_PRODUCT_DESCRIPTION}")
set(CPACK_PACKAGE_HOMEPAGE_URL "${ENDO_PRODUCT_HOMEPAGE}")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_SOURCE_DIR}/LICENSE.txt")
set(CPACK_RESOURCE_FILE_README "${CMAKE_SOURCE_DIR}/README.md")

set(CPACK_PACKAGE_VERSION_MAJOR ${PROJECT_VERSION_MAJOR})
set(CPACK_PACKAGE_VERSION_MINOR ${PROJECT_VERSION_MINOR})
set(CPACK_PACKAGE_VERSION_PATCH ${PROJECT_VERSION_PATCH})

set(CPACK_PACKAGE_FILE_NAME
    "${CPACK_PACKAGE_NAME}-${PROJECT_VERSION}-${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}")
set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY OFF)

# Platform-specific generator selection and configuration
if(WIN32)
    # WIX (.msi) is the single canonical Windows installer. NSIS was dropped:
    # it force-uninstalled before install, which required stopping every running
    # endo.exe. The WIX installer below upgrades without that constraint.
    set(CPACK_GENERATOR "WIX")

    # Install each version into its own directory under "Program Files\Endo\",
    # e.g. "Program Files\Endo\1.2.3\". This is the key to upgrading without
    # stopping running endo.exe processes: a new version's files land in a brand
    # new directory, never touching the locked binary the running process holds.
    # endo locates its data relative to the executable (see InstallPaths.cpp), so
    # a versioned prefix needs no code changes.
    # Use a forward slash as the separator: CPack writes this value verbatim into
    # the generated CPackConfig.cmake, and a literal backslash there would form an
    # invalid CMake string escape (e.g. "Endo\0.1.135" -> bad escape '\0'). The WIX
    # generator splits on '/' and still emits the nested "Endo\<version>\" tree.
    set(CPACK_PACKAGE_INSTALL_DIRECTORY "${ENDO_PRODUCT_DISPLAY_NAME}/${PROJECT_VERSION}")

    # WIX (.msi installer)
    # Stable GUID for MSI upgrade detection — must never change once published.
    set(CPACK_WIX_UPGRADE_GUID "E8A5C7B2-3F1D-4A9E-B6D0-8C2F5E7A1B3D")

    # Custom product template: schedules the major upgrade AFTER the new files
    # are installed and defers removal of the in-use old binary to next reboot,
    # so upgrades never force the user to close running endo.exe processes.
    set(CPACK_WIX_TEMPLATE "${CMAKE_SOURCE_DIR}/cmake/wix-template.wxs")

    # Generate LICENSE.rtf from LICENSE.txt — WIX requires RTF format for the
    # license dialog.  Keep LICENSE.txt as the single source of truth.
    file(READ "${CMAKE_SOURCE_DIR}/LICENSE.txt" _license_text)
    string(REPLACE "\\" "\\\\" _license_text "${_license_text}")
    string(REPLACE "{" "\\{" _license_text "${_license_text}")
    string(REPLACE "}" "\\}" _license_text "${_license_text}")
    string(REPLACE "\n" "\\par\n" _license_text "${_license_text}")
    file(WRITE "${CMAKE_BINARY_DIR}/LICENSE.rtf"
        "{\\rtf1\\ansi\\deff0{\\fonttbl{\\f0\\fswiss Segoe UI;}}\\f0\\fs18\n"
        "${_license_text}"
        "}\n")
    set(CPACK_WIX_LICENSE_RTF "${CMAKE_BINARY_DIR}/LICENSE.rtf")

    # Add endo's bin directory to the system PATH on install/remove on uninstall.
    # The component is defined in wix-env-path.wxs.in (compiled as extra source);
    # the patch file injects the ComponentRef into the product feature.
    #
    # The PATH component GUID is derived deterministically from the version so
    # that each installed version owns a distinct PATH component. This lets an
    # upgrade cleanly add the new version's bin directory and remove the previous
    # one (Environment edits are registry-only and never locked). The new entry is
    # prepended (Part="first" in wix-env-path.wxs.in), so "endo" resolves to the
    # latest install first even if a stray earlier endo entry survives on PATH.
    # Reusing one GUID across versions would violate MSI's component rules (same
    # GUID, differing keypath value) and break migration.
    string(UUID ENDO_PATH_COMPONENT_GUID
        NAMESPACE "${CPACK_WIX_UPGRADE_GUID}"
        NAME "endo-path-${PROJECT_VERSION}"
        TYPE SHA1 UPPER)
    configure_file("${CMAKE_SOURCE_DIR}/cmake/wix-env-path.wxs.in"
                   "${CMAKE_BINARY_DIR}/wix-env-path.wxs" @ONLY)

    # Pin INSTALL_ROOT to this version's directory on an upgrade, cancelling the
    # remembered-install-location search CPack generates into properties.wxi.
    # Without it an upgrade writes the new version's files into the OLD version's
    # directory and RemoveExistingProducts then deletes them. See the fragment.
    configure_file("${CMAKE_SOURCE_DIR}/cmake/wix-install-root.wxs.in"
                   "${CMAKE_BINARY_DIR}/wix-install-root.wxs" @ONLY)

    # wix-legacy-path-cleanup.wxs is static (frozen GUID, version-independent) and
    # is used verbatim — it must not go through configure_file.
    set(CPACK_WIX_EXTRA_SOURCES
        "${CMAKE_BINARY_DIR}/wix-env-path.wxs"
        "${CMAKE_BINARY_DIR}/wix-install-root.wxs"
        "${CMAKE_SOURCE_DIR}/cmake/wix-legacy-path-cleanup.wxs")
    set(CPACK_WIX_PATCH_FILE "${CMAKE_SOURCE_DIR}/cmake/wix-path-env.xml")

    # Branding: the Add/Remove Programs icon, the banner atop every inner dialog,
    # and the image behind Welcome and Finish. cmake/wix-template.wxs wires all
    # three. The two bitmaps are composed from the icon theme at build time
    # rather than committed: WixUI takes uncompressed BMP, and they are derived
    # from the logo. Their layout lives in the script. Without a PowerShell to
    # run it the MSI keeps WixUI's stock bitmaps.
    set(CPACK_WIX_PRODUCT_ICON "${ENDO_PRODUCT_ICON_ICO}")
    find_program(ENDO_POWERSHELL NAMES pwsh powershell)
    if(ENDO_POWERSHELL)
        set(_compose "${CMAKE_SOURCE_DIR}/packaging/windows/compose-installer-bitmaps.ps1")
        set(_bitmaps "${CMAKE_BINARY_DIR}/installer-bitmaps")
        set(CPACK_WIX_UI_BANNER "${_bitmaps}/installer-banner.bmp")
        set(CPACK_WIX_UI_DIALOG "${_bitmaps}/installer-dialog.bmp")
        file(GLOB _icon_pngs "${ENDO_PRODUCT_ICON_THEME_DIR}/*/apps/*.png")
        add_custom_command(
            OUTPUT "${CPACK_WIX_UI_BANNER}" "${CPACK_WIX_UI_DIALOG}"
            COMMAND "${ENDO_POWERSHELL}" -NoProfile -NonInteractive -ExecutionPolicy Bypass
                    -File "${_compose}" -IconTheme "${ENDO_PRODUCT_ICON_THEME_DIR}" -OutputDirectory "${_bitmaps}"
            DEPENDS "${_compose}" ${_icon_pngs}
            COMMENT "Composing the WiX installer bitmaps"
            VERBATIM)
        add_custom_target(installer-bitmaps ALL DEPENDS "${CPACK_WIX_UI_BANNER}" "${CPACK_WIX_UI_DIALOG}")
    else()
        message(STATUS "Endo: no PowerShell found; the MSI keeps WixUI's stock bitmaps.")
    endif()

elseif(APPLE)
    set(CPACK_GENERATOR "DragNDrop")

    set(CPACK_DMG_VOLUME_NAME "${ENDO_PRODUCT_DISPLAY_NAME} ${PROJECT_VERSION}")

    # The DMG's volume icon: DragNDrop copies it to .VolumeIcon.icns and flags
    # the volume with SetFile. A bare CLI executable has no icon slot on macOS
    # (only .app bundles do), so the volume is where the logo shows.
    set(CPACK_PACKAGE_ICON "${ENDO_PRODUCT_ICON_ICNS}")

elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(CPACK_GENERATOR "DEB;RPM")

    # DEB
    set(CPACK_DEBIAN_PACKAGE_MAINTAINER "${CPACK_PACKAGE_CONTACT}")
    set(CPACK_DEBIAN_PACKAGE_SECTION "shells")
    set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
    if(NOT ENABLE_STATIC_LINKING)
        # Loaded only when something is fetched (src/http/CurlLibrary.cpp), so no tool finds it in the program.
        set(CPACK_DEBIAN_PACKAGE_DEPENDS "libcurl4t64 | libcurl4")
        set(CPACK_RPM_PACKAGE_REQUIRES "libcurl.so.4()(64bit)")
    endif()
    set(CPACK_DEBIAN_PACKAGE_HOMEPAGE "${ENDO_PRODUCT_HOMEPAGE}")
    set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)

    # Emit a separate debug-symbols package (endo-dbgsym_<ver>_<arch>.ddeb) and ship
    # a stripped main .deb. This requires the binary to be built unstripped and with
    # a build-id; the `clang-deb` preset (RelWithDebInfo + -Wl,--build-id) satisfies
    # both. A plain `-O3` Release build (no -g) would yield an empty debug package.
    set(CPACK_DEBIAN_DEBUGINFO_PACKAGE ON)

    # RPM
    set(CPACK_RPM_PACKAGE_LICENSE "${ENDO_PRODUCT_LICENSE_SPDX}")
    set(CPACK_RPM_PACKAGE_GROUP "System Environment/Shells")
    set(CPACK_RPM_PACKAGE_URL "${ENDO_PRODUCT_HOMEPAGE}")
    set(CPACK_RPM_PACKAGE_AUTOREQ ON)
    set(CPACK_RPM_FILE_NAME RPM-DEFAULT)

    # Directories the desktop integration installs into that the system owns
    # (cmake/FreedesktopIntegration.cmake), under CPack RPM's default /usr prefix.
    list(TRANSFORM ENDO_FREEDESKTOP_SYSTEM_DIRS PREPEND "/usr/"
         OUTPUT_VARIABLE CPACK_RPM_EXCLUDE_FROM_AUTO_FILELIST_ADDITION)

else()
    set(CPACK_GENERATOR "TGZ")
endif()

# Bundle MSVC runtime DLLs (vcruntime140.dll, msvcp140.dll, etc.) so the
# installer works on machines without the Visual C++ Redistributable.
include(InstallRequiredSystemLibraries)

include(CPack)
