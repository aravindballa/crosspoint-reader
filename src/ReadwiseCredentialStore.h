#pragma once

#include <PersistableStore.h>

#include <string>

/**
 * Readwise Reader API token and export tag. The token is XOR-obfuscated with
 * the device MAC before it is written to SD (same scheme as KOReader/OPDS).
 */
class ReadwiseCredentialStore : public PersistableStore<ReadwiseCredentialStore> {
 private:
  std::string apiKey;
  std::string tag;

  ReadwiseCredentialStore() = default;
  ~ReadwiseCredentialStore() = default;

  friend class PersistableStore<ReadwiseCredentialStore>;

 public:
  static constexpr size_t MAX_API_KEY_LEN = 128;
  static constexpr size_t MAX_TAG_LEN = 48;

  static const char* getFilePath() { return "/.crosspoint/readwise.json"; }
  void toJson(JsonDocument& doc) const;
  bool fromJson(JsonVariantConst doc);

  void setApiKey(const std::string& key);
  const std::string& getApiKey() const { return apiKey; }

  void setTag(const std::string& value);
  const std::string& getTag() const { return tag; }

  bool hasConfig() const { return !apiKey.empty() && !tag.empty(); }
};

#define READWISE_STORE ReadwiseCredentialStore::getInstance()
