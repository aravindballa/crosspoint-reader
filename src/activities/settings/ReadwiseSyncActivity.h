#pragma once

#include <I18n.h>

#include "activities/Activity.h"
#include "network/ReadwiseClient.h"

/**
 * Downloads Readwise Reader documents carrying the configured tag as EPUBs
 * into /Readwise. Page-based listing keeps only ~100 document entries in RAM;
 * already-downloaded articles (matched by filename) are skipped.
 */
class ReadwiseSyncActivity final : public Activity {
 public:
  explicit ReadwiseSyncActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("ReadwiseSync", renderer, mappedInput) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  bool skipLoopDelay() override { return true; }
  bool preventAutoSleep() override { return state_ == SYNCING; }
  void render(RenderLock&&) override;

 private:
  enum State { SYNCING, SUCCESS, NO_CREDENTIALS, FAILED, CANCELLED };

  void performSync();
  bool downloadOne(const char* id, const char* title);
  StrId resultToErrorId(ReadwiseClient::Result result) const;
  void launchWifiSelection();
  void onWifiSelectionComplete(bool connected);

  State state_ = SYNCING;
  std::string statusLine_;
  // Detail line below the failure headline; STR_NONE_OPT = no detail.
  StrId errorStrId_ = StrId::STR_NONE_OPT;
  int downloadedCount_ = 0;
  int skippedCount_ = 0;
  bool started_ = false;
  bool cancelRequested_ = false;
  bool shouldTearDownWifiOnExit_ = false;

  // Per-download scratch that would blow the local-variable stack budget if
  // it lived inside downloadOne()'s frame.
  static constexpr size_t EPUB_PATH_SIZE = 160;
  char epubPath_[EPUB_PATH_SIZE];
  ReadwiseClient::DocumentContent docMeta_{};
};
