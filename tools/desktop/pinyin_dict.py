#!/usr/bin/env python3
"""The dictionary of the pinyin input method (apps/gui/ime/dict.h reads it).

  pinyin_dict.py --archives DIR --out FILE

Sources, admitted by the pins of ports/unihan and ports/jieba: the Mandarin
readings of the Unihan database and the word frequencies and part-of-speech
transitions of jieba.
Two lists were written for this project: tools/desktop/pinyin_readings.txt fixes
the reading of common words whose characters have several, and
tools/desktop/pinyin_phrases.txt adds everyday phrases with a frequency.

Words of one to eight characters, all in GB 2312 (the characters the font
subset holds), seen at least MIN_FREQUENCY times; every single character with
a reading. Costs are -log2(share of the corpus) in eighths of a bit, one byte.

The file, little-endian, read byte by byte so that every profile can use it:

  0   "OKPY0002" (0001 omits the model)
  8   u32 file size, u32 FNV-1a of the bytes from 16 on
  16  u32 syllables, u32 characters
  24  for each length 1..8: u32 records, u32 offset
  88  syllables: 6 bytes each, NUL padded, sorted
      characters: u16 code points, sorted
      records of length n: n * u24 (syllable << 13 | character), u8 cost;
      sorted by the syllables, then the cost, then the characters
      model: one byte per record in group order, then 129 x 129 bytes
      of transition cost corrections biased by 128
"""
from __future__ import annotations

import argparse
import ast
import hashlib
import io
import itertools
import math
import re
import sys
import tarfile
import unicodedata
import zipfile
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
READINGS = ROOT / "tools/desktop/pinyin_readings.txt"
PHRASES = ROOT / "tools/desktop/pinyin_phrases.txt"
MAGIC = b"OKPY0001"
HEADER = 88
MAX_WORD = 8
MIN_FREQUENCY = 20
# A reading below this share of the most common one is an oddity of a word
# with several uncertain characters.
MIN_SHARE = 0.01
MAX_READINGS = 4
RARE_COST = 232  # a character the corpus does not have: 29 bits
CORRECTION = {"lue": "lve", "nue": "nve"}


def gb2312() -> list[str]:
    """The 6763 hanzi of GB 2312, both levels."""
    result = []
    for row in range(0xB0, 0xF8):
        for cell in range(0xA1, 0xFF):
            if row == 0xD7 and cell > 0xF9:
                continue
            result.append(bytes((row, cell)).decode("gb2312"))
    if len(result) != 6763:
        raise ValueError(f"GB 2312 has {len(result)} hanzi, expected 6763")
    return result


def plain(syllable: str) -> str | None:
    """A Unihan reading without its tone; None for one no one types."""
    text = "".join("v" if c == "\u00fc" else c for c in unicodedata.normalize("NFC", "".join(
        c for c in unicodedata.normalize("NFD", syllable) if c == "\u0308" or not unicodedata.combining(c))))
    text = CORRECTION.get(text, text)
    return text if re.fullmatch(r"[a-z]{1,6}", text) and re.search(r"[aeiouv]", text) else None


def readings(unihan: bytes, characters: set[str]) -> dict[str, dict[str, float]]:
    """character -> {syllable: share}, the shares adding up to 1."""
    fields: dict[str, dict[str, str]] = defaultdict(dict)
    with zipfile.ZipFile(io.BytesIO(unihan)) as archive:
        for line in archive.read("Unihan_Readings.txt").decode("utf-8").splitlines():
            if line.startswith("U+"):
                code, field, value = line.split("\t", 2)
                character = chr(int(code[2:], 16))
                if character in characters and field in ("kHanyuPinlu", "kMandarin", "kXHC1983"):
                    fields[character][field] = value
    result = {}
    for character, found in fields.items():
        weights: dict[str, float] = defaultdict(float)
        for item in found.get("kHanyuPinlu", "").split():
            name, count = re.fullmatch(r"(.+)\((\d+)\)", item).groups()
            if plain(name):
                weights[plain(name)] += int(count)
        total = sum(weights.values())
        for rank, name in enumerate(found.get("kMandarin", "").split()):
            if plain(name) and plain(name) not in weights:
                weights[plain(name)] = max(total, 1.0) * (0.02 if total or rank else 1.0)
        total = sum(weights.values())
        for item in found.get("kXHC1983", "").split():
            for name in item.split(":")[1].split(","):
                if plain(name) and plain(name) not in weights:
                    weights[plain(name)] = total * 0.01
        total = sum(weights.values())
        if total:
            result[character] = {name: weight / total for name, weight in weights.items()}
    return result


def fixed_readings(text: str) -> dict[str, list[str]]:
    result = {}
    for line in text.splitlines():
        line = line.split("#")[0].split()
        if not line:
            continue
        word, *syllables = line
        if len(word) != len(syllables):
            raise ValueError(f"pinyin_readings.txt: {word} has {len(syllables)} readings")
        result[word] = syllables
    return result


def phrases(text: str) -> dict[str, int]:
    result: dict[str, int] = {}
    for line in text.splitlines():
        fields = line.split("#")[0].split()
        for word in fields[1:]:
            result.setdefault(word, int(fields[0]))
    return result


def word_readings(word: str, shares: dict[str, dict[str, float]], fixed: dict[str, list[str]]) -> list[tuple]:
    """(syllables, share) of a word, the likeliest first."""
    choices = [shares[character] for character in word]
    if len(word) > 1:
        known: dict[int, str] = {}
        for length in range(len(word), 1, -1):  # the longest fixed words win
            for start in range(len(word) - length + 1):
                for offset, name in enumerate(fixed.get(word[start:start + length], ())):
                    known.setdefault(start + offset, name)
        choices = [{known[index]: 1.0} if index in known else choice for index, choice in enumerate(choices)]
        # Tails nobody means: a character's reading below 1 % is dropped.
        choices = [{n: s for n, s in choice.items() if s >= MIN_SHARE * max(choice.values())} for choice in choices]
    found = [(tuple(n for n, _ in combination), math.prod(s for _, s in combination))
             for combination in itertools.product(*(choice.items() for choice in choices))]
    found.sort(key=lambda item: (-item[1], item[0]))
    if len(word) == 1:
        return found
    best = found[0][1]
    return [item for item in found[:MAX_READINGS] if item[1] >= MIN_SHARE * best]


def cost_of(share: float) -> int:
    return max(1, min(255, round(-8 * math.log2(share))))


def language_model(source: str, emissions: str) -> tuple[dict[tuple[str, bool], int], dict[str, int], bytes]:
    """Quantize word-boundary transitions from jieba's BMES state table."""
    # Read the pinned literal as data. Never import the package or unpickle it.
    probabilities = ast.literal_eval(source.removeprefix("P=").strip())
    tags = sorted({tag for _, tag in probabilities})
    classes = {(tag, single): i for i, (tag, single) in
               enumerate(itertools.product(tags, (False, True)), 1)}
    if len(classes) != 128:
        raise ValueError("unexpected jieba state inventory")
    # A single character is both start and end. For longer words take the
    # transition from E to B, ignoring the within-word B/M/E probabilities.
    rows = [[math.exp(probabilities["S" if one else "E", left].get(
        ("S" if two else "B", right), -math.inf))
        for right, two in classes] for left, one in classes]
    # The word unigram already pays for the new class's marginal probability.
    # Estimate it by power iteration on the same chain, then score only lift.
    prior = [1 / len(rows)] * len(rows)
    for _ in range(32):
        weights = [sum(a * b for a, b in zip(prior, column)) for column in zip(*rows)]
        total = sum(weights)
        prior = [weight / total for weight in weights]
    # The lexicon lists only one tag per word. For a single character
    # use its most probable standalone tag under the same state model.
    emit = ast.literal_eval(emissions.split("P=", 1)[1].strip())
    best = {}
    for (tag, single), index in classes.items():
        if single and prior[index - 1]:
            for char, logp in emit["S", tag].items():
                score = math.log(prior[index - 1]) + logp
                if char not in best or score > best[char][0]:
                    best[char] = score, index
    # Class zero backs off to the unigram for user words and untagged phrases.
    table = bytearray([128] * 129)
    for (tag, single), row in zip(classes, rows):
        # Column zero is a clause ending. Prefer final particles, and
        # expect a complement after a preposition or conjunction.
        ending = -24 if tag == "y" else 16 if tag in ("p", "c", "uj", "d") else 0
        table.append(128 + ending)
        for conditional, marginal in zip(row, prior):
            ratio = conditional / marginal if marginal and any(row) else 1
            adjustment = round(-6 * math.log2(0.25 + 0.75 * ratio))
            table.append(128 + max(-20, adjustment))
    return classes, {c: index for c, (_, index) in best.items()}, bytes(table)


def compile_dictionary(unihan: bytes, words: str, fixed_text: str, phrase_text: str = "",
                       transitions: str = "", emissions: str = "") -> tuple[bytes, dict]:
    characters = gb2312()
    allowed = set(characters)
    shares = readings(unihan, allowed)
    fixed = fixed_readings(fixed_text)
    frequency: dict[str, int] = {}
    classes, singles, matrix = language_model(transitions, emissions) if transitions else ({}, {}, b"")
    tags = {}
    corpus = 0
    for line in words.splitlines():
        fields = line.split(" ")
        if len(fields) < 2 or not fields[1].isdigit():
            continue
        corpus += int(fields[1])
        if len(fields[0]) <= MAX_WORD and set(fields[0]) <= shares.keys():
            if len(fields) == 3:
                tags[fields[0]] = classes.get((fields[2], len(fields[0]) == 1), 0)
            frequency[fields[0]] = max(frequency.get(fields[0], 0), int(fields[1]))
    tags.update(singles)
    for phrase, count in phrases(phrase_text).items():
        if len(phrase) > MAX_WORD or not set(phrase) <= shares.keys():
            raise ValueError(f"pinyin_phrases.txt: {phrase} is too long or outside GB 2312")
        # The list's own count stands unless it is a tenth of ours or less.
        if frequency.get(phrase, 0) * 10 <= count:
            frequency[phrase] = count
    entries: list[list[tuple]] = [[] for _ in range(MAX_WORD + 1)]
    for character in characters:
        for (name,), share in word_readings(character, shares, fixed) if character in shares else ():
            count = frequency.get(character, 0)
            cost = cost_of(share * count / corpus) if count > 1 else min(255, RARE_COST + cost_of(share))
            entries[1].append(((name,), cost, character))
    for word, count in frequency.items():
        if len(word) > 1 and count >= MIN_FREQUENCY:
            for names, share in word_readings(word, shares, fixed):
                entries[len(word)].append((names, cost_of(share * count / corpus), word))
    names = sorted({name for group in entries for item in group for name in item[0]})
    if len(names) > 512:
        raise ValueError(f"{len(names)} syllables do not fit nine bits")
    unknown = {name for value in fixed.values() for name in value} - set(names)
    if unknown:
        raise ValueError(f"pinyin_readings.txt: unknown syllables {sorted(unknown)}")
    used = sorted({character for group in entries for item in group for character in item[2]})
    syllable = {name: index for index, name in enumerate(names)}
    index_of = {character: index for index, character in enumerate(used)}
    body = b"".join(name.encode().ljust(6, b"\0") for name in names)
    body += b"".join(ord(character).to_bytes(2, "little") for character in used)
    table = b""
    model = bytearray()
    for length in range(1, MAX_WORD + 1):
        group = sorted((tuple(syllable[n] for n in item[0]), item[1], tuple(index_of[c] for c in item[2]),
                        tags.get(item[2], 0))
                       for item in entries[length])
        table += len(group).to_bytes(4, "little") + (HEADER + len(body)).to_bytes(4, "little")
        body += b"".join(b"".join((s << 13 | c).to_bytes(3, "little") for s, c in zip(item[0], item[2])) +
                         bytes((item[1],)) for item in group)
        if matrix:
            model.extend(item[3] for item in group)
    model.extend(matrix)
    body += model
    tail = len(names).to_bytes(4, "little") + len(used).to_bytes(4, "little") + table + body
    checksum = 0x811C9DC5
    for byte in tail:
        checksum = ((checksum ^ byte) * 0x01000193) & 0xFFFFFFFF
    data = (b"OKPY0002" if matrix else MAGIC) + (16 + len(tail)).to_bytes(4, "little") + checksum.to_bytes(4, "little") + tail
    return data, {"syllables": len(names), "characters": len(used),
                  "records": [len(group) for group in entries[1:]], "bytes": len(data), "model_bytes": len(model),
                  "without_reading": len(allowed - shares.keys())}


def admit(archives: Path, name: str) -> bytes:
    import json
    port = json.loads((ROOT / "ports" / name / "port.json").read_text())
    data = (archives / port["archive"]).read_bytes()
    if hashlib.sha256(data).hexdigest() != port["sha256"]:
        raise ValueError(f"{port['archive']} differs from the ports/{name} pin")
    return data


def build(archives: Path) -> tuple[bytes, dict]:
    with tarfile.open(fileobj=io.BytesIO(admit(archives, "jieba")), mode="r:gz") as archive:
        words = archive.extractfile("jieba-0.42.1/jieba/dict.txt").read().decode("utf-8")
        transitions = archive.extractfile("jieba-0.42.1/jieba/posseg/prob_trans.py").read().decode("utf-8")
        emissions = archive.extractfile("jieba-0.42.1/jieba/posseg/prob_emit.py").read().decode("utf-8")
    return compile_dictionary(admit(archives, "unihan"), words, READINGS.read_text(encoding="utf-8"),
                              PHRASES.read_text(encoding="utf-8"), transitions, emissions)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--archives", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    data, summary = build(args.archives)
    args.out.write_bytes(data)
    print(f"[desktop] pinyin dictionary: {summary}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
