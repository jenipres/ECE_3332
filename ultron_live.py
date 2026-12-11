"""Ultron V3.5 multimodal backend. Receives 16 kHz s16le PCM from ESP32.

faster-whisper is used only on the PC. Google Translation is contacted through
Node-RED; Edge TTS synthesizes MP3, converted locally to 16-kHz mono s16le PCM.
Edge TTS is an unofficial online interface and can stop working unexpectedly.
"""
from __future__ import annotations
import asyncio
import html
import json
import math
import os
import re
import subprocess
import tempfile
import threading
from pathlib import Path
from urllib.request import Request, urlopen
from uuid import uuid4

RATE = 16000
MODEL_NAME = os.getenv("ULTRON_WHISPER_MODEL", "base")  # multilingual, NOT base.en
COMPUTE_TYPE = os.getenv("ULTRON_WHISPER_COMPUTE", "int8")
DEFAULT_TARGET = os.getenv("ULTRON_LIVE_TARGET", "es").lower()
NODE_RED_URL = os.getenv("ULTRON_NODE_RED_URL", "http://127.0.0.1:1880/ultron-translate")
# Tune using observed RMS logs. A quiet microphone may require a lower threshold.
MIN_RMS = float(os.getenv("ULTRON_LIVE_RMS", "100"))
SUPPORTED_CODES = set("en es ru zh ja fr de ko it pt ar hi tr nl pl uk sv vi id th cs el he ro hu fi da no fa ur bn ta te".split())
VOICE_PREFERRED = {
    "en": "en-US-GuyNeural", "es": "es-ES-ElviraNeural",
    "ru": "ru-RU-SvetlanaNeural", "zh": "zh-CN-XiaoxiaoNeural",
    "ja": "ja-JP-NanamiNeural", "fr": "fr-FR-DeniseNeural",
    "de": "de-DE-KatjaNeural", "ko": "ko-KR-SunHiNeural",
    "it": "it-IT-ElsaNeural", "pt": "pt-BR-FranciscaNeural",
}


def hud_ascii(text: str) -> str:
    # Built-in SSD1306 font is ASCII. Transliterate Cyrillic / CJK to fit it;
    # speak actual native-script text through the MAX98357A amplifier.
    try:
        from unidecode import unidecode
        result = unidecode(text)
    except ImportError:
        import unicodedata
        result = unicodedata.normalize("NFKD", text)
    return "".join(c if c == "\n" or 32 <= ord(c) < 127 else " " for c in result)[:420]


def rms_pcm(pcm: bytes) -> float:
    if not pcm or len(pcm) % 2:
        return 0.0
    import numpy as np
    data = np.frombuffer(pcm, dtype="<i2").astype("float32")
    return float(np.sqrt(np.mean(data * data))) if len(data) else 0.0


class LiveEngine:
    def __init__(self, base: Path):
        self.base = base
        self.target_language = DEFAULT_TARGET if DEFAULT_TARGET in SUPPORTED_CODES and DEFAULT_TARGET != "en" else "es"
        self.partner_language = None
        self.last_result = {}
        self.model = None
        self.lock = threading.RLock()
        self.tts_path = base / "recordings" / "translation_speech.pcm"
        self.speech_id = None
        self.voice_cache = None

    def set_target(self, code: str):
        code = str(code).strip().lower()
        aliases = {"chinese":"zh", "mandarin":"zh", "japanese":"ja", "spanish":"es",
                   "russian":"ru", "french":"fr", "german":"de", "korean":"ko",
                   "italian":"it", "portuguese":"pt", "arabic":"ar", "hindi":"hi"}
        code = aliases.get(code,code)
        if code not in SUPPORTED_CODES or code == "en":
            raise ValueError("Unsupported conversation target code: " + code)
        with self.lock:
            self.target_language = code
            self.partner_language = None
        return code

    def get_model(self):
        if self.model is None:
            from faster_whisper import WhisperModel
            print(f"LIVE: loading multilingual Whisper model {MODEL_NAME!r}; initial download requires internet", flush=True)
            self.model = WhisperModel(MODEL_NAME, device="cpu", compute_type=COMPUTE_TYPE)
        return self.model

    def transcribe(self, pcm: bytes):
        import numpy as np
        samples = np.frombuffer(pcm,dtype="<i2").astype("float32") / 32768.0
        segments, info = self.get_model().transcribe(
            samples, language=None, task="transcribe", beam_size=3,
            condition_on_previous_text=False, vad_filter=True,
            vad_parameters=dict(min_silence_duration_ms=400),
            no_speech_threshold=0.6
        )
        rows=list(segments)
        text=" ".join(s.text.strip() for s in rows if s.text.strip()).strip()
        return text, (info.language or "und"), float(info.language_probability or 0)

    def translate_text(self, source: str, target: str) -> dict:
        payload=json.dumps({"source_text":source[:1600], "target_language":target}, ensure_ascii=False).encode("utf-8")
        req=Request(NODE_RED_URL,data=payload,method="POST",headers={"Content-Type":"application/json"})
        with urlopen(req,timeout=45) as r:
            result=json.loads(r.read(32768).decode("utf-8"))
        if not result.get("ok") or result.get("status") != "ready":
            raise RuntimeError("Node-RED translation failed: "+str(result.get("message") or result.get("status")))
        translation=html.unescape(str(result.get("translated_text") or "")).strip()
        if not translation:
            raise RuntimeError("Node-RED returned empty text")
        return {"text":translation, "language":str(result.get("target_language") or target),
                "source_language":str(result.get("source_language") or "auto")}

    async def _make_mp3(self,text,voice,path):
        import edge_tts
        await edge_tts.Communicate(text,voice).save(str(path))

    def _choose_voice(self, language):
        if language in VOICE_PREFERRED:
            return VOICE_PREFERRED[language]
        import edge_tts
        if self.voice_cache is None:
            self.voice_cache=asyncio.run(edge_tts.list_voices())
        for v in self.voice_cache:
            if str(v.get("Locale", "")).lower().startswith(language.lower()+"-"):
                return v["ShortName"]
        raise RuntimeError("No TTS voice found for " + language)

    def synthesize(self, text: str, language: str) -> dict:
        """Returns audio metadata; speaker streams raw PCM separately from disk."""
        # Limit TTS duration and speaker load: user can repeat with shorter text.
        text = str(text or "").strip()[:350]
        if not text:
            return {"speech_ready":False, "tts_error":"no_text"}
        try:
            from imageio_ffmpeg import get_ffmpeg_exe
            voice = self._choose_voice(language)
            self.tts_path.parent.mkdir(parents=True,exist_ok=True)
            with tempfile.TemporaryDirectory() as tmp:
                mp3=Path(tmp)/"speech.mp3"
                asyncio.run(self._make_mp3(text,voice,mp3))
                result=subprocess.run([get_ffmpeg_exe(),"-nostdin","-loglevel","error","-i",str(mp3),
                         "-f","s16le","-acodec","pcm_s16le","-ac","1","-ar",str(RATE),"pipe:1"],
                         capture_output=True, timeout=35, check=True)
            pcm=result.stdout
            if not pcm or len(pcm)%2 or len(pcm)>1_000_000:
                raise RuntimeError("Generated PCM invalid or too long")
            temp=self.tts_path.with_suffix(".tmp")
            temp.write_bytes(pcm)
            temp.replace(self.tts_path)
            self.speech_id=uuid4().hex[:16]
            return {"speech_ready":True,"speech_id":self.speech_id,"speech_bytes":len(pcm)}
        except Exception as exc:
            print("TTS WARNING:",type(exc).__name__, str(exc)[:180],flush=True)
            self.speech_id=None
            return {"speech_ready":False,"tts_error":str(exc)[:140]}

    def get_speech(self, sid: str):
        with self.lock:
            if sid and sid == self.speech_id and self.tts_path.is_file():
                return self.tts_path.read_bytes()
        return None

    def live_chunk(self, pcm: bytes) -> dict:
        """3-4s audio clip -> auto-detect -> reverse direction if English -> TTS."""
        with self.lock:
            level=rms_pcm(pcm)
            if level < MIN_RMS:
                return {"ok":True,"status":"silence","rms":round(level,1)}
            try:
                text, source_lang, confidence=self.transcribe(pcm)
            except Exception as exc:
                print("WHISPER ERROR:",repr(exc),flush=True)
                return {"ok":False,"status":"stt_error","message":str(exc)[:160]}
            text=text.strip()
            print(f"LIVE STT: lang={source_lang} prob={confidence:.2f} RMS={level:.1f} text={text!r}",flush=True)
            if not text or len(text)<2 or confidence<0.35:
                return {"ok":True,"status":"silence","rms":round(level,1)}
            lowered=re.sub(r"[^a-z ]","",text.lower()).strip()
            if source_lang=="en" and lowered in ("stop live", "exit live", "end live", "stop translation", "stop live translation"):
                print("LIVE: spoken stop recognized",flush=True)
                return {"ok":True,"status":"stopped"}
            if source_lang=="en":
                target=self.partner_language or self.target_language
            else:
                # In Auto mode, partner language tracks the most recently recognized foreign speech.
                target="en"
                if source_lang in SUPPORTED_CODES:
                    self.partner_language=source_lang
            if source_lang==target:
                return {"ok":True,"status":"silence"}
            try:
                tr=self.translate_text(text,target)
            except Exception as exc:
                return {"ok":False,"status":"translation_error","message":str(exc)[:160],"source_text":text}
            out={"ok":True,"status":"ready","source_text":text[:500],
                 "source_language":source_lang,"language_confidence":round(confidence,3),
                 "target_language":target,"translated_text":tr["text"][:700],
                 "hud_text":hud_ascii(tr["text"]),"rms":round(level,1),
                 "partner_language":self.partner_language or self.target_language}
            out.update(self.synthesize(tr["text"],target))
            self.last_result=out
            print(f"LIVE TRANSLATED: {source_lang}->{target}: {tr['text']!r}, speech={out.get('speech_ready')}",flush=True)
            return out

    def photo_speech(self,text: str,language: str="en"):
        with self.lock:
            return self.synthesize(text,language)
