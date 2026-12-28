#include "rhydb/common/cpu_features.h"

namespace rhydb::common {

bool cpuHasAvx512() {
#ifdef RHYDB_HAS_X86_SIMD
   static const bool supported =
      __builtin_cpu_supports("avx512f") && __builtin_cpu_supports("avx512bw");
   return supported;
#else
   return false;
#endif
}

}  // namespace rhydb::common
