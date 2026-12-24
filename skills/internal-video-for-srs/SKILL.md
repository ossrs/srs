---
name: internal-video-for-srs
description: Use when the user wants to create a video for the SRS community, such as a YouTube video to introduce a release, demo features or explain how to use SRS, or wants to record, edit, check or redo a chapter of such a video, or add Chinese subtitles to it.
---

# SRS Video

Create a video for the SRS community together with the user: the AI prepares and edits everything, and the user talks.

For a live stream or a monthly report, use `internal-community-for-srs` instead.

## Who does what

The AI leads:

- Plans the chapters, runs every demo, and records it as a video.
- Writes what to say for each step.
- Edits the user's camera and voice over the demo, checks the result, and joins the final video.

The user:

- Confirms the plan, and reviews the demos.
- Records an explanation of each chapter, in their own words.
- Watches each edited chapter, and uploads the final video.

Never ask the user to run a demo, think up the content, or edit a file.

## Workspace

Keep every file of the video in one folder outside the repository, such as `~/Movies/<video-name>`:

- `stage/`: a copy of `scripts/` of this skill, with the chapters of this video in `chapters.js`.
- `media/`: the clips that the demos play.
- `raw/`: one demo video per chapter, and a JSON file with the start time of each step.
- `takes/`: the user's recordings. Never delete or change them.
- `subtitles/zh/`: the Chinese subtitles, one text file per chapter.
- `final/`: the edited chapters, the joined videos, and the YouTube text.
- `logs/`: check pictures and logs.

Load [references/tools.md](references/tools.md) to set up the workspace and run the tools. It also lists the known problems.

## Style

- **Language**: English, with short and simple sentences.
- **Subtitles**: none in the English video. Short labels on the panes are fine. The [Chinese version](#step-8-make-the-chinese-version) has Chinese subtitles.
- **Picture**: 1920×1080 at 30 fps, one dark theme for all chapters.
- **Side bar**: on the right, with the logo, the chapter title, and the list of steps with the current one marked.
- **Demos**: real terminals and real players with a real stream, never a mockup presented as a real screen.
- **Clock in the picture**: a running clock in the source video lets viewers compare the delay of the players.
- **Slides**: one idea per slide, a few large lines that appear one by one.
- **Camera**: always in a circle, cropped close to the face, never full screen, because the room behind is visible.
  - Large, next to the title, in the opening and the closing.
  - Small, in the bottom right corner, everywhere else.
  - It moves smoothly between the two sizes.
- **Media**: only pictures and clips made for the video, so there is no copyright problem.

## Workflow

### Step 1: Agree on the plan

Propose a plan first, then ask only what the user must decide:

- The audience, the SRS version, and the list of chapters, about 10 for a release.
- For a release, show the major features of SRS too, not only what is new.
- What to leave out, such as removed features, features in development, or a code name.

After the user agrees, prepare all chapters without stopping for more questions.

### Step 2: Check the facts

- Demo the released version, such as its Docker image or tag, not `develop`.
- Run every feature on that version before writing about it. Leave out what does not work, and tell the user.
- Take numbers from git, the changelog or a measurement, never from memory.

### Step 3: Write the chapters

Write them in `chapters.js`. Split each chapter into 3 to 5 steps. Each step has:

- A short title, for the side bar.
- The first sentence to say.
- 2 to 4 short tips. The user talks freely from them, so do not write a full script.
- The demo actions.

Show the important moment within the first 5 to 10 seconds of a step. The user often talks for 10 to 15 seconds and moves on, and the rest of the demo is cut.

### Step 4: Record and check the demos

- Rehearse each chapter quickly, then record it in real time, both with `stage.js`.
- Look at a picture from the end of every step before showing the demo to the user.
- Check that players really play and move, and that no private information is on the screen.

### Step 5: Hand over to the user

Start the studio page with `studio.js`, and give the user its link, `http://localhost:7700`, with these instructions:

1. **Turn on camera and microphone**, and choose the devices.
2. **Prepare** one section, which is one step of a chapter: read the tips, and play its demo with **Space**, **←** and **→**. Ask for changes before recording it.
3. **Record** only this section with **R**. **Space** pauses to think, and continues. **Enter** saves the section.
4. **Review** it right away with **V**: the demo, the camera circle and the voice together. **Space** pauses and continues the review, and **V** stops it. **R** records it again, and **Enter** goes to the next section.

The user can record the sections in any order and on different days, and record one again without touching the others.

Ask the user to record the first chapter alone. Edit and check it, and agree on the style before they record the rest.

### Step 6: Edit and check each chapter

When the user says a chapter is done, edit it again, because they may have recorded some sections again. The last saved recording of each section is used. Then edit it with `edit.js`, run `check.js`, and check:

- **Words**: turn the speech into text on this computer, and compare it with the tips. The tool mishears names and protocols, so ask the user about an unclear word instead of calling it wrong.
- **Picture**: the face is centered, the camera does not freeze, and the important moment of each step is still shown.
- **Sound**: the loudness is the same in all chapters, and there are no long pauses.

Then open the edited chapter for the user, and report:

- Which chapters are good to keep, and which sentence is unclear.
- How to fix it: a cut without a new recording, or a new recording with a suggested sentence.
- What only the user can check, such as whether the lips match the voice.

A change of style, such as the size of the circle, needs a new edit, not a new recording.

### Step 7: Finish

- Join the chapters with `edit.js all`, and check the whole video from start to end.
- Write the YouTube title, description and tags.
- Put the timeline at the end of the description, so YouTube shows clickable chapters:
  - One line per chapter, the start time and then a title, such as `1:17 Quick start with Docker and OBS`.
  - Take the times from `final/youtube-chapters.txt`, which `edit.js all` writes. Never guess them.
  - Add the features to each title, such as "New in 7: RTSP playback, RTMPS, IPv6", because viewers use it to find a topic.
  - YouTube needs the first time at `0:00`, at least three chapters in order, and at least 10 seconds in each.
  - Look at the video at each time. Update the timeline whenever a chapter is cut or recorded again.
- Make the covers with `cover.js`. It uses the user's photo from the first chapter, in the circle.
- Give the user the file. The user uploads it.

### Step 8: Make the Chinese version

Make two videos from one recording: the English one, and a Chinese one with the same English voice and Chinese subtitles. Start when the English chapters are final, because the subtitle times belong to them.

1. **Transcribe** each chapter with `check.js`. It also saves the time of each word.
2. **Correct the English**: fix the names and words that the tool misheard, such as "orange server" for "origin server", and small slips of speech.
3. **Translate** into short Chinese lines, one or two for each sentence:
   - Translate the meaning, not word by word.
   - Use the words of the Chinese SRS documents, such as 源站, 推流, 播放 and Proxy集群. Keep protocol names in English.
   - Keep the corrected English next to each line, so the user can review both.
4. **Draw the subtitles** with `subtitle.js`, and look at pictures from every chapter.
5. **Write the Chinese text to publish**: title, description, tags and chapter times.
6. **Ask the user** about each line that is unclear, does not make sense, or says something different from the demo. Give the time, what was heard, and what the subtitle says now. Do not wait for the answers to make the first version.

The covers, all from `cover.js`:

- **English**: 16:9, for YouTube.
- **Chinese**: 3:4 and 4:3, for WeChat Channels. Each size has its own layout, never a crop of another cover.
- Look at every cover: the face and the text are complete, and do not touch each other.

The style of the subtitles:

- Yellow and bold, with a black outline.
- Large, about 48 pixels high in a 1080p picture.
- One line at the bottom, below the demo and at the left of the camera circle, never over the face.

## Rules

- 🔒 This skill is public. Never write a video, a recording, a script of a video, a personal detail, a host name or a local path into the repository.
- The camera and voice of the user stay on their computer. Never send them to an outside service.
- Run demos beside the user's work: an isolated OBS instance from `internal-obs-control`, never their main OBS, and no change to their SRS checkout.
- Stop everything the demos started, such as SRS, Docker containers and OBS, when the recording is done.
- When a demo finds a bug in SRS or its documents, tell the user. Do not fix it as part of the video.
