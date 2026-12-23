// The chapters of the video: an example to replace. See references/tools.md.
const { pane, card, slide, list, cover } = require('./layout');

module.exports = {
  title: 'Example video',
  // Names for the speech to text, so it does not mishear them.
  words: 'SRS, RTMP, RTMPS, RTSP, SRT, HLS, HTTP-FLV, WebRTC, WHIP, WHEP, HEVC, OBS, FFmpeg, Docker, proxy cluster, origin server.',
  // The text of the covers, and the second of the first chapter where the presenter looks good.
  covers: {
    photo: 3,
    en: { name: '1.0', lines: ['Example video', 'with live demos'] },
    zh: { name: '1.0', lines: ['示例视频', '实战演示'] },
  },
  // Private text to replace in the terminals, before it reaches the screen.
  hide: [[/192\.168\.\d+\.\d+/g, '10.0.0.10']],
  chapters: [
    {
      id: 'ch01',
      title: 'Welcome',
      slides: true,
      steps: [
        { title: 'Hello', sec: 8, big: true, open: 'Hi everyone, welcome.', tips: ['Look at the camera.'] },
        { title: 'What you will see', sec: 10, open: 'I will show you two things.', tips: ['First this.', 'Then that.'] },
      ],
      async run(demo) {
        await demo.ui.wide(true);
        await demo.ui.html(
          `<div class="layer" id="a">${cover('Example video', 'A short description')}</div>` +
          `<div class="layer hide" id="b">${slide('What you will see', list([['First', 'This'], ['Second', 'That']]))}</div>`);
        await demo.next();
        await demo.next();
        await demo.ui.wide(false);
        await demo.ui.hide('#a');
        await demo.ui.show('#b');
        await demo.reveal(2, 2000);
      },
    },
    {
      id: 'ch02',
      title: 'A live demo',
      steps: [
        { title: 'Run a command', sec: 8, open: 'One command is enough.', tips: ['It takes a second.'] },
        { title: 'Play a video', sec: 8, open: 'And here is the picture.', tips: ['Any player works.'] },
      ],
      async run(demo) {
        await demo.ui.html(`<div class="grid" style="grid-template-rows:1fr 1fr">${pane('term', 't1', 'Terminal')}` +
          `<div class="grid" style="grid-template-columns:1fr 1fr">${card('c1', 'Settings', [['Server', 'rtmp://localhost/live']])}` +
          `${pane('video', 'v1', 'Player', 'demo.mp4')}</div></div>`);
        await demo.terminal('t1');
        await demo.next();
        await demo.type('t1', 'echo "Hello from $((3 + 4))"');
        await demo.until('the output', () => /Hello from 7/.test(demo.screen('t1')));
        await demo.next();
        await demo.ui.file('v1', '/media/demo.mp4');
        await demo.until('the player', () => demo.ui.playing('v1'));
      },
    },
  ],
};
