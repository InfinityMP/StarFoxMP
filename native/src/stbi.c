// The one place stb_image.h (v2.34, Sean Barrett, public domain / MIT: the licence is at the end of the header) is
// compiled: JPEG and PNG only (the welcome's pictures, ui_welcome.c), no files, no SIMD (the mod's library runs on any
// x86-64 CPU), no float paths. Its warnings are the vendored file's own.
#if defined(__clang__)
#pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#endif
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_SIMD
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_FAILURE_STRINGS
#include "stb_image.h"
