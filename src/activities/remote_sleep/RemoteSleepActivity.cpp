#include "RemoteSleepActivity.h"

#include <GfxRenderer.h>
#include <HTTPClient.h>
#include <SDCardManager.h>
#include <WiFi.h>
#include <esp_sleep.h>
#include <time.h>
#include <cstdio>

#include "../../CrossPointSettings.h"
#include "../../CrossPointState.h"
#include "../../WifiCredentialStore.h"
#include "../../fontIds.h"

// External functions from main.cpp
extern void exitActivity();
extern void enterNewActivity(Activity* activity);
extern void enterDeepSleep();
extern void enterRemoteSleepDeepSleep(uint8_t refreshHours);

void RemoteSleepActivity::onEnter() {
  Activity::onEnter();
  state = RemoteSleepState::INIT;
  stateStartTime = millis();
  // Log, show status and begin WiFi connection
  Serial.printf("[%lu] [RSL] Remote sleep starting\n", millis());
  // Show status and begin WiFi connection
  renderStatus("Remote sleep starting...");
  renderStatus("Connecting...");
  startWifiConnection();
}

void RemoteSleepActivity::startWifiConnection() {
  Serial.printf("[%lu] [RSL] Loading WiFi credentials\n", millis());
  renderStatus("Loading WiFi credentials...");

  // Load saved credentials
  WIFI_STORE.loadFromFile();

  const auto& credentials = WIFI_STORE.getCredentials();
  if (credentials.empty()) {
    handleError("No saved WiFi");
    return;
  }

  // Use first saved network
  const auto& cred = credentials[0];
  Serial.printf("[%lu] [RSL] Connecting to: %s\n", millis(), cred.ssid.c_str());
  WiFi.mode(WIFI_STA);
  WiFi.begin(cred.ssid.c_str(), cred.password.c_str());

  // Show the SSID on-screen so the user knows which network we're attempting
  char connBuf[128];
  snprintf(connBuf, sizeof(connBuf), "Connecting to %s...", cred.ssid.c_str());
  renderStatus(connBuf);

  state = RemoteSleepState::CONNECTING_WIFI;
  stateStartTime = millis();
}

bool RemoteSleepActivity::checkWifiConnection() { return WiFi.status() == WL_CONNECTED; }

bool RemoteSleepActivity::fetchAndSaveImage() {
  renderStatus("Fetching image...");
  Serial.printf("[%lu] [RSL] Fetching image from: %s\n", millis(), SETTINGS.remoteSleepServerUrl);

  HTTPClient http;
  http.begin(SETTINGS.remoteSleepServerUrl);
  http.setTimeout(30000);
  http.setConnectTimeout(10000);

  int httpCode = http.GET();

  if (httpCode != HTTP_CODE_OK) {
    Serial.printf("[%lu] [RSL] HTTP error: %d\n", millis(), httpCode);
    char errBuf[64];
    snprintf(errBuf, sizeof(errBuf), "HTTP error: %d", httpCode);
    handleError(errBuf);
    http.end();
    return false;
  }

  int contentLength = http.getSize();
  Serial.printf("[%lu] [RSL] Content length: %d bytes\n", millis(), contentLength);

  // Open file for writing using SdMan
  FsFile file;
  if (!SdMan.openFileForWrite("RSL", "/sleep.bmp", file)) {
    Serial.printf("[%lu] [RSL] Failed to open /sleep.bmp for writing\n", millis());
    char errBuf[96];
    snprintf(errBuf, sizeof(errBuf), "Failed to write /sleep.bmp");
    handleError(errBuf);
    http.end();
    return false;
  }

  // Stream response to file
  WiFiClient* stream = http.getStreamPtr();
  uint8_t buffer[512];
  int totalWritten = 0;

  while (http.connected() && (contentLength > 0 || contentLength == -1)) {
    size_t available = stream->available();
    if (available) {
      size_t toRead = min(available, sizeof(buffer));
      size_t bytesRead = stream->readBytes(buffer, toRead);

      if (bytesRead > 0) {
        file.write(buffer, bytesRead);
        totalWritten += bytesRead;

        if (contentLength > 0) {
          contentLength -= bytesRead;
        }
      }
    } else {
      delay(10);
    }

    // Check for timeout
    if (millis() - stateStartTime > HTTP_TIMEOUT_MS) {
      Serial.printf("[%lu] [RSL] HTTP timeout during download\n", millis());
      char errBuf[96];
      snprintf(errBuf, sizeof(errBuf), "HTTP timeout during download");
      file.close();
      http.end();
      handleError(errBuf);
      return false;
    }

    // Break if we've received everything
    if (contentLength == 0) {
      break;
    }
  }

  file.close();
  http.end();

  Serial.printf("[%lu] [RSL] Saved %d bytes to /sleep.bmp\n", millis(), totalWritten);
  // Let the activity loop show the success message/UI
  return totalWritten > 0;
}

void RemoteSleepActivity::handleError(const char* message) {
  Serial.printf("[%lu] [RSL] Error: %s\n", millis(), message);
  // Save and display the error message to the user so they know what happened
  errorMessage = message;
  renderStatus(message);
  state = RemoteSleepState::ERROR;
  stateStartTime = millis();
}

void RemoteSleepActivity::renderStatus(const char* status) {
  Serial.printf("[%lu] [RSL] Status: %s\n", millis(), status);
  renderer.clearScreen();
  renderer.drawCenteredText(UI_12_FONT_ID, renderer.getScreenHeight() / 2, status, true, EpdFontFamily::BOLD);
  renderer.displayBuffer();
}

void RemoteSleepActivity::loop() {
  switch (state) {
    case RemoteSleepState::INIT:
      // Should not reach here - onEnter handles init
      break;

    case RemoteSleepState::CONNECTING_WIFI:
      if (checkWifiConnection()) {
        Serial.printf("[%lu] [RSL] WiFi connected, IP: %s\n", millis(), WiFi.localIP().toString().c_str());
        char ipBuf[64];
        snprintf(ipBuf, sizeof(ipBuf), "WiFi connected: %s", WiFi.localIP().toString().c_str());
        renderStatus(ipBuf);

        // Sync time via NTP
        configTime(0, 0, "pool.ntp.org", "time.nist.gov");
        struct tm timeinfo;
        if (getLocalTime(&timeinfo, 5000)) {
          Serial.printf("[%lu] [RSL] NTP time synced\n", millis());
          renderStatus("Time synced");
        }

        renderStatus("Fetching...");
        state = RemoteSleepState::FETCHING_IMAGE;
        stateStartTime = millis();
      } else if (millis() - stateStartTime > WIFI_TIMEOUT_MS) {
        handleError("WiFi timeout");
      }
      break;

    case RemoteSleepState::FETCHING_IMAGE:
      if (fetchAndSaveImage()) {
        Serial.printf("[%lu] [RSL] Image saved successfully\n", millis());
        renderStatus("Image saved!");
        // Save fetch timestamp
        time_t now;
        time(&now);
        if (now > 1700000000) {  // Sanity check - after Nov 2023
          APP_STATE.lastRemoteSleepFetch = now;
          APP_STATE.saveToFile();
          Serial.printf("[%lu] [RSL] Saved fetch timestamp: %lu\n", millis(), (unsigned long)now);
          char tsBuf[64];
          snprintf(tsBuf, sizeof(tsBuf), "Saved fetch timestamp: %lu", (unsigned long)now);
          renderStatus(tsBuf);
        }
        state = RemoteSleepState::RENDERING;
      } else {
        // Check if we have a cached image
        if (SdMan.exists("/sleep.bmp")) {
            Serial.printf("[%lu] [RSL] Fetch failed, using cached image\n", millis());
            renderStatus("Using cached image");
          state = RemoteSleepState::RENDERING;
        } else {
          handleError("Fetch failed");
        }
      }
      break;

    case RemoteSleepState::RENDERING:
      Serial.printf("[%lu] [RSL] Rendering complete, entering deep sleep\n", millis());
      renderStatus("Rendering complete, entering deep sleep");
      enterRemoteSleepDeepSleep(SETTINGS.remoteSleepRefreshHours);
      // Never reaches here - device enters deep sleep
      break;

    case RemoteSleepState::ERROR:
      // Wait 3 seconds showing error, then sleep anyway (use cached image if available)
      if (millis() - stateStartTime > 3000) {
        if (SdMan.exists("/sleep.bmp")) {
          state = RemoteSleepState::RENDERING;
        } else {
          // No cached image - just sleep with default screen and try again later
          enterRemoteSleepDeepSleep(SETTINGS.remoteSleepRefreshHours);
        }
      }
      break;
  }
}
