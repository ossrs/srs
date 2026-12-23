// node stage.js ch01 ...: run the demos of these chapters and record them into raw/.
// FAST=3 node stage.js ch01 ...: rehearse 3 times faster, with a picture of each step in logs/ and no recording.
const fs = require('fs'), http = require('http'), os = require('os'), path = require('path');
const { spawn, execFileSync } = require('child_process');
const puppeteer = require('puppeteer-core'), pty = require('node-pty'), { WebSocketServer } = require('ws');
const serveFile = require('./serve-file'), video = require('./chapters');

const ROOT = path.join(__dirname, '..'), FAST = +process.env.FAST || 0;
const CHROME = process.env.CHROME || '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome';
const sleep = ms => new Promise(done => setTimeout(done, ms));

// Serve the stage page and media/, and connect each terminal of the page to its shell.
async function serve(shells) {
  const server = http.createServer((req, res) => {
    const name = decodeURIComponent(new URL(req.url, 'http://x').pathname);
    if (name === '/') return serveFile(req, res, __dirname, 'stage.html');
    if (name.startsWith('/media/')) return serveFile(req, res, path.join(ROOT, 'media'), name.slice(7));
    serveFile(req, res, __dirname, name);
  });
  await new Promise(done => server.listen(0, '127.0.0.1', done));

  const url = `http://127.0.0.1:${server.address().port}`;
  // Another web page must not reach the shells.
  const sockets = new WebSocketServer({ server, verifyClient: ({ origin }) => origin === url });
  sockets.on('connection', (socket, req) => {
    const shell = shells[new URL(req.url, 'http://x').searchParams.get('id')];
    if (!shell) return socket.close();
    socket.send(shell.output);
    shell.pty.onData(() => { socket.send(shell.output.slice(shell.sent)); shell.sent = shell.output.length; });
    shell.sent = shell.output.length;
  });
  return { url, close() { sockets.close(); server.close(); server.closeAllConnections(); } };
}

async function record(chapter, number) {
  const shells = {}, processes = [], steps = [], raw = path.join(ROOT, 'raw', chapter.id);
  const server = await serve(shells);
  const browser = await puppeteer.launch({
    executablePath: CHROME, headless: true, pipe: true, defaultViewport: { width: 1920, height: 1080 },
    args: ['--window-size=1920,1080', '--auto-accept-this-tab-capture', '--autoplay-policy=no-user-gesture-required',
      '--allow-loopback-in-peer-connection', '--disable-background-timer-throttling', '--disable-renderer-backgrounding',
      '--mute-audio', '--hide-scrollbars'],
  });
  const page = (await browser.pages())[0], log = [];
  let file, startedAt, stepAt, obs;

  // Keep the current step on the screen for its full length.
  const hold = async () => {
    if (!steps.length) return;
    const sec = chapter.steps[steps.length - 1].sec / (FAST || 1);
    await sleep(Math.max(0, sec * 1000 - (Date.now() - stepAt)));
    if (FAST) await page.screenshot({ path: path.join(ROOT, 'logs', `${chapter.id}-${steps.length}.png`) });
  };

  const demo = {
    sleep,
    // The functions of stage-page.js.
    ui: new Proxy({}, { get: (_, name) => (...args) => page.evaluate((n, a) => window.stage[n](...a), name, args) }),

    // Start the next step. The first one starts the recording.
    async next() {
      await hold();
      if (!steps.length && !FAST) {
        file = fs.openSync(raw + '.webm', 'w');
        await page.evaluate(() => window.recorder.start());
      }
      stepAt = Date.now();
      startedAt = startedAt || stepAt;
      steps.push({ t: (stepAt - startedAt) / 1000 });
      await demo.ui.step(steps.length - 1);
    },
    // Show the lines of a slide one by one.
    async reveal(count, ms) {
      for (let i = 1; i <= count; i++) { await demo.ui.show(`.layer:not(.hide) [data-in="${i}"]`); await sleep(ms); }
    },
    async until(what, check, ms = 15000) {
      for (const end = Date.now() + ms; Date.now() < end; await sleep(100)) if (await check()) return;
      throw new Error('timeout waiting for ' + what);
    },

    async terminal(id, { cols = 109, rows = 16, fontSize = 22, cwd = ROOT, env = {} } = {}) {
      const shell = { output: '', sent: 0 };
      shell.pty = pty.spawn('/bin/bash', ['--norc', '--noprofile'], {
        cols, rows, cwd, name: 'xterm-256color',
        env: { PATH: process.env.PATH, HOME: os.tmpdir(), LANG: 'en_US.UTF-8', PS1: '\\[\\e[1;32m\\]$\\[\\e[0m\\] ', BASH_SILENCE_DEPRECATION_WARNING: '1', ...env },
      });
      shell.pty.onData(text => { for (const [from, to] of video.hide || []) text = text.replace(from, to); shell.output += text; });
      shells[id] = shell;
      await demo.ui.terminal(id, cols, rows, fontSize);
    },
    async type(id, command) {
      for (const c of command) { shells[id].pty.write(c); await sleep(20 + Math.random() * 30); }
      await sleep(350);
      shells[id].pty.write('\r');
    },
    screen: id => shells[id].output.replace(/\x1b\[[0-9;?]*[A-Za-z]/g, ''),

    // Run a server or a publisher in the background, with its log in logs/. It stops with the chapter.
    start(name, command, args, options = {}) {
      const out = fs.openSync(path.join(ROOT, 'logs', name + '.log'), 'w');
      processes.push(spawn(command, args, { ...options, stdio: ['ignore', out, out] }));
    },
  };

  try {
    page.on('console', m => log.push(m.text()));
    await page.exposeFunction('saveChunk', data => { fs.writeSync(file, Buffer.from(data, 'base64')); });
    await page.goto(server.url);
    if (chapter.obs) {
      obs = demo.obs = await require('./obs').connect();
      await page.exposeFunction('obsFrame', obs.frame);
    }
    await demo.ui.rail(`Chapter ${number}`, chapter.title, chapter.steps.map(s => s.title));

    await chapter.run(demo);
    if (steps.length !== chapter.steps.length) throw new Error(`the demo has ${steps.length} of ${chapter.steps.length} steps`);
    await hold();
    if (FAST) return console.log('REHEARSED', chapter.id);

    const dur = (Date.now() - startedAt) / 1000;
    await page.evaluate(() => window.recorder.stop());
    execFileSync('ffmpeg', ['-nostdin', '-v', 'error', '-y', '-i', raw + '.webm', '-vf', 'fps=30,format=yuv420p', '-c:v', 'libx264',
      '-preset', 'veryfast', '-crf', '17', '-movflags', '+faststart', raw + '.mp4'], { stdio: 'inherit' });
    fs.writeFileSync(raw + '.json', JSON.stringify({ dur, steps }, null, 1));
    console.log('RECORDED', chapter.id, dur.toFixed(1) + 's');
  } catch (e) {
    process.exitCode = 1;
    console.log('FAILED', chapter.id, e.message, log.slice(-5).join('\n'));
    await page.screenshot({ path: path.join(ROOT, 'logs', chapter.id + '-failed.png') }).catch(() => {});
  } finally {
    if (file) fs.closeSync(file);
    if (obs) await obs.close().catch(e => console.log('OBS', e.message));
    for (const s of Object.values(shells)) s.pty.write('\x03');
    for (const p of processes) p.kill();
    await sleep(500);
    for (const s of Object.values(shells)) s.pty.kill();
    await browser.close();
    server.close();
  }
}

(async () => {
  for (const dir of ['raw', 'logs', 'media']) fs.mkdirSync(path.join(ROOT, dir), { recursive: true });
  for (const id of process.argv.slice(2)) {
    const i = video.chapters.findIndex(c => c.id === id);
    if (i < 0) throw new Error('no chapter ' + id);
    await record(video.chapters[i], i + 1);
  }
})().catch(e => { console.log('FAILED', e.message); process.exit(1); });
