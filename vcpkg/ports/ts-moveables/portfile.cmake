# Header-only. In this repository the port builds the working tree (the CTest check.vcpkg); in the family registry
# the same file builds the release tag, with the archive's SHA512 filled in by tooling's vcpkg_registry.py. Either
# way core is vcpkg's snicholls-core, never third_party/core (a release archive has no submodules).
set(_tree "${CMAKE_CURRENT_LIST_DIR}/../../..")
if(EXISTS "${_tree}/TSMoveables/ts_moveables.hpp")
    cmake_path(NORMAL_PATH _tree OUTPUT_VARIABLE SOURCE_PATH)
else()
    vcpkg_from_github(
        OUT_SOURCE_PATH SOURCE_PATH
        REPO saxonnicholls/ts-moveables
        REF "v${VERSION}"
        SHA512 0
        HEAD_REF main)
endif()

set(VCPKG_BUILD_TYPE release)
vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS -DTS_MOVEABLES_BUILD_TESTS=OFF -DTS_MOVEABLES_USE_INSTALLED_CORE=ON)
vcpkg_cmake_install()
vcpkg_cmake_config_fixup(PACKAGE_NAME ts_moveables CONFIG_PATH lib/cmake/ts_moveables)
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/lib")
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
