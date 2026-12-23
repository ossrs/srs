// node subtitle.js zh ch01 ...: draw the subtitles of a language on the edited chapters, into final/zh/.
// node subtitle.js zh all: do it for every chapter, and join them into final/video-zh.mp4.
// Each subtitles/zh/ch01.txt has a title line, "# title", then "start end | subtitle | corrected speech".
const fs = require('fs'), path = require('path'), { spawn, execFileSync } = require('child_process');
const ROOT = path.join(__dirname, '..'), [lang, ...args] = process.argv.slice(2);
const TEXT = path.join(ROOT, 'subtitles', lang || ''), OUT = path.join(ROOT, 'final', lang || '');

// Large, bold and yellow, centered below the demo, at the left of the camera circle.
const STYLE = 'Style: Default,PingFang SC,68,&H0000E6FF,&H0000E6FF,&H00000000,&H80000000,-1,0,0,0,100,100,0,0,1,5,1,2,32,404,30,1';

const ffmpeg = (args, cwd) => new Promise((done, fail) => {
  spawn('ffmpeg', ['-nostdin', '-v', 'error', '-y', ...args], { cwd, stdio: ['ignore', 'inherit', 'inherit'] })
    .on('close', code => code ? fail(new Error('ffmpeg exit ' + code)) : done());
});
const duration = file => +execFileSync('ffprobe', ['-v', 'error', '-show_entries', 'format=duration', '-of', 'csv=p=0', file]);
const clock = (sec, comma) => {
  const ms = Math.round(sec * 1000), pad = (n, len = 2) => String(n).padStart(len, '0');
  const time = `${pad(Math.floor(ms / 3600000))}:${pad(Math.floor(ms / 60000) % 60)}:${pad(Math.floor(ms / 1000) % 60)}`;
  return comma ? `${time},${pad(ms % 1000, 3)}` : `${time.slice(1)}.${pad(Math.floor(ms % 1000 / 10))}`;
};

function read(id) {
  const [title, ...lines] = fs.readFileSync(path.join(TEXT, id + '.txt'), 'utf8').trim().split('\n');
  const length = duration(path.join(ROOT, 'final', id + '.mp4'));
  let last = 0;
  const cues = lines.map(line => {
    const [times, text] = line.split('|').map(s => s.trim()), [start, end] = times.split(/\s+/).map(Number);
    if (!text || !(start >= last && end > start && end <= length + 0.05)) throw new Error(`${id}: wrong time or no text: ${line}`);
    if (text.length / (end - start) > 9) console.log(`${id}: too fast to read: ${line}`);
    last = end;
    return { start, end, text };
  });
  return { id, title: title.replace(/^#\s*/, ''), length, cues };
}

async function draw({ id, cues }) {
  const ass = ['[Script Info]', 'ScriptType: v4.00+', 'PlayResX: 1920', 'PlayResY: 1080', '[V4+ Styles]',
    'Format: Name,Fontname,Fontsize,PrimaryColour,SecondaryColour,OutlineColour,BackColour,Bold,Italic,Underline,StrikeOut,ScaleX,ScaleY,Spacing,Angle,BorderStyle,Outline,Shadow,Alignment,MarginL,MarginR,MarginV,Encoding',
    STYLE, '[Events]', 'Format: Layer,Start,End,Style,Text', ...cues.map(c => `Dialogue: 0,${clock(c.start)},${clock(c.end)},Default,${c.text}`)];
  fs.writeFileSync(path.join(OUT, id + '.ass'), ass.join('\n') + '\n');
  await ffmpeg(['-i', path.join(ROOT, 'final', id + '.mp4'), '-vf', `ass=${id}.ass`, '-c:v', 'libx264', '-preset', 'medium', '-crf', '18', '-pix_fmt', 'yuv420p',
    '-c:a', 'copy', '-movflags', '+faststart', id + '.mp4'], OUT);
  console.log('SUBTITLED', id);
}

(async () => {
  if (!args.length) throw new Error('usage: node subtitle.js zh ch01 ... | all');
  fs.mkdirSync(OUT, { recursive: true });
  const all = args[0] === 'all';
  const chapters = (all ? fs.readdirSync(TEXT).filter(f => f.endsWith('.txt')).sort().map(f => f.slice(0, -4)) : args).map(read);
  for (let i = 0; i < chapters.length; i += 2) await Promise.all(chapters.slice(i, i + 2).map(draw));
  if (!all) return;

  const list = path.join(OUT, 'list.txt'), video = path.join(ROOT, 'final', `video-${lang}.mp4`);
  fs.writeFileSync(list, chapters.map(c => `file '${c.id}.mp4'`).join('\n'));
  await ffmpeg(['-f', 'concat', '-i', list, '-c', 'copy', '-movflags', '+faststart', video]);

  let from = 0, srt = [], times = [];
  for (const { title, length, cues } of chapters) {
    times.push(`${Math.floor(from / 60)}:${String(Math.floor(from % 60)).padStart(2, '0')} ${title}`);
    for (const c of cues) srt.push(`${srt.length + 1}\n${clock(from + c.start, true)} --> ${clock(from + c.end, true)}\n${c.text}\n`);
    from += length;
  }
  fs.writeFileSync(path.join(ROOT, 'final', `video-${lang}.srt`), srt.join('\n'));
  fs.writeFileSync(path.join(ROOT, 'final', `youtube-chapters-${lang}.txt`), times.join('\n') + '\n');
  console.log('JOINED', video);
})().catch(e => { console.log('FAILED', e.message); process.exit(1); });
