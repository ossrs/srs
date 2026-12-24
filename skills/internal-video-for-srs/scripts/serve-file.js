// Send a file of a folder over HTTP. Chrome plays and seeks an MP4 only with range requests.
const fs = require('fs'), path = require('path');
const types = { '.html': 'text/html', '.js': 'text/javascript', '.css': 'text/css', '.png': 'image/png', '.mp4': 'video/mp4', '.webm': 'video/webm' };

module.exports = (req, res, dir, name) => {
  const file = path.join(dir, name);
  if (!file.startsWith(dir + path.sep) || !fs.existsSync(file) || !fs.statSync(file).isFile()) return res.writeHead(404).end();

  const size = fs.statSync(file).size, range = /bytes=(\d+)-(\d*)/.exec(req.headers.range || '');
  const start = range ? +range[1] : 0, end = range && range[2] ? Math.min(+range[2], size - 1) : size - 1;
  if (start > end) return res.writeHead(size ? 416 : 200).end();
  const headers = { 'Content-Type': types[path.extname(file)] || 'application/octet-stream', 'Content-Length': end - start + 1, 'Accept-Ranges': 'bytes', 'Cache-Control': 'no-store' };
  if (range) headers['Content-Range'] = `bytes ${start}-${end}/${size}`;
  res.writeHead(range ? 206 : 200, headers);
  fs.createReadStream(file, { start, end }).pipe(res);
};
