vcpkg_from_git(
    OUT_SOURCE_PATH src
    URL https://github.com/kcat/openal-soft.git
    REF bc92f7c83bfeb55a65464f628980100b3c73475b
)
set(VCPKG_POLICY_EMPTY_INCLUDE_FOLDER enabled)
file(INSTALL "${src}/hrtf/Default HRTF.mhr" DESTINATION "${CURRENT_PACKAGES_DIR}/share/sadie-hrtf" RENAME sadie.mhr)
vcpkg_install_copyright(FILE_LIST "${src}/LICENSE.Apache-2.0.txt")
