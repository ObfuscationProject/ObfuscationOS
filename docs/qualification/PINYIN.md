# Pinyin sentence input

## Method

Each line of [the holdout](../../tests/desktop/pinyin_holdout.txt) pairs
lowercase toneless pinyin with one intended simplified Chinese sentence.
These are 80 hand-written examples in two batches of 40, both written
after fixing the model. Neither list is an input to the dictionary build.
The [development list](../../tests/desktop/pinyin_sentences.txt) informed
ranking changes and is reported separately.

Run the hosted engine with the corresponding dictionary.

```sh
python3 tools/desktop/pinyin_dict.py --archives "$ARCHIVES" --out "$DICT"
ime_tests "$DICT" --score=tests/desktop/pinyin_holdout.txt
ime_tests "$DICT" --score=tests/desktop/pinyin_sentences.txt
```

For the baseline, build the original engine and dictionary with just the
score path in the test driver. A version 1 dictionary in the new engine
does not reproduce the original search. Start each line with empty
learning, type the letters and press Space once. Count an exact commit
with no remaining composition. There is no punctuation, editing or
surrounding context. A plausible alternative reading counts as a miss.

| List | Original | Class bigram |
| --- | ---: | ---: |
| Holdout, first half | 31/40 | 30/40 |
| Holdout, second half | 18/40 | 21/40 |
| Combined holdout | 49/80 (61.25%) | 51/80 (63.75%) |
| Development | 26/40 | 31/40 |

Five sentences improved and three regressed. For example, the new first
choice gets 请问这里可以停车吗 right but reads 你好像受伤了 as 你好享受上了.
The sample is small and the two halves differ considerably. These results
do not establish a general accuracy improvement.

## Footprint and timing

The pinned dictionary has 96,716 records. One byte per record and a
129 × 129 byte table add 113,357 bytes, bringing it from 822,096 to
935,453 bytes. The generator reads numeric tables as literals and ships
only derived data. Both dictionaries reproduced byte for byte locally.

On a shared host with the same C compiler at `-O2`, 21 alternating runs
per version each timed 1,737 letter presses. Median process CPU time per
key was 22.4 µs originally and 21.9 µs with the model. The interquartile
ranges overlapped (20.6–24.55 and 17.95–25.0 µs). This measures the
engine while typing, excluding initialization, Space, disk, transport
and drawing. It cannot establish a perceptible latency improvement.

## Integration scope

The hosted engine and panel passed 12,743 checks. The native IME host
target used `--model-sockets` because the host disallowed binding a Unix
socket. This included a clear during a pending save and 32,000 randomized
client steps. The Wayland save and private-field tests used generated
protocol headers and a modeled virtual keyboard. No Wayland session ran.

One offline x86_64 debug QEMU boot used module ABI 110. The supplied
font build's source manifest failed current admission. The guest therefore
used a copy of the supplied desktop filesystem with the newly linked
native engine and editor, dictionary and both guides. The linked static
desktop libraries matched the supplied manifests, SDK, compiler and musl.
This check covers that combination only. It does not qualify a clean
distribution build or other profiles.

In a new account, switch Text Editor to Chinese with Ctrl+Space. Type
`xuexiaolimianyourenma`, Space, comma and `nh1`. Type `shi`, Page Down,
then 2 for 十. Press Shift+Space, 3 and Shift+Space again. Save with Ctrl+S
and shut down. The first candidate matched 学校里面有人吗 and the second
page showed 十 in slot 2. The saved file contained 学校里面有人吗，你好十３.
The user's mode 0600 learning file held six entries with a valid CRC.
Read-only filesystem checks passed before boot and after shutdown.
