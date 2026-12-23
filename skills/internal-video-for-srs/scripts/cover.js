// node cover.js: make the covers into final/, 16:9 in English for YouTube, and 3:4 and 4:3 in Chinese for WeChat Channels.
const fs = require('fs'), path = require('path'), { execFileSync } = require('child_process');
const puppeteer = require('puppeteer-core'), { covers } = require('./chapters');
const FINAL = path.join(__dirname, '..', 'final');
const CHROME = process.env.CHROME || '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome';
const SIZES = [['en', '16x9', 1280, 720], ['zh', '3x4', 1080, 1440], ['zh', '4x3', 1440, 1080]];

const image = data => 'data:image/png;base64,' + data.toString('base64');
const logo = image(fs.readFileSync(path.join(__dirname, 'logo.png')));
// The presenter, from the large circle in the first chapter, without its ring.
const photo = image(execFileSync('ffmpeg', ['-nostdin', '-v', 'error', '-ss', String(covers.photo), '-i', path.join(FINAL, 'ch01.mp4'),
  '-frames:v', '1', '-vf', 'crop=664:664:1160:208', '-f', 'image2pipe', '-c:v', 'png', '-'], { maxBuffer: 1 << 26 }));

// Sizes are in vmin, so all covers look alike. A tall cover has the text above the photo, a wide one at its left.
const html = ({ name, lines }) => `<!doctype html><meta charset="utf-8"><style>
  * { box-sizing: border-box; margin: 0; }
  body { height: 100vh; display: flex; align-items: center; justify-content: space-between; padding: 7vmin; overflow: hidden; color: #fff;
    background: radial-gradient(circle at 25% 35%, #24407c, #0d1321 75%); font-family: -apple-system, "PingFang SC", Arial, sans-serif; }
  .logo { width: 40vmin; display: block; background: #f4f7fc; border-radius: 3.5vmin; padding: 1vmin 3vmin; }
  h1 { font-size: 27vmin; line-height: 1; letter-spacing: -1vmin; margin: 4vmin 0; }
  p { font-size: 8.4vmin; font-weight: 700; line-height: 1.25; color: #ffb347; white-space: nowrap; }
  .photo { flex: none; width: 78vmin; aspect-ratio: 1; object-fit: cover; border-radius: 50%; border: 1.2vmin solid #4da3ff; }
  @media (max-aspect-ratio: 3/2) { .photo { width: 54vmin; } }
  @media (orientation: portrait) {
    body { flex-direction: column; justify-content: space-evenly; text-align: center; background: radial-gradient(circle at 50% 30%, #24407c, #0d1321 75%); }
    div { display: grid; grid-template-columns: auto auto; align-items: center; justify-content: center; gap: 4vmin 5vmin; }
    .logo { width: 38vmin; }
    h1 { font-size: 25vmin; margin: 0; }
    p { grid-column: 1 / 3; }
    .photo { width: 60vmin; }
  }
</style><div><img class="logo" src="${logo}"><h1>${name}</h1><p>${lines.join('<br>')}</p></div><img class="photo" src="${photo}">`;

(async () => {
  const browser = await puppeteer.launch({ executablePath: CHROME, headless: true, pipe: true });
  const page = await browser.newPage();
  for (const [lang, ratio, width, height] of SIZES) {
    if (!covers[lang]) continue;
    const file = path.join(FINAL, `cover-${lang}-${ratio}.png`);
    await page.setViewport({ width, height });
    await page.setContent(html(covers[lang]), { waitUntil: 'load' });
    await page.screenshot({ path: file });
    console.log('COVER', file);
  }
  await browser.close();
})().catch(e => { console.log('FAILED', e.message); process.exit(1); });
