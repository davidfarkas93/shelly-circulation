#pragma once
// Ubuntu's host library may still expose the v2 error-returning API.
#include <mbedtls/version.h>
#include <mbedtls/sha256.h>
#if MBEDTLS_VERSION_MAJOR == 2
#define mbedtls_sha256 mbedtls_sha256_ret
#define mbedtls_sha256_starts mbedtls_sha256_starts_ret
#define mbedtls_sha256_update mbedtls_sha256_update_ret
#define mbedtls_sha256_finish mbedtls_sha256_finish_ret
#endif
