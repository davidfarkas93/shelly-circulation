#pragma once
#include <array>
#include <cstdint>

namespace circulation {
enum class DemandSource : uint8_t { None, Manual, ExternalImmediate, Predicted, Hint, DiagnosticTest };
enum class SubmitResult : uint8_t { Accepted, Duplicate, Invalid, Busy };
struct Request {
  DemandSource source = DemandSource::None;
  uint64_t issued_ms = 0, expires_ms = 0;
  uint64_t id = 0;
  bool live(uint64_t now) const {
    return source != DemandSource::None && now >= issued_ms && now < expires_ms;
  }
};
class DemandInputs {
 public:
  SubmitResult submit(DemandSource source, uint64_t id, uint32_t ttl_ms, uint64_t now, bool retained = false);
  Request take(uint64_t now);
  void clear() { pending_ = {}; }
 private:
  struct Seen { uint64_t id = 0, until = 0; };
  std::array<Seen, 32> seen_{};
  Request pending_{};
};
}
