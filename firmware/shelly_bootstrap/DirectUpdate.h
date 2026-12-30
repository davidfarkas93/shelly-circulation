#pragma once
#include "UpdatePolicy.h"
#include <atomic>
class EnergyService;
namespace circulation { class Runtime; }

class DirectUpdate {
 public:
  // Called on the Arduino loop. While installing, keep the HTTP updater and other
  // maintenance users out until the control task is released or the chip restarts.
  bool installing() const { return installing_; }
  bool poll(EnergyService&, circulation::Runtime&, const char* version, bool clockValid);
 private:
  enum class Result { Idle, Running, Failed, Verified, Activated };
  std::atomic<Result> result_{Result::Idle};
  bool installing_ = false, announce_ = true;
  uint64_t refresh_ = 0, retryPublish_ = 0;
  uint32_t generation_ = 0;
  std::string command_;
  release::Offer offer_;
  // Only the worker accesses these fields from Running until the result is posted.
  release::Offer candidate_;
  const char* current_ = nullptr;
  static void worker(void*);
  bool launch(bool install, const char* version);
  bool publish(EnergyService&, const char* version);
};
