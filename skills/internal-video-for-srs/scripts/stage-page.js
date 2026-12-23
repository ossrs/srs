// Runs in the stage page. stage.js calls these functions as demo.ui.<name>().
const $ = sel => document.querySelector(sel);
const all = sel => [...document.querySelectorAll(sel)];
const video = id => $(`#${id} video`);

// WHIP and WHEP both post an offer and get an answer.
async function exchange(pc, url) {
  await pc.setLocalDescription(await pc.createOffer());
  const res = await fetch(url, { method: 'POST', headers: { 'Content-Type': 'application/sdp' }, body: pc.localDescription.sdp });
  const answer = await res.text();
  if (!res.ok) throw new Error(`${url}: HTTP ${res.status} ${answer}`);
  await pc.setRemoteDescription({ type: 'answer', sdp: answer });
}

window.stage = {
  rail(num, title, steps) {
    $('#num').textContent = num;
    $('#title').textContent = title;
    $('#steps').replaceChildren(...steps.map(s => Object.assign(document.createElement('li'), { textContent: s })));
  },
  step(i) { all('#steps li').forEach((li, k) => { li.className = k < i ? 'done' : k === i ? 'on' : ''; }); },
  wide(on) { document.body.classList.toggle('wide', on); },
  html(html) { $('#main').innerHTML = html; },
  note(id, text) { $(`#${id}-note`).textContent = text; },
  show(sel) { all(sel).forEach(e => { e.classList.add('show'); e.classList.remove('hide'); }); },
  hide(sel) { all(sel).forEach(e => e.classList.add('hide')); },
  focus(id) { all('.pane').forEach(p => p.classList.toggle('focus', p.id === id)); },

  terminal(id, cols, rows, fontSize) {
    const theme = { background: '#0a0f1a', foreground: '#dbe5f5', cursor: '#ffb347', green: '#4cd38a', brightGreen: '#4cd38a' };
    const term = new Terminal({ cols, rows, fontSize, fontFamily: 'Menlo', lineHeight: 1.12, cursorBlink: true, scrollback: 0, theme });
    term.open($(`#${id} .body`));
    term.focus();
    new WebSocket(`ws://${location.host}/?id=${id}`).onmessage = e => term.write(e.data);
  },

  file(id, url) { Object.assign(video(id), { muted: true, loop: true, src: url }).play(); },
  web(id, url) { $(`#${id} iframe`).src = url; },
  flv(id, url) {
    const player = mpegts.createPlayer({ type: url.endsWith('.ts') ? 'mpegts' : 'flv', isLive: true, url },
      { liveBufferLatencyChasing: true, liveBufferLatencyMaxLatency: 1.2, liveBufferLatencyMinRemain: 0.3, enableStashBuffer: false });
    video(id).muted = true;
    player.attachMediaElement(video(id));
    player.load();
    video(id).play();
  },
  hls(id, url) {
    const player = new Hls();
    video(id).muted = true;
    video(id).autoplay = true;
    player.loadSource(url);
    player.attachMedia(video(id));
  },
  async whep(id, url) {
    const pc = new RTCPeerConnection(), media = new MediaStream();
    pc.addTransceiver('audio', { direction: 'recvonly' });
    pc.addTransceiver('video', { direction: 'recvonly' });
    pc.ontrack = e => { media.addTrack(e.track); video(id).srcObject = media; video(id).play(); };
    await exchange(pc, url);
  },
  async whip(id, url, file) {
    const v = Object.assign(video(id), { src: file, loop: true }), pc = new RTCPeerConnection();
    await v.play();
    const media = v.captureStream(30);
    media.getTracks().forEach(t => pc.addTransceiver(t, { direction: 'sendonly', streams: [media] }));
    await exchange(pc, url);
  },
  // Show the OBS program picture, which window.obsFrame() returns as a data URL.
  obs(id) {
    const next = async () => {
      try { $(`#${id} img`).src = await window.obsFrame(); } catch (e) { console.log(e.message); }
      setTimeout(next, 15);
    };
    next();
  },
  playing(id) { const v = video(id); return v.readyState >= 3 && v.currentTime > 0 && v.videoWidth > 0; },
};

window.recorder = {
  async start() {
    const media = await navigator.mediaDevices.getDisplayMedia({ preferCurrentTab: true, video: { frameRate: 30, width: 1920, height: 1080 } });
    this.media = new MediaRecorder(media, { mimeType: 'video/webm;codecs=h264', videoBitsPerSecond: 24e6 });
    this.saved = Promise.resolve();
    this.media.ondataavailable = e => {
      this.saved = this.saved.then(async () => {
        const url = await new Promise(done => { const r = new FileReader(); r.onload = () => done(r.result); r.readAsDataURL(e.data); });
        await window.saveChunk(url.slice(url.indexOf(',') + 1));
      });
    };
    this.media.start(1000);
  },
  async stop() {
    await new Promise(done => { this.media.onstop = done; this.media.stop(); });
    await this.saved;
  },
};
