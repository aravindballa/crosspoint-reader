#include "ReadwiseDownloadActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <WiFi.h>

#include <cstdio>
#include <cstring>
#include <memory>

#include "MappedInputManager.h"
#include "ReadwiseCredentialStore.h"
#include "SilentRestart.h"
#include "activities/network/WifiSelectionActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "network/ReadwiseClient.h"

void ReadwiseDownloadActivity::setStatus(const char* text) {
  strncpy(status, text, sizeof(status) - 1);
  status[sizeof(status) - 1] = '\0';
}

void ReadwiseDownloadActivity::onWifiSelectionComplete(const bool success) {
  if (!success) {
    {
      RenderLock lock(*this);
      state = FAILED;
      errorMessage = tr(STR_WIFI_CONN_FAILED);
    }
    requestUpdate();
    return;
  }
  {
    RenderLock lock(*this);
    state = WORKING;
    setStatus(tr(STR_AUTHENTICATING));
  }
  requestUpdateAndWait();
  runDownload();
}

void ReadwiseDownloadActivity::runDownload() {
  cancelRequested = false;
  wrote = skipped = existed = 0;

  const auto auth = ReadwiseClient::checkAuth();
  if (auth != ReadwiseClient::OK) {
    RenderLock lock(*this);
    state = FAILED;
    errorMessage = auth == ReadwiseClient::AUTH_FAILED ? tr(STR_READWISE_AUTH_FAILED) : tr(STR_READWISE_FAILED);
    requestUpdate();
    return;
  }

  listParser = makeUniqueNoThrow<ReadwiseListParser>();
  if (!listParser) {
    LOG_ERR("RWISE", "OOM: list parser");
    RenderLock lock(*this);
    state = FAILED;
    errorMessage = tr(STR_READWISE_FAILED);
    requestUpdate();
    return;
  }

  char cursor[ReadwiseListParser::CURSOR_LEN] = {};
  int processed = 0;
  bool anyDocs = false;

  while (true) {
    mappedInput.update();
    if (mappedInput.wasPressed(MappedInputManager::Button::Back) || mappedInput.wasHomeGesture()) {
      cancelRequested = true;
    }
    if (cancelRequested) {
      RenderLock lock(*this);
      state = FAILED;
      errorMessage = tr(STR_READWISE_FAILED);
      requestUpdate();
      return;
    }

    {
      RenderLock lock(*this);
      setStatus(tr(STR_LOADING));
    }
    requestUpdateAndWait();

    const auto listErr = ReadwiseClient::fetchListPage(cursor[0] ? cursor : nullptr, *listParser, &cancelRequested);
    if (listErr != ReadwiseClient::OK) {
      RenderLock lock(*this);
      state = FAILED;
      errorMessage = tr(STR_READWISE_FAILED);
      requestUpdate();
      return;
    }
    if (listParser->documentCount() == 0) {
      break;
    }
    anyDocs = true;
    const int total = listParser->totalCount() > 0 ? listParser->totalCount() : listParser->documentCount();

    for (int i = 0; i < listParser->documentCount(); ++i) {
      mappedInput.update();
      if (mappedInput.wasPressed(MappedInputManager::Button::Back) || mappedInput.wasHomeGesture()) {
        cancelRequested = true;
      }
      if (cancelRequested) {
        RenderLock lock(*this);
        state = FAILED;
        errorMessage = tr(STR_READWISE_FAILED);
        requestUpdate();
        return;
      }

      ++processed;
      {
        RenderLock lock(*this);
        snprintf(status, sizeof(status), "%s %d/%d", tr(STR_DOWNLOADING), processed, total);
      }
      requestUpdateAndWait();
      delay(1);

      const auto err = ReadwiseClient::exportDocument(listParser->document(i), &cancelRequested);
      if (err == ReadwiseClient::OK) {
        ++wrote;
      } else if (err == ReadwiseClient::EXISTS) {
        ++existed;
      } else if (err == ReadwiseClient::SKIPPED) {
        ++skipped;
      } else if (err == ReadwiseClient::ABORTED) {
        RenderLock lock(*this);
        state = FAILED;
        errorMessage = tr(STR_READWISE_FAILED);
        requestUpdate();
        return;
      } else {
        ++skipped;
      }
    }

    if (listParser->nextPageCursor()[0] == '\0') {
      break;
    }
    strncpy(cursor, listParser->nextPageCursor(), sizeof(cursor) - 1);
    cursor[sizeof(cursor) - 1] = '\0';
  }

  LOG_INF("RWISE", "done wrote=%d existed=%d skipped=%d", wrote, existed, skipped);
  listParser.reset();

  RenderLock lock(*this);
  if (!anyDocs) {
    state = FAILED;
    errorMessage = tr(STR_READWISE_NO_DOCS);
  } else {
    state = SUCCESS;
    snprintf(status, sizeof(status), "%s (%d)", tr(STR_READWISE_DONE), wrote);
  }
  requestUpdate();
}

void ReadwiseDownloadActivity::onEnter() {
  Activity::onEnter();
  if (WiFi.status() == WL_CONNECTED) {
    onWifiSelectionComplete(true);
    return;
  }
  startActivityForResult(std::make_unique<WifiSelectionActivity>(renderer, mappedInput),
                         [this](const ActivityResult& result) { onWifiSelectionComplete(!result.isCancelled); });
}

void ReadwiseDownloadActivity::onExit() {
  listParser.reset();
  Activity::onExit();
  if (WiFi.getMode() != WIFI_MODE_NULL) {
    WiFi.disconnect(false);
    delay(30);
    silentRestart();
  }
}

void ReadwiseDownloadActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto pageWidth = renderer.getScreenWidth();
  const auto pageHeight = renderer.getScreenHeight();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, tr(STR_READWISE));
  const auto height = renderer.getLineHeight(UI_10_FONT_ID);
  const auto top = (pageHeight - height) / 2;

  if (state == WORKING) {
    renderer.drawCenteredText(UI_10_FONT_ID, top, status);
  } else if (state == SUCCESS) {
    renderer.drawCenteredText(UI_10_FONT_ID, top, status, true, EpdFontFamily::BOLD);
  } else if (state == FAILED) {
    renderer.drawCenteredText(UI_10_FONT_ID, top, tr(STR_READWISE_FAILED), true, EpdFontFamily::BOLD);
    if (errorMessage) {
      renderer.drawCenteredText(UI_10_FONT_ID, top + height + 10, errorMessage);
    }
  }

  const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer();
}

void ReadwiseDownloadActivity::loop() {
  if (state == SUCCESS || state == FAILED) {
    int x = 0;
    int y = 0;
    if (mappedInput.wasPressed(MappedInputManager::Button::Back) ||
        mappedInput.wasPressed(MappedInputManager::Button::Confirm) || mappedInput.wasScreenTapped(x, y)) {
      finish();
    }
  }
}
