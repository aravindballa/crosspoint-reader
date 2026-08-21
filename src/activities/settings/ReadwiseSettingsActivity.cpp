#include "ReadwiseSettingsActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>

#include <memory>
#include <string>

#include "MappedInputManager.h"
#include "ReadwiseCredentialStore.h"
#include "ReadwiseDownloadActivity.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "components/UITheme.h"

namespace fui = freeink::ui;

namespace {
const StrId kMenuNames[ReadwiseSettingsActivity::MENU_ITEMS] = {StrId::STR_READWISE_API_KEY, StrId::STR_READWISE_TAG,
                                                                StrId::STR_READWISE_DOWNLOAD};
}  // namespace

ReadwiseSettingsActivity::ReadwiseSettingsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : UiListActivity("ReadwiseSettings", renderer, mappedInput) {
  for (int i = 0; i < MENU_ITEMS; i++) {
    rowItems_[i].label = I18N.get(kMenuNames[i]);
    rowItems_[i].actionValue = static_cast<int16_t>(i);
  }
}

int ReadwiseSettingsActivity::listCount() const { return MENU_ITEMS; }

const char* ReadwiseSettingsActivity::headerTitle() const { return tr(STR_READWISE); }

void ReadwiseSettingsActivity::activateIndex(const int index) {
  app.clearTapFlash();
  if (index == 0) {
    startActivityForResult(std::make_unique<KeyboardEntryActivity>(
                               renderer, mappedInput, tr(STR_READWISE_API_KEY), READWISE_STORE.getApiKey(),
                               ReadwiseCredentialStore::MAX_API_KEY_LEN, InputType::Password),
                           [this](const ActivityResult& result) {
                             if (!result.isCancelled) {
                               READWISE_STORE.setApiKey(std::get<KeyboardResult>(result.data).text);
                               READWISE_STORE.saveToFile();
                             }
                           });
  } else if (index == 1) {
    startActivityForResult(
        std::make_unique<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_READWISE_TAG), READWISE_STORE.getTag(),
                                                ReadwiseCredentialStore::MAX_TAG_LEN, InputType::Text),
        [this](const ActivityResult& result) {
          if (!result.isCancelled) {
            READWISE_STORE.setTag(std::get<KeyboardResult>(result.data).text);
            READWISE_STORE.saveToFile();
          }
        });
  } else if (index == 2) {
    if (!READWISE_STORE.hasConfig()) {
      return;
    }
    startActivityForResult(std::make_unique<ReadwiseDownloadActivity>(renderer, mappedInput),
                           [](const ActivityResult&) {});
  }
}

void ReadwiseSettingsActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  screen.setContentMargin(fui::Insets{static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), 0,
                                      static_cast<int16_t>(metrics.buttonHintsHeight), 0});
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));

  for (int i = 0; i < MENU_ITEMS; i++) {
    if (i == 0) {
      rowValues_[i] = READWISE_STORE.getApiKey().empty() ? tr(STR_NOT_SET) : "******";
    } else if (i == 1) {
      const auto& tag = READWISE_STORE.getTag();
      rowValues_[i] = tag.empty() ? tr(STR_NOT_SET) : tag;
    } else {
      rowValues_[i] = READWISE_STORE.hasConfig() ? "" : std::string("[") + tr(STR_READWISE_MISSING) + "]";
    }
    rowItems_[i].value = rowValues_[i].empty() ? nullptr : rowValues_[i].c_str();
  }

  fui::ListProps props;
  props.items = rowItems_;
  props.count = static_cast<uint16_t>(MENU_ITEMS);
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch;
  props.valueInset = 8;
  syncListViewport(screen, props);
  screen.list(props);
}
