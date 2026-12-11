// ULTRON V3.5 MULTILINGUAL LIVE INTEGRATED - On-demand OV5640 camera + hands-free audio assistant for ESP32-S3-MINI-1-N8 (no PSRAM)
// ESP32 Arduino 3.x. OV5640 camera: Snap voice command OR physical GPIO41 button.
// Audio: ICS-43434 (GPIO 37/48/47), MAX98357A (GPIO 1/2/3), SD_MODE GPIO36.
// PC: Python Vosk server on Wi-Fi AP SmartGlasses_Debug (PC 192.168.4.2).
#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <ESP_I2S.h>
#include <LittleFS.h>
#include <math.h>
#include "esp_camera.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_system.h"
#include "driver/temperature_sensor.h"
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <ArduinoJson.h>
#include <cstring>
#include <ctype.h>
// The Python/Vosk server remains a separate process on the PC (or future Pi).
// Unified ESP32 dashboard is served on the ESP32 SoftAP at http://192.168.4.1/.


const char *SSID = "SmartGlasses";
const char *PASSWORD = "12345678";
const char *PC_BASE = "http://192.168.4.2:5000";
#define MIC_BCLK 37
#define MIC_WS 48
#define MIC_DATA 47
#define SPK_BCLK 1
#define SPK_WS 2
#define SPK_DATA 3
#define SPK_EN 36
#define MIC_RATE 32000
#define PCM_RATE 16000
#define AUDIO_SHIFT 14
#define MIC_BLOCK_FRAMES 128
#define WAKE_SECONDS 2
#define WAKE_OVERLAP_MS 500 // Preserve final 0.5 sec of prior wake clip across adjacent uploads
// Command mode remains active after "Wake up" until ONE valid command or
// a clearly spoken invalid command. Internally, use 2 s audio clips to stay
// within the ESP32-S3-N8's limited RAM. No two-attempt deadline.
#define COMMAND_SECONDS WAKE_SECONDS
#define COMMAND_POST_PROMPT_FLUSH_MS 320
#define MEMO_SECONDS 5
#define LIVE_SECONDS 4 // 4 s audio segments streamed to PC; no large ESP32 RAM allocation
#define LIVE_TIMEOUT_MS 85000
// Voice memos now live on the PC, NOT in LittleFS.
#define PC_HOST "192.168.4.2"
#define PC_PORT 5000
#define SERVER_TIMEOUT_MS 9000
// Speaker safety: software attenuation and conservative transient limiting.
// Brownout may still occur if the 3.3V rail or amplifier rail is unstable.
#define MEMO_PLAY_GAIN_PERCENT 16   // V2.3 was 35
#define PROMPT_PLAY_GAIN_PERCENT 22 // V2.3 was 45
#define AUDIO_SOFT_LIMIT 11000      // peak clamp after attenuation
#define AUDIO_FADE_SAMPLES 240      // 15 ms at 16 kHz


// OV5640 board wiring (verified in SmartGlasses V12).
#define CAM_SIOD 4
#define CAM_SIOC 5
#define CAM_VSYNC 6
#define CAM_HREF 7
#define CAM_D0 11
#define CAM_D1 9
#define CAM_D2 8
#define CAM_D3 10
#define CAM_D4 12
#define CAM_D5 18
#define CAM_D6 17
#define CAM_D7 16
#define CAM_PCLK 13
#define CAM_XCLK 15
#define CAM_PWDN 38
#define CAM_RESET -1
#define PIC_BUTTON 41

bool cameraOK=false;
volatile bool buttonSnapPending=false;
SemaphoreHandle_t cameraMutex=nullptr;
volatile uint32_t photosSaved=0, photoErrors=0;
volatile uint32_t translationCount=0, translationErrors=0;
volatile bool liveModeActive=false,liveStopRequested=false;
volatile uint32_t liveSegments=0,liveTranslations=0;
char translationPreview[100]="No translation yet";
char sourceLanguage[12]="--";
bool keepTranslationOnHUD=false;
// Printed dashboard preview is ASCII-only and filtered for JSON safety.
void saveTranslationPreview(const char* text, const char* language) {
  size_t o=0;
  for(size_t i=0;text && text[i] && o<sizeof(translationPreview)-1;i++) {
    unsigned char c=(unsigned char)text[i];
    if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||
       c==' '||c=='.'||c==','||c=='!'||c=='?'||c=='-'||c==':'||c==';'||c=='('||c==')')
      translationPreview[o++]=(char)c;
    else if(c>=128) translationPreview[o++]=' ';
  }
  translationPreview[o]=0;
  size_t j=0;
  for(;language && language[j] && j<sizeof(sourceLanguage)-1;j++) {
    char c=language[j];
    if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='-')) break;
    sourceLanguage[j]=c;
  }
  sourceLanguage[j]=0;
}

// Stats are observations, not battery current/voltage measurements.
volatile uint32_t photoLastBytes=0,photoLastWidth=0,photoLastHeight=0,photoLastMs=0;
volatile bool photoTested=false,photoLastOK=false;
volatile uint32_t pcLastOKMs=0,pcAudioFailures=0,wakeHits=0,commandCount=0;
volatile int lastPCCode=0;
volatile uint32_t micPeak=0;
volatile float micRms=0;
volatile bool cameraBusy=false;
httpd_handle_t dashboard=nullptr;
volatile uint32_t lastTemperatureSampleMs=0;
volatile float currentTemp=0,tempMin=0,tempMax=0;
volatile bool tempValid=false;
volatile uint32_t minObservedHeap=UINT32_MAX;
const char* operation="STARTING"; // only written in Arduino loop, read by dashboard
portMUX_TYPE statMux=portMUX_INITIALIZER_UNLOCKED;
char lastEvent[96]="Starting integrated firmware";
char lastCommand[32]="None";
void markEvent(const char* msg){
  portENTER_CRITICAL(&statMux);strncpy(lastEvent,msg,sizeof(lastEvent)-1);lastEvent[sizeof(lastEvent)-1]=0;portEXIT_CRITICAL(&statMux);
}
void markCommand(const char* msg){
  portENTER_CRITICAL(&statMux);strncpy(lastCommand,msg,sizeof(lastCommand)-1);lastCommand[sizeof(lastCommand)-1]=0;portEXIT_CRITICAL(&statMux);
}
// ===== Waveshare 0.91in SSD1306 128x32 HUD (from uploaded HUD.ino) =====
#define HUD_SDA 39
#define HUD_SCL 40
#define HUD_ADDR 0x3C
Adafruit_SSD1306 hud(128,32,&Wire,-1);
bool hudOK=false;
void showHUD(const char* line1,const char* line2){
  if(!hudOK)return;
  hud.clearDisplay();hud.setTextColor(SSD1306_WHITE);
  hud.setTextSize(1);hud.setCursor(0,0);hud.println("SMART GLASSES");
  hud.drawLine(0,10,127,10,SSD1306_WHITE);
  hud.setCursor(0,14);hud.println(line1);
  hud.setCursor(0,24);hud.println(line2);
  hud.display();
}

void startHUD() {
    Wire.begin(HUD_SDA, HUD_SCL);
    Wire.setClock(100000);

    Wire.beginTransmission(HUD_ADDR);
    if (Wire.endTransmission() != 0) {
        Serial.println("HUD I2C address 0x3C did not ACK");
        markEvent("HUD missing at 0x3C");
        return;
    }

    hudOK = hud.begin(SSD1306_SWITCHCAPVCC, HUD_ADDR, true, false);

    if (hudOK) {
        // Rotate OLED 180 degrees
        hud.ssd1306_command(SSD1306_SEGREMAP);
        hud.ssd1306_command(SSD1306_COMSCANINC);

        showHUD("Hello World!", "Ultron V3");
        Serial.println("HUD ready on GPIO39/40");
    } else {
        Serial.println("HUD initialization failed");
        markEvent("HUD initialization failed");
    }
}


// English text is converted to ASCII on PC: SSD1306 built-in font is ASCII.
// Show all four OLED rows for translated text. Text beyond 4 lines is truncated.
void showTranslationOnHUD(const String &english) {
  if(!hudOK)return;
  hud.clearDisplay();hud.setTextSize(1);hud.setTextColor(SSD1306_WHITE);
  String source=english;
  source.replace('\r',' ');
  int pos=0;
  const int cols=21;  // 128px / 6px per character at textSize=1
  for(int row=0;row<4 && pos<(int)source.length();row++) {
    while(pos<(int)source.length() && source[pos]==' ')pos++;
    if(pos>=(int)source.length())break;
    int start=pos;
    int end=start;
    while(end<(int)source.length() && end-start<cols && source[end]!='\n')end++;
    if(end<(int)source.length() && source[end]!='\n' && end-start==cols) {
      int at=end;
      while(at>start && source[at-1]!=' ')at--;
      if(at>start+6)end=at;
    }
    String line=source.substring(start,end);
    line.trim();
    pos=end;
    if(pos<(int)source.length() && source[pos]=='\n')pos++;
    if(row==3 && pos<(int)source.length()){
      if(line.length()>18)line=line.substring(0,18);
      line+="...";
    }
    hud.setCursor(0,row*8);hud.print(line);
  }
  hud.display();
}

// ===== ESP32 die temperature diagnostics (not battery temperature) =====
temperature_sensor_handle_t tempHandle=nullptr;
bool tempSensorOK=false;
void initTemp(){
  temperature_sensor_config_t c=TEMPERATURE_SENSOR_CONFIG_DEFAULT(20,100);
  if(temperature_sensor_install(&c,&tempHandle)==ESP_OK && temperature_sensor_enable(tempHandle)==ESP_OK)tempSensorOK=true;
  Serial.printf("ESP32 temperature sensor: %s\n",tempSensorOK?"ready":"unavailable");
}
void monitorTask(void*){
  for(;;){
    uint32_t freeHeap=ESP.getFreeHeap();if(freeHeap<minObservedHeap)minObservedHeap=freeHeap;
    if(tempSensorOK){float t=0; if(temperature_sensor_get_celsius(tempHandle,&t)==ESP_OK && isfinite(t)){
      currentTemp=t;
      if(!tempValid){tempMin=t;tempMax=t;tempValid=true;}
      if(t<tempMin)tempMin=t;if(t>tempMax)tempMax=t;
      lastTemperatureSampleMs=millis();
    }}
    vTaskDelay(pdMS_TO_TICKS(2000));
  }
}


// Spoken translation is streamed from the PC after the HUD is updated.
bool playSpeechFromPC(const String& speechId);
// JPEG is sent directly from camera FB to PC. No JPEG stored in LittleFS.
// The PC saves snapshots persistently in photos/ for later translation.
bool initCamera() {
  if (cameraOK) return true;

  // Previous full-system tests showed occasional camera DMA malloc failures.
  // Preserve the lower-memory QVGA diagnostic setting from our camera fix.
  Serial.println("\n========== CAMERA MEMORY ==========");
  Serial.printf("Free heap: %u bytes\n", ESP.getFreeHeap());
  Serial.printf("Largest internal block: %u bytes\n",
    heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  Serial.printf("Largest DMA block: %u bytes\n",
    heap_caps_get_largest_free_block(MALLOC_CAP_DMA));

  camera_config_t c = {};
  c.ledc_channel = LEDC_CHANNEL_0;
  c.ledc_timer = LEDC_TIMER_0;
  c.pin_d0 = CAM_D0;
  c.pin_d1 = CAM_D1;
  c.pin_d2 = CAM_D2;
  c.pin_d3 = CAM_D3;
  c.pin_d4 = CAM_D4;
  c.pin_d5 = CAM_D5;
  c.pin_d6 = CAM_D6;
  c.pin_d7 = CAM_D7;
  c.pin_xclk = CAM_XCLK;
  c.pin_pclk = CAM_PCLK;
  c.pin_vsync = CAM_VSYNC;
  c.pin_href = CAM_HREF;
  c.pin_sccb_sda = CAM_SIOD;
  c.pin_sccb_scl = CAM_SIOC;
  c.pin_pwdn = CAM_PWDN;
  c.pin_reset = CAM_RESET;
  c.xclk_freq_hz = 10000000;
  c.pixel_format = PIXFORMAT_JPEG;
  c.frame_size = FRAMESIZE_VGA; // 320 x 240
  c.jpeg_quality = 15;
  c.fb_count = 1;
  c.fb_location = CAMERA_FB_IN_DRAM;
  c.grab_mode = CAMERA_GRAB_WHEN_EMPTY;

  esp_err_t rc = esp_camera_init(&c);
  if (rc != ESP_OK) {
    Serial.printf("OV5640 init failed: 0x%x\n", rc);
    return false;
  }

  // The dashboard showed mirror-reversed lettering (e.g. "Hola" backwards).
  // Correct the JPEG at the sensor, so Snap, PC preview, and OCR all agree.
  // This is applied after EVERY on-demand camera initialization.
  sensor_t *sensor = esp_camera_sensor_get();
  if (sensor && sensor->set_hmirror) {
    int mirrorResult = sensor->set_hmirror(sensor, 1);
    Serial.printf("OV5640 horizontal mirror correction: %s (rc=%d)\n",
                  mirrorResult == 0 ? "enabled" : "FAILED", mirrorResult);
  } else {
    Serial.println("OV5640 horizontal mirror control unavailable");
  }

  cameraOK = true;
  Serial.println("OV5640 ready: resolution set by c.frame_size");
  Serial.printf("Free heap after init: %u bytes\n", ESP.getFreeHeap());
  Serial.printf("Largest DMA block after init: %u bytes\n",
    heap_caps_get_largest_free_block(MALLOC_CAP_DMA));
  return true;
}

// SNAP captures a new photo and stores it on PC. This legacy function also
// supports the older POST /translate JPEG pathway for compatibility.
// The new voice/dashboard Translate instead uses translateSavedPhotoOnPC().
bool sendPhotoToPC(const char *origin, bool doTranslate=false) {
  const uint32_t started=millis();
  photoTested=true;cameraBusy=true;
  operation=doTranslate?"TRANSLATE CAMERA":"CAMERA";
  keepTranslationOnHUD=false;
  showHUD(doTranslate?"TRANSLATE":"CAMERA","Capturing...");
  if(!cameraMutex || !WiFi.softAPgetStationNum()) {
    Serial.println("Camera: PC not connected");
    photoErrors++;if(doTranslate)translationErrors++;
    photoLastOK=false;cameraBusy=false;operation="IDLE";
    markEvent("Camera needs connected PC");
    showHUD("CAMERA","PC unavailable");return false;
  }
  if(xSemaphoreTake(cameraMutex,pdMS_TO_TICKS(4000))!=pdTRUE){
    photoErrors++;if(doTranslate)translationErrors++;
    photoLastOK=false;cameraBusy=false;operation="IDLE";
    Serial.println("Camera busy");return false;
  }

  bool uploaded=false, success=false;
  int serverCode=0;
  String responseBody="";
  WiFiClient client;
  bool connected=false;
  bool cameraStarted=initCamera();
  if(cameraStarted) {
    camera_fb_t* fb=esp_camera_fb_get();
    if(fb && fb->buf && fb->format==PIXFORMAT_JPEG && fb->len>=4){
      photoLastBytes=fb->len;
      photoLastWidth=fb->width;
      photoLastHeight=fb->height;
      const char* route=doTranslate?"/translate":"/photo";
      connected=client.connect(PC_HOST,PC_PORT);
      if(connected){
        client.setTimeout(doTranslate?45000:15000);
        client.printf("POST %s HTTP/1.1\r\nHost: %s:%d\r\nContent-Type: image/jpeg\r\nX-Photo-Source: %s\r\nContent-Length: %u\r\nConnection: close\r\n\r\n",
                      route, PC_HOST, PC_PORT, origin,(unsigned)fb->len);
        size_t sent=0;
        uint32_t deadline=millis()+15000;
        while(sent<fb->len && (int32_t)(deadline-millis())>0){
          size_t n=client.write(fb->buf+sent,min((size_t)1024,fb->len-sent));
          if(n==0){delay(8);continue;}
          sent+=n;
        }
        uploaded=(sent==fb->len);
        if(!uploaded)Serial.printf("Photo transfer incomplete: %u / %u\n",(unsigned)sent,(unsigned)fb->len);
      } else Serial.println("Camera: PC connection failed");
    } else Serial.println("Camera returned invalid JPEG");
    if(fb)esp_camera_fb_return(fb);
    esp_camera_deinit();
    cameraOK=false;
    Serial.printf("Camera released: heap=%u largest=%u\n",ESP.getFreeHeap(),
      heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT));
  } else Serial.println("Camera initialization failed (check DMA heap)");

  // Cloud OCR can take several seconds. Image allocation is ALREADY released.
  if(connected && uploaded){
    uint32_t timeout=millis()+(doTranslate?45000:12000);
    while(!client.available() && client.connected() && (int32_t)(timeout-millis())>0)delay(10);
    if(client.available()){
      String statusLine=client.readStringUntil('\n');statusLine.trim();
      if(statusLine.indexOf(" 200 ")>=0)serverCode=200;
      else if(statusLine.indexOf(" 502 ")>=0)serverCode=502;
      else if(statusLine.indexOf(" 400 ")>=0)serverCode=400;
      Serial.printf("PC %s response: %s\n",doTranslate?"translate":"photo",statusLine.c_str());
      int length=-1;
      for(int i=0;i<30;i++){
        String header=client.readStringUntil('\n');header.trim();
        if(header.length()==0)break;
        String lower=header;lower.toLowerCase();
        if(lower.startsWith("content-length:"))length=header.substring(15).toInt();
      }
      if(doTranslate && length>=0 && length<=8192){
        responseBody.reserve((size_t)length+1);
        int remaining=length;
        char chunk[256];
        while(remaining>0){
          size_t take=min((int)sizeof(chunk),remaining);
          size_t received=client.readBytes(chunk,take);
          if(!received)break;
          for(size_t i=0;i<received;i++)responseBody+=(char)chunk[i];
          remaining-=(int)received;
        }
        if(remaining!=0)Serial.println("Translation JSON response incomplete");
      }
    } else Serial.println("PC response timed out");
  }
  client.stop();

  if(uploaded && serverCode==200){
    photosSaved++;pcLastOKMs=millis();photoLastOK=true;
    if(!doTranslate){
      success=true;markEvent("Photo saved to PC");showHUD("PHOTO","Saved on PC");
    } else {
      // Translation JSON matches the contract in the uploaded Node-RED sketch:
      // {ok, status, source_text, translated_text, hud_text, source_language}
      JsonDocument doc;
      DeserializationError err=deserializeJson(doc,responseBody);
      if(!err && (bool)(doc["ok"]|false) && strcmp(doc["status"]|"","ready")==0){
        const char* translated=doc["hud_text"]|"";
        if(!translated[0])translated=doc["translated_text"]|"";
        if(translated[0]){
          saveTranslationPreview(translated,doc["source_language"]|"--");
          showTranslationOnHUD(String(translated));
          keepTranslationOnHUD=true;
          if((bool)(doc["speech_ready"]|false)) {
            const char* sid=doc["speech_id"]|"";
            if(sid[0]) playSpeechFromPC(String(sid));
          }
          translationCount++;success=true;
          markEvent("English translation shown on HUD");
          Serial.printf("TRANSLATE OK: original=%s\n",(const char*)(doc["source_text"]|""));
          Serial.printf("TRANSLATE English: %s\n",(const char*)(doc["translated_text"]|""));
        }
      }
      if(!success){
        const char* status=err?"bad_json":(const char*)(doc["status"]|"processing_error");
        Serial.printf("TRANSLATE FAILED: %s body=%.180s\n",status,responseBody.c_str());
        markEvent("OCR/translation failed - see PC log");
        showHUD("TRANSLATE","No text/result");
        translationErrors++;
      }
    }
  } else {
    photoLastOK=false;photoErrors++;
    if(doTranslate)translationErrors++;
    markEvent(doTranslate?"OCR server request failed":"Photo upload failed");
    showHUD(doTranslate?"TRANSLATE":"PHOTO",serverCode?"Server error":"Upload failed");
  }
  photoLastMs=millis()-started;
  cameraBusy=false;operation="IDLE";
  xSemaphoreGive(cameraMutex);
  return success;
}

// TRANSLATE uses the LAST JPEG already saved on the PC (by Snap/GPIO41).
// No camera initialization, frame allocation, or new photograph occurs here.
// PC runs Tesseract on the saved JPEG, then Node-RED translates OCR text to English.
bool translateSavedPhotoOnPC() {
  operation="TRANSLATE SAVED PHOTO";
  keepTranslationOnHUD=false;
  showHUD("TRANSLATE","Using saved photo");

  if(!WiFi.softAPgetStationNum()) {
    Serial.println("TRANSLATE: PC not connected");
    translationErrors++;
    markEvent("Translate failed: PC not connected");
    showHUD("TRANSLATE","PC unavailable");
    operation="IDLE";
    return false;
  }

  WiFiClient client;
  HTTPClient http;
  String url=String(PC_BASE)+"/translate-latest";
  if(!http.begin(client,url)) {
    Serial.println("TRANSLATE: HTTP initialization failed");
    translationErrors++;
    markEvent("Translate HTTP setup failed");
    showHUD("TRANSLATE","HTTP setup failed");
    operation="IDLE";
    return false;
  }

  // Allow Google OCR/translation via Node-RED several seconds to finish.
  http.setConnectTimeout(10000);
  http.setTimeout(60000);
  Serial.println("TRANSLATE: requesting last saved PC photo; camera NOT started");
  const int code=http.POST((uint8_t*)nullptr,0);
  lastPCCode=code;
  String body="";
  if(code>0) {
    const int contentSize=http.getSize();
    if(contentSize<0 || contentSize<=8192)body=http.getString();
    else Serial.printf("TRANSLATE: server response too large (%d bytes)\n",contentSize);
  }
  http.end();

  Serial.printf("TRANSLATE: HTTP=%d, response=%u bytes\n",code,(unsigned)body.length());
  JsonDocument doc;
  DeserializationError err=deserializeJson(doc,body);
  if(code==200 && !err && (bool)(doc["ok"]|false) &&
     strcmp(doc["status"]|"","ready")==0) {
    const char* english=doc["hud_text"]|"";
    if(!english[0])english=doc["translated_text"]|"";
    if(english[0]) {
      saveTranslationPreview(english,doc["source_language"]|"--");
      showTranslationOnHUD(String(english));
      keepTranslationOnHUD=true;
      if((bool)(doc["speech_ready"]|false)) {
        const char* sid=doc["speech_id"]|"";
        if(sid[0]) playSpeechFromPC(String(sid));
      }
      translationCount++;
      pcLastOKMs=millis();
      markEvent("Saved photo translated on HUD");
      Serial.printf("TRANSLATE OK: source=%s\n",(const char*)(doc["source_text"]|""));
      Serial.printf("TRANSLATE English: %s\n",(const char*)(doc["translated_text"]|""));
      operation="IDLE";
      return true;
    }
  }

  translationErrors++;
  String resultStatus=err?"bad_json":String((const char*)(doc["status"]|"backend_error"));
  Serial.printf("TRANSLATE FAILED: HTTP=%d status=%s body=%.180s\n",
                code,resultStatus.c_str(),body.c_str());
  if(code==404 && resultStatus=="no_photo") {
    markEvent("No saved photo: Snap first");
    showHUD("TRANSLATE","Take photo first");
  } else if(resultStatus=="no_text") {
    markEvent("Tesseract found no readable text");
    showHUD("TRANSLATE","No readable text");
  } else if(resultStatus=="translation_error" || resultStatus=="missing_api_key") {
    markEvent("Node-RED Google Translate failed");
    showHUD("TRANSLATE","Google API error");
  } else if(code<0) {
    markEvent("Translate PC connection failed");
    showHUD("TRANSLATE","PC unavailable");
  } else {
    markEvent("OCR/translation failed - see PC log");
    showHUD("TRANSLATE","OCR failed");
  }
  operation="IDLE";
  return false;
}

// Dedicated polling task preserves physical SW5 presses while audio capture or
// HTTP requests block the Arduino loop. Camera mutex serializes button and voice snaps.
void cameraButtonTask(void *) {
  bool prev=HIGH, stable=HIGH;uint32_t changed=0;
  for(;;){
    bool val=digitalRead(PIC_BUTTON);
    if(val!=prev)changed=millis();
    if(val!=stable && millis()-changed>=60){
      stable=val;
      if(stable==LOW){
        Serial.println("Physical SW5 pressed");
        buttonSnapPending=true;
        Serial.println("Photo queued from GPIO41; will capture after current audio operation");
      }
    }
    prev=val;vTaskDelay(pdMS_TO_TICKS(15));
  }
}

I2SClass mic(I2S_NUM_0);
I2SClass spk(I2S_NUM_1);
bool micOK=false, spkOK=false, fsOK=false;
bool autoListen=true;
bool commandModeActive=false;  // Visible to the dashboard; loop task owns updates.
int32_t mic32[MIC_BLOCK_FRAMES*2];
int16_t mono64[MIC_BLOCK_FRAMES/2];
// Two seconds of mono 16-bit audio = 64kB, stored in static RAM (NOT on stack).
// Allocated only during the 2-second audio upload, then freed before camera capture.
constexpr size_t LISTEN_BYTES = PCM_RATE * WAKE_SECONDS * sizeof(int16_t);
constexpr size_t WAKE_OVERLAP_SAMPLES = (PCM_RATE * WAKE_OVERLAP_MS) / 1000;
// Shared overlap tail uses 16 KB DRAM for wake OR command clips.
// Reset between modes so the wake phrase is NEVER reused as command audio.
static int16_t wakeOverlap[WAKE_OVERLAP_SAMPLES];
static bool wakeOverlapValid=false;
static uint32_t wakeClipsSent=0;
// Dashboard commands are queued as flags; the main loop owns hardware I/O.
// A second action request while one is waiting is rejected.
// No HTTP callback directly touches camera/I2S/OLED hardware.
volatile uint8_t pendingWebAction=0;
portMUX_TYPE webActionMux=portMUX_INITIALIZER_UNLOCKED;
void updateMicStats(const int16_t* data,size_t n){
  static uint8_t throttle=0;if(++throttle%8!=0 || !n)return;
  uint32_t peak=0;double squares=0;
  for(size_t i=0;i<n;i++){int32_t s=data[i];uint32_t a=(uint32_t)abs(s);if(a>peak)peak=a;squares+=(double)s*s;}
  micPeak=peak;micRms=(float)sqrt(squares/n);
}


// Gain and soft output cap are for testing supply stability, NOT a hardware fix.
static int16_t safeSpeakerSample(int16_t input, uint8_t gain, uint32_t frameIndex) {
  int32_t value=(int32_t)input*gain/100;
  if(frameIndex < AUDIO_FADE_SAMPLES) value=value*(int32_t)frameIndex/AUDIO_FADE_SAMPLES;
  if(value > AUDIO_SOFT_LIMIT) value=AUDIO_SOFT_LIMIT;
  if(value < -AUDIO_SOFT_LIMIT) value=-AUDIO_SOFT_LIMIT;
  return (int16_t)value;
}

void beep() {
  if (!spkOK) return;
  int16_t stereo[128*2];
  digitalWrite(SPK_EN,HIGH);
  for (int n=0;n<3200;n+=128) {
    for(int i=0;i<128;i++) {
      int16_t v=(int16_t)(650*sinf(2*3.14159265f*800*(n+i)/PCM_RATE));
      stereo[2*i]=v; stereo[2*i+1]=v;
    }
    spk.write((uint8_t*)stereo,sizeof(stereo));
  }
  memset(stereo,0,sizeof(stereo));spk.write((uint8_t*)stereo,sizeof(stereo));
  delay(30);digitalWrite(SPK_EN,LOW);
}

// Read 32kHz stereo I2S, keep the LEFT channel and decimate to 16kHz mono.
// A proper antialias low-pass filter can be added in a later revision.
size_t acquireSamples(uint8_t* dst, size_t targetSamples, File* outputFile=nullptr) {
  size_t total=0;
  while(total<targetSamples) {
    size_t received=mic.readBytes((char*)mic32,sizeof(mic32));
    size_t inputFrames=received/(2*sizeof(int32_t));
    if(inputFrames<2) { Serial.println("Microphone read failed");break; }
    size_t out=0;
    for(size_t i=0;i+1<inputFrames && total+out<targetSamples;i+=2) {
      int32_t raw=mic32[2*i] >> AUDIO_SHIFT;
      raw=constrain(raw,-32768,32767);
      mono64[out++]=(int16_t)raw;
    }
    updateMicStats(mono64,out);
    size_t bytes=out*2;
    if(outputFile) {
      if(outputFile->write((const uint8_t*)mono64,bytes)!=bytes) {
        Serial.println("LittleFS full / write failure");break;
      }
    } else {
      memcpy(dst+total*2,mono64,bytes);
    }
    total+=out;
  }
  return total;
}

String uploadAudio(const char *mode, uint32_t seconds) {
  if(!micOK || !WiFi.softAPgetStationNum()) return "";
  size_t samples=(size_t)seconds*PCM_RATE;
  size_t bytes=samples*sizeof(int16_t);
  if(bytes>LISTEN_BYTES) {Serial.println("Audio buffer too small");return "";}
  operation=strcmp(mode,"wake")==0?"WAKE AUDIO":"COMMAND AUDIO";
  uint8_t *audio=(uint8_t*)malloc(bytes);
  if(!audio) {
    Serial.printf("Unable to allocate %u audio bytes; free=%u largest=%u\n",(unsigned)bytes,ESP.getFreeHeap(),heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    pcAudioFailures++;operation="IDLE";markEvent("Audio allocation failed");return "";
  }
  bool isWake = strcmp(mode,"wake")==0;
  bool isCommand = strcmp(mode,"command")==0;
  size_t reused = ((isWake || isCommand) && wakeOverlapValid) ? WAKE_OVERLAP_SAMPLES : 0;
  if(reused) memcpy(audio, wakeOverlap, reused*sizeof(int16_t));
  // The new clip overlaps the preceding *captured* clip by 500 ms. This helps
  // phrases that start near a capture boundary. HTTP transfer gaps remain.
  size_t newCount=acquireSamples(audio+reused*sizeof(int16_t),samples-reused);
  size_t count=reused+newCount;
  if(count!=samples) {wakeOverlapValid=false;free(audio);pcAudioFailures++;operation="IDLE";markEvent("Audio acquisition failed");return "";}
  if(isWake || isCommand) {
    memcpy(wakeOverlap,audio+(samples-WAKE_OVERLAP_SAMPLES)*sizeof(int16_t),WAKE_OVERLAP_SAMPLES*sizeof(int16_t));
    wakeOverlapValid=true;
    if(isWake) wakeClipsSent++;
  }
  HTTPClient http;
  String url=String(PC_BASE)+"/listen?mode="+mode;
  String response="";
  if(http.begin(url)) {
    http.setTimeout(SERVER_TIMEOUT_MS);
    http.addHeader("Content-Type","application/octet-stream");
    http.addHeader("X-Audio-Format","pcm_s16le_16000_mono");
    int code=http.POST(audio,count*sizeof(int16_t));
    lastPCCode=code;
    if(code==200){response=http.getString();pcLastOKMs=millis();}
    else {pcAudioFailures++;markEvent("PC audio HTTP request failed");}
    if(code!=200) Serial.printf("PC listen error: HTTP %d (free=%u largest=%u)\n",code,ESP.getFreeHeap(),heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    http.end();
  } else Serial.println("HTTP begin failed");
  free(audio);operation="IDLE";
  return response;
}

void playPCMFile(File &f) {
  uint32_t playedFrames=0;
  int16_t mono[128],stereo[256];
  digitalWrite(SPK_EN,HIGH);
  while(f.available()) {
    size_t count=f.read((uint8_t*)mono,sizeof(mono))/2;
    if(count==0) break;
    for(size_t i=0;i<count;i++) {
      // Software gain: 35%. Guard against loud audio near your ears.
      int16_t v=safeSpeakerSample(mono[i],MEMO_PLAY_GAIN_PERCENT,playedFrames+i);
      stereo[2*i]=v;stereo[2*i+1]=v;
    }
    playedFrames+=count;
    if(spk.write((uint8_t*)stereo,count*4)!=count*4) {
      Serial.println("Speaker write incomplete");break;
    }
  }
  memset(stereo,0,sizeof(stereo));spk.write((uint8_t*)stereo,sizeof(stereo));
  delay(40);digitalWrite(SPK_EN,LOW);
}

// Streams 16-kHz signed-16-bit MONO PCM from PC to the I2S stereo speaker.
// No large malloc() is needed: the former full-file allocation could fail when
// camera/audio/Wi-Fi/dashboard fragmented internal RAM on the ESP32-S3-N8.
void prompt(const char* name) {
  if (!spkOK) {
    Serial.printf("PROMPT '%s': speaker not initialized\n", name);
    return;
  }

  HTTPClient http;
  String url = String(PC_BASE) + "/prompt/" + name;
  if (!http.begin(url)) {
    Serial.printf("PROMPT '%s': HTTP begin failed\n", name);
    beep();
    return;
  }
  http.setTimeout(SERVER_TIMEOUT_MS);
  int statusCode = http.GET();
  int bytes = http.getSize();
  Serial.printf("PROMPT '%s': HTTP=%d PCM_bytes=%d free=%u largest=%u\n",
                name, statusCode, bytes,
                ESP.getFreeHeap(),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));

  if (statusCode != 200 || bytes <= 0 || bytes > 256000 || (bytes & 1)) {
    Serial.printf("PROMPT '%s': missing or invalid audio response\n", name);
    http.end();
    beep();
    return;
  }

  WiFiClient* stream = http.getStreamPtr();
  if (!stream) {
    Serial.printf("PROMPT '%s': no HTTP stream\n", name);
    http.end();
    beep();
    return;
  }
  stream->setTimeout(5000);  // Milliseconds per chunk

  // 512 bytes PCM -> 256 mono samples -> 512 stereo samples per chunk.
  // Both arrays are small fixed buffers, not large heap allocations.
  uint8_t monoBytes[512];
  int16_t stereo[512];
  uint32_t playedFrames = 0;
  int remaining = bytes;
  bool success = true;

  digitalWrite(SPK_EN, HIGH);
  while (remaining > 0) {
    const size_t n = (remaining > (int)sizeof(monoBytes))
                         ? sizeof(monoBytes) : (size_t)remaining;
    size_t got = stream->readBytes((char*)monoBytes, n);
    if (got != n) {
      Serial.printf("PROMPT '%s': stream short read %u/%u bytes\n",
                    name, (unsigned)got, (unsigned)n);
      success = false;
      break;
    }

    const size_t frames = got / sizeof(int16_t);
    for (size_t i = 0; i < frames; i++) {
      int16_t sample;
      memcpy(&sample, monoBytes + i*2, sizeof(sample));
      int16_t v = safeSpeakerSample(sample, PROMPT_PLAY_GAIN_PERCENT,
                                    playedFrames + i);
      stereo[2*i] = v;
      stereo[2*i+1] = v;
    }

    size_t expectedOutput = frames * 2 * sizeof(int16_t);
    size_t written = spk.write((uint8_t*)stereo, expectedOutput);
    if (written != expectedOutput) {
      Serial.printf("PROMPT '%s': I2S short write %u/%u bytes\n",
                    name, (unsigned)written, (unsigned)expectedOutput);
      success = false;
      break;
    }
    playedFrames += frames;
    remaining -= (int)got;
  }

  memset(stereo, 0, sizeof(stereo));
  spk.write((uint8_t*)stereo, sizeof(stereo));
  delay(30);
  digitalWrite(SPK_EN, LOW);
  http.end();

  Serial.printf("PROMPT '%s': %s, played %.2f seconds\n",
                name, (success && remaining==0) ? "OK" : "FAILED",
                (double)playedFrames / PCM_RATE);
}

// Stream microphone samples directly to the PC, one small block at a time.
// No whole-memo RAM allocation and no LittleFS wear/space limitations.
void recordMemo() {
  if(!micOK || !WiFi.softAPgetStationNum()) {
    Serial.println("Microphone / PC unavailable"); prompt("error");return;
  }
  WiFiClient client;
  client.setTimeout(15000);
  if(!client.connect(PC_HOST, PC_PORT)) {
    Serial.println("Unable to connect to PC for recording");prompt("error");return;
  }
  const size_t totalBytes=(size_t)MEMO_SECONDS*PCM_RATE*sizeof(int16_t);
  client.printf("POST /memo HTTP/1.1\r\nHost: %s:%d\r\nContent-Type: application/octet-stream\r\nX-Audio-Format: pcm_s16le_16000_mono\r\nContent-Length: %u\r\nConnection: close\r\n\r\n", PC_HOST, PC_PORT,(unsigned)totalBytes);
  Serial.printf("Streaming %d-second memo to PC...\n",MEMO_SECONDS);
  size_t frames=0;
  bool failed=false;
  while(frames<(size_t)MEMO_SECONDS*PCM_RATE) {
    size_t received=mic.readBytes((char*)mic32,sizeof(mic32));
    size_t inputFrames=received/(2*sizeof(int32_t));
    if(inputFrames<2) {failed=true;break;}
    size_t out=0;
    for(size_t i=0;i+1<inputFrames && frames+out<(size_t)MEMO_SECONDS*PCM_RATE;i+=2) {
      int32_t raw=mic32[2*i] >> AUDIO_SHIFT;
      mono64[out++]=(int16_t)constrain(raw,-32768,32767);
    }
    updateMicStats(mono64,out);
    const uint8_t* src=(const uint8_t*)mono64;
    size_t left=out*sizeof(int16_t);
    while(left) {
      size_t wrote=client.write(src,left);
      if(!wrote) {failed=true;break;}
      left-=wrote;src+=wrote;
    }
    frames+=out;
    if(failed)break;
  }
  Serial.printf("Memo frames transmitted: %u / %u\n",(unsigned)frames,(unsigned)(MEMO_SECONDS*PCM_RATE));
  if(failed || frames!=(size_t)MEMO_SECONDS*PCM_RATE) {
    Serial.println("Memo stream incomplete; PC will reject it");
    client.stop();prompt("error");return;
  }
  // Wait for HTTP response only AFTER all the samples have been sent.
  uint32_t deadline=millis()+15000;
  while(!client.available() && client.connected() && (int32_t)(deadline-millis())>0) delay(5);
  String result=client.readStringUntil('\n');
  result.trim();
  Serial.println("PC memo upload: "+result);
  client.stop();
  if(result.indexOf(" 200 ")>=0) prompt("recording_done");
  else prompt("error");
}

// Stream the previously recorded memo from the PC, keeping only 256 bytes in RAM.
void playMemo() {
  if(!spkOK || !WiFi.softAPgetStationNum()) {prompt("error");return;}
  HTTPClient http;
  if(!http.begin(String(PC_BASE)+"/memo")) {prompt("error");return;}
  http.setTimeout(15000);
  int statusCode=http.GET();
  if(statusCode==404){http.end();Serial.println("PC has no saved memo");prompt("no_memo");return;}
  if(statusCode!=200){Serial.printf("PC memo GET failed: %d\n",statusCode);http.end();prompt("error");return;}
  int remaining=http.getSize();
  if(remaining<=0 || (remaining&1)) {http.end();Serial.println("Invalid memo size");prompt("error");return;}
  WiFiClient *stream=http.getStreamPtr();
  int16_t mono[128], stereo[256];
  uint32_t playedFrames=0;
  bool okay=true;
  Serial.printf("Playing %d bytes from PC...\n",remaining);
  digitalWrite(SPK_EN,HIGH);
  while(remaining>0) {
    size_t wanted=min((size_t)remaining,sizeof(mono));
    size_t got=stream->readBytes((char*)mono,wanted);
    if(got!=wanted || (got&1)) {okay=false;break;}
    const size_t frames=got/2;
    for(size_t i=0;i<frames;i++) {
      int16_t v=safeSpeakerSample(mono[i],MEMO_PLAY_GAIN_PERCENT,playedFrames+i);
      stereo[2*i]=v;stereo[2*i+1]=v;
    }
    if(spk.write((uint8_t*)stereo,frames*4)!=frames*4){okay=false;break;}
    playedFrames+=frames;
    remaining-=got;
  }
  memset(stereo,0,sizeof(stereo));spk.write((uint8_t*)stereo,sizeof(stereo));
  delay(40);digitalWrite(SPK_EN,LOW);
  http.end();
  if(okay && remaining==0)prompt("playback_complete");
  else {Serial.println("PC playback interrupted");prompt("error");}
}
void serviceControls();
void flushCommandMicrophone();

// SPEAKER: dynamic TTS PCM generated on PC (same 16kHz mono as prompts).
// Streaming preserves DRAM on ESP32-S3-N8. The TTS ID is a short hex token.
bool playSpeechFromPC(const String& speechId) {
  if(!spkOK || speechId.length()<8 || speechId.length()>32)return false;
  for(size_t i=0;i<speechId.length();i++) {
    if(!isxdigit((unsigned char)speechId[i]))return false;
  }
  HTTPClient http;
  if(!http.begin(String(PC_BASE)+"/live/audio?id="+speechId))return false;
  http.setTimeout(20000);
  const int code=http.GET();
  int remaining=http.getSize();
  if(code!=200 || remaining<=0 || remaining>1000000 || (remaining&1)){
    Serial.printf("TTS: HTTP %d / bytes %d\n",code,remaining);
    http.end();return false;
  }
  WiFiClient* stream=http.getStreamPtr();
  if(!stream){http.end();return false;}
  int16_t mono[128], stereo[256];
  uint32_t framesPlayed=0;
  bool ok=true;
  digitalWrite(SPK_EN,HIGH);
  while(remaining>0 && !liveStopRequested){
    size_t wanted=min((size_t)remaining,sizeof(mono));
    size_t got=stream->readBytes((char*)mono,wanted);
    if(got!=wanted || (got&1)){ok=false;break;}
    size_t count=got/2;
    for(size_t i=0;i<count;i++){
      int16_t v=safeSpeakerSample(mono[i],PROMPT_PLAY_GAIN_PERCENT,framesPlayed+i);
      stereo[2*i]=v;stereo[2*i+1]=v;
    }
    if(spk.write((uint8_t*)stereo,count*4)!=count*4){ok=false;break;}
    framesPlayed+=count;
    remaining-=(int)got;
  }
  memset(stereo,0,sizeof(stereo));spk.write((uint8_t*)stereo,sizeof(stereo));
  delay(60);digitalWrite(SPK_EN,LOW);
  http.end();
  Serial.printf("TTS: %s, played %.1f seconds\n",ok&&remaining==0?"OK":"FAILED",(float)framesPlayed/PCM_RATE);
  return ok && remaining==0;
}

// Stream a fixed-duration mono PCM recording directly from I2S to the PC.
// Important: 4s = 128KB, too large to buffer on the ESP32 without PSRAM.
String streamLiveAudio() {
  WiFiClient client;
  client.setTimeout(85000);
  if(!client.connect(PC_HOST,PC_PORT)){
    Serial.println("LIVE: PC not connected");return "";
  }
  const size_t totalFrames=(size_t)LIVE_SECONDS*PCM_RATE;
  const size_t totalBytes=totalFrames*sizeof(int16_t);
  client.printf("POST /live/chunk HTTP/1.1\r\nHost: %s:%d\r\nContent-Type: application/octet-stream\r\nX-Audio-Format: pcm_s16le_16000_mono\r\nContent-Length: %u\r\nConnection: close\r\n\r\n",
                PC_HOST,PC_PORT,(unsigned)totalBytes);
  size_t frames=0;
  bool failed=false;
  while(frames<totalFrames){
    size_t received=mic.readBytes((char*)mic32,sizeof(mic32));
    size_t inputFrames=received/(2*sizeof(int32_t));
    if(inputFrames<2){failed=true;break;}
    size_t out=0;
    for(size_t i=0;i+1<inputFrames && frames+out<totalFrames;i+=2){
      int32_t raw=mic32[2*i]>>AUDIO_SHIFT;
      mono64[out++]=(int16_t)constrain(raw,-32768,32767);
    }
    updateMicStats(mono64,out);
    const uint8_t* src=(const uint8_t*)mono64;
    size_t left=out*2;
    while(left){
      size_t sent=client.write(src,left);
      if(sent==0){failed=true;break;}
      src+=sent;left-=sent;
    }
    frames+=out;
    if(failed)break;
  }
  if(failed || frames!=totalFrames){
    Serial.println("LIVE: microphone upload incomplete");client.stop();return "";
  }
  // The laptop can take time for Whisper / Google Translate / speech synthesis.
  uint32_t deadline=millis()+LIVE_TIMEOUT_MS;
  while(!client.available() && client.connected() &&
        (int32_t)(deadline-millis())>0 && !liveStopRequested)delay(15);
  if(!client.available()){
    Serial.println("LIVE: PC timed out");client.stop();return "";
  }
  String statusLine=client.readStringUntil('\n');statusLine.trim();
  int contentLength=-1;
  for(int i=0;i<35;i++){
    String line=client.readStringUntil('\n');line.trim();
    if(!line.length())break;
    String lower=line;lower.toLowerCase();
    if(lower.startsWith("content-length:"))contentLength=line.substring(15).toInt();
  }
  if(contentLength<0 || contentLength>8192){
    Serial.printf("LIVE: invalid server body %d\n",contentLength);
    client.stop();return "";
  }
  String body="";
  body.reserve(contentLength+1);
  char chunk[256];
  int remain=contentLength;
  while(remain>0){
    size_t n=min((int)sizeof(chunk),remain);
    size_t got=client.readBytes(chunk,n);
    if(!got)break;
    for(size_t i=0;i<got;i++)body+=(char)chunk[i];
    remain-=(int)got;
  }
  client.stop();
  if(remain || statusLine.indexOf(" 200 ")<0){
    Serial.printf("LIVE: HTTP/JSON error: %s\n",statusLine.c_str());return "";
  }
  return body;
}

// One Live session: foreign speech -> English, English -> last detected partner
// language or user-selected default. Stop by saying "Stop live", the dashboard
// Stop Live button, or entering x in Serial Monitor between segments.
void liveTranslationLoop(const String& commandCode) {
  if(!micOK || !spkOK || !WiFi.softAPgetStationNum()){
    showHUD("LIVE","PC/mic unavailable");return;
  }
  if(liveModeActive)return;
  // Optional voice command: Live Russian/Chinese/etc; plain Live is auto.
  String selection="";
  if(commandCode.startsWith("LIVE_"))selection=commandCode.substring(5);
  selection.toLowerCase();
  if(selection.length()){
    String url=String(PC_BASE)+"/live/config";
    HTTPClient setting;
    if(setting.begin(url)){
      setting.addHeader("Content-Type","application/json");
      int rc=setting.POST("{\"target_language\":\""+selection+"\"}");
      Serial.printf("LIVE target config %s: HTTP %d\n",selection.c_str(),rc);
      setting.end();
    }
  }
  liveModeActive=true;
  liveStopRequested=false;
  wakeOverlapValid=false;
  commandModeActive=false;
  keepTranslationOnHUD=false;
  showHUD("LIVE AUTO","Listening...");
  Serial.println("LIVE AUTO: 4s PCM clips, Whisper auto-language; say Stop live to exit.");
  while(liveModeActive && !liveStopRequested && autoListen && WiFi.softAPgetStationNum()){
    serviceControls();
    if(liveStopRequested || !autoListen)break;
    operation="LIVE LISTENING";
    String reply=streamLiveAudio();
    liveSegments++;
    if(liveStopRequested || !autoListen)break;
    if(reply.length()==0){markEvent("Live audio/network error; retrying");delay(100);continue;}
    JsonDocument doc;
    DeserializationError err=deserializeJson(doc,reply);
    if(err){Serial.printf("LIVE: Invalid JSON: %s\n",err.c_str());delay(200);continue;}
    const char* state=doc["status"]|"unknown";
    if(strcmp(state,"stopped")==0){Serial.println("LIVE: spoken Stop live detected");break;}
    if(strcmp(state,"silence")==0){showHUD("LIVE AUTO","Listening...");continue;}
    if(strcmp(state,"ready")!=0){
      Serial.printf("LIVE failure: %s, %s\n",state,(const char*)(doc["message"]|""));
      showHUD("LIVE","Retrying...");delay(250);continue;
    }
    String translation=String((const char*)(doc["hud_text"]|""));
    if(translation.length()==0)translation=String((const char*)(doc["translated_text"]|""));
    saveTranslationPreview(translation.c_str(),doc["source_language"]|"--");
    showTranslationOnHUD(translation);
    keepTranslationOnHUD=true;
    translationCount++;liveTranslations++;
    Serial.printf("LIVE: %s -> %s: %s\n",(const char*)(doc["source_language"]|"?"),
                  (const char*)(doc["target_language"]|"?"),
                  (const char*)(doc["translated_text"]|""));
    operation="LIVE SPEAKING";
    if((bool)(doc["speech_ready"]|false)){
      const char* sid=doc["speech_id"]|"";
      if(sid[0])playSpeechFromPC(String(sid));
    } else Serial.printf("LIVE: voice synthesis unavailable: %s\n",(const char*)(doc["tts_error"]|""));
    // Prevent capturing speaker echo of the just-played translation.
    flushCommandMicrophone();
    // Translated text remains visible until next phrase / session.
  }
  liveModeActive=false;liveStopRequested=false;wakeOverlapValid=false;
  operation="IDLE";
  keepTranslationOnHUD=false;
  showHUD("ULTRON READY","Say: Wake up");
  Serial.println("LIVE: exited; wake-word detection resumed.");
}

void status() {
  Serial.printf("Mic=%s Speaker=%s LittleFS=%s heap=%u\n",micOK?"YES":"NO",spkOK?"YES":"NO",fsOK?"YES":"NO",ESP.getFreeHeap());
  Serial.println("Voice memos: stored on PC, not LittleFS");
  Serial.printf("Camera=%s (on demand) photos=%lu errors=%lu button=GPIO41 queued=%s\n",cameraOK?"ACTIVE":"RELEASED",(unsigned long)photosSaved,(unsigned long)photoErrors,buttonSnapPending?"YES":"NO");
  Serial.printf("Heap largest=%u minimum=%u wake-overlap=%u ms windows=%lu\n",heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),ESP.getMinFreeHeap(),(unsigned)WAKE_OVERLAP_MS,(unsigned long)wakeClipsSent);
  Serial.printf("Playback gain: memo=%d%% prompts=%d%%\n",MEMO_PLAY_GAIN_PERCENT,PROMPT_PLAY_GAIN_PERCENT);
  Serial.printf("HUD=%s TempSensor=%s Web=%s\n",hudOK?"YES":"NO",tempSensorOK?"YES":"NO",dashboard?"YES":"NO");
  Serial.printf("ESP32 IP=%s PC=%s clients=%d auto=%s\n",WiFi.softAPIP().toString().c_str(),PC_BASE,WiFi.softAPgetStationNum(),autoListen?"ON":"OFF");
  if(fsOK) Serial.printf("LittleFS total=%u used=%u bytes\n",(unsigned)LittleFS.totalBytes(),(unsigned)LittleFS.usedBytes());
}
// Drain old microphone samples after the speaker acknowledgement finishes.
// This prevents a delayed "Wake up" or speaker echo becoming the first command.
void flushCommandMicrophone() {
  if (!micOK) return;
  uint32_t until = millis() + COMMAND_POST_PROMPT_FLUSH_MS;
  size_t discarded = 0;
  while ((int32_t)(until - millis()) > 0) {
    const size_t bytes = mic.readBytes((char*)mic32, sizeof(mic32));
    if (bytes == 0) break;
    discarded += bytes;
  }
  wakeOverlapValid = false;
  Serial.printf("Command mic input drained: %u bytes\n", (unsigned)discarded);
}

void execute(const String &reply) {
  operation="COMMAND";
  if(reply.startsWith("CMD=RECORD_AUDIO") || reply.startsWith("CMD=PLAY_AUDIO") ||
     reply.startsWith("CMD=SNAP_PHOTO") || reply.startsWith("CMD=TRANSLATE") || reply.startsWith("CMD=STATUS") || reply.startsWith("CMD=LIVE")){
    commandCount++;
    String code=reply.substring(4);int semi=code.indexOf(';');if(semi>=0)code=code.substring(0,semi);
    markCommand(code.c_str());markEvent("Voice command recognized");
  } else {
    markEvent("Wrong voice command");
    markCommand("WRONG_COMMAND");
  }
  showHUD("COMMAND",reply.startsWith("CMD=UNKNOWN")?"Wrong command":lastCommand);
  if(reply.startsWith("CMD=RECORD_AUDIO")){prompt("recording_started");recordMemo();}
  else if(reply.startsWith("CMD=PLAY_AUDIO")) playMemo();
  else if(reply.startsWith("CMD=SNAP_PHOTO")){
    bool ok=sendPhotoToPC("voice");
    if(ok) {Serial.println("Photo saved on PC"); prompt("photo_taken");}
    else prompt("error");
  }
  else if(reply.startsWith("CMD=TRANSLATE")){
    Serial.println("VOICE TRANSLATE: reusing the last photo saved on PC");
    bool ok=translateSavedPhotoOnPC();
    if(!ok)prompt("error");
    // On success the translated text stays on OLED until the next action.
  }
  else if(reply.startsWith("CMD=STATUS")){status();prompt("status");}
  else if(reply.startsWith("CMD=LIVE")){
    String selection=reply.substring(4);int semicolon=selection.indexOf(';');
    if(semicolon>=0)selection=selection.substring(0,semicolon);
    liveTranslationLoop(selection);
  }
  else {
    Serial.println("Wrong command spoken; returning to wake standby");
    prompt("wrong_command");
  }
  operation="IDLE";
}
void menu() {
  Serial.println("\nULTRON V3.1: persistent command listening ON by default");
  Serial.println("Commands: x pause; g resume; s status; t beep; p play memo; c SNAP; l TRANSLATE; v LIVE AUTO");
  Serial.println("SNAP takes a photo. TRANSLATE reuses the last saved PC photo (no new picture).");
  Serial.println("Translated English fills the OLED until the next action.");
}


// ===== Local lightweight HTTP diagnostics (ESP-IDF httpd task) =====
// This task only reads system state or queues actions. All camera and I2S
// operations happen in loop(), preserving on-demand memory policy.
#include "dashboard_page.h"


const char* resetCause(){
  switch(esp_reset_reason()){
  case ESP_RST_POWERON:return "POWER ON";
  case ESP_RST_SW:return "SOFTWARE RESET";
  case ESP_RST_PANIC:return "PANIC / CRASH";
  case ESP_RST_INT_WDT:return "INT WATCHDOG";
  case ESP_RST_TASK_WDT:return "TASK WATCHDOG";
  case ESP_RST_WDT:return "WATCHDOG";
  case ESP_RST_BROWNOUT:return "BROWNOUT";
  case ESP_RST_DEEPSLEEP:return "DEEP SLEEP";
  default:return "OTHER";}
}

esp_err_t dashboardRoot(httpd_req_t* req){
  httpd_resp_set_type(req,"text/html");
  httpd_resp_set_hdr(req,"Cache-Control","no-store");
  return httpd_resp_send(req,DASHBOARD_HTML,HTTPD_RESP_USE_STRLEN);
}

esp_err_t dashboardStatus(httpd_req_t* req){
  // Strings are snapshotted under the brief critical section.
  char event[sizeof(lastEvent)],cmd[sizeof(lastCommand)];
  portENTER_CRITICAL(&statMux);
  memcpy(event,lastEvent,sizeof(event));memcpy(cmd,lastCommand,sizeof(cmd));
  portEXIT_CRITICAL(&statMux);
  long age=pcLastOKMs?(long)((millis()-pcLastOKMs)/1000):-1L;
  uint32_t heap=ESP.getFreeHeap(), minHeap=ESP.getMinFreeHeap();
  uint32_t fsUsed=fsOK?LittleFS.usedBytes():0, fsTotal=fsOK?LittleFS.totalBytes():0;
  char json[2500];
  char temperatureText[24];
  if(tempValid)snprintf(temperatureText,sizeof(temperatureText),"%.2f",(double)currentTemp);
  else strcpy(temperatureText,"null");
  int used=snprintf(json,sizeof(json),
    "{\"ip\":\"192.168.4.1\",\"uptime\":%lu,\"clients\":%u,\"cpuMHz\":%u,"
    "\"heap\":%lu,\"minHeap\":%lu,\"largest\":%lu,\"observedLow\":%lu,"
    "\"temperature\":%s,\"tempMin\":%.2f,\"tempMax\":%.2f,"
    "\"mic\":%s,\"speaker\":%s,\"hud\":%s,\"listening\":%s,\"commandMode\":%s,"
    "\"fs\":%s,\"fsUsed\":%lu,\"fsTotal\":%lu,"
    "\"flashSize\":%lu,\"psramBytes\":%lu,\"reset\":\"%s\","
    "\"cameraTested\":%s,\"cameraLastOK\":%s,\"cameraBusy\":%s,\"cameraErrors\":%lu,"
    "\"photos\":%lu,\"photoErrors\":%lu,\"photoBytes\":%lu,\"photoWidth\":%lu,\"photoHeight\":%lu,\"photoMs\":%lu,\"buttonPending\":%s,"
    "\"pcAge\":%ld,\"pcHTTP\":%d,\"audioErrors\":%lu,\"wakeClips\":%lu,\"wakeHits\":%lu,\"commands\":%lu,"
    "\"micRms\":%.2f,\"micPeak\":%lu,\"translations\":%lu,\"translationErrors\":%lu,"
    "\"liveMode\":%s,\"liveSegments\":%lu,\"liveTranslations\":%lu,\"sourceLanguage\":\"%s\",\"translationPreview\":\"%s\","
    "\"lastEvent\":\"%s\",\"lastCommand\":\"%s\",\"operation\":\"%s\"}",
    (unsigned long)(millis()/1000),(unsigned)WiFi.softAPgetStationNum(),(unsigned)ESP.getCpuFreqMHz(),
    (unsigned long)heap,(unsigned long)minHeap,(unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),(unsigned long)minObservedHeap,
    temperatureText,(double)tempMin,(double)tempMax,
    micOK?"true":"false",spkOK?"true":"false",hudOK?"true":"false",autoListen?"true":"false",commandModeActive?"true":"false",
    fsOK?"true":"false",(unsigned long)fsUsed,(unsigned long)fsTotal,
    (unsigned long)ESP.getFlashChipSize(),(unsigned long)ESP.getPsramSize(),resetCause(),
    photoTested?"true":"false",photoLastOK?"true":"false",cameraBusy?"true":"false",(unsigned long)photoErrors,
    (unsigned long)photosSaved,(unsigned long)photoErrors,(unsigned long)photoLastBytes,(unsigned long)photoLastWidth,(unsigned long)photoLastHeight,(unsigned long)photoLastMs,buttonSnapPending?"true":"false",
    age,(int)lastPCCode,(unsigned long)pcAudioFailures,(unsigned long)wakeClipsSent,(unsigned long)wakeHits,(unsigned long)commandCount,
    (double)micRms,(unsigned long)micPeak,(unsigned long)translationCount,(unsigned long)translationErrors,
    liveModeActive?"true":"false",(unsigned long)liveSegments,(unsigned long)liveTranslations,
    sourceLanguage,translationPreview,event,cmd,operation);
  if(used<0 || used>=(int)sizeof(json))return httpd_resp_send_err(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Status overflow");
  httpd_resp_set_type(req,"application/json");
  httpd_resp_set_hdr(req,"Cache-Control","no-store");
  return httpd_resp_send(req,json,used);
}

esp_err_t dashboardAction(httpd_req_t* req){
  char query[64],name[24];
  if(httpd_req_get_url_query_str(req,query,sizeof(query))!=ESP_OK ||
     httpd_query_key_value(query,"name",name,sizeof(name))!=ESP_OK)
     return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Missing action");
  // STOP has priority even while the live loop is awaiting laptop processing.
  if(strcmp(name,"stoplive")==0){
    if(liveModeActive)liveStopRequested=true;
    httpd_resp_set_status(req,"202 Accepted");
    return httpd_resp_sendstr(req,"Live stop requested");
  }
  uint8_t op=0;
  if(strcmp(name,"pause")==0)op=1;
  else if(strcmp(name,"resume")==0)op=2;
  else if(strcmp(name,"snap")==0)op=3;
  else if(strcmp(name,"beep")==0)op=4;
  else if(strcmp(name,"hud")==0)op=5;
  else if(strcmp(name,"translate")==0)op=6;
  else if(strcmp(name,"live")==0)op=7;
  if(!op)return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Invalid action");
  bool queued=false;
  portENTER_CRITICAL(&webActionMux);
  if(pendingWebAction==0){pendingWebAction=op;queued=true;}
  portEXIT_CRITICAL(&webActionMux);
  if(!queued)return httpd_resp_send_err(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Previous action still queued");
  httpd_resp_set_status(req,"202 Accepted");httpd_resp_set_type(req,"text/plain");
  return httpd_resp_sendstr(req,"Queued");
}

void startDashboard(){
  httpd_config_t cfg=HTTPD_DEFAULT_CONFIG();
  cfg.server_port=80;cfg.max_uri_handlers=4;
  cfg.stack_size=8192;cfg.lru_purge_enable=true;
  cfg.recv_wait_timeout=5;cfg.send_wait_timeout=5;
  if(httpd_start(&dashboard,&cfg)!=ESP_OK){Serial.println("Dashboard web server START FAILED");markEvent("Web server start failed");return;}
  httpd_uri_t root={};root.uri="/";root.method=HTTP_GET;root.handler=dashboardRoot;
  httpd_uri_t status={};status.uri="/api/status";status.method=HTTP_GET;status.handler=dashboardStatus;
  httpd_uri_t action={};action.uri="/api/action";action.method=HTTP_POST;action.handler=dashboardAction;
  esp_err_t a=httpd_register_uri_handler(dashboard,&root);
  esp_err_t b=httpd_register_uri_handler(dashboard,&status);
  esp_err_t c=httpd_register_uri_handler(dashboard,&action);
  Serial.printf("Dashboard: http://%s/ (handlers %d %d %d)\n",WiFi.softAPIP().toString().c_str(),a,b,c);
}

void setup(){
  Serial.begin(115200);delay(700);
  Serial.println("\n=== SMART GLASSES V3 INTEGRATED ===");
  initTemp();startHUD();
  xTaskCreatePinnedToCore(monitorTask,"monitor",3072,nullptr,1,nullptr,0);
  pinMode(SPK_EN,OUTPUT);digitalWrite(SPK_EN,LOW);
  fsOK=LittleFS.begin(false);
  WiFi.mode(WIFI_AP);bool ap=WiFi.softAP(SSID,PASSWORD);
  Serial.printf("Wi-Fi AP %s at %s\n",ap?"READY":"FAILED",WiFi.softAPIP().toString().c_str());
  pinMode(PIC_BUTTON,INPUT_PULLUP);
  cameraMutex=xSemaphoreCreateMutex();
  Serial.println("OV5640 on-demand: not initialized during voice standby");
  if(cameraMutex){
    BaseType_t taskOK=xTaskCreatePinnedToCore(cameraButtonTask,"cameraButton",4096,nullptr,1,nullptr,1);
    if(taskOK!=pdPASS)Serial.println("Camera button task unavailable");
  }
  mic.setPins(MIC_BCLK,MIC_WS,-1,MIC_DATA);
  micOK=mic.begin(I2S_MODE_STD,MIC_RATE,I2S_DATA_BIT_WIDTH_32BIT,I2S_SLOT_MODE_STEREO);
  spk.setPins(SPK_BCLK,SPK_WS,SPK_DATA,-1);
  spkOK=spk.begin(I2S_MODE_STD,PCM_RATE,I2S_DATA_BIT_WIDTH_16BIT,I2S_SLOT_MODE_STEREO);
  startDashboard();
  showHUD("ULTRON READY","Say: Wake up");
  operation="IDLE";markEvent("Integrated system ready");
  menu();status();
}
// Dashboard/Serial controls also work during the persistent command state.
// A queued physical GPIO41 capture can be handled between audio clips.
void serviceControls() {
  uint8_t webOp=0;
  portENTER_CRITICAL(&webActionMux);
  webOp=pendingWebAction;
  pendingWebAction=0;
  portEXIT_CRITICAL(&webActionMux);
  if(webOp){
    if(webOp==1){autoListen=false;wakeOverlapValid=false;markEvent("Listening paused from dashboard");showHUD("LISTENING","PAUSED");}
    else if(webOp==2){autoListen=true;wakeOverlapValid=false;markEvent("Listening resumed from dashboard");showHUD("ULTRON READY","Say: Wake up");}
    else if(webOp==3){markEvent("Dashboard photo requested");sendPhotoToPC("dashboard");}
    else if(webOp==4){markEvent("Dashboard speaker test");showHUD("SPEAKER","Test beep");beep();}
    else if(webOp==5){keepTranslationOnHUD=false;markEvent("HUD test requested");showHUD("Hello World!","OLED OK");delay(700);}
    else if(webOp==6){markEvent("Dashboard translation requested");translateSavedPhotoOnPC();}
    else if(webOp==7){markEvent("Dashboard LIVE AUTO requested");liveTranslationLoop("LIVE");}
  }
  while(Serial.available()) {
    char c=(char)tolower(Serial.read());
    if(c=='x'){autoListen=false;wakeOverlapValid=false;Serial.println("Listening PAUSED");}
    if(c=='g'){autoListen=true;wakeOverlapValid=false;Serial.println("Listening RESUMED");}
    if(c=='s')status();
    if(c=='t')beep();
    if(c=='p')playMemo();
    if(c=='c')sendPhotoToPC("serial");
    if(c=='l')translateSavedPhotoOnPC();
    if(c=='v' && !liveModeActive)liveTranslationLoop("LIVE");
  }
  if(buttonSnapPending) {
    buttonSnapPending=false;
    Serial.println("Processing queued GPIO41 photo...");
    sendPhotoToPC("button");
  }
}

void listenForOneCommand() {
  commandModeActive = true;
  operation="WAIT COMMAND";
  wakeOverlapValid=false;
  markEvent("Command mode active: waiting for one command");
  showHUD("LISTENING", "Say one command");
  Serial.println("COMMAND MODE: listening until a recognized command or spoken wrong command.");
  Serial.println("Silence / partial / unsure audio will NOT end this mode.");

  uint32_t clips=0;
  while(autoListen && micOK && spkOK && WiFi.softAPgetStationNum()) {
    serviceControls();
    if(!autoListen) break;  // User explicitly paused it.
    operation="WAIT COMMAND";
    showHUD("LISTENING","Record/Play/Snap");
    String reply=uploadAudio("command",COMMAND_SECONDS);
    clips++;
    Serial.printf("COMMAND clip %lu: %s\n",(unsigned long)clips,reply.c_str());

    // Network error: retry. No guess and no "wrong command" prompt.
    if(!reply.startsWith("CMD=")) {
      markEvent("Command HTTP/audio error; retrying");
      delay(80);
      continue;
    }

    if(reply.startsWith("CMD=NO_SPEECH") || reply.startsWith("CMD=AMBIGUOUS") ||
       reply.startsWith("CMD=WAKE_ECHO")) {
      // Silent, clipped, noisy, or echoing windows are not wrong commands.
      // Audio overlap stays on for the next consecutive command clip.
      continue;
    }

    if(reply.startsWith("CMD=RECORD_AUDIO") || reply.startsWith("CMD=PLAY_AUDIO") ||
       reply.startsWith("CMD=SNAP_PHOTO") || reply.startsWith("CMD=TRANSLATE") ||
       reply.startsWith("CMD=STATUS") || reply.startsWith("CMD=LIVE")) {
      Serial.println("COMMAND RECOGNIZED: executing once");
      commandModeActive=false;
      wakeOverlapValid=false;
      execute(reply);
      break;
    }

    if(reply.startsWith("CMD=UNKNOWN")) {
      Serial.println("SPOKEN INVALID COMMAND: replying 'Wrong command'");
      commandModeActive=false;
      wakeOverlapValid=false;
      execute(reply);
      break;
    }
    // Unrecognized status codes are treated as retryable, not actions.
  }

  commandModeActive=false;
  wakeOverlapValid=false;
  operation="IDLE";
  if(autoListen) {
    if(!keepTranslationOnHUD)showHUD("ULTRON READY","Say: Wake up");
    Serial.println("Command session ended. Back to wake standby.");
  } else showHUD("LISTENING","PAUSED");
  // Allow speaker output to settle before re-entering wake detection.
  delay(250);
}

void loop(){
  serviceControls();
  if(!autoListen || !micOK || !spkOK || !WiFi.softAPgetStationNum()) {
    static uint32_t lastHud=0;
    if(hudOK && millis()-lastHud>6000){
      lastHud=millis();
      if(!autoListen)showHUD("LISTENING","PAUSED");
      else if(!WiFi.softAPgetStationNum())showHUD("WAIT FOR PC","Wi-Fi connect");
      else showHUD("PERIPHERAL ERROR","Check dashboard");
    }
    delay(100);return;
  }
  // Wake phase: overlapping 2-second windows for "Wake up".
  String wake=uploadAudio("wake",WAKE_SECONDS);
  if(buttonSnapPending) return; // Main loop handles pending photo on next pass.
  if(!wake.startsWith("WAKE=YES")) return;
  wakeOverlapValid=false;  // Never reuse wake phrase frames for commands.
  wakeHits++;markEvent("Wake up recognized");operation="ACKNOWLEDGMENT";
  showHUD("WAKE UP","Yes, sir");
  Serial.printf("WAKE DETECTED: Wake up (window %lu)\n",(unsigned long)wakeClipsSent);
  prompt("yes_sir");
  // The previous 1500ms dead time caused commands spoken promptly to be lost.
  // Instead, start command mode immediately after the audio prompt and a brief
  // microphone-buffer drain. Tell the user to speak after "Yes, sir" finishes.
  flushCommandMicrophone();
  listenForOneCommand();
}
