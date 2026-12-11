"""Tesseract OCR extracted and adapted from the supplied teammate smart-glasses script.

The earlier code polled ESP32 /status and /photo, processed images in a thread,
and opened desktop GUI windows. This module instead processes the saved JPEG
passed from Ultron's existing Python server on-demand after TRANSLATE.

Requires: opencv-python, numpy, pytesseract and separately installed Tesseract.
"""
import os
import time
from pathlib import Path

import cv2
import numpy as np
import pytesseract

DEFAULT_WINDOWS_TESSERACT = Path(r"C:\Program Files\Tesseract-OCR\tesseract.exe")
configured_exe = os.environ.get("ULTRON_TESSERACT_EXE", "").strip()
if configured_exe:
    pytesseract.pytesseract.tesseract_cmd = configured_exe
elif DEFAULT_WINDOWS_TESSERACT.is_file():
    pytesseract.pytesseract.tesseract_cmd = str(DEFAULT_WINDOWS_TESSERACT)

MIN_CONFIDENCE = float(os.environ.get("ULTRON_OCR_MIN_CONFIDENCE", "65"))
FLIP_IMAGE = os.environ.get("ULTRON_OCR_FLIP", "0") == "1"
LANGUAGES = os.environ.get("ULTRON_OCR_LANGUAGES", "eng+spa")
PSM = int(os.environ.get("ULTRON_OCR_PSM", "11"))
SAVE_DEBUG_IMAGE = os.environ.get("ULTRON_OCR_DEBUG_IMAGE", "1") == "1"
SCALE = 1.25


def prepare_for_ocr(image):
    """Match teammate's grayscale -> 1.25x cubic -> CLAHE (1.5, 8x8)."""
    gray = cv2.cvtColor(image, cv2.COLOR_BGR2GRAY)
    enlarged = cv2.resize(gray, None, fx=SCALE, fy=SCALE,
                          interpolation=cv2.INTER_CUBIC)
    clahe = cv2.createCLAHE(clipLimit=1.5, tileGridSize=(8, 8))
    return clahe.apply(enlarged)


def get_available_langs():
    try:
        return set(pytesseract.get_languages(config=""))
    except pytesseract.TesseractNotFoundError as exc:
        raise RuntimeError("Tesseract executable missing. Install Tesseract OCR, "
                           "or set ULTRON_TESSERACT_EXE to tesseract.exe") from exc


def extract_ocr(jpeg, output_directory=None, languages=None, save_debug=None, log_words=True):
    """Read JPEG, run Tesseract, filter conf >=65 and return result dict.

    If ULTRON_OCR_FLIP=1, mirror photo before OCR (only when necessary!).
    The final result includes recognized_text, word_count, average_confidence.
    """
    t0 = time.monotonic()
    image = cv2.imdecode(np.frombuffer(jpeg, dtype=np.uint8), cv2.IMREAD_COLOR)
    if image is None:
        raise ValueError("Could not decode saved JPEG for OCR")
    if FLIP_IMAGE:
        image = cv2.flip(image, 1)
    processed = prepare_for_ocr(image)

    selected_languages = languages or LANGUAGES
    wanted = selected_languages.split("+")
    installed = get_available_langs()
    missing = [lang for lang in wanted if lang not in installed]
    if missing:
        raise RuntimeError("Tesseract language pack(s) missing: " + ", ".join(missing)
                           + ". Install language training data in Tesseract's tessdata folder "
                           + "(for Spanish, spa.traineddata), or set ULTRON_OCR_LANGUAGES=eng")

    data = pytesseract.image_to_data(
        processed, lang=selected_languages, config=f"--oem 1 --psm {PSM}",
        output_type=pytesseract.Output.DICT, timeout=20,
    )
    accepted = []
    annotations = []
    for i, token in enumerate(data.get("text", [])):
        word = str(token).strip()
        if not word:
            continue
        try:
            confidence = float(data["conf"][i])
        except (ValueError, TypeError):
            continue
        if log_words:
            print(f"OCR WORD: {word!r} confidence={confidence:.1f}%", flush=True)
        if confidence < MIN_CONFIDENCE:
            continue
        if len(word) == 1 and not word.isalnum():
            continue
        accepted.append((word, confidence))
        annotations.append((word, confidence, i))

    source_text = " ".join(w for w, _ in accepted).strip()
    average_confidence = round(sum(c for _, c in accepted) / len(accepted), 1) if accepted else 0.0
    result = {
        "recognized_text": source_text,
        "ocr_languages": selected_languages,
        "word_count": len(accepted),
        "average_confidence": average_confidence,
        "image_width": int(image.shape[1]),
        "image_height": int(image.shape[0]),
        "duration_ms": int((time.monotonic() - t0) * 1000),
    }

    if (SAVE_DEBUG_IMAGE if save_debug is None else save_debug) and output_directory is not None:
        debug_dir = Path(output_directory) / "ocr_debug"
        debug_dir.mkdir(parents=True, exist_ok=True)
        overlay = image.copy()
        for word, confidence, i in annotations:
            x = round(int(data["left"][i]) / SCALE)
            y = round(int(data["top"][i]) / SCALE)
            w = round(int(data["width"][i]) / SCALE)
            h = round(int(data["height"][i]) / SCALE)
            cv2.rectangle(overlay, (x, y), (x + w, y + h), (255, 0, 0), 1)
            cv2.putText(overlay, f"{word} {confidence:.0f}%",
                        (x, max(10, y - 3)), cv2.FONT_HERSHEY_SIMPLEX,
                        0.36, (255, 0, 0), 1)
        filename = "ocr_" + time.strftime("%Y%m%d_%H%M%S") + ".jpg"
        path = debug_dir / filename
        cv2.imwrite(str(path), overlay)
        result["debug_image"] = str(path)

    if log_words:
        print("TESSERACT: ", result, flush=True)
    return result
