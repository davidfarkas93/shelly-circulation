#include "DeviceIdentity.h"
#include "ReleaseProof.h"
#ifdef HOST_SIGNATURE_TEST
// Ubuntu's host library may still expose the v2 error-returning API.
#include <mbedtls/version.h>
#include <mbedtls/sha256.h>
#if MBEDTLS_VERSION_MAJOR == 2
#define mbedtls_sha256 mbedtls_sha256_ret
#define mbedtls_sha256_starts mbedtls_sha256_starts_ret
#define mbedtls_sha256_update mbedtls_sha256_update_ret
#define mbedtls_sha256_finish mbedtls_sha256_finish_ret
#endif
#include "SignedUpdate.h"
#endif
#include <cassert>
#include <iostream>

struct Store {
  std::string value;
  bool fail = false, corrupt = false;
  unsigned writes = 0;
  bool isKey(const char*) const { return !value.empty(); }
  bool putString(const char*, const char* data) {
    ++writes;
    if (fail) return false;
    value = corrupt ? "partial" : data;
    return true;
  }
  std::string getString(const char*, const char*) const { return value; }
};

int main() {
  Store store;
  release::Identity identity;
  const std::string seed = "v1|016|" + std::string(16, 'a') + std::string(8, 'b');
  assert(!release::load(store, identity));
  assert(!release::load(store, identity, "partial"));
  assert(store.writes == 0);
  store.fail = true;
  assert(!release::load(store, identity, seed.c_str()));
  store.fail = false;
  store.corrupt = true;
  assert(!release::load(store, identity, seed.c_str()));
  assert(!release::load(store, identity, seed.c_str()));
  assert(store.writes == 2);
  store = {};
  assert(release::load(store, identity, seed.c_str()));
  assert(release::load(store, identity));
  assert(release::load(store, identity, seed.c_str()));
  assert(!release::load(store, identity, (seed + "x").c_str()));
  assert(store.writes == 1 && identity.admin.size() == 16 && identity.ap.size() == 8);
  assert(!identity.decode("v1|016|" + std::string(32,'x')));
  assert(!identity.decode(seed + "\n"));
  assert(!identity.decode("v1|999|a"));
  uint64_t v;
  for (auto bad : {"", "1.1", "1..2", "1.2.3-beta", "1.2.3.4", "1.02.3", "65536.0.0"})
    assert(!release::version(bad, v));
  release::Proof proof;
  std::string suffix = ":" + std::string(64, 'b') + ":" + std::string(140, 'c');
  assert(proof.parse("1.10.0" + suffix, 2048, "1.9.9", false));
  assert(!proof.parse("1.2.3" + suffix, 2048, "1.2.3", false));
  assert(proof.parse("1.2.3" + suffix, 2048, "1.2.3", true));
  assert(!proof.parse("1.2.2" + suffix, 2048, "1.2.3", true));
  assert(!proof.parse("1.2.4" + suffix + "00ff00", 2048, "1.2.3", false));
  assert(!proof.parse("1.2.4" + suffix + "xz", 2048, "1.2.3", false));
#ifdef HOST_SIGNATURE_TEST
  std::string line, record;
  std::getline(std::cin, record);
  assert(identity.decode(record) && identity.admin.size() == 32 && identity.ap.size() == 24);
  std::getline(std::cin, line);
  SignedUpdate verifier;
  unsigned char data[2048] = {};
  assert(verifier.begin(line.c_str(), sizeof(data), "1.7.1", false));
  assert(verifier.append(data, 500) && verifier.append(data + 500, sizeof(data) - 500));
  assert(verifier.matches());
  assert(verifier.begin(line.c_str(), sizeof(data), "1.7.1", false));
  data[1234] = 1;
  assert(verifier.append(data, sizeof(data)) && !verifier.matches());
  assert(!verifier.begin(line.c_str(), sizeof(data) - 1, "1.7.1", false));
  assert(!verifier.begin(line.c_str(), sizeof(data), "1.8.0", false));
  line.back() = line.back() == 'a' ? 'b' : 'a';
  assert(!verifier.begin(line.c_str(), sizeof(data), "1.7.1", false));
#endif
}
