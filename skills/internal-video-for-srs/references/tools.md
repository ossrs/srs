# Video Tools

The scripts in `scripts/` of this skill record the demos, record the user, and edit the video. Run them from a copy in the video workspace, never in the repository.

## Requirements

- Google Chrome, Node.js 22.12 or later, and FFmpeg with libx264. `CHROME` sets another path of Chrome.
- macOS with Xcode command line tools, to find the face. On other systems, the circle uses the middle of the picture.
- `uv` on a Mac with Apple silicon, to turn speech into text with Whisper. The first run downloads the model, about 1.6 GB.
- FFmpeg with libass and the PingFang SC font, for Chinese subtitles.
- OBS with `internal-obs-control`, for demos that publish from OBS.
- Docker, for demos that use the SRS image.

## Set up the workspace

From the root of the SRS repository:

```bash
VIDEO=~/Movies/<video-name>
mkdir -p "$VIDEO/media"
cp -R skills/internal-video-for-srs/scripts "$VIDEO/stage"
cp skills/internal-community-for-srs/assets/circle-mask.png "$VIDEO/stage/circle-mask.png"
cp skills/internal-community-for-srs/assets/srs-alpha-512x256.png "$VIDEO/stage/logo.png"
cd "$VIDEO/stage" && npm install
```

Put the clips that the demos play into `media/`; the example chapters need `media/demo.mp4`. Then write the chapters, and run:

```bash
FAST=3 node stage.js ch01     # rehearse 3 times faster, with a picture of each step in logs/
node stage.js ch01 ch02       # record the demos into raw/
node studio.js                # the recording page for the user, http://localhost:7700
node edit.js ch01             # put the last recording of each section over the demo, into final/
node check.js ch01            # words, pauses, loudness and pictures of the edited chapter
node edit.js all              # edit and join all chapters, and write the YouTube chapter times
node subtitle.js zh ch01      # draw the Chinese subtitles on an edited chapter, into final/zh/
node subtitle.js zh all       # do it for all chapters, and join them into final/video-zh.mp4
node cover.js                 # make the covers into final/: 16:9 in English, 3:4 and 4:3 in Chinese
```

## Chapter definitions

`chapters.js` holds two example chapters: replace them. `layout.js` has the HTML blocks for slides, terminals and players, and `stage-page.js` has the functions of `demo.ui`.

This file defines all chapters. Both the recorder and the studio page read it, so the demo and the talking points always match:

- For each chapter: an id such as `ch01`, a title, and the list of steps.
- For each step: a title, a length in seconds, the first sentence, and the tips. `big: true` shows the large camera circle.
- `slides: true` for a chapter with only slides, so the edit cuts the silence at the end of its steps.
- `obs: true` for a chapter that uses OBS, with the id of the isolated instance in `OBS_INSTANCE`.
- `run(demo)` runs the demo, and calls `demo.next()` at the start of each step. The first call starts the recording, so prepare the page before it.
- `hide` lists the private text to replace in the terminals.
- `words` lists the names that the speech to text must know.
- `covers` has the text of the covers in each language, and `photo`, the second of the edited `ch01` to take the user's photo from. It must be in a step with the large circle.

## Stage: record a demo

A 1920×1080 web page in headless Chrome shows the demo, and Chrome records its own tab.

- **Terminals**: xterm.js connected over a websocket to a real shell from `node-pty`. Commands are typed at a human speed.
- **Players**: mpegts.js for HTTP-FLV, hls.js for HLS, and WebRTC for WHIP and WHEP.
- **OBS**: `obs.js` sets the stream server, starts and stops the stream, and takes screenshots of the scene many times a second.
- **Recording**: `getDisplayMedia` with `MediaRecorder`, and Chrome started with `--auto-accept-this-tab-capture`. FFmpeg converts the result to H.264 at 30 fps.
- **Step times**: written to a JSON file next to the video, for the studio and the edit.

Details that matter:

- Wait for a real condition, such as the player playing, never only for a fixed time. Fail the recording when it does not come.
- Give the shell a clean environment with a plain prompt, and replace private text, such as local addresses, before it reaches the screen.
- Keep the command visible in the title of the terminal pane when the log scrolls it away.
- Demos that use the same SRS ports must run one at a time. Chapters with only slides can be recorded in parallel.

## Studio: record the user

A local web page, on `127.0.0.1` only, where the user watches the demos and records:

- It shows the demo, the current step, its first sentence and its tips, with the camera in a circle and a sound meter.
- It records the camera and the microphone with `MediaRecorder` at 1080p, and writes to disk every second.
- Echo cancellation, noise suppression and automatic gain are off, because the edit sets the loudness.
- Each section, which is one step, is its own recording: a WebM file, and a JSON file with the step number and the length.
- A pause stops the recording and the demo together, so the file has no gap and the edit needs no cut. The picture of the user jumps a little there, so pause between sentences.
- The demo waits at the end of a step when the user talks longer than the demo.
- A review plays the saved recording over the demo in the browser, without an edit. It is close to the final picture, but the edit also centers the face, sets the loudness, and cuts the silence in slides.
- A recording counts only when it is saved. `takes.js` finds the last saved one of each step, for the studio and for the edit.

Restart the studio after changing the chapter definitions, but never while the user is recording.

## Edit

One FFmpeg command per chapter puts the recording over the demo:

- **Step by step**: for each step, take the last recording of the user, which can be in different files, and the demo from the start of that step. Cut the demo when the user talks less, and hold its last picture when they talk more.
- **Silence**: in chapters with only slides, cut the silence at the end of each step, and keep about 0.6 seconds. Do not cut it in demos, where the user may be waiting for the picture.
- **Camera**: crop a square of 80% of the picture height around the face, then apply the circle mask and a thin blue ring.
- **Circle**: 684 pixels at (1150, 198) next to the title, and 324 pixels at (1556, 716) in the corner. The move between them takes 0.7 seconds.
- **Face position**: find the face in about 9 pictures of each recording, and use the median, because the user sits differently each time. On macOS, the Vision framework does this locally.
- **Sound**: a high-pass filter at 70 Hz, then `loudnorm=I=-15:TP=-1.5:LRA=11`, at 48 kHz stereo.
- **Joining**: all chapters have the same encoding, so they join without encoding again. Compute the YouTube chapter times from their lengths.

## Checks

`check.js` runs all of these except the freezes:

- **Contact sheet**: 9 pictures over the chapter in one image.
- **Freezes**: run `freezedetect` on the recording in `takes/`.
- **Pauses and loudness**: `silencedetect` and `ebur128` on the edited chapter.
- **Speech to text**: Whisper large-v3-turbo, on this computer. Give it the names in `words`: a tool without them misheard clear sentences, and the user was asked to record again for nothing.

## Chinese subtitles

`subtitles/zh/ch01.txt` has the Chinese title of the chapter, then one line for each subtitle: start and end in seconds of the chapter, the subtitle, and the corrected English.

```
# 快速起步
0.3 3.1 | 我来演示如何用Docker运行SRS | Let me show you how to use SRS by Docker.
```

- Take the times from the words in `logs/ch01.json`. The first word of a sentence can be too early after a pause, so check it.
- Keep a line below about 22 Chinese characters, so it fits next to the camera circle.
- `subtitle.js` stops on a wrong time, and warns when a line is too fast to read.
- It also writes an SRT file and the YouTube chapter times in Chinese.
- After a chapter is edited again, check its times again.

After changing `studio.html` or `edit.js`, test them with Chrome's fake camera and sound before the user records: `--use-fake-device-for-media-stream --use-fake-ui-for-media-stream`.

## Known problems

- **`node-pty` fails with `posix_spawnp failed`**: its prebuilt `spawn-helper` is not executable. `npm install` fixes it; run it again.
- **The recording shows a test pattern**: Chrome's fake device flags replace the tab capture too. Publish a clip from the browser with `captureStream` instead.
- **A WebRTC player gets HTTP 400 from SRS**: the publisher has no sound, but the player asks for it. Use a clip with sound.
- **WebRTC is seconds behind**: the encoder uses B-frames or a long key frame interval. `obs.js` sets x264 with `tune=zerolatency bframes=0 keyint=60`.
- **FFmpeg stops in a terminal of the demo**: it waits for the keyboard. Add `-nostdin`.
- **The OBS picture is frozen**: restart the media source after replacing its file.
- **The clock in OBS is blank**: use a text source and update it over the websocket, not a browser source.
- **SRT does not work in a local build**: SRS was built with `--srt=off`. Use the Docker image.
