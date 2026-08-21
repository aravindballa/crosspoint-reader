#pragma once

#include <ReadwiseListParser.h>

#include <memory>

#include "activities/Activity.h"

class ReadwiseDownloadActivity final : public Activity {
 public:
  explicit ReadwiseDownloadActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("ReadwiseDownload", renderer, mappedInput) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool preventAutoSleep() override { return true; }

 private:
  enum State { WIFI_SELECTION, WORKING, SUCCESS, FAILED };

  State state = WIFI_SELECTION;
  char status[96] = {};
  const char* errorMessage = nullptr;
  bool cancelRequested = false;
  int wrote = 0;
  int skipped = 0;
  int existed = 0;
  std::unique_ptr<ReadwiseListParser> listParser;

  void onWifiSelectionComplete(bool success);
  void runDownload();
  void setStatus(const char* text);
};
