#pragma once
#include <algorithm>
#include <cstdint>
namespace circulation {
// Volatile, non-retained lease. A session cannot be revived after loss or expiry.
class HygieneLease {
 public:
  static constexpr uint64_t kMaxMs=2700000, kHeartbeatMs=90000;
  bool receive(bool active,int64_t session,int64_t stamp,uint64_t received,uint64_t now,bool time_valid,int64_t utc) {
    if(!time_valid || session<1735689600 || stamp<session || stamp>utc || utc-stamp>45 ||
       now<received || now-received>45000 || (stamp<last_stamp_ || (active && stamp==last_stamp_)))return false;
    if(!active){last_stamp_=stamp;invalidate();retired_=std::max(retired_,session);return true;}
    if(session<=retired_)return false;
    if(session_ && !live(now)){invalidate();if(session<=retired_)return false;}
    if(session_ && session!=session_)return false;
    if(!session_){
      if(utc-session>60)return false; // Reboot/reconnect cannot replay an old run.
      session_=session;deadline_=now+kMaxMs-uint64_t(utc-session)*1000;
    }
    last_stamp_=stamp;
    until_=std::min(deadline_,received+kHeartbeatMs-uint64_t(utc-stamp)*1000);
    return true;
  }
  bool live(uint64_t now)const{return session_ && now<until_ && now<deadline_;}
  void invalidate(){retired_=std::max(retired_,session_);session_=0;until_=deadline_=0;}
  uint64_t session()const{return uint64_t(session_);}
  uint64_t until()const{return until_;}
 private:
  int64_t session_=0,retired_=0,last_stamp_=0;
  uint64_t deadline_=0,until_=0;
};
}
