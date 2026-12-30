#include "HaTelemetrySchema.h"
#include <cassert>
#include <cstring>
#include <set>
#include <string>
#include <cstdio>
int main(){std::set<std::string> ids,keys;for(const auto& e:circulation::kHaEntities){assert(ids.insert(e.id).second);assert(keys.insert(e.key).second);assert(std::strstr(e.domain,"sensor"));assert(!std::strstr(e.key,"password"));assert(!std::strstr(e.key,"command"));}assert(ids.size()>=30);
for(const char* key:{"effective_return_min_c","return_trend_c","thermal_control","thermal_proposal_s",
                     "thermal_proposals","thermal_cycles","thermal_streak","thermal_warning","last_stop_reason"})
  assert(keys.count(key));
std::printf("PASS %zu unique read-only Home Assistant entities\n",ids.size());}
