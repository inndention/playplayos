# Media tools: FFmpeg 9, Whisper and Kokoro

The image carries its own builds of three media tools, made in CI from pinned
sources and added to the disk as extra trees. None of them is on the air path.

| Tool | Where | What it is for |
| --- | --- | --- |
| FFmpeg 9.1 (`ffmpeg`, `ffprobe`) | `/usr/lib/playplay/ffmpeg`, linked into `/usr/local/bin` | Render, ingest, previews, network cameras, transcription |
| whisper.cpp 1.9.6 | built into FFmpeg as the `whisper` audio filter | Speech to text: captions and SRT files |
| sherpa-onnx 1.13.8 (`sherpa-onnx-offline-tts`) | `/usr/lib/playplay/sherpa`, linked into `/usr/local/bin` | Speaking with the Kokoro voices |

`/usr/local/bin` comes before `/usr/bin`, so everything in PlayPlay that runs
`ffmpeg` gets version 9. Debian's FFmpeg 7.1 stays in `/usr/bin`; its codec
libraries are the ones FFmpeg 9 is built against, so the image needs nothing
extra.

## FFmpeg 9

`tools/build-ffmpeg.sh` builds FFmpeg from the `n9.1` tag (checked against its
commit) with GPL 3 codecs: x264, x265, VP8/9, dav1d, SVT-AV1, Opus, MP3,
Vorbis, libass subtitles, SRT, PulseAudio, V4L2, VA-API and DRM. Scaling uses
FFmpeg's own `scale` filter (bicubic, lanczos, spline and the rest) and
`zscale` (zimg) for colour-accurate resizing and HDR to SDR.

To build it by hand on Debian trixie (with the `-dev` packages listed in
`.github/workflows/image.yml`):

```
tools/build-ffmpeg.sh /tmp/ffmpeg9          # full build
tools/build-ffmpeg.sh /tmp/ffmpeg9 minimal  # FFmpeg + whisper only
```

## Whisper transcription

The `whisper` filter needs a model file. Models are not in the image: they
are downloaded on the box from Settings into
`/var/lib/playplay/models/whisper`. A file is transcribed with:

```
ffmpeg -i clip.mxf -vn -af "aresample=16000,whisper=model=/var/lib/playplay/models/whisper/ggml-base.en.bin:destination=clip.srt:format=srt" -f null -
```

## Kokoro voices

`tools/build-sherpa.sh` builds sherpa-onnx's offline text-to-speech tool from
the `v1.13.8` tag. Its build brings ONNX Runtime and espeak-ng. The Kokoro
voice files (model, voices, tokens and espeak-ng data) are downloaded on the
box from Settings into `/var/lib/playplay/models/kokoro`.

## Licences

FFmpeg is built with `--enable-gpl --enable-version3`, so the build is GPL 3,
the same as PlayPlay OS. whisper.cpp is MIT, sherpa-onnx and the Kokoro
voices Apache 2.0, ONNX Runtime MIT. Each tree carries its licence files.

## Self-test

On an installed image the self-test checks that `ffmpeg` is version 9 with
the `whisper`, `scale` and `zscale` filters, and that the speech tool starts
and has its Kokoro options.
