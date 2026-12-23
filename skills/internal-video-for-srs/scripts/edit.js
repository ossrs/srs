// node edit.js ch01 ...: put the last take of the presenter over the demo, into final/.
// node edit.js all: edit every chapter, join them into final/video.mp4, and write the YouTube chapter times.
const fs = require('fs'), os = require('os'), path = require('path'), { spawn, spawnSync, execFileSync } = require('child_process');
const swift = require('./swift'), video = require('./chapters');
const ROOT = path.join(__dirname, '..'), OUT = path.join(ROOT, 'final');
fs.mkdirSync(OUT, { recursive: true });

// The camera circle with its ring, as size, x and y: large next to the title, small in the corner.
const LARGE = [684, 1150, 198], SMALL = [324, 1556, 716], RING = 10, MOVE = 0.7;

const ffmpeg = args => new Promise((done, fail) => {
  spawn('ffmpeg', ['-nostdin', '-v', 'error', '-y', ...args], { stdio: ['ignore', 'inherit', 'inherit'] })
    .on('close', code => code ? fail(new Error('ffmpeg exit ' + code)) : done());
});
const duration = file => +execFileSync('ffprobe', ['-v', 'error', '-show_entries', 'format=duration', '-of', 'csv=p=0', file]);

// The length of a step without the silence at its end.
function trimSilence(take, start, length, keep) {
  const filter = `atrim=start=${start}:duration=${length},asetpts=PTS-STARTPTS,silencedetect=n=-45dB:d=0.3`;
  const log = spawnSync('ffmpeg', ['-hide_banner', '-nostdin', '-i', take, '-vn', '-af', filter, '-f', 'null', '-'], { encoding: 'utf8' }).stderr;
  const last = name => +([...log.matchAll(new RegExp(`silence_${name}: ([\\d.]+)`, 'g'))].pop() || [])[1];
  const from = last('start'), to = last('end');
  const untilEnd = from >= 0 && !(to > from && to < length - 0.15);
  return untilEnd ? Math.min(length, from + keep) : length;
}

// The presenter sits differently in each take, so find the face.
function findFace(take, length) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'face-')), files = [];
  for (let i = 0; i < 9; i++) {
    files.push(path.join(dir, i + '.png'));
    spawnSync('ffmpeg', ['-nostdin', '-v', 'error', '-ss', String(length * (i + 0.5) / 9), '-i', take, '-frames:v', '1', '-vf', 'scale=960:-1', files[i]]);
  }
  const [x, y] = (swift('face', files) || '').split(' ').map(Number);
  fs.rmSync(dir, { recursive: true });
  if (!y) console.log('No face found, using the middle of the picture');
  return y ? [x, y] : [0.5, 0.55];
}

async function edit(chapter) {
  const name = fs.readdirSync(path.join(ROOT, 'takes')).filter(f => f.startsWith(chapter.id + '-') && f.endsWith('.json')).sort().pop();
  if (!name) throw new Error('no recording of ' + chapter.id);
  const json = path.join(ROOT, 'takes', name), take = json.replace('.json', '.webm'), raw = path.join(ROOT, 'raw', chapter.id);
  const { marks, end } = JSON.parse(fs.readFileSync(json)), demo = JSON.parse(fs.readFileSync(raw + '.json'));

  // The last try of each step in the take, and the same step in the demo.
  const parts = chapter.steps.map((step, i) => {
    const k = marks.map(m => m.step).lastIndexOf(i), last = i + 1 === chapter.steps.length;
    if (k < 0) throw new Error(`${name} has no step ${i + 1}`);
    const start = marks[k].t, full = (k + 1 < marks.length ? marks[k + 1].t : end) - start;
    const demoEnd = last ? demo.dur : demo.steps[i + 1].t;
    const length = chapter.slides ? trimSilence(take, start, full, last ? 1 : 0.6) : full;
    return { start, length, demoStart: demo.steps[i].t, demoLength: Math.min(length, demoEnd - demo.steps[i].t - 0.05), circle: step.big ? LARGE : SMALL };
  });
  const [faceX, faceY] = findFace(take, end), inner = LARGE[0] - 2 * RING;

  const filters = parts.map(({ start, length, demoStart, demoLength, circle }, i) => {
    const from = i ? parts[i - 1].circle : circle, p = `clip(t/${MOVE},0,1)`;
    const move = k => from === circle ? circle[k] : `'${from[k]}+(${circle[k] - from[k]})*${p}*${p}*(3-2*${p})'`;
    const fadeIn = i === 0 && circle === LARGE ? ',fade=t=in:st=0.4:d=0.5:alpha=1' : '';
    return [
      `[0:v]trim=start=${demoStart}:duration=${demoLength},setpts=PTS-STARTPTS,fps=30,tpad=stop_mode=clone:stop_duration=${length - demoLength + 1},trim=duration=${length},format=yuv420p[demo${i}]`,
      `[1:v]trim=start=${start}:duration=${length},setpts=PTS-STARTPTS,fps=30,crop=w='min(iw,ih)*0.8':h='min(iw,ih)*0.8':x='clip(iw*${faceX}-ow/2,0,iw-ow)':y='clip(ih*${faceY}-oh*0.52,0,ih-oh)',scale=${inner}:${inner},format=rgba[face${i}]`,
      `[2:v]trim=duration=${length + 1},split[m${i}][r${i}]`,
      `[m${i}]scale=${inner}:${inner},format=rgba,alphaextract[mask${i}]`,
      `[r${i}]scale=${LARGE[0]}:${LARGE[0]},format=rgba,colorchannelmixer=rr=0.30:gg=0.64:bb=1[ring${i}]`,
      `[face${i}][mask${i}]alphamerge[round${i}]`,
      `[ring${i}][round${i}]overlay=${RING}:${RING}:format=rgb,format=rgba,scale=w=${move(0)}:h=${move(0)}:eval=${from === circle ? 'init' : 'frame'}${fadeIn}[camera${i}]`,
      `[demo${i}][camera${i}]overlay=x=${move(1)}:y=${move(2)},trim=duration=${length}[v${i}]`,
      `[1:a]atrim=start=${start}:duration=${length},asetpts=PTS-STARTPTS,aresample=48000,apad=whole_dur=${length},afade=t=in:d=0.03,afade=t=out:st=${length - 0.05}:d=0.05[a${i}]`,
    ].join(';');
  });
  filters.push(parts.map((_, i) => `[v${i}][a${i}]`).join('') + `concat=n=${parts.length}:v=1:a=1[v][voice]`,
    '[voice]highpass=f=70,loudnorm=I=-15:TP=-1.5:LRA=11,aresample=48000,aformat=channel_layouts=stereo[a]');

  const out = path.join(OUT, chapter.id + '.mp4');
  await ffmpeg(['-i', raw + '.mp4', '-i', take, '-loop', '1', '-framerate', '30', '-i', path.join(__dirname, 'circle-mask.png'),
    '-filter_complex', filters.join(';'), '-map', '[v]', '-map', '[a]', '-r', '30', '-c:v', 'libx264', '-preset', 'medium', '-crf', '18', '-pix_fmt', 'yuv420p',
    '-c:a', 'aac', '-b:a', '192k', '-t', String(parts.reduce((sum, p) => sum + p.length, 0)), '-movflags', '+faststart', out]);
  console.log('EDITED', chapter.id, duration(out).toFixed(1) + 's from', name);
  return out;
}

(async () => {
  const ids = process.argv.slice(2), all = ids[0] === 'all', files = [];
  const chapters = all ? video.chapters : ids.map(id => video.chapters.find(c => c.id === id) || (() => { throw new Error('no chapter ' + id); })());
  for (let i = 0; i < chapters.length; i += 2) files.push(...await Promise.all(chapters.slice(i, i + 2).map(edit)));
  if (!all) return;

  fs.writeFileSync(path.join(OUT, 'list.txt'), files.map(f => `file '${path.basename(f)}'`).join('\n'));
  await ffmpeg(['-f', 'concat', '-i', path.join(OUT, 'list.txt'), '-c', 'copy', '-movflags', '+faststart', path.join(OUT, 'video.mp4')]);
  let time = 0;
  const times = files.map((f, i) => {
    const line = `${Math.floor(time / 60)}:${String(Math.floor(time % 60)).padStart(2, '0')} ${chapters[i].title}`;
    time += duration(f);
    return line;
  });
  fs.writeFileSync(path.join(OUT, 'youtube-chapters.txt'), times.join('\n') + '\n');
  console.log('JOINED', path.join(OUT, 'video.mp4'));
})().catch(e => { console.log('FAILED', e.message); process.exit(1); });
