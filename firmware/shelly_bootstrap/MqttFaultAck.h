#pragma once
#include <cstdint>

namespace circulation {
inline constexpr char kFaultAckTopic[] = "circulation/command/ack_max_runtime";
inline constexpr char kFaultAckButtonId[] = "hiba_nyugtazasa";
inline constexpr char kFaultAckCommandTemplate[] =
    "{{ {'value': true, 'timestamp': (as_timestamp(now()) | int)} | to_json }}";

inline bool freshFaultAck(int64_t timestamp, bool time_valid, int64_t now) {
  return time_valid && timestamp >= now - 10 && timestamp <= now + 2;
}
}
