set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE static)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_CMAKE_SYSTEM_NAME MinGW)
set(VCPKG_CHAINLOAD_TOOLCHAIN_FILE "${CMAKE_CURRENT_LIST_DIR}/../toolchains/ucrt64-gcc17.cmake")
# Pass PATH to port builds without hashing it: the shell-dependent PATH would change every ABI key.
set(VCPKG_ENV_PASSTHROUGH_UNTRACKED PATH)
set(VCPKG_HASH_ADDITIONAL_FILES
    "C:/msys64/ucrt64/bin/gcc.exe"
    "C:/msys64/ucrt64/bin/g++.exe"
    "C:/msys64/ucrt64/bin/windres.exe")
# The workspace ISA (stack_isa in the root CMakeLists.txt); keep the two lists identical.
set(stack_isa_flags "-march=x86-64-v4 -mtune=znver5 -maes -mpclmul -mvaes -mvpclmulqdq -mgfni -madx -mavx512vbmi -mavx512vbmi2 -mavx512ifma -mavx512vnni -mavx512bitalg -mavx512vpopcntdq -mavx512bf16 -mprfchw -mrdrnd -mrdseed -mclflushopt -mclwb -mxsavec -mxsaveopt -mxsaves -mfsgsbase -mrdpid -mpku -mwbnoinvd")
set(VCPKG_C_FLAGS "${stack_isa_flags}")
set(VCPKG_CXX_FLAGS "${stack_isa_flags}")
