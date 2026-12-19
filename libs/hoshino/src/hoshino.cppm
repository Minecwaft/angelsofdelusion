module;
#if !defined(__AVX512F__) || !defined(__AVX512BW__) || !defined(__AVX512VL__) || !defined(__AVX512VBMI2__) || \
    !defined(__AVX512VNNI__) || !defined(__VAES__) || !defined(__VPCLMULQDQ__) || !defined(__GFNI__) ||         \
    !defined(__BMI2__)
#error "angelsofdelusion needs the workspace AVX-512 baseline: build through the root CMake (stack_isa)"
#endif
export module hoshino;
export import std;
export import :result;
export import :win32;
export import :platform;
export import :memory;
export import :jobs;
export import :radix;
export import :containers;
export import :binary;
export import :delta;
export import :tools;
export import :text;
export import :format;
export import :dense;
export import :hash;
export import :crc;
export import :rng;
export import :clock;
export import :effects;
export import :trace;
export import :reflection;
friend module sunna_tests.crc;
friend module sunna_bench.kernels;
