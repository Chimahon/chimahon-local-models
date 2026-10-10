# chimahon-local-models

Downloadable on-device OCR payloads used by Chimahon.

## Structure

```
screenai_models/   # Lens OCR: TFLite models, protobuf configs, LM FSTs (-> models.zip)
paddle_ocr/        # Paddle OCR: PP-OCRv6 manga NCNN models + prebuilt libpaddle_ocr.so per ABI (-> paddle-ocr.zip)
```

## Release

Trigger the `Release Models` workflow manually with a version tag:

```bash
gh workflow run release-models.yml -f version=v2.6
```

Or use the GitHub UI: Actions → Release Models → Run workflow.

## Paddle OCR v0.2

The Paddle payload uses Kellenok's manga detector and recognizer v0.2,
from [PP-OCRv6_manga](https://huggingface.co/Kellenok/PP-OCRv6_manga)
at revision `8ee29e094b6aac77dd067c70805438782fa16ab0`.
Weights remain NCNN FP16: detection is 866,916 bytes and recognition is
10,562,152 bytes, exactly the same sizes as the previous bundle.
The 18,708-symbol dictionary is unchanged.

[MODEL_INFO.json](paddle_ocr/MODEL_INFO.json) records source and payload SHA-256
hashes, tool versions, and desktop CPU validation results.

Upstream v0.2 retrains detection on more manga, webtoon, and illustration data,
and improves rare-kanji and sound-effect recognition. Its model card reports
combined end-to-end CER improving from 13.81% to 11.34%.
These are upstream benchmarks, not measurements of this NCNN conversion.

### Rebuild the NCNN payload

Download the FP32 source files `det/manga_det_v0.2.onnx`,
`rec/manga_rec_v0.2.onnx`, and `ppocrv6_dict.txt` from the pinned revision.
Keep their directory structure in a local source directory.
Install pnnx 20260526 and obtain ncnnoptimize from NCNN 20260526.
Then convert into a staging directory:

```text
python tools/convert_paddle_ocr.py --source SOURCE_DIR --output STAGING_DIR --ncnnoptimize PATH_TO_NCNNOPTIMIZE
```

The script supplies two input shapes to preserve variable image and text widths,
retains the native library's `input`/`output` blob names, and removes the
recognizer's terminal Softmax so the payload continues to expose CTC logits.
It copies the dictionary with the bundle's existing CRLF line endings.
It does not create or publish a release.

Desktop CPU validation compares NCNN against the FP32 ONNX sources at
detector sizes 128x128, 480x640, and 960x960, and recognizer widths
16, 128, 320, and 640 (height 48). A rendered text page gives 99.985%
detection-mask agreement, and both runtimes decode the sample as
"Hello Manga". Android device validation and full manga accuracy
benchmarks have not been run.

Upstream's demo also uses pixel-budget resizing for long webtoon strips and
a 2400-pixel recognition width for extremely wide lines. Those are inference
pipeline choices; this payload update keeps the existing native library.

## Lens OCR v2.6

Japanese and Chinese decoding now uses the ScreenAI `hanijpan.tflite` recognizer
with matching labels, priors, and separate Japanese/Chinese language models.
Korean decoding uses the matched `kore.tflite` bundle, including its labels,
priors, language model, and decoder configuration. The obsolete Korean
recognizer files are removed.

The Korean payload was taken from the ScreenAI desktop archives with runtime
version `153.3.0.0`; Linux and Windows contain identical model files.
[KOREAN_MODEL_INFO.json](screenai_models/KOREAN_MODEL_INFO.json) records its
provenance and SHA-256 hashes. The model training date is unknown, and Android
inference and Korean accuracy comparisons have not been run. The existing
Android native libraries are retained.
