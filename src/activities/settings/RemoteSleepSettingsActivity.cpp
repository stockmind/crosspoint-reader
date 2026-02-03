#include "RemoteSleepSettingsActivity.h"

#include <GfxRenderer.h>

#include <cstring>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "activities/remote_sleep/RemoteSleepActivity.h"
#include "fontIds.h"

namespace {
constexpr int MENU_ITEMS = 4;
const char* menuNames[MENU_ITEMS] = {"Enable Remote Sleep", "Remote Sleep Refresh (hrs)", "Remote Sleep Server URL", "Test Remote Sleep Now"};
}  // namespace

void RemoteSleepSettingsActivity::taskTrampoline(void* param) {
  auto* self = static_cast<RemoteSleepSettingsActivity*>(param);
  self->displayTaskLoop();
}

void RemoteSleepSettingsActivity::onEnter() {
  ActivityWithSubactivity::onEnter();

  renderingMutex = xSemaphoreCreateMutex();
  selectedIndex = 0;
  updateRequired = true;

  xTaskCreate(&RemoteSleepSettingsActivity::taskTrampoline, "RemoteSleepSettingsTask",
              4096,               // Stack size
              this,               // Parameters
              1,                  // Priority
              &displayTaskHandle  // Task handle
  );
}

void RemoteSleepSettingsActivity::onExit() {
  ActivityWithSubactivity::onExit();

  xSemaphoreTake(renderingMutex, portMAX_DELAY);
  if (displayTaskHandle) {
    vTaskDelete(displayTaskHandle);
    displayTaskHandle = nullptr;
  }
  vSemaphoreDelete(renderingMutex);
  renderingMutex = nullptr;
}

void RemoteSleepSettingsActivity::loop() {
  if (subActivity) {
    subActivity->loop();
    return;
  }

  if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
    onBack();
    return;
  }

  if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
    handleSelection();
    return;
  }

  if (mappedInput.wasPressed(MappedInputManager::Button::Up) ||
      mappedInput.wasPressed(MappedInputManager::Button::Left)) {
    selectedIndex = (selectedIndex + MENU_ITEMS - 1) % MENU_ITEMS;
    updateRequired = true;
  } else if (mappedInput.wasPressed(MappedInputManager::Button::Down) ||
             mappedInput.wasPressed(MappedInputManager::Button::Right)) {
    selectedIndex = (selectedIndex + 1) % MENU_ITEMS;
    updateRequired = true;
  }
}

void RemoteSleepSettingsActivity::handleSelection() {
  xSemaphoreTake(renderingMutex, portMAX_DELAY);

  if (selectedIndex == 0) {
    // Toggle enable
    SETTINGS.remoteSleepModeEnabled = !SETTINGS.remoteSleepModeEnabled;
    SETTINGS.saveToFile();
    updateRequired = true;
  } else if (selectedIndex == 1) {
    // Refresh hours - open keyboard to enter number
    char buf[4];
    snprintf(buf, sizeof(buf), "%u", static_cast<unsigned>(SETTINGS.remoteSleepRefreshHours));
    exitActivity();
    enterNewActivity(new KeyboardEntryActivity(
        renderer, mappedInput, "Remote Sleep Refresh (hrs)", buf, 1,
        2,     // maxLength (up to 2 digits)
        false, // not password
        [this](const std::string& val) {
          int v = atoi(val.c_str());
          if (v < 1) v = 1;
          if (v > 24) v = 24;
          SETTINGS.remoteSleepRefreshHours = static_cast<uint8_t>(v);
          SETTINGS.saveToFile();
          exitActivity();
          updateRequired = true;
        },
        [this]() {
          exitActivity();
          updateRequired = true;
        }));
  } else if (selectedIndex == 2) {
    // Server URL
    exitActivity();
    enterNewActivity(new KeyboardEntryActivity(
        renderer, mappedInput, "Remote Sleep Server URL", SETTINGS.remoteSleepServerUrl, 10,
        255,    // maxLength
        false,  // not password
        [this](const std::string& url) {
          strncpy(SETTINGS.remoteSleepServerUrl, url.c_str(), sizeof(SETTINGS.remoteSleepServerUrl) - 1);
          SETTINGS.remoteSleepServerUrl[sizeof(SETTINGS.remoteSleepServerUrl) - 1] = '\0';
          SETTINGS.saveToFile();
          exitActivity();
          updateRequired = true;
        },
        [this]() {
          exitActivity();
          updateRequired = true;
        }));
  } else if (selectedIndex == 3) {
    // Test remote sleep now
    exitActivity();
    enterNewActivity(new RemoteSleepActivity(renderer, mappedInput));
  }

  xSemaphoreGive(renderingMutex);
}

void RemoteSleepSettingsActivity::displayTaskLoop() {
  while (true) {
    if (updateRequired && !subActivity) {
      updateRequired = false;
      xSemaphoreTake(renderingMutex, portMAX_DELAY);
      render();
      xSemaphoreGive(renderingMutex);
    }
    vTaskDelay(10 / portTICK_PERIOD_MS);
  }
}

void RemoteSleepSettingsActivity::render() {
  renderer.clearScreen();

  const auto pageWidth = renderer.getScreenWidth();

  // Draw header
  renderer.drawCenteredText(UI_12_FONT_ID, 15, "Remote Sleep", true, EpdFontFamily::BOLD);

  // Draw selection highlight
  renderer.fillRect(0, 70 + selectedIndex * 30 - 2, pageWidth - 1, 30);

  for (int i = 0; i < MENU_ITEMS; i++) {
    const int settingY = 70 + i * 30;
    const bool isSelected = (i == selectedIndex);

    renderer.drawText(UI_10_FONT_ID, 20, settingY, menuNames[i], !isSelected);

    const char* status = "";
    char statusBuf[64];
    if (i == 0) {
      status = (SETTINGS.remoteSleepModeEnabled) ? "ON" : "OFF";
    } else if (i == 1) {
      snprintf(statusBuf, sizeof(statusBuf), "%u", static_cast<unsigned>(SETTINGS.remoteSleepRefreshHours));
      status = statusBuf;
    } else if (i == 2) {
      status = (strlen(SETTINGS.remoteSleepServerUrl) > 0) ? "[Set]" : "[Not Set]";
    }

    if (status && strlen(status) > 0) {
      const auto width = renderer.getTextWidth(UI_10_FONT_ID, status);
      renderer.drawText(UI_10_FONT_ID, pageWidth - 20 - width, settingY, status, !isSelected);
    }
  }

  // Draw button hints
  const auto labels = mappedInput.mapLabels("« Back", "Select", "", "");
  renderer.drawButtonHints(UI_10_FONT_ID, labels.btn1, labels.btn2, labels.btn3, labels.btn4);

  renderer.displayBuffer();
}
