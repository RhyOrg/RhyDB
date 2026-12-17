#pragma once

// AVX-512 is x86-only; the project also targets Apple-Silicon macOS and wasm, where
// <immintrin.h>, the `target` attribute and `__builtin_cpu_supports` do not exist. Code with an
// AVX-512 kernel compiles it only behind this guard and picks it at runtime with `cpuHasAvx512()`,
// with a scalar fallback everywhere else. The guard lives in a header so that tests can see which
// kernels a build contains.
#if defined(__x86_64__) || defined(_M_X64)
#define RHYDB_HAS_X86_SIMD 1
#endif

namespace rhydb::common {

/// Whether the running CPU has the AVX-512 subsets (avx512f and avx512bw) that RhyDB's AVX-512
/// kernels need. Always false where this build has no x86 SIMD path at all.
bool cpuHasAvx512();

}  // namespace rhydb::common
