// node check.js ch01 ...: print the words, pauses and loudness of the edited chapters, and make a contact sheet in logs/.
// The words come from Whisper, which runs on this computer. The time of each word is in logs/ch01.json.
const fs = require('fs'), path = require('path'), { spawnSync, execFileSync } = require('child_process'), video = require('./chapters');
const ROOT = path.join(__dirname, '..'), LOGS = path.join(ROOT, 'logs');
const ffmpeg = (...args) => spawnSync('ffmpeg', ['-hide_banner', '-nostdin', '-y', ...args], { encoding: 'utf8' }).stderr;

function words(id, file) {
  spawnSync('uvx', ['--from', 'mlx-whisper', 'mlx_whisper', file, '--model', 'mlx-community/whisper-large-v3-turbo', '--language', 'en',
    '--initial-prompt', video.words, '--condition-on-previous-text', 'False', '--word-timestamps', 'True', '--output-format', 'json', '--output-dir', LOGS]);
  const json = path.join(LOGS, id + '.json');
  if (!fs.existsSync(json)) return ['No speech to text on this computer'];
  return JSON.parse(fs.readFileSync(json)).segments.map(s => {
    const unsure = s.words.filter(w => w.probability < 0.45).map(w => w.word.trim());
    return `${s.start.toFixed(1).padStart(6)} ${s.text.trim()}${unsure.length ? `  [unsure: ${unsure.join(', ')}]` : ''}`;
  });
}

for (const id of process.argv.slice(2)) {
  const file = path.join(ROOT, 'final', id + '.mp4'), sheet = path.join(LOGS, id + '-sheet.png');
  const length = +execFileSync('ffprobe', ['-v', 'error', '-show_entries', 'format=duration', '-of', 'csv=p=0', file]);

  ffmpeg('-i', file, '-vf', `fps=9/${length},scale=640:-1,tile=3x3`, '-frames:v', '1', sheet);
  const sound = ffmpeg('-i', file, '-vn', '-af', 'silencedetect=n=-32dB:d=1.5,ebur128=peak=true', '-f', 'null', '-');
  const summary = sound.slice(sound.lastIndexOf('Summary:'));

  console.log(`== ${id}: ${length.toFixed(1)}s, ${/I:\s+(\S+ LUFS)/.exec(summary)[1]}, peak ${/Peak:\s+(\S+ dBFS)/.exec(summary)[1]}`);
  console.log('Pauses:', [...sound.matchAll(/silence_end: ([\d.]+) \| silence_duration: ([\d.]+)/g)].map(m => `${(+m[2]).toFixed(1)}s before ${(+m[1]).toFixed(1)}s`).join(', ') || 'none');
  console.log(words(id, file).join('\n'));
  console.log('Pictures:', sheet);
}
