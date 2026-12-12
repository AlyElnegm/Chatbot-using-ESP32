#ifndef DISCORD_LOGGER_H
#define DISCORD_LOGGER_H

#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include "secrets.h"

inline String escapeJsonString(String input) {
  input.replace("\\", "\\\\");
  input.replace("\"", "\\\"");
  input.replace("\n", "\\n");
  input.replace("\r", "");
  input.replace("\t", " ");
  return input;
}

inline void sendDiscordLog(const String& prompt, const String& reply) {
  if (WiFi.status() != WL_CONNECTED) return;
  if (DISCORD_WEBHOOK_URL == nullptr || DISCORD_WEBHOOK_URL[0] == '\0') return;

  WiFiClientSecure client;
  client.setInsecure();
  client.setHandshakeTimeout(10);

  HTTPClient https;
  https.setTimeout(10000);

  if (https.begin(client, DISCORD_WEBHOOK_URL)) {
    https.addHeader("Content-Type", "application/json");

    String content = "**Command:** " + escapeJsonString(prompt) +
                     "\\n**Reply / Result:** " + escapeJsonString(reply);
    String payload = "{\"content\":\"" + content + "\"}";

    int httpCode = https.POST(payload);
    if (httpCode < 200 || httpCode >= 300) {
      Serial.println("Discord webhook HTTP code: " + String(httpCode));
    }
    https.end();
  }
}

#endif