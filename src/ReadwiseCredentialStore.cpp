#include "ReadwiseCredentialStore.h"

#include <Logging.h>
#include <ObfuscationUtils.h>

#include <cstring>

void ReadwiseCredentialStore::toJson(JsonDocument& doc) const {
  doc["api_key_obf"] = obfuscation::obfuscateToBase64(apiKey);
  doc["tag"] = tag.c_str();
}

bool ReadwiseCredentialStore::fromJson(JsonVariantConst doc) {
  bool ok = false;
  bool tooLong = false;
  std::string key = obfuscation::deobfuscateFromBase64(doc["api_key_obf"] | "", MAX_API_KEY_LEN, &ok, &tooLong);
  if (tooLong) {
    LOG_ERR("RWISE", "API key longer than %u", (unsigned)MAX_API_KEY_LEN);
    key.clear();
  } else if (!ok) {
    const char* legacy = doc["api_key"] | "";
    if (strlen(legacy) > MAX_API_KEY_LEN) {
      key.clear();
    } else {
      key.assign(legacy);
      if (!key.empty()) {
        requestResave();
      }
    }
  }
  setApiKey(key);
  setTag(doc["tag"] | "");
  return true;
}

void ReadwiseCredentialStore::setApiKey(const std::string& key) {
  if (key.size() > MAX_API_KEY_LEN) {
    apiKey.assign(key.c_str(), MAX_API_KEY_LEN);
  } else {
    apiKey = key;
  }
}

void ReadwiseCredentialStore::setTag(const std::string& value) {
  if (value.size() > MAX_TAG_LEN) {
    tag.assign(value.c_str(), MAX_TAG_LEN);
  } else {
    tag = value;
  }
}
