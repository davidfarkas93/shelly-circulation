#pragma once
#include "UpdatePolicy.h"
#include <cassert>
#include <algorithm>
#ifdef HOST_SIGNATURE_TEST
#include "ReleaseManifest.h"
#endif

inline void policyTests() {
  using namespace release;
  assert(allowedUrl(std::string(releases)+"latest/download/firmware-ota.json"));
  assert(allowedUrl("https://release-assets.githubusercontent.com/asset?test=1"));
  for (auto url : {"http://github.com/download", "https://github.com/other/releases/download",
                   "https://release-assets.githubusercontent.com.invalid/f", "https://localhost/",
                   "https://release-assets.githubusercontent.com@invalid.com/file"})
    assert(!allowedUrl(url));
  assert(allowedControl(true, true, true, false));
  assert(!allowedControl(false, true, true, false));
  assert(!allowedControl(true, false, true, false));
  assert(!allowedControl(true, true, false, false));
  assert(!allowedControl(true, true, true, true));

  Command message;
  std::string requested = "install:1.8.0:synthetic";
  int n = int(requested.size());
  assert(!message.capture(requested.data(), n, n, true, false, 3, 10));
  assert(!message.capture(requested.data(), n, n, false, true, 3, 10));
  assert(!message.capture(requested.data(), n-1, n, false, false, 3, 10));
  assert(!message.capture("x\0x", 3, 3, false, false, 3, 10));
  assert(message.capture(requested.data(), n, n, false, false, 3, 10));
  assert(message.matches(requested, 3, 20));
  assert(!message.matches(requested, 4, 20));
  assert(!message.matches(requested, 3, 15010));
  assert(!message.matches("install:1.8.1:synthetic", 3, 11));
  assert(!message.matches("", 3, 12));
  struct Status {
    bool task_running=true, persistence_ok=true, maintenance_acknowledged=false;
    struct { bool pump_running=false, diagnostic_running=false, hygiene_running=false; int fault=0; } controller;
  } status;
  assert(idle(status, 0));
  for (bool* field : {&status.task_running, &status.persistence_ok, &status.maintenance_acknowledged,
                      &status.controller.pump_running, &status.controller.diagnostic_running,
                      &status.controller.hygiene_running}) {
    *field = !*field;
    assert(!idle(status, 0));
    *field = !*field;
  }
  status.controller.fault=1;
  assert(!idle(status, 0));
}

#ifdef HOST_SIGNATURE_TEST
struct FakeDownload {
  size_t available = 2048;
  bool corrupt = false, completeBody = true;
  bool open(size_t expected) const { return expected == 2048; }
  int read(unsigned char* buf, size_t count) {
    auto n = std::min({size_t(37), count, available});
    std::memset(buf, 0, n);
    if (corrupt && available == 2048) buf[0] = 1;
    available -= n;
    return int(n);
  }
  bool complete() const { return completeBody; }
};
struct FakeSlot {
  bool valid = true, writable = true, activated = false;
  size_t written = 0;
  bool begin(const unsigned char*, size_t) const { return valid; }
  bool write(const unsigned char*, size_t n) { written += n; return writable; }
  bool activate() { activated = true; return true; }
};

inline void downloadTests(const std::string& json) {
  release::Offer offer;
  assert(!release::manifest("{}", "1.7.1", offer));
  assert(!release::manifest(json + "x", "1.7.1", offer));
  assert(!release::manifest(json, "1.8.1", offer));
  assert(release::manifest(json, "1.8.0", offer));
  assert(!offer.newer("1.8.0"));
  auto changed = json;
  changed.replace(changed.find("1.8.0"), 5, "1.8.1");
  assert(!release::manifest(changed, "1.7.1", offer));
  changed = json;
  changed.replace(changed.find("ota"), 3, "first-flash");
  assert(!release::manifest(changed, "1.7.1", offer));
  assert(release::manifest(json, "1.7.1", offer) && offer.newer("1.7.1"));
  auto run = [&](FakeDownload source, FakeSlot sink, bool success) {
    SignedUpdate verifier;
    assert(verifier.begin(offer.proof.c_str(), offer.bytes, "1.7.1", false));
    assert(release::transfer(source, sink, verifier, offer.bytes) == success);
    assert(sink.activated == success);
    if (success) assert(sink.written == offer.bytes);
  };
  run({}, {}, true);
  run({2047}, {}, false);                 // Truncated
  run({2048, true}, {}, false);           // Corrupt
  run({2048, false, false}, {}, false);   // Incomplete HTTP framing
  run({}, {false}, false);                // Invalid image header
  run({}, {true, false}, false);          // Flash failure
}
#endif
