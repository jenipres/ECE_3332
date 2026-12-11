"""Non-invasive PC setup check: run with `py check_setup.py`."""
import importlib.util, os, pathlib, urllib.request, json
here=pathlib.Path(__file__).parent
print('=== Ultron V3.5 PC setup check ===')
for package in ('vosk','numpy','cv2','pytesseract','PIL','faster_whisper','edge_tts','imageio_ffmpeg','unidecode'):
    print(f'{package:18} {"OK" if importlib.util.find_spec(package) else "MISSING"}')
print('Vosk model folder:', 'FOUND' if any(here.glob('vosk-model-*')) else 'MISSING - copy the working Vosk model')
print('Prompts folder:', 'FOUND' if (here/'prompts').is_dir() else 'MISSING')
for url in ('http://127.0.0.1:1880/ultron-translation-health','http://127.0.0.1:5000/live/status'):
    try:
        with urllib.request.urlopen(url,timeout=2) as f:
            body=f.read(1000).decode('utf-8','replace')
            print(url, f.status, body[:200])
    except Exception as exc:
        print(url, 'not reachable:', str(exc)[:100])
print('Target (default if no partner detected):',os.getenv('ULTRON_LIVE_TARGET','es'))
print('Photo rotation clockwise:',os.getenv('ULTRON_PHOTO_ROTATE','90'))
