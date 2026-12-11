#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include "secrets.h"

// ================= USER SETTINGS =================
const char* ssid = WIFI_SSID;
const char* password = WIFI_PASS;
const String apiKey = GEMINI_API_KEY;
// =================================================

#define BUTTON_PIN 4
#define LED_PIN 2
// Set LCD address to 0x27 (or 0x3F if 0x27 doesn't show text)
LiquidCrystal_I2C lcd(0x27, 16, 2);
WebServer server(80);

volatile bool hardwareButtonPressed = false;
unsigned long lastDebounceTime = 0;

// HTML + JavaScript Webpage hosted on the ESP32
const char index_html[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html>
<head>
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>ESP32 Voice Bot</title>
  <style>
    body { font-family: sans-serif; background: #121212; color: #fff; text-align: center; padding: 20px; }
    #chat { max-width: 500px; margin: 20px auto; text-align: left; background: #1e1e1e; padding: 15px; border-radius: 10px; height: 300px; overflow-y: auto; }
    .user { color: #4fc3f7; margin: 8px 0; }
    .bot { color: #81c784; margin: 8px 0; }
    button { background: #00e676; color: #000; border: none; padding: 15px 30px; font-size: 18px; font-weight: bold; border-radius: 50px; cursor: pointer; }
    button:active { background: #00c853; }
    #status { color: #aaa; margin-top: 10px; font-size: 14px; }
  </style>
</head>
<body>
  <h2>ESP32 AI Assistant</h2>
  <button id="talkBtn" onclick="startListening()">Tap or Press Button to Talk</button>
  <div id="status">Ready</div>
  <div id="chat"></div>

  <script>
    const chat = document.getElementById('chat');
    const status = document.getElementById('status');
    const SpeechRecognition = window.SpeechRecognition || window.webkitSpeechRecognition;
    const recognition = new SpeechRecognition();
    recognition.lang = 'en-US';

    function appendMsg(sender, text, cls) {
      chat.innerHTML += `<div class="${cls}"><b>${sender}:</b> ${text}</div>`;
      chat.scrollTop = chat.scrollHeight;
    }

    function speak(text) {
      window.speechSynthesis.cancel();
      const utterance = new SpeechSynthesisUtterance(text);
      window.speechSynthesis.speak(utterance);
    }

    function startListening() {
      status.innerText = "Listening...";
      recognition.start();
    }

    recognition.onresult = async (event) => {
      const userText = event.results[0][0].transcript;
      appendMsg("You", userText, "user");
      status.innerText = "ESP32 is thinking...";

      try {
        const res = await fetch('/ask?msg=' + encodeURIComponent(userText));
        const reply = await res.text();
        appendMsg("Bot", reply, "bot");
        status.innerText = "Ready";
        speak(reply);
      } catch (e) {
        status.innerText = "Error reaching ESP32";
      }
    };

    recognition.onerror = (e) => { status.innerText = "Mic error: " + e.error; };

    // Poll ESP32 every 400ms to check if the physical push button was pressed
    setInterval(async () => {
      try {
        const res = await fetch('/btn');
        const state = await res.text();
        if (state === "1") {
          startListening();
        }
      } catch (e) {}
    }, 400);
  </script>
</body>
</html>
)rawliteral";

void lcdPrint(String line1, String line2 = "") {
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print(line1.substring(0, 16));
  lcd.setCursor(0, 1);
  lcd.print(line2.substring(0, 16));
}
// Store up to 8 messages (4 user + 4 bot turns) to protect ESP32 heap RAM
const int MAX_HISTORY = 8;
struct ChatTurn {
  String role;  // "user" or "model"
  String text;
};
ChatTurn chatHistory[MAX_HISTORY];
int historyCount = 0;

void addTurn(String role, String text) {
  if (historyCount < MAX_HISTORY) {
    chatHistory[historyCount].role = role;
    chatHistory[historyCount].text = text;
    historyCount++;
  } else {
    // Shift older messages out to make room for the newest one
    for (int i = 0; i < MAX_HISTORY - 1; i++) {
      chatHistory[i] = chatHistory[i + 1];
    }
    chatHistory[MAX_HISTORY - 1].role = role;
    chatHistory[MAX_HISTORY - 1].text = text;
  }
}
String askGemini(String prompt) {
  // Save the user's new message to history first
  addTurn("user", prompt);

  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient https;

  String url = "https://generativelanguage.googleapis.com/v1beta/models/gemini-3.5-flash-lite:generateContent";

  if (https.begin(client, url)) {
    https.addHeader("Content-Type", "application/json");
    https.addHeader("x-goog-api-key", apiKey);

    JsonDocument doc;

    // Set persistent persona/length rules via systemInstruction
    JsonObject sysInst = doc["systemInstruction"].to<JsonObject>();
    JsonArray sysParts = sysInst["parts"].to<JsonArray>();
    // 1. Update your systemInstruction text inside askGemini():
    sysParts.add<JsonObject>()["text"] =
      "Reply in 1 or 2 short, conversational sentences suitable for text-to-speech. "
      "You also control an LED connected to the ESP32. "
      "If the user asks to turn the light/LED on, end your reply with [LED_ON]. "
      "If they ask to turn it off, end your reply with [LED_OFF]. "
      "If they ask to blink or flash it, end your reply with [LED_BLINK]. "
      "Only include a tag when the user asks to change the light.";

    // Pack the entire saved conversation history into "contents"
    JsonArray contents = doc["contents"].to<JsonArray>();
    for (int i = 0; i < historyCount; i++) {
      JsonObject msgObj = contents.add<JsonObject>();
      msgObj["role"] = chatHistory[i].role;
      JsonArray parts = msgObj["parts"].to<JsonArray>();
      parts.add<JsonObject>()["text"] = chatHistory[i].text;
    }

    String requestBody;
    serializeJson(doc, requestBody);

    int httpCode = https.POST(requestBody);
    if (httpCode > 0) {
      String response = https.getString();
      JsonDocument responseDoc;
      if (!deserializeJson(responseDoc, response)) {
        const char* replyText = responseDoc["candidates"][0]["content"]["parts"][0]["text"];
        https.end();
        if (replyText) {
          String replyStr = String(replyText);
          addTurn("model", replyStr);

          // Check for hardware action tags, execute them, and remove the tag from spoken text
          if (replyStr.indexOf("[LED_ON]") != -1) {
            digitalWrite(LED_PIN, HIGH);
            replyStr.replace("[LED_ON]", "");
          } else if (replyStr.indexOf("[LED_OFF]") != -1) {
            digitalWrite(LED_PIN, LOW);
            replyStr.replace("[LED_OFF]", "");
          } else if (replyStr.indexOf("[LED_BLINK]") != -1) {
            replyStr.replace("[LED_BLINK]", "");
            for (int i = 0; i < 6; i++) {
              digitalWrite(LED_PIN, !digitalRead(LED_PIN));
              delay(200);
            }
          }

          replyStr.trim();
          return replyStr;
        }
      }
    }
    https.end();
  }
  return "Sorry, I could not connect to the AI.";
}
void setup() {
  Serial.begin(115200);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);

  lcd.init();
  lcd.backlight();
  lcdPrint("Connecting WiFi", "Please wait...");

  WiFi.begin(ssid, password);
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }

  String ip = WiFi.localIP().toString();
  Serial.println("\nConnected! Open http://" + ip);
  lcdPrint("Bot Ready! IP:", ip);

  // Route 1: Serve the phone web interface
  server.on("/", []() {
    server.send(200, "text/html", index_html);
  });

  // Route 2: Handle chat prompt from phone
  server.on("/ask", []() {
    if (server.hasArg("msg")) {
      String msg = server.arg("msg");
      lcdPrint("You:", msg);
      delay(800);
      lcdPrint("Thinking...", "");

      String reply = askGemini(msg);
      lcdPrint("Bot:", reply);
      server.send(200, "text/plain", reply);
    } else {
      server.send(400, "text/plain", "Missing msg");
    }
  });

  // Route 3: Check physical button press
  server.on("/btn", []() {
    if (hardwareButtonPressed) {
      hardwareButtonPressed = false;
      server.send(200, "text/plain", "1");
    } else {
      server.send(200, "text/plain", "0");
    }
  });

  server.begin();
}

void loop() {
  server.handleClient();

  // Check physical push button (active LOW)
  if (digitalRead(BUTTON_PIN) == LOW && (millis() - lastDebounceTime > 500)) {
    lastDebounceTime = millis();
    hardwareButtonPressed = true;
    lcdPrint("Listening...", "Speak into phone");
  }
}
