#include <cstdint>
#include <cstdlib>

// tinflate.c refers to these, but the fonts never ask for a checksum.
extern "C" uint32_t uzlib_adler32(const void*, unsigned int, uint32_t) { std::abort(); }
extern "C" uint32_t uzlib_crc32(const void*, unsigned int, uint32_t) { std::abort(); }
