// Drive an isolated OBS instance of the internal-obs-control skill. OBS_INSTANCE is its id.
const crypto = require('crypto'), fs = require('fs'), os = require('os'), path = require('path'), WebSocket = require('ws');
const sleep = ms => new Promise(done => setTimeout(done, ms));
const sha = text => crypto.createHash('sha256').update(text).digest('base64');

// The websocket config of the instance, whose folder differs between systems.
function config(id) {
  const home = process.env.OBS_CONTROL_HOME || path.join(os.homedir(), '.cache/internal-obs-control');
  const dir = path.join(home, 'instances', id);
  const file = fs.readdirSync(dir, { recursive: true }).find(f => f.endsWith(path.join('obs-websocket', 'config.json')));
  return JSON.parse(fs.readFileSync(path.join(dir, file)));
}

exports.connect = async () => {
  const id = process.env.OBS_INSTANCE;
  if (!id) throw new Error('set OBS_INSTANCE to the id of an isolated OBS instance');
  const { server_port: port, server_password: password } = config(id);
  const socket = new WebSocket(`ws://127.0.0.1:${port}`), waiting = {};
  let count = 0;

  const call = (requestType, requestData = {}) => new Promise((resolve, reject) => {
    const requestId = String(++count);
    waiting[requestId] = { resolve, reject, requestType };
    socket.send(JSON.stringify({ op: 6, d: { requestType, requestId, requestData } }));
  });
  await new Promise((resolve, reject) => {
    socket.on('error', reject);
    socket.on('message', message => {
      const { op, d } = JSON.parse(message);
      if (op === 0) {
        const authentication = d.authentication && sha(sha(password + d.authentication.salt) + d.authentication.challenge);
        socket.send(JSON.stringify({ op: 1, d: { rpcVersion: 1, eventSubscriptions: 0, authentication } }));
      }
      if (op === 2) resolve();
      if (op === 7) {
        const { requestType, ...request } = waiting[d.requestId];
        delete waiting[d.requestId];
        if (d.requestStatus.result) request.resolve(d.responseData);
        else request.reject(new Error(`${requestType}: ${d.requestStatus.comment}`));
      }
    });
  });

  const active = async () => (await call('GetStreamStatus')).outputActive;
  const waitActive = async want => { for (let i = 0; i < 60; i++) { if (await active() === want) return true; await sleep(100); } return false; };
  const setting = (parameterName, parameterValue) => call('SetProfileParameter', { parameterCategory: 'SimpleOutput', parameterName, parameterValue });

  // OBS builds its output again only when the profile changes, so switch away and back.
  const service = async (streamServiceType, streamServiceSettings, audio) => {
    await obs.stop();
    await call('SetStreamServiceSettings', { streamServiceType, streamServiceSettings });
    await setting('StreamAudioEncoder', audio);
    await setting('StreamEncoder', 'x264');
    await setting('Preset', 'veryfast');
    await setting('UseAdvanced', 'true');
    await setting('x264Settings', 'tune=zerolatency bframes=0 keyint=60 min-keyint=60');
    const { currentProfileName, profiles } = await call('GetProfileList');
    await call('SetCurrentProfile', { profileName: profiles.find(p => p !== currentProfileName) });
    await sleep(300);
    await call('SetCurrentProfile', { profileName: currentProfileName });
    await sleep(500);
  };

  const scene = (await call('GetCurrentProgramScene')).currentProgramSceneName;
  const obs = {
    call,
    // For RTMP and SRT.
    rtmp: (server, key) => service('rtmp_custom', { server, key, use_auth: false }, 'aac'),
    whip: server => service('whip_custom', { server, bearer_token: '' }, 'opus'),
    async start() {
      await call('StartStream');
      if (!await waitActive(true)) throw new Error('OBS did not start the stream');
    },
    async stop() {
      if (!await active()) return;
      await call('StopStream');
      await waitActive(false);
      await sleep(1000);
    },
    frame: async () => (await call('GetSourceScreenshot', { sourceName: scene, imageFormat: 'jpg', imageWidth: 960, imageHeight: 540, imageCompressionQuality: 85 })).imageData,
    // Show the time in a text source, to compare the delay of the players.
    clock(inputName) {
      obs.timer = setInterval(() => {
        const now = new Date(), text = now.toTimeString().slice(0, 8) + '.' + Math.floor(now.getMilliseconds() / 100);
        if (text !== obs.time) call('SetInputSettings', { inputName, inputSettings: { text } }).catch(() => {});
        obs.time = text;
      }, 15);
    },
    async close() { clearInterval(obs.timer); await obs.stop(); socket.close(); },
  };
  return obs;
};
