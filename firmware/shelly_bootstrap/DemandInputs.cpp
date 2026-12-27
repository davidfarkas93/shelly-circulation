#include "DemandInputs.h"
#include <limits>

namespace circulation {
SubmitResult DemandInputs::submit(DemandSource source, uint64_t id, uint32_t ttl, uint64_t now, bool retained) {
  if (retained || !id || source == DemandSource::None || ttl == 0 || ttl > 120000 ||
      now > std::numeric_limits<uint64_t>::max() - 600000) return SubmitResult::Invalid;
  for (const auto& item : seen_) if (item.id == id && now < item.until) return SubmitResult::Duplicate;
  if (pending_.live(now)) return SubmitResult::Busy;
  Seen* free = nullptr;
  for (auto& item : seen_) if (!item.id || now >= item.until) { free = &item; break; }
  if (!free) return SubmitResult::Busy;  // Never evict an unexpired replay-protection entry.
  *free = {id, now + 600000};
  pending_ = {source, now, now + ttl, id};
  return SubmitResult::Accepted;
}
Request DemandInputs::take(uint64_t now) {
  Request result = pending_.live(now) ? pending_ : Request{};
  pending_ = {};  // Blocked/expired requests must not become delayed pump starts.
  return result;
}
}
