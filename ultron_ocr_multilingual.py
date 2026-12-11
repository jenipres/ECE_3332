"""Ultron V3.6: Tesseract-only multilingual photo OCR (no Cloud Vision).

In auto mode, compare separate Tesseract language-group passes. OCR confidences
across scripts are only heuristics, not a calibrated language detector. Best for
short readable signs with a known set of installed traineddata models.
"""
import math
import os
import re

from ultron_ocr_tesseract import extract_ocr, get_available_langs

# Semicolon-separated groups. Each + group runs in one Tesseract pass.
# Only installed packs are considered; absent packs are skipped.
DEFAULT_CANDIDATES = 'eng+spa;rus;chi_sim;chi_tra;jpn;kor;fra+deu;ara'

SCRIPT_RANGES = {
    'rus': ((0x0400, 0x052F),),
    'chi_sim': ((0x3400, 0x9FFF),),
    'chi_tra': ((0x3400, 0x9FFF),),
    'jpn': ((0x3040, 0x30FF), (0x3400, 0x9FFF)),
    'kor': ((0xAC00, 0xD7AF),),
    'ara': ((0x0600, 0x06FF),),
}


def _script_ratio(text, languages):
    ranges = tuple(r for lang in languages.split('+') for r in SCRIPT_RANGES.get(lang, ()))
    if not ranges:
        return 0.0
    letters = [c for c in text if c.isalpha()]
    if not letters:
        return 0.0
    return sum(any(start <= ord(c) <= end for start, end in ranges) for c in letters) / len(letters)


def _score(result, languages):
    text = result.get('recognized_text', '')
    confidence = float(result.get('average_confidence', 0))
    n = len([c for c in text if c.isalnum()])
    if n == 0:
        return -1.0
    # Confidence is most important; text length helps avoid one stray character.
    score = confidence + min(12.0, math.log1p(n) * 2.5)
    if any(lang in SCRIPT_RANGES for lang in languages.split('+')):
        # Reject plausible-looking Latin gibberish from a non-Latin model.
        ratio = _script_ratio(text, languages)
        score += 12 * ratio - 22 * (1 - ratio)
    return score


def _candidates(installed):
    chosen = os.getenv('ULTRON_OCR_CANDIDATES', DEFAULT_CANDIDATES)
    groups = []
    for raw in chosen.split(';'):
        parts = [part.strip() for part in raw.split('+') if part.strip()]
        available = [part for part in parts if part in installed]
        if available:
            name = '+'.join(available)
            if name not in groups:
                groups.append(name)
    return groups


def extract_photo_ocr(jpeg, output_directory=None):
    mode = os.getenv('ULTRON_PHOTO_OCR_MODE', 'auto').lower().strip()
    if mode not in ('auto', 'tesseract'):
        raise ValueError('ULTRON_PHOTO_OCR_MODE must be auto or tesseract (no Cloud Vision)')
    installed = get_available_langs()
    if mode == 'tesseract':
        result = extract_ocr(jpeg, output_directory=output_directory)
        result['ocr_engine'] = 'tesseract'
        result['source_language_hint'] = 'auto'
        return result

    groups = _candidates(installed)
    if not groups:
        raise RuntimeError('No matching Tesseract language packs installed. '
                           'Install eng.traineddata and other packs in tessdata.')
    print('PHOTO OCR: local Tesseract auto candidates=' + ', '.join(groups), flush=True)
    ranked = []
    for languages in groups:
        try:
            result = extract_ocr(jpeg, languages=languages, save_debug=False, log_words=False)
            score = _score(result, languages)
            print(f'PHOTO OCR: {languages}: score={score:.1f}, '
                  f'conf={result["average_confidence"]}, text={result["recognized_text"][:80]!r}', flush=True)
            ranked.append((score, languages, result))
        except Exception as exc:
            print(f'PHOTO OCR: candidate {languages} failed: {str(exc)[:140]}', flush=True)
    if not ranked:
        raise RuntimeError('No Tesseract OCR candidate completed successfully')
    ranked.sort(key=lambda entry: entry[0], reverse=True)
    score, languages, result = ranked[0]
    # If no meaningful text survived the confidence threshold, report no text.
    result['ocr_engine'] = 'tesseract'
    result['source_language_hint'] = 'auto'
    print(f'PHOTO OCR: selected {languages} score={score:.1f}', flush=True)
    return result
