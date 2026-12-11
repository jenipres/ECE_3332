# Ultron V3.5 — Multilingual Live Auto + Photo Translation Speech (TEST BUILD)

**This is an integration prototype, not a production-ready or hardware-verified release.**
It starts from your V3.4 Tesseract + Node-RED + Vosk system. Back up that working system before changing anything. The OV5640 camera's earlier SCCB `0x106` failure is a **separate, unresolved hardware issue**; Live mode can be tested without the camera.

## Features

- **Wake up → Snap:** takes a photo with OV5640 and saves it to the PC; dashboard and GPIO41 also supported (provided the camera hardware responds).
- **Wake up → Translate:** reuses the latest photo, Tesseract OCR → Node-RED/Google English translation → OLED, then speaks the English translation through the MAX98357A.
- **Wake up → Live / Live Auto:** repeated **4-second listening windows**; PC `faster-whisper` auto-detects language, Google translates text, and `edge-tts` generates speech for OLED + speaker.
- **Foreign speech → English** automatically. **English speech → last detected partner language**, or the configured default (Spanish). Example: Russian speech → English; then English → Russian. Say *Live Russian* to select Russian before hearing a partner.
- **Stop Live:** say "Stop live" in English at a recording window, click **Stop Live** on the dashboard, or pause listening. Then returns to wake-word standby.
- Existing **Record, Playback, Status**, speaker prompts, saved photos, and dashboard retained.

**Important limitation:** This is **phrase-by-phrase**, not gapless simultaneous translation. The glasses collect 4 seconds of microphone data, wait for the laptop to process and speak it, then resume listening; speech that occurs during processing/playback is missed. Multiple people talking at once will not reliably translate. There is no guaranteed coverage of every world language; see below.

## 1. Copy files and install dependencies (Windows)

1. Back up your working `FINAL` Arduino folder and `ultron_pc_server.py` / Node-RED flow.
2. Extract this ZIP to a new folder, for example `C:\Ultron_V3_5`.
3. **Copy your existing Vosk model directory**, usually `vosk-model-small-en-us-0.15`, into the same folder as `ultron_pc_server.py`.
4. Keep the included `prompts` files, or replace with your preferred working WAV prompts.
5. In Command Prompt, change directory to your extracted folder and install:

   ```bat
   py -m pip install -r requirements.txt
   py -m pip install -r requirements_live.txt
   ```

6. Install Tesseract OCR separately with `eng` + `spa` traineddata, as in V3.4. Windows default install path is `C:\Program Files\Tesseract-OCR\tesseract.exe`. For other OCR languages, install the relevant Tesseract traineddata and update `ULTRON_OCR_LANGUAGES`. **Whisper handles multilingual LIVE speech; Tesseract only handles printed photo text**.
7. Keep your working Node.js / Node-RED installation. To pre-download the Whisper model while your laptop has internet, optionally run:
   ```bat
   py -c "from faster_whisper import WhisperModel; WhisperModel('base', device='cpu', compute_type='int8'); print('Whisper ready')"
   ```

### First Whisper run

The PC downloads the multilingual `faster-whisper` **base** model automatically on its first Live request; this requires internet and may use hundreds of MB. It runs on the laptop CPU in int8 mode, *not* on the ESP32. Start with `base` for speed. If accuracy is poor and your laptop can handle it, set before starting Python:

```bat
set "ULTRON_WHISPER_MODEL=small"
```

Do not use `base.en` or `small.en`; those are English-only. No extra Vosk foreign models are needed for Live.

## 2. Import the updated Node-RED flow

1. Open `http://127.0.0.1:1880` after running `node-red`.
2. **Disable the old Ultron translation flow tab** that served `/ultron-translate` (and duplicate `/text-entry`, `/translation`, etc.). Keep one copy of each endpoint.
3. Import `Ultron_Teammate_NodeRED_Final_Flow.json` from this V3.5 ZIP. Click Deploy.
4. Configure the *new flow's* environment variables: `ULTRON_TRANSLATE_MODE` = `google`, and `GOOGLE_TRANSLATE_API_KEY` = your authorized restricted key. Set the type to **String** if entering a literal in the flow editor (not **env** unless that OS variable really exists). Do not share the key.
5. Restart Node-RED if you configured a process-level key. Verify `http://127.0.0.1:1880/ultron-translation-health` says `mode: google` and `api_key_configured: true`.
6. This flow now accepts `target_language`, e.g. `en`, `ru`, `es`, `zh`, and automatically detects the incoming text's source language via Google Translation.

**The computer needs both networks:** one adapter connected to the ESP32 SoftAP `SmartGlasses` or `SmartGlasses_Debug`, **and a separate internet connection** via Ethernet / USB tethering / second Wi-Fi adapter, for Google Translation and Edge TTS. Check that the PC still has `192.168.4.2` on the ESP32 network. The ESP32 is `192.168.4.1`.

**TTS note:** This prototype uses community `edge-tts` (online Microsoft Edge read-aloud interface), not an official supported API; it may fail or change without notice. If unavailable, the HUD still shows translated text while the server logs `TTS WARNING` / `speech_ready=false`. Google translation API key does not authorize Google's TTS API; they are separate products.

## 3. Start the servers

In separate Command Prompt windows:

**Node-RED:**
```bat
node-red
```

**Python server** (from this extracted directory, where Vosk model is located):
```bat
set "ULTRON_TRANSLATE_BACKEND=tesseract_nodered"
set "ULTRON_NODE_RED_URL=http://127.0.0.1:1880/ultron-translate"
set "ULTRON_LIVE_TARGET=es"
set "ULTRON_PHOTO_ROTATE=90"
py ultron_pc_server.py
```

Alternative: double-click `Ultron_Server_Menu.bat`, choose **3 Start BOTH**. If your Google key is set only in a separate Command Prompt's temporary environment, the launcher will not automatically inherit it; configure the key where Node-RED actually starts.

**Rotate photo:** `ULTRON_PHOTO_ROTATE=90` rotates new photos clockwise as requested earlier; use `0` if your current capture is already upright. A flipped (mirrored) image is different from a 90-degree rotation. Keep `ULTRON_OCR_FLIP=0` unless your camera photo really needs mirroring.

## 4. Upload Arduino firmware

- Copy **both** `FINAL/FINAL.ino` and `FINAL/dashboard_page.h` into the same Arduino sketch folder named `FINAL`.
- Arduino IDE: ESP32S3 Dev Module, Arduino ESP32 core 3.x, 8 MB flash, PSRAM disabled. Install Adafruit GFX, Adafruit SSD1306, ArduinoJson 7 as in V3.4.
- Compile then upload. This package keeps the V3.4 mirror-fix camera baseline at QVGA 320×240 to conserve RAM; change it only after hardware repair and a successful memory test. This ZIP does not fix `OV5640 0x106` detection failures.
- Open Serial Monitor at **115200**. Connect the PC to the ESP32 network and keep separate internet access.

### Test order

1. On PC visit `http://127.0.0.1:5000/live/status` (Python running) and `http://127.0.0.1:1880/ultron-translation-health` (Node-RED running).
2. On the ESP32 dashboard `http://192.168.4.1`, test existing **HUD** / **speaker**, then **Start Live Auto** to bypass Vosk command detection for the first test.
3. Say slowly in Spanish: **"Hola, ¿cómo estás?"** during the 4s recording window. The HUD should show English; the speaker should say English if online Edge TTS succeeds.
4. After that, say in English: **"I am doing well."** If Spanish was just detected, it should translate into Spanish; the OLED displays Latin-script Spanish and speaker speaks Spanish.
5. To test English → Russian *before* a Russian partner speaks, run `py set_live_target.py`, select **Russian**, then start Live. Or say **"Wake up" → "Live Russian"** (may be less reliable than the PC menu initially).
6. Say **"Stop live"** in one input window, or use the dashboard **Stop Live** button. You should return to wake-phrase listening. The dashboard **Start Live Auto** button also works without the wake command.
7. When your camera is operational: Snap Spanish text; Translate. The **same saved photo** is reused, the English appears on OLED, and its translation is spoken.

### Debug checkpoints

- Vosk wake/commands: `WAKE HIT` / `COMMAND: ... => CMD=LIVE`.
- Whisper: `LIVE STT: lang=es prob=... RMS=...`.
- Node-RED translation: `LIVE TRANSLATED: es->en ...`.
- Speech generation: `speech=True` or `TTS WARNING`.
- ESP32 speaker: `TTS: OK, played ... seconds`.
- If Live repeatedly says silence when you speak, inspect printed RMS and lower `ULTRON_LIVE_RMS` from default 100 toward 50. Watch for false positives in quiet rooms.
- If Whisper misdetects languages in short utterances, speak a full sentence and consider `ULTRON_WHISPER_MODEL=small`.
- On a 128x32 OLED, **non-Latin scripts are romanized/transliterated**, e.g. Russian appears in Latin characters. The PC retains original Unicode text and TTS speaks the native-language text. True Chinese/Cyrillic glyph display requires additional OLED font rendering and may not fit.
- Internet/ENOTFOUND? Keep second connection and verify DNS `nslookup translation.googleapis.com`.

### Supported directions

Multilingual Whisper *automatically detects* the spoken source language. Node-RED Google can translate to many language codes; Edge TTS voice availability varies by locale. This prototype's predefined choices include Spanish, Russian, Mandarin Chinese, Japanese, French, German, Korean, Italian, Portuguese, Arabic and Hindi. **Not every language is supported or reliably identified.** English → foreign requires a partner-language default if none has yet been detected; Spanish is the initial default.

### Privacy and safety

- Live mode sends microphone audio over your trusted ESP32 Wi-Fi to the PC. The **recognized text** goes online to Google Translation; the **translated text** goes to the online TTS service. Get the consent of conversation participants.
- Keep your authorized Cloud API key out of source code, public repositories, screenshots, and committed Node-RED flows. Use restricted credentials and monitor billing/quota.
- MAX98357A playback volume is deliberately conservative because earlier tests saw a brownout with loud audio. Test at low volume away from ears.
- Avoid changing the camera power and SCCB wiring based on software tests alone; the previously observed camera `0x106` error requires hardware investigation.

### References used in this integration

- faster-whisper repository: https://github.com/SYSTRAN/faster-whisper (multilingual transcription and integrated VAD)
- Vosk models and grammar: https://alphacephei.com/vosk/models
- edge-tts project: https://github.com/rany2/edge-tts (experimental online speech synthesis)
- Node-RED HTTP cookbook: https://cookbook.nodered.org/http/post-json-data-to-a-flow

All performance results are unverified on your PCB. Local Python syntax, Node-RED function logic, and mock response/routing tests were performed. The Arduino sketch still requires a full compile and hardware test in your Arduino IDE.
