// The game's sound in the page: what the engine played for each picture (worker.js), out of an AudioWorklet on the audio
// clock, which a browser does not slow in a background tab. Used by index.js only. Licence: GPL version 3 or later.
//
// Pictures and sound come out of the engine together, a frame at a time, but not evenly: USB brings packets in bursts.
// The sound waits in a buffer of BUFFER_MS so it never runs dry, and each picture is shown when its sound is heard, so the
// picture is BUFFER_MS later than without sound. If the buffer runs dry anyway, the sound stops until it is full again
// (counted as a gap); if it grows past BUFFER_MS + SLACK_MS (the DS's clock is a little faster or slower than the
// computer's), its oldest sound is left out.

export const BUFFER_MS = 150, SLACK_MS = 100;   // 150, fixed (owner, 28 Dec: less delay than 200; a buffer that grows and shrinks was dropped, #162). Black, White, Black 2 and White 2 send in bursts: in emulator plays 100 ran dry 17 to 25 times a minute, 200 about 4 to 7

const WORKLET = `
class DsSound extends AudioWorkletProcessor {
  constructor({ processorOptions: o }) {
    super(); this.q = []; this.at = 0; this.buffered = 0; this.played = 0; this.playing = false; this.gaps = 0;
    this.target = o.target; this.most = o.most; this.reported = 0;
    this.port.onmessage = ({ data }) => {
      if (data.flush) { this.played += this.buffered; this.q = []; this.at = 0; this.buffered = 0; this.playing = false; return; }
      this.q.push(data); this.buffered += data.length >> 1;
      if (this.buffered > this.most) this.drop(this.buffered - this.target);
    };
  }
  drop(n) {                                   // leaves out the oldest n samples (stereo pairs)
    while (n > 0 && this.q.length) {
      const c = this.q[0], k = Math.min((c.length >> 1) - this.at, n);
      this.at += k; n -= k; this.buffered -= k; this.played += k;
      if (this.at >= c.length >> 1) { this.q.shift(); this.at = 0; }
    }
  }
  process(_, [out]) {
    const L = out[0], R = out[1] || out[0], n = L.length;
    if (!this.playing && this.buffered >= this.target) this.playing = true;
    if (this.playing && this.buffered < n) { this.playing = false; this.gaps++; }
    if (this.playing) {
      for (let i = 0; i < n; i++) {
        const c = this.q[0]; L[i] = c[2 * this.at] / 32768; R[i] = c[2 * this.at + 1] / 32768;
        if (++this.at >= c.length >> 1) { this.q.shift(); this.at = 0; }
      }
      this.buffered -= n; this.played += n;
    }
    if (currentTime - this.reported > 0.05) {
      this.reported = currentTime;
      this.port.postMessage({ played: this.played, buffered: this.buffered, playing: this.playing, gaps: this.gaps });
    }
    return true;
  }
}
registerProcessor('ds-sound', DsSound);`;

/** Starts sound (call from a click: browsers play nothing before one). */
export async function startSound(bufferMs = BUFFER_MS) {
  const ctx = new AudioContext({ latencyHint: 'interactive' });
  const url = URL.createObjectURL(new Blob([WORKLET], { type: 'text/javascript' }));
  try { await ctx.audioWorklet.addModule(url); } finally { URL.revokeObjectURL(url); }
  const rate = ctx.sampleRate, target = Math.round(rate * bufferMs / 1000), most = Math.round(rate * (bufferMs + SLACK_MS) / 1000);
  const node = new AudioWorkletNode(ctx, 'ds-sound', { outputChannelCount: [2], processorOptions: { target, most } });
  const gain = ctx.createGain(); node.connect(gain).connect(ctx.destination);
  let pushed = 0, rec = null, heard = { played: 0, at: 0, playing: false, gaps: 0, buffered: 0 };
  node.port.onmessage = ({ data }) => { heard = { ...data, at: performance.now() }; };
  if (ctx.state !== 'running') await ctx.resume();
  return {
    rate,
    /** Sound of one picture (Int16Array, stereo). Returns the number of its first sample, for now(). */
    push(s) { const first = pushed; pushed += s.length >> 1; node.port.postMessage(s, [s.buffer]); return first; },
    /** The number the next sound pushed will start at. */
    end() { return pushed; },
    /** The number of the sample being heard now. */
    now() { return heard.playing ? heard.played + (performance.now() - heard.at) * rate / 1000 : heard.played; },
    flush() { node.port.postMessage({ flush: true }); },
    volume(v) { gain.gain.value = v; },
    /** The game's sound as a MediaStream (for the Record button), before the page's volume and mute. */
    stream() { if (!rec) { rec = ctx.createMediaStreamDestination(); node.connect(rec); } return rec.stream; },
    stats() { return { gaps: heard.gaps, bufferedMs: Math.round(heard.buffered * 1000 / rate) }; },
    close() { ctx.close(); },
  };
}
