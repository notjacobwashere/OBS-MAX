// SPDX-License-Identifier: GPL-2.0-or-later
// Receives only the named synthetic cameras in isolated Chromium user data.
// No physical devices, external requests, microphone or calls.
const { chromium } = require('playwright');
const readline = require('node:readline/promises');
const [channel, ...expected] = process.argv.slice(2);
if (!['chrome', 'msedge'].includes(channel) || expected.length !== 2 ||
    !expected.every(name => name.startsWith('OBS MAX - QA-0cd2'))) {
  throw new Error('Specify chrome or msedge and exactly two fixture cameras');
}
const origin = 'http://127.0.0.1:43003';
async function run() {
  const browser = await chromium.launch({
    channel, headless: true, timeout: 25000,
    args: ['--disable-background-networking', '--disable-component-update', '--no-first-run', '--disable-sync']
  });
  const rl = readline.createInterface({input: process.stdin});
  try {
    const context = await browser.newContext({serviceWorkers: 'block'});
    await context.grantPermissions(['camera'], {origin});
    await context.route('**/*', route => route.request().url() === origin + '/'
      ? route.fulfill({status: 200, contentType: 'text/html', body: '<!doctype html><title>OBS MAX local receiver</title><body></body>'})
      : route.abort());
    const page = await context.newPage();
    await page.goto(origin + '/');
    await page.evaluate(() => {
      window.changes = 0;
      navigator.mediaDevices.addEventListener('devicechange', () => window.changes++);
    });
    const labels = await page.evaluate(async () =>
      (await navigator.mediaDevices.enumerateDevices())
        .filter(d => d.kind === 'videoinput' && d.label.startsWith('OBS MAX - QA-0cd2'))
        .map(d => d.label));
    console.log(JSON.stringify({channel, version: browser.version(), labels}));
    await page.evaluate(async (expected) => {
      const devices = await navigator.mediaDevices.enumerateDevices();
      window.feeds = await Promise.all(expected.map(async name => {
        const selected = devices.filter(d => d.kind === 'videoinput' && d.label === name);
        if (selected.length !== 1 || !selected[0].deviceId)
          throw new Error('Unavailable or ambiguous fixture camera ' + name);
        const stream = await navigator.mediaDevices.getUserMedia({
          audio: false, video: {deviceId: {exact: selected[0].deviceId}}
        });
        const track = stream.getVideoTracks()[0];
        if (track.label !== name) throw new Error('Wrong camera opened');
        const el = document.createElement('video');
        el.muted = true;
        el.playsInline = true;
        document.body.appendChild(el);
        el.srcObject = stream;
        await el.play();
        return el;
      }));
    }, expected);
    const sample = async () => page.evaluate(async () => {
      const delay = ms => new Promise(r => setTimeout(r,ms));
      await delay(450);
      return window.feeds.map(el => {
        const canvas = document.createElement('canvas');
        canvas.width = 8;
        canvas.height = 8;
        const ctx = canvas.getContext('2d');
        ctx.drawImage(el, 0, 0, 8, 8);
        const track = el.srcObject.getVideoTracks()[0];
        return {name:track.label, width:el.videoWidth, height:el.videoHeight,
                state:track.readyState, rgb:[...ctx.getImageData(4,4,1,1).data.slice(0,3)]};
      });
    });
    console.log(JSON.stringify({before:await sample()}));
    for await (const line of rl) {
      if (line === 'close') break;
      if (line === 'list') {
        const state = await page.evaluate(async () => ({
          labels:(await navigator.mediaDevices.enumerateDevices())
            .filter(d => d.kind === 'videoinput' && d.label.startsWith('OBS MAX - QA-0cd2'))
            .map(d => d.label), changes: window.changes
        }));
        console.log(JSON.stringify(state));
        continue;
      }
      if (line !== 'sample') throw new Error('Unsupported test action');
      console.log(JSON.stringify({after:await sample()}));
    }
    await page.evaluate(() => window.feeds.forEach(v => v.srcObject.getTracks().forEach(t => t.stop())));
    await context.close();
  } finally {
    rl.close();
    await browser.close();
  }
}
run().catch(error => {console.error(error.message);process.exitCode = 1;});
