#pragma once
#include "SignedUpdate.h"
#include "UpdatePolicy.h"
#include <cJSON.h>
#include <cmath>
#include <memory>

namespace release {
inline bool manifest(const std::string& data, const char* running, Offer& offer) {
  if (data.empty() || data.size() > 2048 || data.find('\0') != std::string::npos ||
      data.find('\\') != std::string::npos) return false;
  // The release generator emits a flat object. Reject nesting before cJSON
  // can recurse on the small worker stack.
  if (data.front() != '{' || data.find('{', 1) != std::string::npos ||
      data.find('[') != std::string::npos) return false;
  std::unique_ptr<cJSON, decltype(&cJSON_Delete)> doc(
      cJSON_ParseWithOpts(data.c_str(), nullptr, true), cJSON_Delete);
  if (!cJSON_IsObject(doc.get()) || cJSON_GetArraySize(doc.get()) != 5) return false;
  auto field = [&](const char* name) { return cJSON_GetObjectItemCaseSensitive(doc.get(), name); };
  auto kind = field("kind"), size = field("bytes"), ver = field("version");
  auto hash = field("sha256"), sig = field("signature");
  if (!cJSON_IsString(kind) || std::strcmp(kind->valuestring, "ota") ||
      !cJSON_IsNumber(size) || !std::isfinite(size->valuedouble) ||
      size->valuedouble < 1024 || size->valuedouble > maxBytes || size->valuedouble != size->valueint ||
      !cJSON_IsString(ver) || !cJSON_IsString(hash) || !cJSON_IsString(sig) ||
      std::strlen(hash->valuestring) != 64 || std::strlen(sig->valuestring) > 144) return false;
  uint64_t numeric;
  if (!version(ver->valuestring, numeric)) return false;
  std::string proof = std::string(ver->valuestring) + ":" + hash->valuestring + ":" + sig->valuestring;
  SignedUpdate verifier;
  // A signed equal version is valid for display. Installation always requires newer.
  if (!verifier.begin(proof.c_str(), size->valueint, running, true)) return false;
  offer = {ver->valuestring, proof, size_t(size->valueint)};
  return true;
}
}
