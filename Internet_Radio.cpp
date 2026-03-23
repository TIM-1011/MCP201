#include <WiFi.h>               // Include WiFi library for ESP32's WiFi functionality
#include <VS1053.h>             // Include library to control the VS1053 MP3 decoder
#include <Wire.h>               // Include library for I2C communication
#include <Adafruit_GFX.h>       // Include library for "graphic driver for the display"
#include <Adafruit_SSD1306.h>   // Include library to control SSD1306 Display

#define VS1053_CS 32            // Chip Select for VS1053
#define VS1053_DCS 33           // Data Command Select for VS1053
#define VS1053_DREQ 35          // Data Request pin for VS1053

#define SCREEN_WIDTH 128        // Define for SSD1306 Display
#define SCREEN_HEIGHT 64
#define OLED_RESET -1
#define SCREEN_ADDRESS 0x3C     // Common I2C address; try 0x3D if 0x3C fails

#define BUTTON_PREV 16          // Pin for the 'previous station' button
#define BUTTON_NEXT 17          // Pin for the 'next station' button

#define BUFFER_SIZE 65536       // 64KB (65536)
uint8_t ringBuffer[BUFFER_SIZE];
int head = 0;                   // Where we write new data from WiFi
int tail = 0;                   // Where we read data for the VS1053
bool isBuffering = true;

#define MAX_LINES 8
String screenBuffer[8];
int currentLineCount = 0;

// WiFi settings: replace with your own network credentials
const char* ssid = "LoanThanh";        // Your WiFi network name
const char* password = "LamGiCo@123";  // Your WiFi network password

// Radio station details
const char* stationNames[] = {"Vermont Public", "FFH Lounge", "FFH Summer", "ERT Kosmos"};                                              // Array of station names
const char* stationHosts[] = {"vpr.streamguys1.com", "mp3.ffh.de", "mp3.ffh.de", "radiostreaming.ert.gr"};                              // Host URLs for the stations
const char* stationPaths[] = {"/vpr64.mp3", "/ffhchannels/hqlounge.mp3", "/ffhchannels/hqsummerfeeling.mp3", "/ert-kosmos"};            // Paths to the radio streams
int currentStation = 0;                                                                                                                 // Index of the currently playing station
const int totalStations = sizeof(stationNames) / sizeof(stationNames[0]);                                                               // Calculate the number of available stations

VS1053 player(VS1053_CS, VS1053_DCS, VS1053_DREQ);                         // VS1053 object to control MP3 playback
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);  // SSD1306 object to control display
WiFiClient client;                                                         // WiFi client object to connect to the radio stream

void setup() {
  Serial.begin(115200);  // Start the serial monitor for debugging

  Wire.begin(21, 22);  // Default ESP32 pins (SDA=21, SCL=22)

  if (!display.begin(SSD1306_SWITCHCAPVCC, SCREEN_ADDRESS)) {
    Serial.print(F("SSD1306 allocation failed\n"));
    for (;;)
      ;
  }

  display.setTextWrap(true);
  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);

  delay(2000);                                 // Wait for VS1053 and PAM8403 amplifier to power up

  Serial.print("\n\nESP32 WiFi Radio\n\n");    // Debug message in the serial monitor
  scrollPrint("ESP32 WiFi Radio\n\n");

  SPI.begin();                                 // Initialize SPI communication for VS1053
  player.begin();                              // Start the VS1053 decoder
  player.writeRegister(0x03, 0x6000);          // Set clock multiplier to 3.0x + 1.5x allow (0x6000)
  player.writeRegister(0x07, 0x1e03);          // 0x07 is the address for WRAMADDR,
  player.writeRegister(0x06, 0x0000);          // Disable EarSpeaker, 0x06 is the address for WRAM
  SPI.setFrequency(4000000);                   // Set SPI to a higher speed if supported (standard is often 2MHz-4MHz)

  if (!player.isChipConnected()) {
    Serial.print("VS1053 Not Found!\n\n");
    scrollPrint("VS1053 Not Found!\n\n");
  } else {
    Serial.print("VS1053 Found!\n\n");
    scrollPrint("VS1053 Found!\n\n");
  }

  player.loadDefaultVs1053Patches();          // Load patches for MP3 decoding if needed
  player.switchToMp3Mode();                   // Switch VS1053 to MP3 decoding mode
  player.setVolume(80);                       // Set the volume (range: 0-100)

  Serial.print("Connecting to SSID " + String(ssid) + "\n");
  scrollPrint("Connecting to SSID\n" + String(ssid));
  WiFi.begin(ssid, password);  // Start WiFi connection

  // Disable WiFi power saving mode for a more stable connection
  WiFi.setSleep(false);

  // Attempt to connect to WiFi with retries
  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 20) {
    delay(500);
    Serial.print(".");  // Print dots to indicate connection progress
    scrollAppend(".");
    attempts++;
  }
  scrollPrint("");

  // Check if WiFi connection is successful
  if (WiFi.status() == WL_CONNECTED) {
    Serial.print("WiFi connected\n");
    scrollPrint("WiFi connected");
    Serial.print("IP address: " + WiFi.localIP().toString() + "\n"); // Print the assigned IP address
    scrollPrint("IP address:");
    scrollPrint(WiFi.localIP().toString());
  }

  // Initialize button pins with pull-up resistors
  pinMode(BUTTON_NEXT, INPUT_PULLUP);
  pinMode(BUTTON_PREV, INPUT_PULLUP);

  connectToHost();  // Connect to the radio station stream
}

void loop() {
  if (!client.connected()) {
    connectToHost();
    isBuffering = true;
    return;
  }

  // --- 1. EFFICIENT WIFI DOWNLOAD ---
  // Read in large chunks directly into the ring buffer space
  int available = client.available();
  if (available > 0) {
    // Determine how much space we have until the end of the buffer
    int spaceToEnd = BUFFER_SIZE - head;
    int toRead = min(available, spaceToEnd);
    
    // Check if we would overwrite the tail (buffer full)
    int currentFill = (head - tail + BUFFER_SIZE) % BUFFER_SIZE;
    int maxCanRead = BUFFER_SIZE - currentFill - 1;
    toRead = min(toRead, maxCanRead);

    if (toRead > 0) {
      int bytesRead = client.read(&ringBuffer[head], toRead);
      if (bytesRead > 0) {
        head = (head + bytesRead) % BUFFER_SIZE;
      }
    }
  }

  // --- 2. CALCULATE FILL LEVEL ---
  int currentLevel = (head - tail + BUFFER_SIZE) % BUFFER_SIZE;

  // --- 3. PLAYBACK CONTROL ---
  if (isBuffering) {
    // Wait for 80% fill to survive long network dips
    if (currentLevel > (BUFFER_SIZE * 0.8)) {
      isBuffering = false;
      Serial.print("Buffer Ready");
      scrollPrint("");
      scrollPrint("Buffer ready");
      scrollPrint("");
      scrollPrint("PLAYING...");
    }
  } else {
    // Feed VS1053 in 32-byte chunks (standard SDI requirement)
    while (player.data_request() && currentLevel >= 32) {
      player.playChunk(&ringBuffer[tail], 32);
      tail = (tail + 32) % BUFFER_SIZE;
      currentLevel = (head - tail + BUFFER_SIZE) % BUFFER_SIZE;
    }

    // Check for Underflow
    if (currentLevel < 64) {
      isBuffering = true;
      Serial.print("!! Underflow - Re-buffering...\n");
    }
  }

  // Admin tasks (Buttons, etc.) - Only every 100ms
  static unsigned long lastAdmin = 0;
  if (millis() - lastAdmin > 100) {
    handleButtons();
    lastAdmin = millis();
  }
}

void scrollPrint(String text) {
  // 1. Shift lines up if we are at the limit
  if (currentLineCount >= MAX_LINES) {
    for (int i = 0; i < MAX_LINES - 1; i++) {
      screenBuffer[i] = screenBuffer[i + 1];
    }
    screenBuffer[MAX_LINES - 1] = text;
  } else {
    screenBuffer[currentLineCount] = text;
    currentLineCount++;
  }

  // 2. Redraw only when called (avoid calling this during music playback)
  updateDisplay();
}

void updateDisplay() {
  display.clearDisplay();
  display.setCursor(0, 0);
  for (int i = 0; i < currentLineCount; i++) {
    display.print(screenBuffer[i] + "\n");
  }
  display.display();  // This takes ~40ms, use sparingly!
}

void scrollAppend(String text) {
  if (currentLineCount > 0) {
    // Add the new text (like a dot) to the very last string in our buffer
    screenBuffer[currentLineCount - 1] += text;
  } else {
    // If the buffer is empty, just start a new line
    scrollPrint(text);
    return;
  }
  // Redraw the screen to show the appended text
  display.clearDisplay();
  display.setCursor(0, 0);
  for (int i = 0; i < currentLineCount; i++) {
    display.print(screenBuffer[i] + "\n");
  }
  display.display();
  // Also print to Serial so they stay in sync
  Serial.print(text);
}

void connectToHost() {
  // Connect to the current radio station's server
  Serial.print("\nConnecting to " + String(stationNames[currentStation]) + "\n");
  scrollPrint("");
  scrollPrint("Connecting to");
  scrollPrint(stationNames[currentStation]);
  scrollPrint("");
  delay(1500);

  if (!client.connect(stationHosts[currentStation], 80)) {
    Serial.print("Connection failed\n");  // Display error if connection fails
    scrollPrint("Connection failed");
    delay(3000);
    return;
  }

  // Send HTTP request to the server to get the radio stream
  Serial.print("Requesting stream: " + String(stationHosts[currentStation]) + String(stationPaths[currentStation]) + "\n");
  scrollPrint("Requesting stream: ");
  scrollPrint(stationHosts[currentStation]); scrollPrint(stationPaths[currentStation]);

  client.print(String("GET ") + stationPaths[currentStation] + " HTTP/1.1\r\n" + "Host: " + stationHosts[currentStation] + "\r\n" + "Connection: close\r\n\r\n");

  // Skip the HTTP headers in the response
  while (client.connected()) {
    String line = client.readStringUntil('\n');
    if (line == "\r")
      break;  // End of headers
  }
}

void handleButtons() {
  static bool lastButtonNextState = HIGH;  // Track the previous state of the 'next' button
  static bool lastButtonPrevState = HIGH;  // Track the previous state of the 'previous' button

  bool currentButtonNextState = digitalRead(BUTTON_NEXT);  // Read current state of 'next' button
  bool currentButtonPrevState = digitalRead(BUTTON_PREV);  // Read current state of 'previous' button

  // If 'next' button is pressed (LOW), switch to the next station
  if (lastButtonNextState == HIGH && currentButtonNextState == LOW)
  {
    Serial.print("\n\nNext Station:");
    scrollPrint("NEXT STATION");
    nextStation();
  }

  // If 'previous' button is pressed (LOW), switch to the previous station
  if (lastButtonPrevState == HIGH && currentButtonPrevState == LOW)
  {
    Serial.print("\n\nPrevious Station");
    scrollPrint("PREVIOUS STATION");
    previousStation();
  } 

  lastButtonNextState = currentButtonNextState;  // Update the last state for the 'next' button
  lastButtonPrevState = currentButtonPrevState;  // Update the last state for the 'previous' button
}

void nextStation() {
  currentStation = (currentStation + 1) % totalStations;
  connectToHost();
}

void previousStation() {
  currentStation = (currentStation - 1 + totalStations) % totalStations;
  connectToHost();
}