#pragma once
#include "ReleaseKey.h"
#include "ReleaseProof.h"
#include <mbedtls/pk.h>
#include <mbedtls/sha256.h>
#include <cstring>

class SignedUpdate {
  release::Proof proof;
  mbedtls_sha256_context stream;
 public:
  SignedUpdate() { mbedtls_sha256_init(&stream); }
  ~SignedUpdate() { mbedtls_sha256_free(&stream); }
  bool begin(const char* header, size_t size, const char* current, bool migrating) {
    if (!proof.parse(header, size, current, migrating)) return false;
    unsigned char hash[32];
    mbedtls_pk_context key;
    mbedtls_pk_init(&key);
    bool ok = mbedtls_pk_parse_public_key(&key, releaseKey, sizeof(releaseKey)) == 0 &&
      mbedtls_sha256(reinterpret_cast<const unsigned char*>(proof.message.data()),
                     proof.message.size(), hash, 0) == 0 &&
      mbedtls_pk_verify(&key, MBEDTLS_MD_SHA256, hash, sizeof(hash),
                        proof.signature, proof.length) == 0;
    mbedtls_pk_free(&key);
    return ok && mbedtls_sha256_starts(&stream, 0) == 0;
  }
  bool append(const unsigned char* bytes, size_t size) {
    return mbedtls_sha256_update(&stream, bytes, size) == 0;
  }
  bool matches() {
    unsigned char actual[32];
    return mbedtls_sha256_finish(&stream, actual) == 0 &&
           std::memcmp(actual, proof.digest, sizeof(actual)) == 0;
  }
};
