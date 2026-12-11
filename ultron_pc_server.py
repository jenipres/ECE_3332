"""ULTRON V3 Integrated Companion PC server (wake phrase: Wake up). Vosk offline transcription; ESP32 streams short PCM windows.
Camera supports voice Snap and the physical button. Requires: py -m pip install vosk
"""
import json
import re
import wave
import os
import math
import html
import unicodedata
import time
from datetime import datetime
from urllib.request import Request, urlopen
from pathlib import Path
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse, parse_qs
from ultron_live import LiveEngine
LIVE = LiveEngine(Path(__file__).resolve().parent)
from vosk import KaldiRecognizer, Model, SetLogLevel

BASE=Path(__file__).resolve().parent
# tesseract_nodered is the final system: saved JPEG -> local Tesseract ->
# teammate's Node-RED Google Translate flow -> English -> OLED.
# Legacy modes: demo, google, nodered (POST JPEG to the previous /read-image).
TRANSLATE_BACKEND=os.environ.get("ULTRON_TRANSLATE_BACKEND","tesseract_nodered").strip().lower()
NODE_RED_URL=os.environ.get("ULTRON_NODE_RED_URL","http://127.0.0.1:1880/ultron-translate")
MAX_PHOTO_BYTES=350000

RATE=16000
MEMO_FILE=BASE/"recordings"/"ultron_memo.pcm"
MAX_MEMO_BYTES=32*RATE*2
MODELS=("vosk-model-small-en-us-0.15","vosk-model-small-en-us-0.22","vosk-model-en-us-0.22")
model_dir=next((BASE/name for name in MODELS if (BASE/name).is_dir()),None)
if model_dir is None: raise SystemExit("Vosk model missing next to this .py file")
SetLogLevel(-1)
print("Loading Vosk:",model_dir.name,flush=True)
model=Model(str(model_dir))

# V2.9: use common vocabulary wake phrase instead of "Hey Ultron".
# Keep [unk] in restricted grammar for non-wake speech.
WAKE_PHRASE="wake up"
WAKE_GRAMMAR=["wake up", "[unk]"]
# Short command vocabulary: common, clearly spoken words first. Vosk documents
# constrained grammars for limited command sets. [unk] reduces forced matches.
# Avoid obscure/unsupported words: watch server startup logs if unsure.
COMMAND_GRAMMAR=["record", "recording", "start recording",
                 "play", "playback", "play back", "play recording",
                 "status", "system status", "snap", "take picture", "take a picture",
                 "translate", "translation", "translate text", "translate photo", "read text",
                 "live", "live auto", "live translation", "live translate", "live spanish", "live russian", "live chinese", "live japanese", "live french", "live german", "live korean", "live italian",
                 "[unk]"]

# "Wrong command" only when general Vosk heard actual speech rather than a
# quiet/noisy window. Tune after inspecting the printed RMS values from your mic.
# At the observed V3 idle RMS around 55, this avoids many false cancellations.
MIN_KNOWN_COMMAND_RMS = 35
MIN_WRONG_COMMAND_RMS = 105
BACKGROUND_FILLERS = {"um", "uh", "eh", "the", "it", "and", "yeah", "okay"}

def pcm_rms(pcm):
    """16-bit little-endian mono. Python on Windows/Raspberry Pi is little-endian."""
    if not pcm:
        return 0.0
    samples = memoryview(pcm).cast('h')
    return math.sqrt(sum(int(v) * int(v) for v in samples) / len(samples))

def classify_command_audio(general, focused, rms):
    """Return one command, NO_SPEECH, AMBIGUOUS, or UNKNOWN.

    UNKNOWN is reserved for audible, transcribed speech that is not a supported
    command. Empty audio and residual WAKE UP echoes should not close command mode.
    """
    g = clean(general)
    f = clean(focused)
    primary = command(f)
    secondary = command(g)

    if rms < MIN_KNOWN_COMMAND_RMS:
        return "NO_SPEECH", g or f
    if primary != "UNKNOWN" and secondary != "UNKNOWN" and primary != secondary:
        # "Live Russian" may be decoded as just "Live" by one recognizer.
        if primary.startswith("LIVE_") and secondary == "LIVE":
            return primary, f
        if secondary.startswith("LIVE_") and primary == "LIVE":
            return secondary, g
        return "AMBIGUOUS", f + ' | ' + g
    if primary != "UNKNOWN":
        return primary, f
    if secondary != "UNKNOWN":
        return secondary, g

    if not g or g == "unk" or wake(g):
        return "NO_SPEECH", g or f
    # Restricted decoding occasionally guesses a word from a silent window.
    # Only unrestricted recognition is allowed to prove a wrong command.
    if rms < MIN_WRONG_COMMAND_RMS or g in BACKGROUND_FILLERS:
        return "NO_SPEECH", g
    return "UNKNOWN", g


def transcribe(pcm,grammar=None):
    rec=KaldiRecognizer(model,RATE,json.dumps(grammar)) if grammar else KaldiRecognizer(model,RATE)
    parts=[]
    for i in range(0,len(pcm),4000):
        if rec.AcceptWaveform(pcm[i:i+4000]):parts.append(json.loads(rec.Result()).get("text",""))
    parts.append(json.loads(rec.FinalResult()).get("text",""))
    return " ".join(t for t in parts if t).strip()

def clean(text):return " ".join(re.findall(r"[a-z]+",text.lower()))

def wake(text):
    # Require BOTH words adjacent; do not trigger on "wake" or "up" alone.
    tokens=clean(text).split()
    return any(tokens[i:i+2]==["wake","up"] for i in range(len(tokens)-1))

def command(text):
    """Map clear, isolated post-wake speech to the ESP32's existing command codes."""
    s=clean(text)
    w=s.split()
    if not w or s=="unk":
        return "UNKNOWN"
    # Live Auto is a new command; optional language sets English response target.
    if s in ("live", "live auto", "live translation", "live translate"):
        return "LIVE"
    for lang in ("spanish", "russian", "chinese", "japanese", "french", "german", "korean", "italian"):
        if s in ("live " + lang, "live in " + lang):
            return "LIVE_" + {"spanish":"ES","russian":"RU","chinese":"ZH","japanese":"JA", "french":"FR", "german":"DE", "korean":"KO", "italian":"IT"}[lang]
    # STOP/CANCEL is not implemented in this firmware. It is a wrong command,
    # not a request to start recording.
    if any(k in w for k in ("stop", "cancel", "end")):
        return "UNKNOWN"
    # Prefer exact short commands or ordinary phrases, not arbitrary text.
    if s in ("record", "recording", "start recording", "begin recording", "record audio"):
        return "RECORD_AUDIO"
    if s in ("play", "playback", "play back", "play recording", "play memo", "replay"):
        return "PLAY_AUDIO"
    if s in ("status", "system status", "get status", "diagnostics"):
        return "STATUS"
    if s in ("snap", "snapshot", "take picture", "take a picture", "photo", "take photo"):
        return "SNAP_PHOTO"
    if s in ("translate", "translation", "translate text", "translate photo",
             "translate this", "read text", "read and translate", "translate image"):
        return "TRANSLATE"
    return "UNKNOWN"


# Pre-recorded Windows SAPI response files: 16 kHz 16-bit mono WAV.
# Converted to raw PCM by this server before sending to ESP32.
def read_prompt(name):
    file=BASE/"prompts"/(name+".wav")
    if not file.is_file():return None
    with wave.open(str(file),"rb") as w:
        if w.getnchannels()!=1 or w.getsampwidth()!=2 or w.getframerate()!=RATE:
            print("Wrong prompt WAV format:",file.name)
            return None
        return w.readframes(w.getnframes())


# OCR and translation run on the PC / future Raspberry Pi, never the ESP32.
# Local Tesseract OCR needs installed language packs. Node-RED Google Translate
# requires internet access from the PC.
def to_hud_ascii(value):
    # Adafruit SSD1306 built-in 5x7 font does not handle arbitrary UTF-8.
    # Keep full Unicode translation in PC logs; send ASCII display text to OLED.
    text=unicodedata.normalize("NFKD",str(value))
    return "".join(ch if 32<=ord(ch)<=126 or ch=='\n' else " " for ch in text)

def translate_jpeg(jpeg):
    if TRANSLATE_BACKEND in ("tesseract_nodered", "tesseract"):
        # Process the saved JPEG here on the PC; Node-RED only translates TEXT.
        # No additional photo is captured. No teammate-specific exec path needed.
        from ultron_ocr_multilingual import extract_photo_ocr
        start = time.monotonic()
        ocr = extract_photo_ocr(jpeg, output_directory=BASE / "photos")
        source = str(ocr.get("recognized_text") or "").strip()[:1200]
        if not source:
            print("TRANSLATE OCR: No readable text above confidence threshold", flush=True)
            return {"ok": False, "status": "no_text", "source_text": "",
                    "translated_text": "", "hud_text": "",
                    "ocr_word_count": 0,
                    "ocr_average_confidence": 0}
        request_payload = json.dumps({"source_text": source,
                                      "target_language": "en",
                                      "word_count": ocr["word_count"],
                                      "average_confidence": ocr["average_confidence"],
                                      "ocr_engine": ocr.get("ocr_engine", "tesseract")},
                                     ensure_ascii=False).encode("utf-8")
        req = Request(NODE_RED_URL, data=request_payload, method="POST",
                      headers={"Content-Type": "application/json"})
        print(f"TRANSLATE OCR: sending {len(source)} recognized chars to Node-RED: {NODE_RED_URL}", flush=True)
        with urlopen(req, timeout=35) as response:
            raw = response.read(16384)
        try:
            result = json.loads(raw.decode("utf-8"))
        except (ValueError, UnicodeDecodeError) as exc:
            raise RuntimeError("Node-RED did not respond with valid UTF-8 JSON") from exc
        if not result.get("ok") or result.get("status") != "ready":
            return {"ok": False, "status": str(result.get("status") or "translation_error"),
                    "source_text": source, "translated_text": "", "hud_text": "",
                    "message": str(result.get("message") or "")[:180]}
        english = html.unescape(str(result.get("translated_text") or "")).strip()
        if not english:
            return {"ok": False, "status": "empty_translation", "source_text": source,
                    "translated_text": "", "hud_text": ""}
        print(f"TRANSLATE COMPLETE: OCR {ocr['duration_ms']} ms, "
              f"total {int((time.monotonic()-start)*1000)} ms", flush=True)
        return {"ok": True, "status": "ready", "source_text": source,
                "translated_text": english[:1200],
                "hud_text": to_hud_ascii(english)[:1200],
                "source_language": str(result.get("source_language") or "auto")[:10],
                "ocr_word_count": ocr["word_count"],
                "ocr_average_confidence": ocr["average_confidence"],
                "ocr_engine": ocr.get("ocr_engine", "unknown")}
    if TRANSLATE_BACKEND=="demo":
        return {"ok":True,"status":"ready", "source_text":"Demo mode - no OCR",
                "translated_text":"HELLO WORLD - DEMO ONLY", "source_language":"--",
                "hud_text":"HELLO WORLD - DEMO ONLY"}
    if TRANSLATE_BACKEND=="nodered":
        # The supplied standalone sketch POSTS image/jpeg to a Node-RED flow.
        # This wrapper keeps Ultron in SoftAP mode and forwards over the PC.
        req=Request(NODE_RED_URL,data=jpeg,method="POST",
                    headers={"Content-Type":"image/jpeg"})
        with urlopen(req,timeout=55) as r:
            payload=r.read(16384)
        result=json.loads(payload.decode("utf-8"))
        if result.get("status")=="uploaded":
            return {"ok":False,"status":"upload_only", "source_text":"",
                    "translated_text":"", "hud_text":"", "source_language":"--"}
        text=str(result.get("translated_text") or "")
        if not result.get("ok") or result.get("status")!="ready" or not text:
            return {"ok":False,"status":str(result.get("status") or "no_text")}
        return {"ok":True,"status":"ready",
                "source_text":str(result.get("source_text") or "")[:1200],
                "translated_text":text[:1200],"hud_text":to_hud_ascii(text)[:1200],
                "source_language":str(result.get("source_language") or "--")[:10]}
    if TRANSLATE_BACKEND!="google":
        raise RuntimeError("Invalid ULTRON_TRANSLATE_BACKEND (tesseract_nodered, google, nodered, demo)")

    # Official Google Cloud Python client libraries; ADC credentials are on PC.
    from google.cloud import vision
    from google.cloud import translate_v2 as translate
    vision_client=vision.ImageAnnotatorClient()
    image=vision.Image(content=jpeg)
    ocr=vision_client.text_detection(image=image)
    if ocr.error.message:
        raise RuntimeError("Google Vision: " + ocr.error.message)
    source=ocr.text_annotations[0].description.strip() if ocr.text_annotations else ""
    if not source:
        return {"ok":False,"status":"no_text", "source_text":"",
                "translated_text":"", "hud_text":"", "source_language":"--"}
    # Limit backend cost and OLED transfer size; full images are saved on PC.
    source=source[:1200]
    translation_client=translate.Client()
    result=translation_client.translate(source, target_language="en", format_="text")
    english=html.unescape(str(result.get("translatedText") or "")).strip()
    if not english:
        return {"ok":False,"status":"empty_translation", "source_text":source,
                "translated_text":"", "hud_text":"", "source_language":"--"}
    return {"ok":True,"status":"ready","source_text":source,
            "translated_text":english[:1200],"hud_text":to_hud_ascii(english)[:1200],
            "source_language":str(result.get("detectedSourceLanguage") or "--")[:10]}

def save_photo(jpeg,source):
    """Save/rotate the real capture before OCR; clockwise degrees are configurable."""
    folder=BASE/"photos";folder.mkdir(parents=True,exist_ok=True)
    allowed=("voice","button","serial","dashboard","translate")
    origin=source if source in allowed else "unknown"
    name=f"ultron_{datetime.now().strftime('%Y%m%d_%H%M%S_%f')}_{origin}.jpg"
    path=folder/name
    try:
        angle=int(os.environ.get("ULTRON_PHOTO_ROTATE","90"))%360
        if angle:
            from PIL import Image
            from io import BytesIO
            with Image.open(BytesIO(jpeg)) as image:
                image.convert("RGB").rotate(-angle,expand=True).save(path,"JPEG",quality=95)
            print(f"SNAP: rotated saved image {angle} degrees clockwise",flush=True)
        else:
            path.write_bytes(jpeg)
    except Exception as exc:
        print(f"PHOTO ROTATION WARNING: {exc}. Saving original.",flush=True)
        path.write_bytes(jpeg)
    return name


def latest_photo_path():
    """Select the most recent Snap/button/dashboard photo saved on this PC."""
    folder=BASE/"photos"
    if not folder.is_dir():
        return None
    images=list(folder.glob("ultron_*.jpg"))
    return max(images,key=lambda f:f.stat().st_mtime_ns) if images else None


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        route=urlparse(self.path).path
        if route=="/health":return self.respond(200,b"ULTRON V3.1 PERSISTENT COMMAND SERVER READY", "text/plain")
        # Read-only preview for the ESP32 diagnostic dashboard.
        # This is served by the PC, never stored in ESP32 RAM/flash.
        if route=="/latest-photo":
            latest=latest_photo_path()
            if latest is None:return self.respond(404,b"NO_PHOTO","text/plain")
            return self.respond(200,latest.read_bytes(),"image/jpeg")
        if route=="/live/status":
            return self.respond_json(200,{"ok":True,"target_language":LIVE.target_language,
                "partner_language":LIVE.partner_language,"last_result":LIVE.last_result,
                "model":os.getenv("ULTRON_WHISPER_MODEL","base")})
        if route=="/live/audio":
            speech_id=parse_qs(urlparse(self.path).query).get("id",[""])[0]
            pcm=LIVE.get_speech(speech_id)
            if pcm is None:return self.respond(404,b"NO_SPEECH", "text/plain")
            return self.respond(200,pcm,"application/octet-stream")
        if route=="/memo":
            if not MEMO_FILE.is_file():return self.respond(404,b"NO_MEMO","text/plain")
            data=MEMO_FILE.read_bytes()
            return self.respond(200,data,"application/octet-stream")
        if route.startswith("/prompt/"):
            name=route.removeprefix("/prompt/")
            allowed={"yes_sir","recording_started","recording_done","playback_complete","no_memo","status","unknown","wrong_command","error","photo_taken"}
            if name not in allowed:return self.respond(404,b"NOT_FOUND","text/plain")
            audio=read_prompt(name)
            # Compatibility: if the new phrase hasn't been installed, the
            # existing unknown-voice file still plays instead of a beep.
            if audio is None and name == "wrong_command":
                audio=read_prompt("unknown")
            if audio is None:return self.respond(404,b"PROMPT_MISSING","text/plain")
            return self.respond(200,audio,"application/octet-stream")
        return self.respond(404,b"NOT_FOUND","text/plain")

    def do_POST(self):
        route=urlparse(self.path)
        if route.path=="/live/config":
            try:
                n=int(self.headers.get("Content-Length","0"))
                if n<2 or n>1024:return self.respond_json(413,{"ok":False,"status":"bad_size"})
                data=json.loads(self.rfile.read(n).decode("utf-8"))
                code=LIVE.set_target(data.get("target_language","es"))
                return self.respond_json(200,{"ok":True,"target_language":code})
            except Exception as exc:
                return self.respond_json(400,{"ok":False,"status":"invalid_target","message":str(exc)[:100]})
        if route.path=="/live/chunk":
            if self.headers.get("X-Audio-Format")!="pcm_s16le_16000_mono":
                return self.respond_json(415,{"ok":False,"status":"bad_format"})
            try:n=int(self.headers.get("Content-Length","0"))
            except ValueError:return self.respond_json(400,{"ok":False,"status":"bad_length"})
            if n<32000 or n>240000 or n%2:return self.respond_json(413,{"ok":False,"status":"bad_length"})
            pcm=self.rfile.read(n)
            if len(pcm)!=n:return self.respond_json(400,{"ok":False,"status":"incomplete_audio"})
            result=LIVE.live_chunk(pcm)
            return self.respond_json(200 if result.get("ok") else 502,result)
        if route.path=="/translate-latest":
            # Voice/dashboard Translate deliberately sends NO new JPEG.
            # Reuse the most recently stored photo from Snap or GPIO41.
            latest=latest_photo_path()
            if latest is None:
                print("TRANSLATE: No saved photo. Use Snap or GPIO41 first.",flush=True)
                return self.respond_json(404,{"ok":False,"status":"no_photo",
                    "message":"Take a photo first using Snap, GPIO41, or dashboard"})
            try:
                jpeg=latest.read_bytes()
                if not (1000<=len(jpeg)<=MAX_PHOTO_BYTES and
                        jpeg.startswith(b"\xff\xd8") and jpeg.endswith(b"\xff\xd9")):
                    return self.respond_json(422,{"ok":False,"status":"invalid_saved_photo"})
                print(f"TRANSLATE: reusing photos/{latest.name} ({len(jpeg)} bytes); NO capture",flush=True)
                result=translate_jpeg(jpeg)
                if result.get("ok"):
                    result.update(LIVE.photo_speech(result.get("translated_text", ""), "en"))
                if result.get("ok"):
                    print(f"TRANSLATE: source language={result.get('source_language')}; "
                          f"original={result.get('source_text')!r}; "
                          f"english={result.get('translated_text')!r}",flush=True)
                else:
                    print(f"TRANSLATE: no result ({result.get('status')})",flush=True)
                return self.respond_json(200,result)
            except Exception as exc:
                print(f"TRANSLATE BACKEND ERROR: {type(exc).__name__}: {exc}",flush=True)
                return self.respond_json(502,{"ok":False,"status":"backend_error",
                                          "message":str(exc)[:160]})
        if route.path in ("/photo", "/translate"):
            if self.headers.get("Content-Type")!="image/jpeg":
                return self.respond(415,b"EXPECTED_JPEG","text/plain")
            try:n=int(self.headers.get("Content-Length","0"))
            except ValueError:return self.respond(400,b"BAD_LENGTH","text/plain")
            if not 1000<=n<=MAX_PHOTO_BYTES:return self.respond(413,b"PHOTO_SIZE_INVALID","text/plain")
            jpeg=self.rfile.read(n)
            if len(jpeg)!=n or not jpeg.startswith(b"\xff\xd8") or not jpeg.endswith(b"\xff\xd9"):
                return self.respond(400,b"JPEG_INVALID","text/plain")
            source=self.headers.get("X-Photo-Source","unknown")
            name=save_photo(jpeg,source)
            if route.path=="/photo":
                print(f"SNAP: saved photos/{name} ({len(jpeg)} bytes)",flush=True)
                return self.respond(200,b"PHOTO_SAVED","text/plain")
            try:
                result=translate_jpeg(jpeg)
                if result.get("ok"):
                    result.update(LIVE.photo_speech(result.get("translated_text", ""), "en"))
                if result.get("ok"):
                    print(f"TRANSLATE: source language={result.get('source_language')}; "
                          f"original={result.get('source_text')!r}; "
                          f"english={result.get('translated_text')!r}",flush=True)
                else:
                    print(f"TRANSLATE: no result ({result.get('status')})",flush=True)
                return self.respond_json(200,result)
            except Exception as exc:
                print(f"TRANSLATE BACKEND ERROR: {type(exc).__name__}: {exc}",flush=True)
                return self.respond_json(502,{"ok":False,"status":"backend_error", "message":str(exc)[:160]})
        if route.path=="/memo":
            if self.headers.get("X-Audio-Format")!="pcm_s16le_16000_mono":return self.respond(415,b"BAD_AUDIO_FORMAT","text/plain")
            try:n=int(self.headers.get("Content-Length","0"))
            except ValueError:return self.respond(400,b"BAD_LENGTH","text/plain")
            if n<2 or n>MAX_MEMO_BYTES or n%2:return self.respond(400,b"BAD_MEMO_SIZE","text/plain")
            MEMO_FILE.parent.mkdir(parents=True,exist_ok=True)
            temp=MEMO_FILE.with_suffix(".part")
            received=0
            try:
                self.connection.settimeout(20)
                with temp.open("wb") as f:
                    while received<n:
                        chunk=self.rfile.read(min(8192,n-received))
                        if not chunk:break
                        f.write(chunk);received+=len(chunk)
                if received!=n:
                    temp.unlink(missing_ok=True)
                    return self.respond(400,b"INCOMPLETE_MEMO","text/plain")
                os.replace(temp,MEMO_FILE)
                print(f"MEMO: stored {n} bytes ({n/(RATE*2):.1f}s) on PC",flush=True)
                return self.respond(200,b"MEMO_SAVED","text/plain")
            except (OSError,TimeoutError) as exc:
                temp.unlink(missing_ok=True)
                print("Memo transfer failed:",exc,flush=True)
                return self.respond(500,b"MEMO_FAILED","text/plain")
        if route.path!="/listen":return self.respond(404,b"NOT_FOUND","text/plain")
        mode=parse_qs(route.query).get("mode",[""])[0]
        if mode not in ("wake","command"):return self.respond(400,b"BAD_MODE","text/plain")
        if self.headers.get("X-Audio-Format")!="pcm_s16le_16000_mono":return self.respond(415,b"BAD_AUDIO_FORMAT","text/plain")
        try:n=int(self.headers.get("Content-Length",0))
        except ValueError:return self.respond(400,b"BAD_LENGTH","text/plain")
        if n<16000 or n>100000 or n%2:return self.respond(400,b"BAD_AUDIO_LENGTH","text/plain")
        pcm=self.rfile.read(n)
        if len(pcm)!=n:return self.respond(400,b"INCOMPLETE_AUDIO","text/plain")
        if mode=="wake":
            general=transcribe(pcm)
            detected=wake(general)
            focused=""
            if not detected:
                focused=transcribe(pcm,WAKE_GRAMMAR)
                detected=wake(focused)
            if detected:
                print(f"WAKE HIT: general={general!r}, focused={focused!r}",flush=True)
            elif general or focused:
                print(f"WAKE MISS: general={general!r}, focused={focused!r}",flush=True)
            result="WAKE=YES" if detected else "WAKE=NO"
        else:
            focused=transcribe(pcm,COMMAND_GRAMMAR)
            general=transcribe(pcm)
            rms=pcm_rms(pcm)
            detected, selected=classify_command_audio(general, focused, rms)
            result="CMD="+detected
            # Limit silent-window log spam while retaining every informative clip.
            if detected!="NO_SPEECH" or general or focused:
                print(f"COMMAND: focused={focused!r}, general={general!r}, "
                      f"RMS={rms:.1f} => {result}", flush=True)
            result+="; TEXT="+clean(selected)[:90]+f"; RMS={rms:.1f}"
        self.respond(200,result.encode("utf-8"),"text/plain")

    def respond_json(self,status,payload):
        body=json.dumps(payload,ensure_ascii=False).encode("utf-8")
        return self.respond(status,body,"application/json; charset=utf-8")

    def respond(self,status,body,ctype):
        self.send_response(status)
        self.send_header("Content-Type",ctype)
        self.send_header("Content-Length",str(len(body)))
        self.end_headers()
        try:self.wfile.write(body)
        except (ConnectionResetError,BrokenPipeError):pass

if __name__=="__main__":
    print("Ultron V3.5 WHISPER + MULTILINGUAL TTS + OCR PC SERVER listening on http://0.0.0.0:5000",flush=True)
    print("Wake phrase: Wake up",flush=True)
    print("Live mode: faster-whisper multilingual auto detection; English -> partner language (default Spanish)", flush=True)
    print("TTS: online Edge neural voices -> FFmpeg -> 16 kHz signed-16-bit PCM",flush=True)
    print(f"Translate backend: {TRANSLATE_BACKEND} (endpoint POST /translate-latest, no new JPEG)",flush=True)
    if TRANSLATE_BACKEND=="google":
        print("Google Cloud: enable Vision + Translation and configure Application Default Credentials.",flush=True)
        print("PC needs a separate internet route while connected to SmartGlasses_Debug.",flush=True)
    if TRANSLATE_BACKEND in ("nodered", "tesseract_nodered", "tesseract"):
        print(f"Node-RED destination: {NODE_RED_URL}",flush=True)
    if TRANSLATE_BACKEND in ("tesseract_nodered", "tesseract"):
        print("OCR: local Tesseract (eng+spa), confidence >=65; Google translation via Node-RED", flush=True)
    print("Voice prompts available:", ", ".join(p.stem for p in (BASE/"prompts").glob("*.wav")),flush=True)
    ThreadingHTTPServer(("0.0.0.0",5000),Handler).serve_forever()
