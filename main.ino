#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <ESPmDNS.h>
#include <ArduinoJson.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <ESP32Servo.h>
#include <time.h>
#include "secrets.h"
#include "discord_logger.h"

// ================= USER SETTINGS =================
const char* ssid = WIFI_SSID;
const char* password = WIFI_PASS;
const String apiKey = GEMINI_API_KEY;

// Timezone offset in seconds (Egypt Standard Time = UTC+2 = 7200s)
const long gmtOffset_sec = 7200;
const int daylightOffset_sec = 0;

// Set to true if your relay turns ON when signal is LOW (standard 12VDC-SL-C optocoupler board)
const bool RELAY_ACTIVE_LOW = true;
// =================================================

#define BUTTON_PIN 4
#define LED_PIN 2
#define BUZZER_PIN 18
#define SERVO_PIN 13

// 4-Channel Relay Pins (IN1 to IN4)
#define RELAY1_PIN 26  // IN1 -> Fan
#define RELAY2_PIN 27  // IN2 -> Lamp
#define RELAY3_PIN 14  // IN3 -> Heater
#define RELAY4_PIN 33  // IN4 -> Charger

LiquidCrystal_I2C lcd(0x27, 16, 2);
WebServer server(80);
Servo botServo;

// Custom 5x8 LCD Pixel Icons (Moods)
byte faceHappy[8] = {
  0b00000, 0b01010, 0b01010, 0b00000,
  0b10001, 0b01110, 0b00000, 0b00000
};
byte faceThink[8] = {
  0b00000, 0b01010, 0b00000, 0b00100,
  0b01010, 0b00100, 0b00000, 0b00000
};
byte faceAngry[8] = {
  0b10001, 0b01010, 0b00000, 0b01110,
  0b10001, 0b00000, 0b00000, 0b00000
};
byte faceLove[8] = {
  0b01010, 0b11111, 0b11111, 0b01110,
  0b00100, 0b10001, 0b01110, 0b00000
};

int currentMood = 0;

// Scrolling LCD State
String lcdLine1 = "";
String lcdScrollText = "";
int scrollPos = 0;
unsigned long lastScrollTime = 0;

// Timer & Alarm State
bool timerActive = false;
unsigned long timerEndMillis = 0;

// Button State (Short Tap vs. 1.5s Long Press)
volatile bool hardwareButtonPressed = false;
bool btnWasDown = false;
unsigned long btnDownTime = 0;
bool longPressHandled = false;

// Rolling Conversation Memory (8 messages = 4 turns)
const int MAX_HISTORY = 8;
struct ChatTurn {
  String role;
  String text;
};
ChatTurn chatHistory[MAX_HISTORY];
int historyCount = 0;

const char index_html[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html>
<head>
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>ESP32 Voice Bot</title>
  <style>
    body { font-family: sans-serif; background: #121212; color: #fff; text-align: center; padding: 15px; margin: 0; }
    #chat { max-width: 500px; margin: 15px auto; text-align: left; background: #1e1e1e; padding: 15px; border-radius: 10px; height: 280px; overflow-y: auto; }
    .user { color: #4fc3f7; margin: 8px 0; }
    .bot { color: #81c784; margin: 8px 0; }
    .controls { display: flex; justify-content: center; gap: 8px; flex-wrap: wrap; }
    button { background: #00e676; color: #000; border: none; padding: 12px 18px; font-size: 15px; font-weight: bold; border-radius: 50px; cursor: pointer; }
    button.secondary { background: #333; color: #fff; }
    button.active-mode { background: #29b6f6; color: #000; }
    #textForm { max-width: 500px; margin: 10px auto; display: flex; gap: 8px; }
    #textInput { flex: 1; padding: 12px; border-radius: 25px; border: 1px solid #444; background: #1e1e1e; color: #fff; font-size: 16px; }
    #status { color: #aaa; margin-top: 8px; font-size: 14px; }
  </style>
</head>
<body>
  <h2>ESP32 AI Assistant</h2>
  <div class="controls">
    <button id="talkBtn" onclick="unlockAndListen()">Talk</button>
    <button id="loopBtn" class="secondary" onclick="toggleLoop()">Loop: OFF</button>
    <button id="ttsBtn" class="secondary" onclick="toggleTTS()">Voice: ON</button>
    <button class="secondary" onclick="clearMemory()">Clear</button>
  </div>
  <div id="status">Ready</div>
  <div id="chat"></div>

  <form id="textForm" onsubmit="sendTyped(event)">
    <input id="textInput" type="text" placeholder="Or type a message..." autocomplete="off">
    <button type="submit">Send</button>
  </form>

  <script>
    const chat = document.getElementById('chat');
    const status = document.getElementById('status');
    const ttsBtn = document.getElementById('ttsBtn');
    const loopBtn = document.getElementById('loopBtn');

    const SpeechRecognition = window.SpeechRecognition || window.webkitSpeechRecognition;
    const recognition = SpeechRecognition ? new SpeechRecognition() : null;
    if (recognition) recognition.lang = 'en-US';

    let ttsEnabled = true;
    let loopEnabled = false;
    let isListening = false;
    let selectedVoice = null;

    function loadVoices() {
      const voices = window.speechSynthesis.getVoices();
      if (voices.length > 0) {
        selectedVoice = voices.find(v => v.lang.startsWith('en') && v.name.includes('Google'))
                     || voices.find(v => v.lang.startsWith('en'))
                     || voices[0];
      }
    }
    loadVoices();
    window.speechSynthesis.onvoiceschanged = loadVoices;

    function toggleLoop() {
      loopEnabled = !loopEnabled;
      loopBtn.innerText = loopEnabled ? "Loop: ON" : "Loop: OFF";
      loopBtn.className = loopEnabled ? "active-mode" : "secondary";
      if (loopEnabled) unlockAndListen();
    }

    function toggleTTS() {
      ttsEnabled = !ttsEnabled;
      ttsBtn.innerText = ttsEnabled ? "Voice: ON" : "Voice: OFF";
      if (!ttsEnabled) window.speechSynthesis.cancel();
      else speak("Voice enabled", false);
    }

    async function clearMemory() {
      await fetch('/clear');
      chat.innerHTML = '';
      status.innerText = "Memory Cleared!";
    }

    function appendMsg(sender, text, cls) {
      chat.innerHTML += `<div class="${cls}"><b>${sender}:</b> ${text}</div>`;
      chat.scrollTop = chat.scrollHeight;
    }

    function speak(text, autoListenAfter) {
      if (!ttsEnabled || !('speechSynthesis' in window)) {
        if (autoListenAfter && loopEnabled) setTimeout(startListening, 400);
        return;
      }
      window.speechSynthesis.cancel();
      const cleanText = text.replace(/[*#_`]/g, '');
      const utterance = new SpeechSynthesisUtterance(cleanText);
      if (selectedVoice) utterance.voice = selectedVoice;
      utterance.onend = () => {
        if (autoListenAfter && loopEnabled) startListening();
      };
      window.speechSynthesis.speak(utterance);
    }

    async function sendMessage(userText) {
      if (!userText.trim()) return;
      appendMsg("You", userText, "user");
      status.innerText = "ESP32 is thinking...";

      const lower = userText.toLowerCase();
      const stopLoop = lower.includes("stop listening") || lower === "stop" || lower.includes("goodbye");
      if (stopLoop && loopEnabled) {
        loopEnabled = false;
        loopBtn.innerText = "Loop: OFF";
        loopBtn.className = "secondary";
      }

      try {
        const res = await fetch('/ask?msg=' + encodeURIComponent(userText));
        const reply = await res.text();
        appendMsg("Bot", reply, "bot");
        status.innerText = "Ready";
        speak(reply, !stopLoop);
      } catch (e) {
        status.innerText = "Error reaching ESP32";
      }
    }

    function unlockAndListen() {
      if ('speechSynthesis' in window) {
        window.speechSynthesis.speak(new SpeechSynthesisUtterance(''));
      }
      startListening();
    }

    function startListening() {
      if (!recognition || isListening) return;
      status.innerText = "Listening...";
      try {
        recognition.start();
        isListening = true;
      } catch (e) {}
    }

    function sendTyped(e) {
      e.preventDefault();
      const input = document.getElementById('textInput');
      const text = input.value;
      input.value = '';
      sendMessage(text);
    }

    if (recognition) {
      recognition.onresult = (event) => {
        isListening = false;
        const userText = event.results[0][0].transcript;
        sendMessage(userText);
      };
      recognition.onerror = (e) => {
        isListening = false;
        status.innerText = "Mic: " + e.error;
      };
      recognition.onend = () => { isListening = false; };
    }

    setInterval(async () => {
      try {
        const res = await fetch('/btn');
        const state = await res.text();
        if (state === "1") startListening();
      } catch (e) {}
    }, 400);
  </script>
</body>
</html>
)rawliteral";

void setRelayChannel(int ch, bool on) {
  int pin = -1;
  if (ch == 1) pin = RELAY1_PIN;
  else if (ch == 2) pin = RELAY2_PIN;
  else if (ch == 3) pin = RELAY3_PIN;
  else if (ch == 4) pin = RELAY4_PIN;
  if (pin == -1) return;

  if (RELAY_ACTIVE_LOW) {
    digitalWrite(pin, on ? LOW : HIGH);
  } else {
    digitalWrite(pin, on ? HIGH : LOW);
  }
}

void setAllRelays(bool on) {
  for (int i = 1; i <= 4; i++) setRelayChannel(i, on);
}

// Direct square-wave buzzer driver (~2 kHz) — avoids ESP32Servo PWM timer conflicts
void playAlarmBeep(int beeps = 4) {
  for (int b = 0; b < beeps; b++) {
    digitalWrite(BUZZER_PIN, HIGH);
    delay(200);
    digitalWrite(BUZZER_PIN, LOW);
    delay(150);
  }
}

void servoWave() {
  for (int i = 0; i < 2; i++) {
    botServo.write(40);
    delay(250);
    botServo.write(140);
    delay(250);
  }
  botServo.write(90);
}

void servoShakeNo() {
  for (int i = 0; i < 3; i++) {
    botServo.write(60);
    delay(160);
    botServo.write(120);
    delay(160);
  }
  botServo.write(90);
}

void setLCD(String topText, String bottomText, int mood = -1) {
  if (mood >= 0 && mood <= 3) currentMood = mood;
  lcdLine1 = topText.substring(0, 14);
  lcdScrollText = bottomText;
  scrollPos = 0;
  lastScrollTime = millis();

  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print(lcdLine1);
  lcd.setCursor(15, 0);
  lcd.write(byte(currentMood));

  lcd.setCursor(0, 1);
  lcd.print(lcdScrollText.substring(0, 16));
}

void updateLCDScroll() {
  if (lcdScrollText.length() <= 16) return;
  if (millis() - lastScrollTime >= 350) {
    lastScrollTime = millis();
    String padded = lcdScrollText + "    ";
    String windowText = "";
    for (int i = 0; i < 16; i++) {
      windowText += padded[(scrollPos + i) % padded.length()];
    }
    lcd.setCursor(0, 1);
    lcd.print(windowText);
    scrollPos = (scrollPos + 1) % padded.length();
  }
}

String getFormattedTime() {
  struct tm timeinfo;
  if (!getLocalTime(&timeinfo, 100)) return "Time unavailable";
  char timeStr[64];
  strftime(timeStr, sizeof(timeStr), "%A, %B %d, %Y at %I:%M %p", &timeinfo);
  return String(timeStr);
}

void addTurn(String role, String text) {
  if (historyCount < MAX_HISTORY) {
    chatHistory[historyCount].role = role;
    chatHistory[historyCount].text = text;
    historyCount++;
  } else {
    for (int i = 0; i < MAX_HISTORY - 1; i++) {
      chatHistory[i] = chatHistory[i + 1];
    }
    chatHistory[MAX_HISTORY - 1].role = role;
    chatHistory[MAX_HISTORY - 1].text = text;
  }
}

String askGemini(String prompt) {
  if (WiFi.status() != WL_CONNECTED) {
    WiFi.reconnect();
    delay(1000);
  }

  WiFiClientSecure client;
  client.setInsecure();
  client.setHandshakeTimeout(15);

  HTTPClient https;
  https.setTimeout(15000);

  String url = "https://generativelanguage.googleapis.com/v1beta/models/gemini-3.5-flash-lite:generateContent";

  if (https.begin(client, url)) {
    https.addHeader("Content-Type", "application/json");
    https.addHeader("x-goog-api-key", apiKey);

    JsonDocument doc;
    String currentTime = getFormattedTime();

    JsonObject sysInst = doc["systemInstruction"].to<JsonObject>();
    JsonArray sysParts = sysInst["parts"].to<JsonArray>();
    sysParts.add<JsonObject>()["text"] =
      "You are a smart AI companion for a smart home system running on an ESP32 microcontroller. "
      "Reply in 1 or 2 short, conversational sentences suitable for text-to-speech. "
      "Current local date and time: " + currentTime + ". "
      "Hardware & Emotion Tags (append at the end of your reply, never speak them aloud): "
      "- [LED_ON], [LED_OFF], or [LED_BLINK] for the onboard indicator LED only. ( night light) "
      "- Relay channels: [RELAY1_ON]/[RELAY1_OFF] controls the fan (IN1), "
      "[RELAY2_ON]/[RELAY2_OFF] controls the lamp(room light) (IN2), "
      "[RELAY3_ON]/[RELAY3_OFF] controls the heater (IN3), "
      "[RELAY4_ON]/[RELAY4_OFF] controls the charger (IN4), "
      "and [ALL_RELAYS_ON]/[ALL_RELAYS_OFF] controls all relay devices. "
      "- [SERVO_WAVE] to wave, [SERVO_NO] to shake no, or [SERVO_ANGLE:X] (0-180) to move. "
      "- [TIMER:SECONDS] when asked to set a timer/alarm (e.g. 2 min = [TIMER:120]), or [BEEP] for an alert. "
      "- Always end with one mood tag: [MOOD_HAPPY], [MOOD_ANGRY], or [MOOD_LOVE]. "
      "STRICT RULE: NEVER output [LED_...], [RELAY...], [SERVO_...], or [TIMER:...] tags unless the user explicitly commands you to control that hardware.";

    // Pack saved history + current prompt (only commit to history after success)
    JsonArray contents = doc["contents"].to<JsonArray>();
    for (int i = 0; i < historyCount; i++) {
      JsonObject msgObj = contents.add<JsonObject>();
      msgObj["role"] = chatHistory[i].role;
      JsonArray parts = msgObj["parts"].to<JsonArray>();
      parts.add<JsonObject>()["text"] = chatHistory[i].text;
    }
    JsonObject newMsg = contents.add<JsonObject>();
    newMsg["role"] = "user";
    newMsg["parts"].to<JsonArray>().add<JsonObject>()["text"] = prompt;

    String requestBody;
    serializeJson(doc, requestBody);

    int httpCode = https.POST(requestBody);
    Serial.println("HTTP Code: " + String(httpCode));

    if (httpCode == 200) {
      String response = https.getString();
      JsonDocument responseDoc;
      if (!deserializeJson(responseDoc, response)) {
        const char* replyText = responseDoc["candidates"][0]["content"]["parts"][0]["text"];
        https.end();
        if (replyText) {
          String replyStr = String(replyText);

          // 1. LED Controls (GPIO 2)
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
              delay(180);
            }
          }

          // 2. 4-Channel Relay Controls (IN1 - IN4)
          for (int ch = 1; ch <= 4; ch++) {
            String onTag = "[RELAY" + String(ch) + "_ON]";
            String offTag = "[RELAY" + String(ch) + "_OFF]";
            if (replyStr.indexOf(onTag) != -1) {
              setRelayChannel(ch, true);
              replyStr.replace(onTag, "");
            }
            if (replyStr.indexOf(offTag) != -1) {
              setRelayChannel(ch, false);
              replyStr.replace(offTag, "");
            }
          }
          if (replyStr.indexOf("[ALL_RELAYS_ON]") != -1) {
            setAllRelays(true);
            replyStr.replace("[ALL_RELAYS_ON]", "");
          }
          if (replyStr.indexOf("[ALL_RELAYS_OFF]") != -1) {
            setAllRelays(false);
            replyStr.replace("[ALL_RELAYS_OFF]", "");
          }

          // 3. Servo Controls (GPIO 13)
          if (replyStr.indexOf("[SERVO_WAVE]") != -1) {
            replyStr.replace("[SERVO_WAVE]", "");
            servoWave();
          } else if (replyStr.indexOf("[SERVO_NO]") != -1) {
            replyStr.replace("[SERVO_NO]", "");
            servoShakeNo();
          }
          int angleIdx = replyStr.indexOf("[SERVO_ANGLE:");
          if (angleIdx != -1) {
            int endIdx = replyStr.indexOf("]", angleIdx);
            if (endIdx != -1) {
              int angle = replyStr.substring(angleIdx + 13, endIdx).toInt();
              angle = constrain(angle, 0, 180);
              botServo.write(angle);
              replyStr.remove(angleIdx, (endIdx - angleIdx) + 1);
            }
          }

          // 4. Buzzer & Countdown Timer Controls (GPIO 25)
          if (replyStr.indexOf("[BEEP]") != -1) {
            replyStr.replace("[BEEP]", "");
            playAlarmBeep(2);
          }
          int timerIdx = replyStr.indexOf("[TIMER:");
          if (timerIdx != -1) {
            int endIdx = replyStr.indexOf("]", timerIdx);
            if (endIdx != -1) {
              long seconds = replyStr.substring(timerIdx + 7, endIdx).toInt();
              if (seconds > 0) {
                timerActive = true;
                timerEndMillis = millis() + (seconds * 1000UL);
              }
              replyStr.remove(timerIdx, (endIdx - timerIdx) + 1);
            }
          }

          // 5. Mood Tags
          if (replyStr.indexOf("[MOOD_ANGRY]") != -1) {
            currentMood = 2;
            replyStr.replace("[MOOD_ANGRY]", "");
          } else if (replyStr.indexOf("[MOOD_LOVE]") != -1) {
            currentMood = 3;
            replyStr.replace("[MOOD_LOVE]", "");
          } else {
            currentMood = 0;
            replyStr.replace("[MOOD_HAPPY]", "");
          }

          replyStr.trim();

          addTurn("user", prompt);
          addTurn("model", replyStr);
          return replyStr;
        }
      }
    } else if (httpCode > 0) {
      Serial.println("API Error Body: " + https.getString());
    } else {
      Serial.println("TLS/HTTP Error: " + https.errorToString(httpCode));
    }
    https.end();
  }
  return "Sorry, I could not connect to the AI.";
}

void setup() {
  Serial.begin(115200);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  pinMode(LED_PIN, OUTPUT);
  pinMode(BUZZER_PIN, OUTPUT);

  pinMode(RELAY1_PIN, OUTPUT);
  pinMode(RELAY2_PIN, OUTPUT);
  pinMode(RELAY3_PIN, OUTPUT);
  pinMode(RELAY4_PIN, OUTPUT);

  digitalWrite(LED_PIN, LOW);
  digitalWrite(BUZZER_PIN, LOW);
  setAllRelays(false);

  botServo.attach(SERVO_PIN);
  botServo.write(90);

  lcd.init();
  lcd.backlight();
  lcd.createChar(0, faceHappy);
  lcd.createChar(1, faceThink);
  lcd.createChar(2, faceAngry);
  lcd.createChar(3, faceLove);

  setLCD("Connecting WiFi", "Please wait...", 1);

  WiFi.setSleep(false);
  WiFi.begin(ssid, password);
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }

  configTime(gmtOffset_sec, daylightOffset_sec, "pool.ntp.org", "time.nist.gov");
  MDNS.begin("esp32bot");

  String ip = WiFi.localIP().toString();
  Serial.println("\nConnected! Open http://" + ip);
  setLCD("Bot Ready!", ip + " (esp32bot.local)", 0);

  server.on("/", []() {
    server.send(200, "text/html", index_html);
  });

  server.on("/ask", []() {
    if (server.hasArg("msg")) {
      String msg = server.arg("msg");
      setLCD("You:", msg, 0);
      delay(400);
      setLCD("Thinking...", "Asking Gemini...", 1);

      String reply = askGemini(msg);
      sendDiscordLog(msg, reply);
      setLCD("Bot:", reply, currentMood);
      server.send(200, "text/plain", reply);
      setLCD("Bot:", reply, currentMood);
      server.send(200, "text/plain", reply);
    } else {
      server.send(400, "text/plain", "Missing msg");
    }
  });

  server.on("/btn", []() {
    if (hardwareButtonPressed) {
      hardwareButtonPressed = false;
      server.send(200, "text/plain", "1");
    } else {
      server.send(200, "text/plain", "0");
    }
  });

  server.on("/clear", []() {
    historyCount = 0;
    setLCD("Memory Wiped!", "Ready for new chat", 0);
    server.send(200, "text/plain", "Cleared");
  });

  server.begin();
}

void loop() {
  server.handleClient();
  updateLCDScroll();

  if (timerActive && (long)(millis() - timerEndMillis) >= 0) {
    timerActive = false;
    setLCD("TIME IS UP!", "Alarm triggered!", 2);
    playAlarmBeep(6);
  }

  bool btnDown = (digitalRead(BUTTON_PIN) == LOW);

  if (btnDown && !btnWasDown) {
    btnWasDown = true;
    btnDownTime = millis();
    longPressHandled = false;
  } else if (btnDown && btnWasDown && !longPressHandled) {
    if (millis() - btnDownTime >= 1500) {
      longPressHandled = true;
      historyCount = 0;
      setLCD("Memory Cleared!", "Hold detected", 0);
    }
  } else if (!btnDown && btnWasDown) {
    btnWasDown = false;
    if (!longPressHandled && (millis() - btnDownTime > 50)) {
      hardwareButtonPressed = true;
      setLCD("Listening...", "Speak into phone", 1);
    }
  }
}
