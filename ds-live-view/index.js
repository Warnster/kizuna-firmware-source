// Live DS view: draws both screens of a DS game from the DSpico's "KZR1" packets. docs/ds-live-view-design.md.
// Licence: GPL version 3 or later (the engine in dsview.wasm contains melonDS).
//
//   const view = await createDsView({ top, bottom, onStatus });   two <canvas> of 256 x 192
//   view.packet(u8, now)   one whole packet, from "KZR1" on, in the order they arrive
//   view.line(text)        one text line from the DSpico
//   view.reset()           another game or console was picked; a DS restart is noticed here without it
//   await view.sound(on)   the game's sound on or off; turn it on from a click (browsers play nothing before one). While it
//                          is on, each picture is shown when its sound is heard: sound.js BUFFER_MS later than without
//   view.volume(v)         0 to 1
//   view.soundStream()     the game's sound as a MediaStream (Record button), or null while sound is off
//   view.close()
//   onStatus({ state: 'waiting' | 'live' | 'held' | 'error', fps, lost, message, sound }), once a second; sound is null
//   or { gaps, bufferedMs, lost } (gaps: times the sound ran dry; lost: sound writes lost on the DS or on the way)

const LATE = 'Getting the whole picture from your DS. This takes a few seconds.';
const QUIET = 'Nothing is coming from the DS. Check the cable, and that the DS is open and the game is running.';
const SLOW = 'The picture is running behind the game in this scene. It catches up by itself.';
const SLOW_LONG = ' If it keeps happening, closing other programs or tabs can help.';     // after SLOW_LONG_MS behind (owner, #158)
const SLOW_LONG_MS = 20000;
// Chrome slows a page down while its window is hidden or covered, unless it plays sound (#158): shown instead of SLOW when the
// page was hidden at some point in the last HIDDEN_MS, which is also when the customer looks at it again and it is catching up.
const HIDDEN = 'Chrome slows this page down while its window is hidden or covered. Keep it in view.';
const HIDDEN_MS = 30000;
const BROKEN = 'The live picture stopped. Reload the page, then restart the game.';

/* Opt-in only, for finding faults (kizuna-ds-capture#33): with ?dsrec in the page's address every packet is kept, as
 * u16 length + packet (the .ef of tools/redraw_record.py), and a link under the screens saves them. Nothing is sent anywhere.
 * A second link saves the timing (#158) as JSON: `arrived`, each packet's arrival in ms since the first one (same order as the
 * .ef), and `seconds`, one row a second: t (s), behind and waitMax (ms a packet waited in the worker: the last one, the
 * longest), busy (ms the engine worked), packets, gap (longest ms between two packets here), hidden, sound, message. */
function startRecording(bottom) {
  if (typeof location === 'undefined' || !new URLSearchParams(location.search).has('dsrec')) return null;
  const parts = [], arrived = [], seconds = []; let bytes = 0, count = 0, first = 0;
  const link = () => { const a = document.createElement('a'); a.href = '#'; a.style.cssText = 'display:block;margin:6px 0;font-size:13px'; return a; };
  const a = link(), b = link(); b.textContent = 'Save DS timing';
  const label = () => { a.textContent = `Save DS recording (${count} packets, ${(bytes / 1048576).toFixed(1)} MB)`; };
  label(); setInterval(label, 1000);
  const save = (blob, ext) => {
    const t = new Date(), n = (x) => String(x).padStart(2, '0');
    const url = URL.createObjectURL(blob), d = document.createElement('a'); d.href = url;
    d.download = `kizuna-dsrec-${t.getFullYear()}${n(t.getMonth() + 1)}${n(t.getDate())}-${n(t.getHours())}${n(t.getMinutes())}${n(t.getSeconds())}.${ext}`;
    d.click(); setTimeout(() => URL.revokeObjectURL(url), 60000);
  };
  a.onclick = (e) => { e.preventDefault(); save(new Blob(parts, { type: 'application/octet-stream' }), 'ef'); };
  b.onclick = (e) => { e.preventDefault(); save(new Blob([JSON.stringify({ arrived, seconds })], { type: 'application/json' }), 'json'); };
  (bottom.parentElement || bottom).after(a, b);
  return {
    add(p, at) {
      const h = new Uint8Array(2); h[0] = p.length & 255; h[1] = p.length >> 8; parts.push(h, p.slice()); bytes += 2 + p.length; count++;
      first ||= at; arrived.push(Math.round((at - first) * 10) / 10);
    },
    second(row) { seconds.push(row); },
  };
}

import { startSound } from './sound.js';

export async function createDsView({ top, bottom, onStatus = () => {} }) {
  const worker = new Worker(new URL('./worker.js', import.meta.url), { type: 'module' });
  const screens = [top, bottom].map(c => { c.width = 256; c.height = 192; return c.getContext('2d'); });
  let newest = null, raf = 0, closed = false, failed = false, started = 0, last = 0, stats = null, slowSince = 0, gap = 0, said = '', hiddenAt = 0;
  let snd = null, held = [];                    // with sound on: pictures waiting for their sound to be heard
  const rec = startRecording(bottom);

  await new Promise((ready, no) => {
    worker.onmessage = ({ data }) => (data.ready ? ready() : no(new Error(data.error || 'the engine did not start')));
    worker.onerror = e => no(new Error(e.message || 'the engine did not load'));
  }).catch(e => { worker.terminate(); throw e; });

  worker.onerror = e => { failed = true; console.error('ds-render', e.message); tell(); };
  worker.onmessage = ({ data }) => {
    if (data.error) { failed = true; console.error('ds-render', data.error); tell(); return; }
    if (data.stats) {
      stats = data.stats;
      if (rec) rec.second({ t: Math.round((performance.now() - started) / 100) / 10, behind: Math.round(stats.behind), waitMax: stats.waitMax,
        busy: stats.busy, packets: stats.packets, gap: Math.round(gap), hidden: document.hidden, sound: !!snd, message: said.slice(0, 16) });
      gap = 0; return;
    }
    if (snd) {
      held.push({ picture: data.picture, first: data.sound ? snd.push(data.sound) : snd.end() });
      if (held.length > 120) { const o = held.shift(); worker.postMessage({ back: o.picture }, [o.picture]); }   // sound stopped
      if (!raf) raf = requestAnimationFrame(draw);
      return;
    }
    // Only the newest picture is shown; the ones it overtakes go back to be filled again.
    if (newest) worker.postMessage({ back: newest }, [newest]);
    newest = data.picture;
    if (!raf) raf = requestAnimationFrame(draw);
  };
  function draw() {
    raf = 0;
    if (snd && !closed) {                       // the newest picture whose sound has begun to be heard
      const now = snd.now();
      while (held.length && held[0].first <= now) {
        if (newest) worker.postMessage({ back: newest }, [newest]);
        newest = held.shift().picture;
      }
      if (held.length) raf = requestAnimationFrame(draw);
      if (!newest) return;
    }
    if (!newest || closed) return;
    screens.forEach((s, i) => s.putImageData(new ImageData(new Uint8ClampedArray(newest, i * 196608, 196608), 256, 192), 0, 0));
    worker.postMessage({ back: newest }, [newest]); newest = null;
  }

  let shown = 0;
  const seenHidden = () => { if (document.hidden) hiddenAt = performance.now(); };
  document.addEventListener('visibilitychange', seenHidden);
  function tell() {
    seenHidden();
    const now = performance.now(), fps = stats ? stats.drawn - shown : 0; if (stats) shown = stats.drawn;
    let state = 'live', message = '';
    if (failed) { state = 'error'; message = BROKEN; }
    else if (!started) state = 'waiting';
    else if (now - last > 3000) { state = 'held'; message = QUIET; }
    else if (!stats || !stats.drawn) state = 'waiting';
    else if (stats.late) { state = 'held'; message = LATE; }
    else if (stats.behind > 1000) message = hiddenAt && now - hiddenAt < HIDDEN_MS ? HIDDEN : SLOW;
    if (message !== SLOW) slowSince = 0;
    else if (!slowSince) slowSince = now;
    else if (now - slowSince >= SLOW_LONG_MS) message = SLOW + SLOW_LONG;
    said = message;
    const sound = snd ? { ...snd.stats(), lost: stats ? stats.soundGaps + stats.soundLost : 0 } : null;
    onStatus({ state, fps: Math.max(0, fps), lost: stats ? stats.missing + stats.damaged : 0, message, sound });
  }
  const timer = setInterval(tell, 1000);

  return {
    packet(u8) {
      if (closed || failed) return;
      const now = performance.now(); if (last && now - last > gap) gap = now - last;
      last = now; started ||= last;
      const p = u8.slice();
      if (rec) rec.add(p, now);
      worker.postMessage({ packet: p, at: performance.timeOrigin + last }, [p.buffer]);
    },
    line() {},                          // the packets' own numbers already show what was lost
    reset() { if (!closed) { worker.postMessage({ reset: true }); stats = null; shown = started = 0; newest = null; held = []; if (snd) snd.flush(); } },
    async sound(on) {
      if (closed || !on === !snd) return;
      if (on) { snd = await startSound(); worker.postMessage({ sound: snd.rate }); return; }
      worker.postMessage({ sound: 0 }); snd.close(); snd = null;
      if (held.length) { newest = held.pop().picture; held = []; if (!raf) raf = requestAnimationFrame(draw); }
    },
    volume(v) { if (snd) snd.volume(v); },
    soundStream() { return snd ? snd.stream() : null; },
    close() { closed = true; clearInterval(timer); document.removeEventListener('visibilitychange', seenHidden); cancelAnimationFrame(raf); worker.terminate(); if (snd) snd.close(); },
  };
}
