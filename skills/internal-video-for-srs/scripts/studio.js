// node studio.js: the page where the presenter watches the demos and records, on http://localhost:7700.
const fs = require('fs'), http = require('http'), path = require('path');
const serveFile = require('./serve-file'), takes = require('./takes'), video = require('./chapters');
const ROOT = path.join(__dirname, '..'), TAKES = path.join(ROOT, 'takes'), PORT = +process.env.PORT || 7700;
fs.mkdirSync(TAKES, { recursive: true });

// The chapters with a recorded demo, and the last recording of each step.
const chapters = () => video.chapters.flatMap(({ id, title, steps }) => {
  const file = path.join(ROOT, 'raw', id + '.json');
  if (!fs.existsSync(file)) return [];
  const demo = JSON.parse(fs.readFileSync(file)), recorded = takes(TAKES, id, steps.length);
  return [{ id, title, dur: demo.dur, steps: steps.map((s, i) => ({ ...s, t: demo.steps[i].t, take: recorded[i] })) }];
});

http.createServer((req, res) => {
  const url = new URL(req.url, 'http://x'), local = /^(localhost|127\.0\.0\.1):\d+$/;
  // Another web page must not read or write here.
  if (!local.test(req.headers.host) || (req.headers.origin && req.headers.origin !== 'http://' + req.headers.host)) return res.writeHead(403).end();

  if (url.pathname === '/') return serveFile(req, res, __dirname, 'studio.html');
  if (url.pathname.startsWith('/raw/')) return serveFile(req, res, path.join(ROOT, 'raw'), url.pathname.slice(5));
  if (url.pathname.startsWith('/takes/')) return serveFile(req, res, TAKES, url.pathname.slice(7));
  if (url.pathname === '/api/video') {
    res.writeHead(200, { 'Content-Type': 'application/json' });
    return res.end(JSON.stringify({ title: video.title, chapters: chapters() }));
  }
  if (url.pathname === '/api/save' && req.method === 'POST') {
    const name = url.searchParams.get('name') || '';
    if (!/^[\w-]+\.(webm|json)$/.test(name)) return res.writeHead(400).end();
    const file = fs.createWriteStream(path.join(TAKES, name), { flags: url.searchParams.has('append') ? 'a' : 'wx' });
    file.on('finish', () => res.writeHead(200).end()).on('error', e => res.writeHead(500).end(e.message));
    return req.pipe(file);
  }
  res.writeHead(404).end();
}).listen(PORT, '127.0.0.1', () => console.log(`Studio: http://localhost:${PORT}`));
