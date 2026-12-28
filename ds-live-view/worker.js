// The drawing engine in a worker: packets in, pictures out. Used by index.js only. Licence: GPL version 3 or later.
import load from './dsview.js';

// Since the last report: packets taken, ms spent on them, and the longest a packet waited here (kizuna-ds-capture#158).
const since = { packets: 0, busy: 0, waitMax: 0 };
let m = null, inp = 0, pic = 0, stat = 0, snd = 0, soundOn = false, late = false, goodChecks = 0, behind = 0, restarts = 0, reported = 0;
const free = [];

/* Joined in the middle, a screen the game has not loaded yet is one colour nearly everywhere. */
function plain(first) {
  const seen = new Map(), p = m.HEAPU32; let most = 0;
  for (let i = first; i < first + 49152; i += 7) { const n = (seen.get(p[i]) || 0) + 1; seen.set(p[i], n); if (n > most) most = n; }
  return most > 0.6 * 49152 / 7;
}
function report() {
  reported = performance.now();
  const s = m.HEAPU32.subarray(stat >> 2, (stat >> 2) + 7);
  if (s[6] !== restarts) { restarts = s[6]; goodChecks = 0; }
  if (!s[5]) { late = false; goodChecks = 0; } else if (!goodChecks) late = true;
  else if (late && s[0]) {
    goodChecks = plain(pic >> 2) || plain((pic >> 2) + 49152) ? 0 : goodChecks + 1;
    if (goodChecks >= 3) late = false;                 // three seconds with a picture on both screens
  }
  const v = m.HEAPU32.subarray((stat >> 2) + 7, (stat >> 2) + 10);
  postMessage({ stats: { drawn: s[0], missing: s[1], damaged: s[2], late, restarts: s[6], behind, soundGaps: v[0], soundLost: v[1], waves: v[2],
    packets: since.packets, busy: Math.round(since.busy), waitMax: Math.round(since.waitMax) } });
  since.packets = since.busy = since.waitMax = 0;
}

onmessage = ({ data }) => {
  try {
    if (data.back) { if (free.length < 4) free.push(data.back); return; }
    if (data.reset) { m._dsv_init(); late = false; goodChecks = restarts = 0; return; }
    if ('sound' in data) { m._dsv_sound(data.sound); soundOn = !!data.sound; return; }      // the browser's sample rate, or 0
    const p = data.packet; if (p.length > 1024) return;
    m.HEAPU8.set(p, inp); m._dsv_push(p.length);
    const began = performance.now();
    behind = performance.timeOrigin + began - data.at;                          // how long this packet waited here
    since.packets++; if (behind > since.waitMax) since.waitMax = behind;
    // With packets queued up, the timer below does not get its turn.
    if (performance.now() - reported > 1000) report();
    while (m._dsv_step()) {
      const b = free.pop() || new ArrayBuffer(393216);
      new Uint8Array(b).set(m.HEAPU8.subarray(pic, pic + 393216));
      // The sound of this picture's frame goes with it: the page plays it and shows the picture when it is heard.
      const k = soundOn ? m._dsv_sound_take() : 0;
      if (k) { const s = new Int16Array(2 * k); s.set(m.HEAP16.subarray(snd >> 1, (snd >> 1) + 2 * k)); postMessage({ picture: b, sound: s }, [b, s.buffer]); }
      else postMessage({ picture: b }, [b]);
    }
    since.busy += performance.now() - began;
  } catch (e) { postMessage({ error: String(e) }); }
};

try {
  m = await load(); m._dsv_init(); inp = m._dsv_in(); pic = m._dsv_picture(); stat = m._dsv_stats(); snd = m._dsv_sound_out();
  setInterval(() => { if (performance.now() - reported > 900) report(); }, 1000);
  postMessage({ ready: true });
} catch (e) { postMessage({ error: String(e) }); }
