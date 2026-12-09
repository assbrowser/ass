// ass://welcome — First-Run Full-Window Onboarding & Studio Audio Engine
// Zero inline HTML / innerHTML (Trusted Types `none` clean).
// All dynamic DOM is built via createElement / createElementNS / textContent.
// Single-director rAF architecture: strictly one active canvas loop per chapter,
// cached ResizeObserver bounds (zero getBoundingClientRect() inside rAF).

import {
  TAU,
  KEY_LIGHT,
  ART_CATALOG,
  layout,
  fitCanvas,
  mount,
  renderArt,
} from '../dot-art.js';

const live = typeof chrome !== 'undefined' && typeof chrome.send === 'function';
const $ = (id) => document.getElementById(id);
const $$ = (sel, rootEl = document) => [...rootEl.querySelectorAll(sel)];
const send = (method, ...args) => assTheme.sendWithPromise(method, ...args);
const START_URL = 'chrome://ass-start/';
const REDUCE_MOTION = matchMedia('(prefers-reduced-motion: reduce)');
const OS_DARK = matchMedia('(prefers-color-scheme: dark)');
const root = document.documentElement;
const pickerApi = window.assColorPicker || null;

// ---- Zero-Reflow Cached Canvas Helper --------------------------------------
function createCachedCanvas(canvas, maxDpr = 1.5, onResize = null) {
  let ctx = null;
  let w = 0;
  let h = 0;
  let dpr = 1;

  const measure = (notify = false) => {
    if (!canvas) return;
    const nw = Math.max(0, Math.round(canvas.clientWidth || canvas.offsetWidth || 0));
    const nh = Math.max(0, Math.round(canvas.clientHeight || canvas.offsetHeight || 0));
    const ndpr = Math.min(window.devicePixelRatio || 1, maxDpr);
    if (nw === 0 || nh === 0) return;
    if (nw !== w || nh !== h || ndpr !== dpr || !ctx) {
      w = nw;
      h = nh;
      dpr = ndpr;
      canvas.width = Math.round(w * dpr);
      canvas.height = Math.round(h * dpr);
      ctx = canvas.getContext('2d');
      if (ctx) ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
      if (notify && typeof onResize === 'function') onResize();
    }
  };

  if (typeof ResizeObserver !== 'undefined' && canvas) {
    new ResizeObserver(() => measure(true)).observe(canvas);
  }
  window.addEventListener('resize', () => measure(true));

  return {
    get ctx() {
      if (!ctx || w === 0 || h === 0) measure(false);
      return ctx;
    },
    get w() { return w; },
    get h() { return h; },
    sync() { measure(false); },
  };
}

// ---- Offline Studio WebAudio Engine ----------------------------------------
const CHORD_MOODS = {
  alabaster: {
    pad: [130.81, 196.0, 246.94, 293.66],
    scale: [261.63, 293.66, 329.63, 392.0, 493.88, 587.33, 659.25],
    cutoff: 520,
  },
  obsidian: {
    pad: [110.0, 164.81, 196.0, 246.94],
    scale: [220.0, 246.94, 261.63, 329.63, 392.0, 493.88, 523.25],
    cutoff: 380,
  },
  blueprint: {
    pad: [155.56, 233.08, 293.66, 349.23],
    scale: [233.08, 293.66, 311.13, 349.23, 466.16, 587.33, 698.46],
    cutoff: 560,
  },
  sage: {
    pad: [174.61, 220.0, 261.63, 329.63],
    scale: [261.63, 293.66, 329.63, 349.23, 440.0, 493.88, 659.25],
    cutoff: 480,
  },
  terracotta: {
    pad: [146.83, 220.0, 261.63, 329.63],
    scale: [220.0, 261.63, 293.63, 329.63, 349.23, 440.0, 523.25],
    cutoff: 440,
  },
};

function createAudioEngine() {
  let ctx = null;
  let master = null;
  let dryBus = null;
  let wetBus = null;
  let padFilterA = null;
  let padFilterB = null;
  let padVoices = [];
  let noiseBuf = null;
  let analyser = null;
  let freqData = null;

  let enabled = false;
  let currentChapter = 1;
  let currentMood = 'alabaster';
  let customScale = null;
  let customPad = null;
  let motifTimer = 0;
  let lastIdx = 2;

  function makeTapeCurve() {
    const n = 2048;
    const curve = new Float32Array(n);
    for (let i = 0; i < n; i++) {
      const x = (i * 2) / n - 1;
      curve[i] = Math.tanh(x * 1.25) * 0.92;
    }
    return curve;
  }

  function makePinkNoise(audioCtx) {
    const len = audioCtx.sampleRate * 3;
    const buf = audioCtx.createBuffer(1, len, audioCtx.sampleRate);
    const out = buf.getChannelData(0);
    let b0 = 0, b1 = 0, b2 = 0, b3 = 0, b4 = 0, b5 = 0, b6 = 0;
    for (let i = 0; i < len; i++) {
      const w = Math.random() * 2 - 1;
      b0 = 0.99886 * b0 + w * 0.0555179;
      b1 = 0.99332 * b1 + w * 0.0750759;
      b2 = 0.96900 * b2 + w * 0.1538520;
      b3 = 0.86650 * b3 + w * 0.3104856;
      b4 = 0.55000 * b4 + w * 0.5329522;
      b5 = -0.7616 * b5 - w * 0.0168980;
      out[i] = (b0 + b1 + b2 + b3 + b4 + b5 + b6 + w * 0.5362) * 0.08;
      b6 = w * 0.115926;
    }
    return buf;
  }

  function makeHallImpulse(audioCtx, duration = 4.2) {
    const sr = audioCtx.sampleRate;
    const len = Math.floor(sr * duration);
    const buf = audioCtx.createBuffer(2, len, sr);
    const earlyMs = [13, 21, 32, 47, 68, 94];

    for (let ch = 0; ch < 2; ch++) {
      const data = buf.getChannelData(ch);
      let lp1 = 0;
      let lp2 = 0;
      for (let i = 0; i < len; i++) {
        const t = i / sr;
        const attack = Math.min(1, t / 0.045);
        const env = attack * Math.exp(-t * 1.15);
        const n = Math.random() * 2 - 1;
        lp1 += (n - lp1) * 0.18;
        lp2 += (lp1 - lp2) * 0.24;
        data[i] = lp2 * env * 0.42;
      }
      earlyMs.forEach((ms, idx) => {
        const sampleIdx = Math.floor(((ms + (ch === 1 ? 3.5 : 0)) / 1000) * sr);
        if (sampleIdx < len) {
          data[sampleIdx] += (idx % 2 === 0 ? 1 : -1) * (0.28 / (idx + 1));
        }
      });
    }
    return buf;
  }

  function ensureContext() {
    if (ctx) return ctx;
    const AudioCtx = window.AudioContext || window.webkitAudioContext;
    if (!AudioCtx) return null;
    ctx = new AudioCtx();

    noiseBuf = makePinkNoise(ctx);

    const convolver = ctx.createConvolver();
    convolver.buffer = makeHallImpulse(ctx, 4.2);

    const saturator = ctx.createWaveShaper();
    saturator.curve = makeTapeCurve();
    saturator.oversample = '2x';

    const comp = ctx.createDynamicsCompressor();
    comp.threshold.value = -18;
    comp.knee.value = 22;
    comp.ratio.value = 2.6;
    comp.attack.value = 0.018;
    comp.release.value = 0.35;

    const airCut = ctx.createBiquadFilter();
    airCut.type = 'lowpass';
    airCut.frequency.value = 6200;
    airCut.Q.value = 0.5;

    master = ctx.createGain();
    master.gain.value = 0.0001;

    analyser = ctx.createAnalyser();
    analyser.fftSize = 64;
    analyser.smoothingTimeConstant = 0.86;
    freqData = new Uint8Array(analyser.frequencyBinCount);

    dryBus = ctx.createGain();
    dryBus.gain.value = 0.68;

    wetBus = ctx.createGain();
    wetBus.gain.value = 0.54;

    dryBus.connect(saturator);
    wetBus.connect(convolver);
    convolver.connect(saturator);
    saturator.connect(airCut);
    airCut.connect(comp);
    comp.connect(master);
    master.connect(analyser);
    analyser.connect(ctx.destination);

    padFilterA = ctx.createBiquadFilter();
    padFilterA.type = 'lowpass';
    padFilterA.frequency.value = 340;
    padFilterA.Q.value = 0.7;

    padFilterB = ctx.createBiquadFilter();
    padFilterB.type = 'lowpass';
    padFilterB.frequency.value = 680;
    padFilterB.Q.value = 0.55;

    const padOut = ctx.createGain();
    padOut.gain.value = 0.16;
    padFilterA.connect(padFilterB);
    padFilterB.connect(padOut);
    padOut.connect(dryBus);
    padOut.connect(wetBus);

    const breathLfo = ctx.createOscillator();
    breathLfo.type = 'sine';
    breathLfo.frequency.value = 0.11;
    const breathDepth = ctx.createGain();
    breathDepth.gain.value = 95;
    breathLfo.connect(breathDepth);
    breathDepth.connect(padFilterA.frequency);
    breathLfo.start();

    const chord = CHORD_MOODS[currentMood].pad;
    padVoices = chord.map((freq, idx) => {
      const pan = ctx.createStereoPanner();
      pan.pan.value = (idx - 1.5) * 0.24;

      const oscA = ctx.createOscillator();
      oscA.type = 'sawtooth';
      oscA.frequency.value = idx === 0 ? freq * 0.5 : freq;
      oscA.detune.value = -4.2 + idx * 1.4;

      const oscB = ctx.createOscillator();
      oscB.type = 'triangle';
      oscB.frequency.value = idx === 0 ? freq * 0.5 : freq;
      oscB.detune.value = 4.2 - idx * 1.1;

      const vib = ctx.createOscillator();
      vib.frequency.value = 0.16 + idx * 0.03;
      const vibG = ctx.createGain();
      vibG.gain.value = 3.2;
      vib.connect(vibG);
      vibG.connect(oscA.detune);
      vibG.connect(oscB.detune);
      vib.start();

      const g = ctx.createGain();
      g.gain.value = idx === 0 ? 0.36 : 0.17;

      oscA.connect(g);
      oscB.connect(g);
      g.connect(pan);
      pan.connect(padFilterA);
      oscA.start();
      oscB.start();
      return { oscA, oscB, gain: g };
    });

    return ctx;
  }

  function getActiveSpec() {
    const base = CHORD_MOODS[currentMood] || CHORD_MOODS.alabaster;
    if (customPad && customScale) {
      return { pad: customPad, scale: customScale, cutoff: base.cutoff };
    }
    return base;
  }

  function playFeltNote(freq, velocity = 0.24, duration = 3.4, warmth = 1.0) {
    if (!enabled || !ctx) return;
    const now = ctx.currentTime;

    const pan = ctx.createStereoPanner();
    const normPitch = Math.max(-1, Math.min(1, Math.log2(freq / 261.63) * 0.35));
    pan.pan.value = normPitch * 0.42;

    const filter = ctx.createBiquadFilter();
    filter.type = 'lowpass';
    const peakCut = Math.min(2600, freq * 4.4 * warmth);
    const tailCut = Math.max(210, freq * 1.18);
    filter.frequency.setValueAtTime(peakCut, now);
    filter.frequency.exponentialRampToValueAtTime(tailCut, now + Math.min(1.6, duration * 0.48));
    filter.Q.value = 0.6;

    const env = ctx.createGain();
    env.gain.setValueAtTime(0.0001, now);
    env.gain.linearRampToValueAtTime(velocity, now + 0.022);
    env.gain.exponentialRampToValueAtTime(velocity * 0.38, now + 0.45);
    env.gain.exponentialRampToValueAtTime(0.0001, now + duration);

    const p1 = ctx.createOscillator();
    p1.type = 'sine';
    p1.frequency.setValueAtTime(freq, now);

    const p2 = ctx.createOscillator();
    p2.type = 'sine';
    p2.frequency.setValueAtTime(freq * 2.0012, now);
    const g2 = ctx.createGain();
    g2.gain.setValueAtTime(0.24, now);
    g2.gain.exponentialRampToValueAtTime(0.04, now + 1.1);

    const p3 = ctx.createOscillator();
    p3.type = 'triangle';
    p3.frequency.setValueAtTime(freq * 3.0035, now);
    const g3 = ctx.createGain();
    g3.gain.setValueAtTime(0.06, now);
    g3.gain.exponentialRampToValueAtTime(0.005, now + 0.55);

    const felt = ctx.createBufferSource();
    felt.buffer = noiseBuf;
    const feltLp = ctx.createBiquadFilter();
    feltLp.type = 'lowpass';
    feltLp.frequency.value = Math.min(680, freq * 1.8 + 180);
    const feltG = ctx.createGain();
    feltG.gain.setValueAtTime(0.0001, now);
    feltG.gain.linearRampToValueAtTime(velocity * 0.35, now + 0.005);
    feltG.gain.exponentialRampToValueAtTime(0.0001, now + 0.036);

    const wood = ctx.createOscillator();
    wood.type = 'sine';
    wood.frequency.setValueAtTime(128, now);
    wood.frequency.exponentialRampToValueAtTime(64, now + 0.026);
    const woodG = ctx.createGain();
    woodG.gain.setValueAtTime(velocity * 0.11, now);
    woodG.gain.exponentialRampToValueAtTime(0.0001, now + 0.032);

    p1.connect(filter);
    p2.connect(g2); g2.connect(filter);
    p3.connect(g3); g3.connect(filter);
    felt.connect(feltLp); feltLp.connect(feltG); feltG.connect(filter);
    wood.connect(woodG); woodG.connect(filter);

    filter.connect(env);
    env.connect(pan);
    pan.connect(dryBus);
    pan.connect(wetBus);

    p1.start(now); p2.start(now); p3.start(now); felt.start(now); wood.start(now);
    const stopAt = now + duration + 0.08;
    p1.stop(stopAt); p2.stop(stopAt); p3.stop(stopAt);
    felt.stop(now + 0.06); wood.stop(now + 0.05);
  }

  function scheduleMotif() {
    clearTimeout(motifTimer);
    if (!enabled || !ctx) return;
    const gap = currentChapter === 1 ? 3800 : currentChapter === 7 ? 3200 : 2800;
    const jitter = Math.random() * 1400;
    motifTimer = setTimeout(() => {
      if (!enabled || !ctx) return;
      const spec = getActiveSpec();
      const step = Math.random() < 0.52 ? 1 : -1;
      lastIdx = Math.max(0, Math.min(spec.scale.length - 1, lastIdx + step));
      const vel = currentChapter === 1 ? 0.11 : 0.16;
      playFeltNote(spec.scale[lastIdx], vel, 3.8, 0.92);
      if (Math.random() < 0.42) {
        const harmonyIdx = (lastIdx + 2) % spec.scale.length;
        setTimeout(() => {
          if (enabled) playFeltNote(spec.scale[harmonyIdx], vel * 0.72, 3.2, 0.85);
        }, 480);
      }
      scheduleMotif();
    }, gap + jitter);
  }

  function syncPad() {
    if (!ctx || !padVoices.length) return;
    const now = ctx.currentTime;
    const spec = getActiveSpec();
    const chapterMul =
      currentChapter === 1 ? 0.64 :
      currentChapter === 2 ? 0.95 :
      currentChapter === 7 ? 0.82 :
      currentChapter === 8 ? 1.15 : 0.92;
    padFilterA.frequency.cancelScheduledValues(now);
    padFilterA.frequency.setTargetAtTime(Math.max(220, spec.cutoff * chapterMul), now, 0.75);

    spec.pad.forEach((f, i) => {
      if (!padVoices[i]) return;
      const target = i === 0 ? f * 0.5 : f;
      padVoices[i].oscA.frequency.setTargetAtTime(target, now, 0.45);
      padVoices[i].oscB.frequency.setTargetAtTime(target, now, 0.45);
    });
  }

  async function setEnabled(next) {
    enabled = Boolean(next);
    if (enabled) {
      const c = ensureContext();
      if (!c) return false;
      if (c.state === 'suspended') {
        try { await c.resume(); } catch { /* noop */ }
      }
      const now = c.currentTime;
      master.gain.cancelScheduledValues(now);
      master.gain.setTargetAtTime(0.82, now, 0.45);
      syncPad();
      scheduleMotif();
    } else if (ctx && master) {
      clearTimeout(motifTimer);
      const now = ctx.currentTime;
      master.gain.cancelScheduledValues(now);
      master.gain.setTargetAtTime(0.0001, now, 0.16);
    }
    return enabled;
  }

  function setState({ chapter, mood } = {}) {
    if (typeof chapter === 'number') currentChapter = chapter;
    if (mood && CHORD_MOODS[mood]) {
      currentMood = mood;
      customPad = null;
      customScale = null;
    }
    if (enabled && ctx) syncPad();
  }

  function setCustomColorHarmony(hueNorm = 0.5) {
    const roots = [130.81, 146.83, 155.56, 174.61, 196.0, 220.0];
    const r = roots[Math.floor(((hueNorm % 1) + 1) % 1 * roots.length)];
    customPad = [r, r * 1.5, r * 1.875, r * 2.25];
    customScale = [r * 2, r * 2.25, r * 2.5, r * 3, r * 3.75, r * 4.5, r * 5];
    if (enabled && ctx) syncPad();
  }

  function playWoodTick(pitch = 1.0) {
    if (!enabled || !ctx || !noiseBuf) return;
    const now = ctx.currentTime;
    const src = ctx.createBufferSource();
    src.buffer = noiseBuf;
    const bp = ctx.createBiquadFilter();
    bp.type = 'bandpass';
    bp.frequency.value = 1280 * pitch;
    bp.Q.value = 2.8;
    const g = ctx.createGain();
    g.gain.setValueAtTime(0.0001, now);
    g.gain.linearRampToValueAtTime(0.032, now + 0.002);
    g.gain.exponentialRampToValueAtTime(0.0001, now + 0.016);

    const body = ctx.createOscillator();
    body.type = 'sine';
    body.frequency.setValueAtTime(195 * pitch, now);
    body.frequency.exponentialRampToValueAtTime(76 * pitch, now + 0.014);
    const bg = ctx.createGain();
    bg.gain.setValueAtTime(0.035, now);
    bg.gain.exponentialRampToValueAtTime(0.0001, now + 0.018);

    src.connect(bp); bp.connect(g); g.connect(dryBus);
    body.connect(bg); bg.connect(dryBus);
    src.start(now); body.start(now);
    src.stop(now + 0.025); body.stop(now + 0.024);
  }

  function playAirMorph(stepIndex = 0) {
    if (!enabled || !ctx || !noiseBuf) return;
    const now = ctx.currentTime;

    [-0.38, 0.38].forEach((panPos, idx) => {
      const src = ctx.createBufferSource();
      src.buffer = noiseBuf;
      const bp = ctx.createBiquadFilter();
      bp.type = 'bandpass';
      bp.frequency.setValueAtTime(idx === 0 ? 320 : 880, now);
      bp.frequency.exponentialRampToValueAtTime(idx === 0 ? 1150 : 340, now + 0.38);
      bp.Q.value = 1.8;

      const pan = ctx.createStereoPanner();
      pan.pan.value = panPos;

      const g = ctx.createGain();
      g.gain.setValueAtTime(0.0001, now);
      g.gain.linearRampToValueAtTime(0.065, now + 0.14);
      g.gain.exponentialRampToValueAtTime(0.0001, now + 0.46);

      src.connect(bp); bp.connect(g); g.connect(pan);
      pan.connect(dryBus); pan.connect(wetBus);
      src.start(now, idx * 0.4);
      src.stop(now + 0.5);
    });

    const spec = getActiveSpec();
    const rootNote = spec.scale[stepIndex % 4];
    const fifthNote = spec.scale[(stepIndex + 2) % spec.scale.length];
    playFeltNote(rootNote, 0.17, 3.6, 0.95);
    setTimeout(() => {
      if (enabled) playFeltNote(fifthNote, 0.13, 3.4, 1.05);
    }, 90);
  }

  function playOvertureAwaken() {
    if (!enabled || !ctx) return;
    const spec = getActiveSpec();
    playFeltNote(spec.scale[0], 0.22, 4.0, 1.02);
    setTimeout(() => enabled && playFeltNote(spec.scale[3], 0.18, 3.8, 1.08), 110);
    setTimeout(() => enabled && playFeltNote(spec.scale[4], 0.15, 4.2, 1.12), 240);
  }

  function playHarpHarmonic(norm = 0.5) {
    if (!enabled || !ctx) return;
    const spec = getActiveSpec();
    const idx = Math.max(0, Math.min(spec.scale.length - 1, Math.floor(norm * spec.scale.length)));
    playFeltNote(spec.scale[idx] * 1.5, 0.11, 2.2, 1.15);
  }

  function playColorBloom(mood) {
    if (mood && CHORD_MOODS[mood]) {
      currentMood = mood;
      customPad = null;
      customScale = null;
    }
    if (!enabled || !ctx) return;
    syncPad();
    playWoodTick(1.05);
    const spec = getActiveSpec();
    playFeltNote(spec.pad[1], 0.15, 3.2, 0.95);
    setTimeout(() => enabled && playFeltNote(spec.scale[4], 0.12, 3.0, 1.08), 120);
  }

  function playImportOrbital() {
    if (!enabled || !ctx) return;
    const spec = getActiveSpec();
    [0, 2, 4, 6].forEach((idx, i) => {
      setTimeout(() => {
        if (enabled) playFeltNote(spec.scale[idx % spec.scale.length], 0.14, 2.4, 1.05);
      }, i * 115);
    });
  }

  function playImportComplete() {
    if (!enabled || !ctx) return;
    const spec = getActiveSpec();
    playFeltNote(spec.pad[0] * 2, 0.18, 3.6, 1.0);
    setTimeout(() => enabled && playFeltNote(spec.pad[2], 0.16, 3.6, 1.08), 110);
    setTimeout(() => enabled && playFeltNote(spec.pad[3] * 1.5, 0.14, 4.0, 1.15), 220);
  }

  // Warm final cadence chord that blooms immediately and decays cleanly to silence over 850ms
  function playFinaleResolve() {
    if (!enabled || !ctx || !master) return;
    clearTimeout(motifTimer);
    const now = ctx.currentTime;
    const spec = getActiveSpec();
    if (padFilterA) {
      padFilterA.frequency.cancelScheduledValues(now);
      padFilterA.frequency.setTargetAtTime(1180, now, 0.08);
    }
    const notes = [spec.pad[0], spec.pad[1], spec.pad[2], spec.pad[3], spec.scale[4], spec.scale[6]];
    notes.forEach((f, i) => {
      setTimeout(() => {
        if (ctx) playFeltNote(f, 0.19 - i * 0.015, 1.4, 1.12);
      }, i * 32);
    });
    master.gain.cancelScheduledValues(now);
    master.gain.setTargetAtTime(0.92, now, 0.04);
    master.gain.setTargetAtTime(0.0001, now + 0.18, 0.18);
  }

  function getLevel() {
    if (!enabled || !analyser || !freqData) return 0;
    analyser.getByteFrequencyData(freqData);
    let sum = 0;
    for (let i = 0; i < freqData.length; i++) sum += freqData[i];
    return Math.min(1, sum / (freqData.length * 130));
  }

  return {
    get isEnabled() { return enabled; },
    setEnabled,
    setState,
    setCustomColorHarmony,
    playWoodTick,
    playAirMorph,
    playOvertureAwaken,
    playHarpHarmonic,
    playColorBloom,
    playImportOrbital,
    playImportComplete,
    playFinaleResolve,
    getLevel,
  };
}

const audio = createAudioEngine();

// ---- Palette Presets & Perceptual OKLab / OKLCH Color Engine ---------------
const PALETTE_MOOD_MAP = {
  system: 'alabaster',
  'mono-light': 'alabaster',
  'mono-dark': 'obsidian',
  blueprint: 'blueprint',
  paper: 'terracotta',
  signal: 'terracotta',
  moss: 'sage',
  cobalt: 'blueprint',
  espresso: 'terracotta',
  terminal: 'sage',
  plum: 'obsidian',
  graphite: 'obsidian',
  fjord: 'blueprint',
  matcha: 'sage',
  dusk: 'terracotta',
  porcelain: 'alabaster',
};

const FALLBACK_SWATCHES = [
  { id: 'mono-light', label: 'Paper', ink: '#000000', ground: '#ffffff' },
  { id: 'mono-dark', label: 'Ink', ink: '#ffffff', ground: '#000000' },
  { id: 'blueprint', label: 'Blueprint', ink: '#eef4ff', ground: '#0a1628' },
  { id: 'paper', label: 'Warm Paper', ink: '#1a1714', ground: '#f5efe6' },
  { id: 'signal', label: 'Signal', ink: '#ff8a6a', ground: '#09090b' },
  { id: 'moss', label: 'Moss', ink: '#ddf3e4', ground: '#0d1b14' },
  { id: 'cobalt', label: 'Cobalt', ink: '#0a1933', ground: '#edf3ff' },
  { id: 'espresso', label: 'Espresso', ink: '#f5e9dc', ground: '#17110d' },
  { id: 'terminal', label: 'Terminal', ink: '#7cff9b', ground: '#07110a' },
  { id: 'plum', label: 'Plum', ink: '#f7ebf9', ground: '#180e1c' },
  { id: 'fjord', label: 'Fjord', ink: '#e7f2f8', ground: '#0c1b26' },
  { id: 'matcha', label: 'Matcha', ink: '#10261c', ground: '#eaf4ec' },
];

const CURATED_SWATCHES = (() => {
  const fromPicker = pickerApi && Array.isArray(pickerApi.DEFAULT_PRESETS)
    ? pickerApi.DEFAULT_PRESETS.filter((p) => !p.auto && p.ink && p.ground)
    : [];
  const merged = fromPicker.length ? fromPicker : FALLBACK_SWATCHES;
  return merged.slice(0, 12);
})();

const clamp = (v, lo, hi) => (v < lo ? lo : v > hi ? hi : v);
const parseRgb = (hex) => [1, 3, 5].map((i) => parseInt(hex.slice(i, i + 2), 16));
const toHex = (r, g, b) =>
  '#' + [r, g, b].map((v) => clamp(Math.round(v), 0, 255).toString(16).padStart(2, '0')).join('');

const srgbToLin = (c) => {
  const v = clamp(c, 0, 255) / 255;
  return v <= 0.04045 ? v / 12.92 : Math.pow((v + 0.055) / 1.055, 2.4);
};
const linToSrgb = (v) => {
  const c = clamp(v, 0, 1);
  return c <= 0.0031308 ? c * 12.92 * 255 : (1.055 * Math.pow(c, 1 / 2.4) - 0.055) * 255;
};

function rgbToOklab(hex) {
  const [r, g, b] = parseRgb(hex).map(srgbToLin);
  const l = Math.cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b);
  const m = Math.cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b);
  const s = Math.cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b);
  return [
    0.2104542553 * l + 0.7936177850 * m - 0.0040720468 * s,
    1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s,
    0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s,
  ];
}

function oklabToRgb255(L, a, b) {
  const l_ = L + 0.3963377774 * a + 0.2158037573 * b;
  const m_ = L - 0.1055613458 * a - 0.0638541728 * b;
  const s_ = L - 0.0894841775 * a - 1.2914855480 * b;
  const l = l_ * l_ * l_;
  const m = m_ * m_ * m_;
  const s = s_ * s_ * s_;
  return [
    linToSrgb(+4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s),
    linToSrgb(-1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s),
    linToSrgb(-0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s),
  ];
}

function oklabToHex(L, a, b) {
  const [r, g, bl] = oklabToRgb255(L, a, b);
  return toHex(r, g, bl);
}

function oklchToHex(L, C, hDeg) {
  const rad = (hDeg * Math.PI) / 180;
  return oklabToHex(L, Math.cos(rad) * C, Math.sin(rad) * C);
}

function hexToOklch(hex) {
  const [L, a, b] = rgbToOklab(hex);
  const C = Math.hypot(a, b);
  let h = (Math.atan2(b, a) * 180) / Math.PI;
  if (h < 0) h += 360;
  return [L, C, h];
}

function mixOklabHex(hexA, hexB, t) {
  const a = rgbToOklab(hexA);
  const b = rgbToOklab(hexB);
  return oklabToHex(
    a[0] + (b[0] - a[0]) * t,
    a[1] + (b[1] - a[1]) * t,
    a[2] + (b[2] - a[2]) * t,
  );
}

const lumOf = (hex) => (pickerApi ? assTheme.lum(hex) : 0);
const contrastOf = (a, b) => (pickerApi ? pickerApi.contrast(a, b) : assTheme.ratio(a, b));

function solveOptimalInk(groundHex, minRatio = 7.65) {
  const wantDarkGround = lumOf(groundHex) <= 0.36;
  if (pickerApi && typeof pickerApi.autoInkForGround === 'function') {
    const cand = pickerApi.autoInkForGround(groundHex, wantDarkGround ? 'dark' : 'light');
    if (cand && contrastOf(cand, groundHex) >= minRatio) return cand;
  }
  const [gL, ga, gb] = rgbToOklab(groundHex);
  const gHue = Math.atan2(gb, ga);
  const gChroma = Math.hypot(ga, gb);
  const inkChroma = Math.min(0.032, gChroma * 0.25);

  let lo = wantDarkGround ? gL : 0.02;
  let hi = wantDarkGround ? 0.995 : gL;
  for (let step = 0; step < 18; step++) {
    const mid = (lo + hi) * 0.5;
    const cand = oklabToHex(mid, Math.cos(gHue) * inkChroma, Math.sin(gHue) * inkChroma);
    const cr = contrastOf(cand, groundHex);
    if (wantDarkGround) {
      if (cr >= minRatio) hi = mid;
      else lo = mid;
    } else {
      if (cr >= minRatio) lo = mid;
      else hi = mid;
    }
  }
  const bestL = wantDarkGround ? Math.min(0.995, hi + 0.02) : Math.max(0.02, lo - 0.02);
  return oklabToHex(bestL, Math.cos(gHue) * inkChroma, Math.sin(gHue) * inkChroma);
}

function ensureAccessiblePair(candInk, candGround) {
  let ink = candInk;
  let ground = candGround;
  if (contrastOf(ink, ground) >= 7.6) return { ink, ground };
  if (state.activeTarget === 'ground' || state.autoInk) {
    ink = solveOptimalInk(ground, 7.65);
    return { ink, ground };
  }
  const [, C, hDeg] = hexToOklch(ink);
  const wantLightInk = lumOf(ground) <= 0.36;
  let lo = wantLightInk ? 0.5 : 0.02;
  let hi = wantLightInk ? 0.995 : 0.55;
  for (let step = 0; step < 16; step++) {
    const mid = (lo + hi) * 0.5;
    const test = oklchToHex(mid, C, hDeg);
    if (contrastOf(test, ground) >= 7.65) {
      if (wantLightInk) hi = mid;
      else lo = mid;
    } else {
      if (wantLightInk) lo = mid;
      else hi = mid;
    }
  }
  ink = oklchToHex(wantLightInk ? hi : lo, C, hDeg);
  if (contrastOf(ink, ground) < 7.55) ink = solveOptimalInk(ground, 7.65);
  return { ink, ground };
}

// ---- Query Params (preview & QA only when !live) & State -----------------
const params = new URLSearchParams(location.search);
const previewAct = !live ? Math.max(1, Math.min(8, Number(params.get('act')) || 1)) : 1;
const previewTone = !live ? (params.get('tone') || params.get('theme')) : null;
const previewVibe = !live ? params.get('vibe') : null;
const previewLayout = !live ? params.get('layout') : null;
const previewGlass = !live ? params.get('glass') : null;
const previewPick = !live ? params.get('pick') : null;
const previewVal = !live ? Math.max(1, Math.min(6, Number(params.get('val')) || 1)) : 1;
const previewHover = !live && params.get('hover') === '1';
const instantMode = !live && (params.get('instant') === '1' || params.has('act'));

if (instantMode) document.body.dataset.instant = 'true';

const initDark = previewTone === 'dark' || (!previewTone && OS_DARK.matches);
const initInk = initDark ? '#ffffff' : '#000000';
const initGround = initDark ? '#000000' : '#ffffff';

const state = {
  chapter: previewAct,
  soundDesired: true,
  isSystem: !previewTone,
  tone: initDark ? 'dark' : 'light',
  colorName: !previewTone ? 'System' : initDark ? 'Ink' : 'Paper',
  presetId: !previewTone ? 'system' : initDark ? 'mono-dark' : 'mono-light',
  ink: initInk,
  ground: initGround,
  autoInk: true,
  activeTarget: 'ground',
  vibe: ART_CATALOG.some((a) => a.id === previewVibe) ? previewVibe : 'constellation',
  layout: previewLayout === 'top' ? 'top' : 'sidebar',
  spaceGlass: previewGlass === '1',
  browser: null,
  importPhase: 'select',
  valStep: previewVal,
  locked: false,
  finishing: false,
  finaleExitStart: 0,
};

let fieldCtrl = null;
let lastBackdropKey = '';
let vibeThumbCanvases = [];
let vibeThumbsDirty = true;

// ---- Theme / Colors IPC Helpers --------------------------------------------
const wireThemePayload = (override = {}) => ({
  colors: state.isSystem ? null : { ink: state.ink, ground: state.ground },
  pattern: assTheme.current.pattern,
  shape: assTheme.current.shape,
  density: assTheme.current.density,
  radius: assTheme.current.radius,
  ...override,
});

function matchPresetName(ink, ground, isSystem) {
  if (isSystem) return { id: 'system', label: 'System' };
  const nInk = ink.toLowerCase();
  const nGround = ground.toLowerCase();
  const found = CURATED_SWATCHES.find((s) => s.ink === nInk && s.ground === nGround);
  if (found) return { id: found.id, label: found.label };
  return { id: 'custom', label: 'Custom Space' };
}

function renderVibeThumbnails() {
  vibeThumbsDirty = false;
  const ink = state.ink;
  for (const { canvas, id } of vibeThumbCanvases) {
    if (id === 'none') {
      const [ctx, w, h] = fitCanvas(canvas, 2);
      if (ctx && w > 0) {
        ctx.fillStyle = ink;
        ctx.globalAlpha = 0.45;
        ctx.beginPath();
        ctx.arc(w * 0.5, h * 0.5, 2.2, 0, TAU);
        ctx.fill();
        ctx.globalAlpha = 1;
      }
    } else {
      renderArt(canvas, id, { ink, motion: 'still', maxDpr: 2, density: 10 });
    }
  }
}

function maybeRenderVibeThumbnails() {
  if (state.chapter === 3 && vibeThumbsDirty) renderVibeThumbnails();
}

function applyColorsNow(ink, ground, { isSystem = false, label = null } = {}) {
  state.ink = ink;
  state.ground = ground;
  state.isSystem = Boolean(isSystem);
  const dark = lumOf(ground) <= 0.4;
  state.tone = dark ? 'dark' : 'light';
  if (label) {
    state.colorName = label;
  } else {
    const matched = matchPresetName(ink, ground, state.isSystem);
    state.presetId = matched.id;
    state.colorName = matched.label;
  }

  root.dataset.tone = state.tone;
  if (state.isSystem) {
    const sysInk = dark ? '#ffffff' : '#000000';
    const sysGround = dark ? '#000000' : '#ffffff';
    state.ink = sysInk;
    state.ground = sysGround;
    assTheme.apply({ ...assTheme.current, colors: null, tone: 'system' });
    root.style.setProperty('--ink', sysInk);
    root.style.setProperty('--ground', sysGround);
    root.dataset.tone = state.tone;
  } else {
    assTheme.apply({
      ...assTheme.current,
      colors: { ink, ground },
      tone: state.tone,
      muted: undefined,
    });
  }

  if (fieldCtrl) fieldCtrl.setInk(state.ink);
  for (const el of $$('.space-label-sync')) {
    el.textContent = state.colorName;
  }
  syncThemeToggleUI();
  vibeThumbsDirty = true;
  maybeRenderVibeThumbnails();
  syncRamsStudioUI();
}

let blendRaf = 0;
function transitionColorsTo(nextInk, nextGround, animate = true, opts = {}) {
  cancelAnimationFrame(blendRaf);
  if (!animate || instantMode || REDUCE_MOTION.matches) {
    root.classList.remove('is-blending');
    applyColorsNow(nextInk, nextGround, opts);
    return;
  }
  const startInk = state.ink;
  const startGround = state.ground;
  const t0 = performance.now();
  const dur = 300;
  root.classList.add('is-blending');

  const tick = (now) => {
    const p = Math.min(1, (now - t0) / dur);
    const eased = 1 - Math.pow(1 - p, 3);
    const midInk = mixOklabHex(startInk, nextInk, eased);
    const midGround = mixOklabHex(startGround, nextGround, eased);
    if (p < 1) {
      state.ink = midInk;
      state.ground = midGround;
      root.style.setProperty('--ink', midInk);
      root.style.setProperty('--ground', midGround);
      root.dataset.tone = lumOf(midGround) <= 0.4 ? 'dark' : 'light';
      if (fieldCtrl) fieldCtrl.setInk(midInk);
      blendRaf = requestAnimationFrame(tick);
    } else {
      root.classList.remove('is-blending');
      applyColorsNow(nextInk, nextGround, opts);
    }
  };
  blendRaf = requestAnimationFrame(tick);
}

let themeCommitTimer = 0;
function commitThemeIPC() {
  clearTimeout(themeCommitTimer);
  if (!live || state.locked) return;
  const payload = wireThemePayload();
  if (payload.colors && contrastOf(payload.colors.ink, payload.colors.ground) < 7.5) return;
  send('ass.setTheme', payload).then(
    (synced) => adoptThemeFromHost(synced, { skipSyncUi: true }),
    (reason) => {
      if (String(reason) === 'welcome already completed') state.locked = true;
    },
  );
}

function scheduleThemeIPC() {
  clearTimeout(themeCommitTimer);
  if (!live || state.locked) return;
  themeCommitTimer = setTimeout(commitThemeIPC, 90);
}

function adoptThemeFromHost(t, { skipSyncUi = false } = {}) {
  if (!t || typeof t !== 'object') return;
  if (!assTheme.apply(t)) return;
  const dark = assTheme.isDark(t);
  const isSys = !t.colors;
  const ink = isSys ? (dark ? '#ffffff' : '#000000') : t.colors.ink;
  const ground = isSys ? (dark ? '#000000' : '#ffffff') : t.colors.ground;
  state.isSystem = isSys;
  state.ink = ink;
  state.ground = ground;
  state.tone = dark ? 'dark' : 'light';
  const matched = matchPresetName(ink, ground, isSys);
  state.presetId = matched.id;
  state.colorName = matched.label;
  root.dataset.tone = state.tone;
  if (isSys) {
    root.style.setProperty('--ink', ink);
    root.style.setProperty('--ground', ground);
  }
  if (fieldCtrl) fieldCtrl.setInk(ink);
  for (const el of $$('.space-label-sync')) el.textContent = state.colorName;
  syncThemeToggleUI();
  vibeThumbsDirty = true;
  if (state.chapter === 1) overtureCtrl.redraw();
  else if (state.chapter === 7) valuesCtrl.redraw();
  else if (state.chapter === 8) feastCtrl.redraw();
  if (!skipSyncUi) {
    maybeRenderVibeThumbnails();
    syncRamsStudioUI();
  }
}

// ---- Topbar: Icon-Only Sound (Default ON) & Theme + Skip -------------------
const audioBtn = $('audio-toggle');
const audioIcoOff = $('audio-ico-off');
const audioIcoOn = $('audio-ico-on');
const eqBars = [$('eq-1'), $('eq-2'), $('eq-3')];
let eqRaf = 0;

function stopEqBars() {
  cancelAnimationFrame(eqRaf);
  eqRaf = 0;
  eqBars.forEach((b) => { b.style.transform = 'scaleY(0.4)'; });
}

function updateEqBars() {
  if (!audio.isEnabled || state.finishing) {
    stopEqBars();
    return;
  }
  const lvl = audio.getLevel();
  const t = performance.now() * 0.004;
  eqBars.forEach((bar, i) => {
    const wave = 0.35 + 0.65 * Math.abs(Math.sin(t + i * 1.35)) * (0.45 + lvl * 1.45);
    bar.style.transform = `scaleY(${Math.min(1.45, wave).toFixed(2)})`;
  });
  eqRaf = requestAnimationFrame(updateEqBars);
}

function syncAudioUI(active) {
  audioBtn.setAttribute('aria-pressed', String(active));
  audioBtn.setAttribute('aria-label', active ? 'Mute sound and music' : 'Enable sound and music');
  audioIcoOff.hidden = active;
  audioIcoOn.hidden = !active;
}

async function ensureAudioStarted() {
  if (!state.soundDesired) return false;
  if (audio.isEnabled) return true;
  const ok = await audio.setEnabled(true);
  if (ok) {
    syncAudioUI(true);
    audio.setState({ chapter: state.chapter });
    cancelAnimationFrame(eqRaf);
    eqRaf = requestAnimationFrame(updateEqBars);
  }
  return ok;
}

// Sound defaults ON — seamlessly awaken WebAudio on very first user gesture anywhere
function onFirstGesture(e) {
  if (!state.soundDesired || audio.isEnabled || state.finishing) return;
  if (e.target instanceof Element && e.target.closest('#audio-toggle')) return;
  ensureAudioStarted();
}
document.addEventListener('pointerdown', onFirstGesture, { capture: true, passive: true });
document.addEventListener('keydown', onFirstGesture, { capture: true, passive: true });

audioBtn.addEventListener('click', async (e) => {
  e.stopPropagation();
  const next = !state.soundDesired;
  state.soundDesired = next;
  syncAudioUI(next);
  await audio.setEnabled(next);
  if (next) {
    audio.setState({ chapter: state.chapter });
    audio.playWoodTick(1.1);
    cancelAnimationFrame(eqRaf);
    eqRaf = requestAnimationFrame(updateEqBars);
  } else {
    stopEqBars();
  }
});

const themeBtn = $('theme-toggle');
const sunIco = $('theme-ico-sun');
const moonIco = $('theme-ico-moon');

function syncThemeToggleUI() {
  const dark = state.tone === 'dark';
  themeBtn.setAttribute('aria-pressed', String(dark));
  themeBtn.setAttribute('aria-label', dark ? 'Switch to Light tone' : 'Switch to Dark tone');
  sunIco.hidden = dark;
  moonIco.hidden = !dark;
}

themeBtn.addEventListener('click', async (e) => {
  e.stopPropagation();
  await ensureAudioStarted();
  const nextDark = state.tone !== 'dark';
  const swatch = nextDark
    ? { id: 'mono-dark', label: 'Ink', ink: '#ffffff', ground: '#000000' }
    : { id: 'mono-light', label: 'Paper', ink: '#000000', ground: '#ffffff' };
  state.presetId = swatch.id;
  state.colorName = swatch.label;
  state.isSystem = false;
  transitionColorsTo(swatch.ink, swatch.ground, true, { isSystem: false, label: swatch.label });
  audio.playColorBloom(nextDark ? 'obsidian' : 'alabaster');
  if (live && !state.locked) {
    send('ass.setTheme', wireThemePayload({ colors: { ink: swatch.ink, ground: swatch.ground } })).then(
      (synced) => adoptThemeFromHost(synced, { skipSyncUi: true }),
      (reason) => {
        if (String(reason) === 'welcome already completed') state.locked = true;
      },
    );
  }
});

// ---- Persistent Dot-Art Backdrop Controller (#field-bg) --------------------
function destroyBackdrop() {
  const fieldCanvas = $('field-bg');
  fieldCanvas.style.opacity = '0';
  if (fieldCtrl) {
    fieldCtrl.destroy();
    fieldCtrl = null;
    const ctx = fieldCanvas.getContext('2d');
    if (ctx) ctx.clearRect(0, 0, fieldCanvas.width, fieldCanvas.height);
  }
  lastBackdropKey = '';
}

function syncBackdropForChapter() {
  const ch = state.chapter;
  const fieldCanvas = $('field-bg');

  // Chapters 1, 7, and 8 render their own dedicated full-screen canvases
  if (ch === 1 || ch === 7 || ch === 8 || state.finishing) {
    destroyBackdrop();
    return;
  }

  let style;
  let alpha;
  let calm;
  let cssOpacity;

  if (ch === 2) {
    // Chapter 2: strictly subtle starry constellation (never bright mark behind text)
    style = 'constellation';
    alpha = 0.55;
    calm = true;
    cssOpacity = '0.20';
  } else if (ch === 3) {
    style = state.vibe;
    alpha = 0.78;
    calm = false;
    cssOpacity = '1';
  } else if (ch === 4) {
    style = state.vibe;
    alpha = 0.42;
    calm = true;
    cssOpacity = '0.68';
  } else if (ch === 5) {
    style = state.vibe === 'none' ? 'waves' : state.vibe;
    alpha = 0.85;
    calm = false;
    cssOpacity = '1';
  } else {
    // Chapter 6: subtle backdrop behind Import Studio
    style = state.vibe === 'mark' ? 'constellation' : state.vibe;
    alpha = 0.34;
    calm = true;
    cssOpacity = '0.32';
  }

  fieldCanvas.style.opacity = cssOpacity;
  const motionMode = REDUCE_MOTION.matches ? 'still' : 'gentle';
  const nextKey = `${style}|${alpha}|${calm}|${motionMode}`;
  if (!fieldCtrl) {
    fieldCtrl = mount(fieldCanvas, {
      style,
      motion: motionMode,
      ink: state.ink,
      alpha,
      calm,
      maxDpr: 1.5,
    });
    lastBackdropKey = nextKey;
  } else if (nextKey !== lastBackdropKey) {
    fieldCtrl.update({
      style,
      motion: motionMode,
      ink: state.ink,
      alpha,
      calm,
      maxDpr: 1.5,
    });
    lastBackdropKey = nextKey;
  }
}

// ---- CHAPTER 1: Single-Loop Zero-GC Float32Array Overture Sculpture --------
const overtureCtrl = (() => {
  const canvas = $('overture-canvas');
  let rafId = 0;
  let active = false;
  const cached = createCachedCanvas(canvas, 2, () => {
    if (active) drawFrame(performance.now());
  });
  const { pts, rmax } = layout('honeycomb', 27);
  const N = pts.length;
  const settled = instantMode || REDUCE_MOTION.matches;

  const tx = new Float32Array(N);
  const ty = new Float32Array(N);
  const nx = new Float32Array(N);
  const ny = new Float32Array(N);
  const nz = new Float32Array(N);
  const cover = new Float32Array(N);
  const delayMs = new Float32Array(N);
  const pxArr = new Float32Array(N);
  const pyArr = new Float32Array(N);
  const vxArr = new Float32Array(N);
  const vyArr = new Float32Array(N);

  for (let i = 0; i < N; i++) {
    const pt = pts[i];
    const targetX = pt[0];
    const targetY = pt[1];
    tx[i] = targetX;
    ty[i] = targetY;
    nx[i] = pt[2];
    ny[i] = pt[3];
    nz[i] = pt[4];
    cover[i] = pt[5];

    const dist = Math.hypot(targetX, targetY);
    const angle = (i * 2.399963) % TAU;
    delayMs[i] = Math.min(260, dist * 210);
    if (settled) {
      pxArr[i] = targetX;
      pyArr[i] = targetY;
    } else {
      const startR = 1.25 + (i % 7) * 0.14;
      pxArr[i] = Math.cos(angle) * startR;
      pyArr[i] = Math.sin(angle) * startR;
    }
  }

  let lx = KEY_LIGHT[0], ly = KEY_LIGHT[1];
  let tlx = KEY_LIGHT[0], tly = KEY_LIGHT[1];
  let ptrX = 999, ptrY = 999;
  const tStart = performance.now();
  let lastT = tStart;

  const omega = 16.0;
  const omega2 = omega * omega;
  const damp2 = 2 * 0.88 * omega;

  let canvasLeft = 0, canvasTop = 0, canvasW = 300, canvasH = 300;
  const syncRect = () => {
    const r = canvas.getBoundingClientRect();
    canvasLeft = r.left;
    canvasTop = r.top;
    canvasW = Math.max(1, r.width);
    canvasH = Math.max(1, r.height);
  };
  window.addEventListener('resize', syncRect);

  $('ch-1').addEventListener('pointermove', (e) => {
    if (!active) return;
    if (canvasW <= 1) syncRect();
    const rx = ((e.clientX - canvasLeft) / canvasW) * 2 - 1;
    const ry = ((e.clientY - canvasTop) / canvasH) * 2 - 1;
    tlx = clamp(rx * 0.72, -0.85, 0.85);
    tly = clamp(ry * 0.72, -0.85, 0.85);
    ptrX = rx * 1.1;
    ptrY = ry * 1.1;
  });

  const drawFrame = (now) => {
    const ctx = cached.ctx;
    const cw = cached.w;
    const ch = cached.h;
    if (!ctx || cw <= 0 || ch <= 0) return;

    const elapsed = now - tStart;
    const dt = clamp((now - lastT) / 1000, 0.004, 0.025);
    lastT = now;

    ctx.clearRect(0, 0, cw, ch);
    lx += (tlx - lx) * 0.12;
    ly += (tly - ly) * 0.12;
    const lz = Math.sqrt(Math.max(0.08, 1 - lx * lx - ly * ly));
    const cx = cw * 0.5;
    const cy = ch * 0.5;
    const R = Math.min(cw, ch) * 0.42;
    const rScale = rmax * R * 0.88;

    ctx.fillStyle = state.ink;
    ctx.beginPath();

    for (let i = 0; i < N; i++) {
      let x = pxArr[i];
      let y = pyArr[i];
      if (!settled && elapsed >= delayMs[i]) {
        let vx = vxArr[i];
        let vy = vyArr[i];
        let ax = omega2 * (tx[i] - x) - damp2 * vx;
        let ay = omega2 * (ty[i] - y) - damp2 * vy;

        const dx = x - ptrX;
        const dy = y - ptrY;
        const d2 = dx * dx + dy * dy;
        if (d2 < 0.14 && d2 > 0.0001) {
          const d = Math.sqrt(d2);
          const push = (0.37 - d) * 14.0;
          ax += (dx / d) * push;
          ay += (dy / d) * push;
        }
        vx += ax * dt;
        vy += ay * dt;
        x += vx * dt;
        y += vy * dt;
        pxArr[i] = x;
        pyArr[i] = y;
        vxArr[i] = vx;
        vyArr[i] = vy;
      }
      const lit = Math.max(0, nx[i] * lx + ny[i] * ly + nz[i] * lz);
      const level = cover[i] * (0.44 * (0.5 + 0.5 * nz[i]) + 0.56 * lit);
      const r = rScale * Math.sqrt(Math.min(1, level));
      if (r < 0.35) continue;
      const sx = cx + x * R;
      const sy = cy + y * R;
      ctx.moveTo(sx + r, sy);
      ctx.arc(sx, sy, r, 0, TAU);
    }
    ctx.fill();
  };

  const step = (now) => {
    if (!active) return;
    drawFrame(now);
    if (!settled) {
      rafId = requestAnimationFrame(step);
    } else {
      rafId = 0;
    }
  };

  return {
    start() {
      cached.sync();
      syncRect();
      if (active) return;
      active = true;
      lastT = performance.now();
      drawFrame(lastT);
      if (!settled) rafId = requestAnimationFrame(step);
    },
    redraw() {
      if (active) drawFrame(performance.now());
    },
    stop() {
      active = false;
      if (rafId) {
        cancelAnimationFrame(rafId);
        rafId = 0;
      }
    },
  };
})();

$('ch-1').addEventListener('click', async () => {
  await ensureAudioStarted();
  audio.playOvertureAwaken();
  goChapter(2);
});

// ---- CHAPTER 2 (Step A): Dieter Rams Direct-Manipulation Color Studio -----
const colorStudioEl = $('color-studio');
const wheelWrap = $('rams-wheel-wrap');
const wheelCanvas = $('rams-wheel');
const orbGround = $('rams-orb-ground');
const orbInk = $('rams-orb-ink');
const lumaTrack = $('rams-luma-track');
const lumaThumb = $('rams-luma-thumb');
const swatchesWrap = $('rams-swatches');
const spaceNameLabel = $('rams-space-name');
const systemBtn = $('rams-system');
const autoInkBtn = $('rams-auto-ink');
const inspireBtn = $('rams-inspire');

let wheelRendered = false;
function renderRamsWheelOnce() {
  if (wheelRendered) return;
  const [ctx, w, h] = fitCanvas(wheelCanvas, 2);
  if (!ctx || w <= 0) return;
  wheelRendered = true;

  const size = Math.round(w * 2);
  const off = document.createElement('canvas');
  off.width = size;
  off.height = size;
  const octx = off.getContext('2d');
  const img = octx.createImageData(size, size);
  const data = img.data;
  const cx = size * 0.5;
  const cy = size * 0.5;
  const radMax = size * 0.5 - 2;

  for (let py = 0; py < size; py++) {
    for (let px = 0; px < size; px++) {
      const dx = (px - cx) / radMax;
      const dy = (py - cy) / radMax;
      const r = Math.hypot(dx, dy);
      if (r > 1) continue;
      const a = dx * 0.22 * r;
      const b = dy * 0.22 * r;
      const L = 0.62 - r * 0.14;
      const [rr, gg, bb] = oklabToRgb255(L, a, b);
      const idx = (py * size + px) * 4;
      data[idx] = clamp(Math.round(rr), 0, 255);
      data[idx + 1] = clamp(Math.round(gg), 0, 255);
      data[idx + 2] = clamp(Math.round(bb), 0, 255);
      data[idx + 3] = r > 0.985 ? Math.round((1 - (r - 0.985) / 0.015) * 255) : 255;
    }
  }
  octx.putImageData(img, 0, 0);
  ctx.clearRect(0, 0, w, h);
  ctx.drawImage(off, 0, 0, w, h);

  ctx.strokeStyle = 'rgba(255, 255, 255, 0.18)';
  ctx.lineWidth = 0.8;
  for (const frac of [0.33, 0.66]) {
    ctx.beginPath();
    ctx.arc(w * 0.5, h * 0.5, (w * 0.5 - 1) * frac, 0, TAU);
    ctx.stroke();
  }
}

function buildCuratedSwatches() {
  swatchesWrap.textContent = '';
  for (const sw of CURATED_SWATCHES) {
    const btn = document.createElement('button');
    btn.type = 'button';
    btn.className = 'rams-swatch';
    btn.dataset.preset = sw.id;
    btn.setAttribute('aria-label', sw.label);
    btn.setAttribute('aria-pressed', String(!state.isSystem && state.presetId === sw.id));

    const c = document.createElement('canvas');
    c.width = 48;
    c.height = 48;
    const cctx = c.getContext('2d');
    cctx.fillStyle = sw.ground;
    cctx.fillRect(0, 0, 48, 48);
    cctx.fillStyle = sw.ink;
    cctx.beginPath();
    cctx.moveTo(48, 0);
    cctx.lineTo(48, 48);
    cctx.lineTo(0, 48);
    cctx.closePath();
    cctx.fill();

    btn.appendChild(c);
    swatchesWrap.appendChild(btn);

    btn.addEventListener('pointerenter', () => audio.playWoodTick(1.12));
    btn.addEventListener('click', async (e) => {
      e.stopPropagation();
      await ensureAudioStarted();
      state.presetId = sw.id;
      state.colorName = sw.label;
      state.isSystem = false;
      transitionColorsTo(sw.ink, sw.ground, true, { isSystem: false, label: sw.label });
      audio.playColorBloom(PALETTE_MOOD_MAP[sw.id] || 'alabaster');
      commitThemeIPC();
    });
  }
}
buildCuratedSwatches();

function syncRamsStudioUI() {
  renderRamsWheelOnce();
  if (!orbGround || !orbInk) return;
  const maxC = 0.22;
  const radPx = 114;

  const [, ag, bg] = rgbToOklab(state.ground);
  const gx = clamp(ag / maxC, -1, 1) * radPx;
  const gy = clamp(bg / maxC, -1, 1) * radPx;
  orbGround.style.transform = `translate(calc(-50% + ${gx.toFixed(1)}px), calc(-50% + ${gy.toFixed(1)}px))`;

  const [, ai, bi] = rgbToOklab(state.ink);
  const ix = clamp(ai / maxC, -1, 1) * radPx;
  const iy = clamp(bi / maxC, -1, 1) * radPx;
  orbInk.style.transform = `translate(calc(-50% + ${ix.toFixed(1)}px), calc(-50% + ${iy.toFixed(1)}px))`;

  const activeHex = state.activeTarget === 'ground' ? state.ground : state.ink;
  const [L] = rgbToOklab(activeHex);
  const pct = clamp(((L - 0.02) / 0.97) * 100, 0, 100);
  lumaThumb.style.left = `${pct.toFixed(1)}%`;
  lumaTrack.setAttribute('aria-valuenow', String(Math.round(pct)));

  systemBtn.setAttribute('aria-pressed', String(state.isSystem));
  spaceNameLabel.textContent = state.colorName;
  for (const sw of $$('.rams-swatch', swatchesWrap)) {
    sw.setAttribute('aria-pressed', String(!state.isSystem && sw.dataset.preset === state.presetId));
  }
}

let lastWheelToneAt = 0;
function applyWheelCoord(clientX, clientY, commitTone = false) {
  const rect = wheelWrap.getBoundingClientRect();
  const nx = clamp(((clientX - rect.left) / rect.width) * 2 - 1, -1, 1);
  const ny = clamp(((clientY - rect.top) / rect.height) * 2 - 1, -1, 1);
  const r = Math.min(1, Math.hypot(nx, ny));
  const ang = Math.atan2(ny, nx);
  const hDeg = ((ang * 180) / Math.PI + 360) % 360;
  const C = r * 0.22;

  const curHex = state.activeTarget === 'ground' ? state.ground : state.ink;
  const [curL] = rgbToOklab(curHex);
  const nextColor = oklchToHex(curL, C, hDeg);

  state.presetId = 'custom';
  let nextGround = state.ground;
  let nextInk = state.ink;
  if (state.activeTarget === 'ground') {
    nextGround = nextColor;
    if (state.autoInk) nextInk = solveOptimalInk(nextGround);
  } else {
    nextInk = nextColor;
  }
  const safe = ensureAccessiblePair(nextInk, nextGround);
  applyColorsNow(safe.ink, safe.ground, { isSystem: false, label: 'Custom Space' });
  scheduleThemeIPC();

  const now = performance.now();
  if (commitTone || now - lastWheelToneAt > 140) {
    lastWheelToneAt = now;
    const hueNorm = hDeg / 360;
    audio.setCustomColorHarmony(hueNorm);
    audio.playHarpHarmonic(hueNorm);
  }
}

let draggingWheel = false;
wheelWrap.addEventListener('pointerdown', async (e) => {
  e.stopPropagation();
  draggingWheel = true;
  wheelWrap.setPointerCapture(e.pointerId);
  await ensureAudioStarted();
  applyWheelCoord(e.clientX, e.clientY, true);
});
wheelWrap.addEventListener('pointermove', (e) => {
  if (!draggingWheel) return;
  applyWheelCoord(e.clientX, e.clientY, false);
});
wheelWrap.addEventListener('pointerup', (e) => {
  e.stopPropagation();
  if (draggingWheel) {
    draggingWheel = false;
    commitThemeIPC();
  }
});
wheelWrap.addEventListener('click', (e) => e.stopPropagation());

function applyLumaAtClientX(clientX) {
  const rect = lumaTrack.getBoundingClientRect();
  const frac = clamp((clientX - rect.left) / Math.max(1, rect.width), 0, 1);
  const targetL = 0.02 + frac * 0.97;
  const curHex = state.activeTarget === 'ground' ? state.ground : state.ink;
  const [, C, hDeg] = hexToOklch(curHex);
  const nextColor = oklchToHex(targetL, C, hDeg);

  state.presetId = 'custom';
  let nextGround = state.ground;
  let nextInk = state.ink;
  if (state.activeTarget === 'ground') {
    nextGround = nextColor;
    if (state.autoInk) nextInk = solveOptimalInk(nextGround);
  } else {
    nextInk = nextColor;
  }
  const safe = ensureAccessiblePair(nextInk, nextGround);
  applyColorsNow(safe.ink, safe.ground, { isSystem: false, label: 'Custom Space' });
  scheduleThemeIPC();
}

let draggingLuma = false;
lumaTrack.addEventListener('pointerdown', async (e) => {
  e.stopPropagation();
  draggingLuma = true;
  lumaTrack.setPointerCapture(e.pointerId);
  await ensureAudioStarted();
  applyLumaAtClientX(e.clientX);
  audio.playWoodTick(1.06);
});
lumaTrack.addEventListener('pointermove', (e) => {
  if (!draggingLuma) return;
  applyLumaAtClientX(e.clientX);
});
lumaTrack.addEventListener('pointerup', (e) => {
  e.stopPropagation();
  if (draggingLuma) {
    draggingLuma = false;
    commitThemeIPC();
  }
});
lumaTrack.addEventListener('click', (e) => e.stopPropagation());
lumaTrack.addEventListener('keydown', (e) => {
  if (e.key !== 'ArrowLeft' && e.key !== 'ArrowRight') return;
  e.preventDefault();
  e.stopPropagation();
  const rect = lumaTrack.getBoundingClientRect();
  const curHex = state.activeTarget === 'ground' ? state.ground : state.ink;
  const [L] = rgbToOklab(curHex);
  const curFrac = clamp((L - 0.02) / 0.97, 0, 1);
  const delta = e.key === 'ArrowRight' ? 0.05 : -0.05;
  applyLumaAtClientX(rect.left + clamp(curFrac + delta, 0, 1) * rect.width);
  commitThemeIPC();
});

for (const tab of $$('.rams-tab')) {
  tab.addEventListener('click', async (e) => {
    e.stopPropagation();
    await ensureAudioStarted();
    state.activeTarget = tab.dataset.target;
    for (const t of $$('.rams-tab')) {
      t.setAttribute('aria-pressed', String(t === tab));
    }
    audio.playWoodTick(state.activeTarget === 'ground' ? 0.98 : 1.14);
    syncRamsStudioUI();
  });
}

systemBtn.addEventListener('click', async (e) => {
  e.stopPropagation();
  await ensureAudioStarted();
  const dark = OS_DARK.matches;
  state.presetId = 'system';
  state.colorName = 'System';
  transitionColorsTo(dark ? '#ffffff' : '#000000', dark ? '#000000' : '#ffffff', true, {
    isSystem: true,
    label: 'System',
  });
  audio.playColorBloom(dark ? 'obsidian' : 'alabaster');
  commitThemeIPC();
});

autoInkBtn.addEventListener('click', async (e) => {
  e.stopPropagation();
  await ensureAudioStarted();
  state.autoInk = !state.autoInk;
  autoInkBtn.setAttribute('aria-pressed', String(state.autoInk));
  if (state.autoInk) {
    applyColorsNow(solveOptimalInk(state.ground), state.ground, {
      isSystem: state.isSystem,
      label: state.colorName,
    });
    commitThemeIPC();
  }
  audio.playWoodTick(state.autoInk ? 1.18 : 0.92);
});

const INSPIRE_NAMES = ['Nocturne Slate', 'Dawn Vellum', 'Deep Fjord', 'Cedar Paper', 'Mineral Cobalt', 'Velvet Pine'];
let inspireIdx = 0;
inspireBtn.addEventListener('click', async (e) => {
  e.stopPropagation();
  await ensureAudioStarted();
  let nextGround;
  let nextInk;
  let label;
  const darkMode = inspireIdx % 2 === 0;
  if (pickerApi && typeof pickerApi.generateInspireCombo === 'function') {
    const combo = pickerApi.generateInspireCombo({ polarity: darkMode ? 'dark' : 'light' });
    if (combo && combo.ink && combo.ground && contrastOf(combo.ink, combo.ground) >= 7.6) {
      nextInk = combo.ink;
      nextGround = combo.ground;
      label = combo.name || INSPIRE_NAMES[inspireIdx % INSPIRE_NAMES.length];
    }
  }
  if (!nextGround || !nextInk) {
    const hue = (inspireIdx * 137.5 + Math.random() * 24) % 360;
    nextGround = oklchToHex(darkMode ? 0.16 : 0.95, darkMode ? 0.045 : 0.025, hue);
    nextInk = solveOptimalInk(nextGround);
    label = INSPIRE_NAMES[inspireIdx % INSPIRE_NAMES.length];
  }
  const safe = ensureAccessiblePair(nextInk, nextGround);
  const [, , hueDeg] = hexToOklch(safe.ground);
  state.presetId = 'custom';
  state.colorName = label;
  inspireIdx++;
  transitionColorsTo(safe.ink, safe.ground, true, { isSystem: false, label });
  audio.setCustomColorHarmony(hueDeg / 360);
  audio.playHarpHarmonic(hueDeg / 360);
  commitThemeIPC();
});

colorStudioEl.addEventListener('click', (e) => e.stopPropagation());

function triggerIrisWipe(onMidpoint) {
  if (instantMode || REDUCE_MOTION.matches) {
    onMidpoint();
    return;
  }
  const iris = $('iris-wipe');
  iris.classList.remove('is-sweeping');
  void iris.offsetWidth;
  iris.classList.add('is-sweeping');
  setTimeout(onMidpoint, 260);
  setTimeout(() => iris.classList.remove('is-sweeping'), 720);
}

const advanceFromColor = async () => {
  await ensureAudioStarted();
  audio.playAirMorph(1);
  triggerIrisWipe(() => goChapter(3));
};

$('ch-2').addEventListener('click', (e) => {
  if (e.target.closest('#color-studio')) return;
  advanceFromColor();
});
$('btn-ch2-next').addEventListener('click', (e) => {
  e.stopPropagation();
  advanceFromColor();
});

// ---- CHAPTER 3 (Step B): Vibe — Live ART_CATALOG Gallery + Locked Blur ----
const vibeGallery = $('vibe-gallery');
function syncVibeSelection() {
  for (const b of $$('#vibe-gallery .vibe-thumb')) {
    b.setAttribute('aria-pressed', String(b.dataset.vibe === state.vibe));
  }
}

function buildVibeGallery() {
  vibeGallery.textContent = '';
  vibeThumbCanvases = [];
  for (const item of ART_CATALOG) {
    const labelText = item.id === 'mark' ? 'Ass Mark' : item.label;
    const btn = document.createElement('button');
    btn.type = 'button';
    btn.className = 'vibe-thumb';
    btn.dataset.vibe = item.id;
    btn.setAttribute('aria-pressed', String(state.vibe === item.id));
    btn.setAttribute('aria-label', labelText);

    const canvas = document.createElement('canvas');
    canvas.className = 'vibe-thumb-canvas';
    canvas.setAttribute('aria-hidden', 'true');

    const label = document.createElement('span');
    label.className = 'vibe-thumb-name';
    label.textContent = labelText;

    btn.append(canvas, label);
    vibeGallery.appendChild(btn);
    vibeThumbCanvases.push({ canvas, id: item.id });

    btn.addEventListener('pointerenter', () => audio.playWoodTick(1.14));
    btn.addEventListener('click', async () => {
      await ensureAudioStarted();
      state.vibe = item.id;
      syncVibeSelection();
      syncBackdropForChapter();
      const idx = ART_CATALOG.findIndex((a) => a.id === item.id);
      audio.playHarpHarmonic((idx % 12) / 12);
      if (live && !state.locked) {
        send('ass.setArtPrefs', { art_style: item.id }).catch(() => {});
      }
    });
  }
  renderVibeThumbnails();
}
buildVibeGallery();

$('btn-ch3-next').addEventListener('click', async () => {
  await ensureAudioStarted();
  audio.playAirMorph(2);
  if (!instantMode && !REDUCE_MOTION.matches) {
    document.body.dataset.vibePart = 'true';
    setTimeout(() => {
      goChapter(4);
      setTimeout(() => { delete document.body.dataset.vibePart; }, 320);
    }, 220);
  } else {
    goChapter(4);
  }
});

// ---- CHAPTER 4 (Step C): Layout — Hover Previews Live, Click Commits! ----
function setLayoutMode(nextLayout) {
  state.layout = nextLayout === 'top' ? 'top' : 'sidebar';
  $('ch-4').dataset.layout = state.layout;
  $('layout-center-stage').dataset.layout = state.layout;
  $('ch-5').dataset.layout = state.layout;
  $('mat-center-stage').dataset.layout = state.layout;
  for (const b of $$('#layout-choices .type-choice')) {
    b.setAttribute('aria-pressed', String(b.dataset.layout === state.layout));
  }
}

let layoutAdvanceTimer = 0;
for (const btn of $$('#layout-choices .type-choice')) {
  btn.addEventListener('pointerenter', () => {
    if (state.chapter === 4 && btn.dataset.layout !== state.layout) {
      setLayoutMode(btn.dataset.layout);
      audio.playWoodTick(btn.dataset.layout === 'sidebar' ? 0.96 : 1.14);
    }
  });
  btn.addEventListener('focus', () => {
    if (state.chapter === 4 && btn.dataset.layout !== state.layout) {
      setLayoutMode(btn.dataset.layout);
    }
  });
  btn.addEventListener('click', async () => {
    await ensureAudioStarted();
    clearTimeout(layoutAdvanceTimer);
    setLayoutMode(btn.dataset.layout);
    audio.playAirMorph(3);
    if (live && !state.locked) {
      send('ass.setSettings', { tab_layout: state.layout }).then(
        adoptSettingsFromHost,
        (reason) => {
          if (String(reason) === 'welcome already completed') state.locked = true;
        },
      );
    }

    const advance = () => {
      if (!instantMode && !REDUCE_MOTION.matches) {
        const sheen = $('sheen-veil');
        sheen.classList.remove('is-sweeping');
        void sheen.offsetWidth;
        sheen.classList.add('is-sweeping');
        setTimeout(() => goChapter(5), 160);
        setTimeout(() => sheen.classList.remove('is-sweeping'), 560);
      } else {
        goChapter(5);
      }
    };
    layoutAdvanceTimer = setTimeout(advance, instantMode ? 0 : 200);
  });
}

// ---- CHAPTER 5 (Step D): Material — Stable Glass + Opaque Matte Overlay ----
const layoutChapter = $('ch-4');
const matChapter = $('ch-5');
const matCaption = $('mat-caption');

function setMaterialGlass(glassOn) {
  state.spaceGlass = Boolean(glassOn);
  const flag = String(state.spaceGlass);
  layoutChapter.dataset.glass = flag;
  matChapter.dataset.glass = flag;
  for (const btn of $$('#mat-choices .type-choice')) {
    btn.setAttribute('aria-pressed', String((btn.dataset.material === 'glass') === state.spaceGlass));
  }
  matCaption.textContent = state.spaceGlass
    ? 'Optical frosted glass that lets your Start Page breathe through.'
    : 'Solid paper matte with a crisp hairline edge.';
}

let matAdvanceTimer = 0;
for (const btn of $$('#mat-choices .type-choice')) {
  const isGlass = btn.dataset.material === 'glass';
  btn.addEventListener('pointerenter', () => {
    if (state.chapter === 5 && isGlass !== state.spaceGlass) {
      setMaterialGlass(isGlass);
      audio.playWoodTick(isGlass ? 1.18 : 0.94);
    }
  });
  btn.addEventListener('focus', () => {
    if (state.chapter === 5 && isGlass !== state.spaceGlass) setMaterialGlass(isGlass);
  });
  btn.addEventListener('click', async () => {
    await ensureAudioStarted();
    clearTimeout(matAdvanceTimer);
    setMaterialGlass(isGlass);
    audio.playColorBloom(isGlass ? 'blueprint' : 'alabaster');
    if (live && !state.locked) {
      send('ass.setSettings', { spaceGlass: state.spaceGlass }).then(
        adoptSettingsFromHost,
        (reason) => {
          if (String(reason) === 'welcome already completed') state.locked = true;
        },
      );
    }
    matAdvanceTimer = setTimeout(() => goChapter(6), instantMode ? 0 : 280);
  });
}

// ---- CHAPTER 6: Dynamic Installed-Only Import Studio ---------------------
const BROWSER_LABELS = {
  chrome: 'Chrome',
  arc: 'Arc',
  dia: 'Dia',
  safari: 'Safari',
  zen: 'Zen',
  brave: 'Brave',
  firefox: 'Firefox',
  edge: 'Edge',
  orion: 'Orion',
  vivaldi: 'Vivaldi',
  opera: 'Opera',
};
const BROWSER_ICON_FILES = {
  chrome: '../icons/chrome.svg',
  arc: '../icons/arc.svg',
  dia: '../icons/dia.svg',
  safari: '../icons/safari.svg',
  zen: '../icons/zen.svg',
};

const PREVIEW_SCANS = [
  {
    browserId: 'chrome', displayName: 'Chrome', installed: true, hasData: true, tccBlocked: false,
    bookmarksCount: 412, historyCount: 2480, extensionsCount: 9, passwordsCount: 64, spacesCount: 4,
    profiles: [
      { dirName: 'Default', displayName: 'Personal', email: '', isPrimary: true, bookmarksCount: 184, historyCount: 1200, extensionsCount: 5, passwordsCount: 38, spacesCount: 2 },
      { dirName: 'Profile 1', displayName: 'Work', email: '', isPrimary: false, bookmarksCount: 162, historyCount: 920, extensionsCount: 3, passwordsCount: 18, spacesCount: 1 },
      { dirName: 'Profile 2', displayName: 'Side Project', email: '', isPrimary: false, bookmarksCount: 66, historyCount: 360, extensionsCount: 1, passwordsCount: 8, spacesCount: 1 },
    ],
  },
  {
    browserId: 'arc', displayName: 'Arc', installed: true, hasData: true, tccBlocked: false,
    bookmarksCount: 268, historyCount: 1840, extensionsCount: 7, passwordsCount: 48, spacesCount: 4,
    profiles: [
      { dirName: 'Default', displayName: 'Personal', email: '', isPrimary: true, bookmarksCount: 140, historyCount: 1100, extensionsCount: 4, passwordsCount: 28, spacesCount: 2 },
      { dirName: 'Profile 1', displayName: 'Studio', email: '', isPrimary: false, bookmarksCount: 128, historyCount: 740, extensionsCount: 3, passwordsCount: 20, spacesCount: 2 },
    ],
  },
  {
    browserId: 'dia', displayName: 'Dia', installed: true, hasData: true, tccBlocked: false,
    bookmarksCount: 194, historyCount: 960, extensionsCount: 5, passwordsCount: 34, spacesCount: 2,
    profiles: [
      { dirName: 'Default', displayName: 'Default', email: '', isPrimary: true, bookmarksCount: 132, historyCount: 620, extensionsCount: 3, passwordsCount: 22, spacesCount: 1 },
      { dirName: 'Profile 1', displayName: 'Research', email: '', isPrimary: false, bookmarksCount: 62, historyCount: 340, extensionsCount: 2, passwordsCount: 12, spacesCount: 1 },
    ],
  },
  {
    browserId: 'safari', displayName: 'Safari', installed: true, hasData: true, tccBlocked: false,
    bookmarksCount: 310, historyCount: 1920, extensionsCount: 0, passwordsCount: 82, spacesCount: 3,
    profiles: [],
  },
  {
    browserId: 'zen', displayName: 'Zen', installed: true, hasData: true, tccBlocked: false,
    bookmarksCount: 215, historyCount: 1150, extensionsCount: 0, passwordsCount: 29, spacesCount: 3,
    profiles: [],
  },
];

const importStudio = $('import-studio');
const browserGrid = $('browser-grid');
const importEmptyEl = $('import-empty');
const importSelectStatusEl = $('import-select-status');
const phaseSelect = $('import-phase-select');
const phaseConfigure = $('import-phase-configure');
const phaseTransfer = $('import-phase-transfer');
const tccBanner = $('imp-tcc-banner');
const columnsEl = $('imp-columns');
const profilesListEl = $('imp-profiles-list');
const typesListEl = $('imp-types-list');
const inlineNoteEl = $('imp-inline-note');
const importRunBtn = $('btn-import-run');
const transferStatus = $('import-transfer-status');
const transferExtsEl = $('imp-transfer-extensions');
const importNextBtn = $('btn-ch6-next');

let scannedList = live ? [] : PREVIEW_SCANS;
let scannedMap = new Map(scannedList.map((b) => [b.browserId, b]));
let scanStarted = false;
let scanResolved = !live;
let selectedProfiles = new Set();
let userToggledProfiles = false;
let selectedCategories = { bookmarks: true, spaces: true, history: true, extensions: true };
let userToggledCategories = new Set();

function formatNum(n) {
  return Number(n || 0).toLocaleString();
}
function plural(n, one, many = `${one}s`) {
  return `${formatNum(n)} ${Number(n) === 1 ? one : many}`;
}

function browserDisplayName(spec, fallbackId) {
  return (spec && spec.displayName) || BROWSER_LABELS[fallbackId] || fallbackId;
}

// Native macOS NSWorkspace PNG (`iconDataUrl`) first, then bundled official SVGs, then crisp globe glyph
function makeBrowserGraphic(spec, size = 48) {
  const id = spec && spec.browserId ? spec.browserId : '';
  const dataUrl = spec && typeof spec.iconDataUrl === 'string' ? spec.iconDataUrl : '';
  if (dataUrl.startsWith('data:image/') || dataUrl.startsWith('chrome://')) {
    const img = document.createElement('img');
    img.className = 'browser-app-icon';
    img.src = dataUrl;
    img.alt = '';
    img.width = size;
    img.height = size;
    return img;
  }
  if (BROWSER_ICON_FILES[id]) {
    const img = document.createElement('img');
    img.className = 'browser-app-icon';
    img.src = BROWSER_ICON_FILES[id];
    img.alt = '';
    img.width = size;
    img.height = size;
    return img;
  }
  const ico = document.createElement('kubai-icon');
  ico.setAttribute('name', 'globe');
  ico.setAttribute('stroke', '1.5');
  ico.setAttribute('size', String(Math.round(size * 0.78)));
  return ico;
}

function makeCheckEl() {
  const wrap = document.createElement('span');
  wrap.className = 'imp-check-box';
  const ico = document.createElement('kubai-icon');
  ico.setAttribute('name', 'check');
  ico.setAttribute('stroke', '2');
  wrap.appendChild(ico);
  return wrap;
}

function summarizeSpec(spec) {
  if (!spec) return 'Ready to import';
  if (spec.tccBlocked) return 'Permission needed for Safari library';
  const parts = [];
  const pCount = Array.isArray(spec.profiles) ? spec.profiles.length : 0;
  if (pCount > 1) parts.push(plural(pCount, 'profile'));
  if (spec.bookmarksCount > 0) parts.push(plural(spec.bookmarksCount, 'bookmark'));
  else if (spec.spacesCount > 0) parts.push(plural(spec.spacesCount, 'space'));
  else if (spec.historyCount > 0) parts.push(plural(spec.historyCount, 'history item'));
  return parts.length ? parts.join(' · ') : 'Ready to import';
}

function computeBrowserStats(spec) {
  if (!spec) return { bookmarks: 0, spaces: 0, history: 0, extensions: 0, passwords: 0 };
  const profs = Array.isArray(spec.profiles) ? spec.profiles : [];
  if (!profs.length) {
    return {
      bookmarks: Number(spec.bookmarksCount) || 0,
      spaces: Number(spec.spacesCount) || 0,
      history: Number(spec.historyCount) || 0,
      extensions: Number(spec.extensionsCount) || 0,
      passwords: Number(spec.passwordsCount) || 0,
    };
  }
  const active = profs.filter((p) => selectedProfiles.has(p.dirName));
  const use = active.length ? active : profs;
  const summed = use.reduce(
    (acc, p) => ({
      bookmarks: acc.bookmarks + (Number(p.bookmarksCount) || 0),
      spaces: acc.spaces + (Number(p.spacesCount) || 0),
      history: acc.history + (Number(p.historyCount) || 0),
      extensions: acc.extensions + (Number(p.extensionsCount) || 0),
      passwords: acc.passwords + (Number(p.passwordsCount) || 0),
    }),
    { bookmarks: 0, spaces: 0, history: 0, extensions: 0, passwords: 0 },
  );
  // Fall back to top-level counts if profile records omit granular history/spaces totals
  return {
    bookmarks: summed.bookmarks || Number(spec.bookmarksCount) || 0,
    spaces: summed.spaces || Number(spec.spacesCount) || 0,
    history: summed.history || Number(spec.historyCount) || 0,
    extensions: summed.extensions || Number(spec.extensionsCount) || 0,
    passwords: summed.passwords || Number(spec.passwordsCount) || 0,
  };
}

function renderBrowserGrid() {
  browserGrid.textContent = '';
  const installed = scannedList.filter((b) => b && b.installed);
  if (installed.length === 0) {
    browserGrid.hidden = true;
    importEmptyEl.hidden = !scanResolved;
    return;
  }
  browserGrid.hidden = false;
  importEmptyEl.hidden = true;

  for (const spec of installed) {
    const name = browserDisplayName(spec, spec.browserId);
    const btn = document.createElement('button');
    btn.type = 'button';
    btn.className = 'browser-mark';
    btn.dataset.browser = spec.browserId;
    btn.setAttribute('aria-label', `Import from ${name}`);

    const label = document.createElement('span');
    label.textContent = name;
    btn.append(makeBrowserGraphic(spec, 48), label);
    browserGrid.appendChild(btn);

    btn.addEventListener('pointerenter', () => audio.playWoodTick(1.08));
    btn.addEventListener('click', async () => {
      await ensureAudioStarted();
      audio.playWoodTick(1.16);
      openConfigureBrowser(spec.browserId);
    });
  }
}

const importOrbitCtrl = (() => {
  const canvas = $('import-orbit-canvas');
  let angle = 0;
  let rafId = 0;
  let active = false;
  const cached = createCachedCanvas(canvas, 2, () => {
    if (active) drawFrame();
  });

  const drawFrame = () => {
    const ctx = cached.ctx;
    const w = cached.w;
    const h = cached.h;
    if (!ctx || w <= 0 || h <= 0) return;

    ctx.clearRect(0, 0, w, h);
    if (!REDUCE_MOTION.matches && !instantMode) {
      angle += importNextBtn.hidden ? 0.036 : 0.009;
    }
    const cx = w * 0.5;
    const cy = h * 0.5;
    const count = 48;
    const baseR = importNextBtn.hidden ? 74 : 64;
    ctx.fillStyle = state.ink;
    for (let i = 0; i < count; i++) {
      const a = angle + (i / count) * TAU;
      const pulse = importNextBtn.hidden ? 0.6 + 0.4 * Math.sin(a * 3 - angle * 3) : 1;
      const r = 1.4 + pulse * 1.3;
      ctx.globalAlpha = importNextBtn.hidden ? 0.25 + pulse * 0.65 : 0.45;
      ctx.beginPath();
      ctx.arc(cx + Math.cos(a) * baseR, cy + Math.sin(a) * baseR, r, 0, TAU);
      ctx.fill();
    }
    ctx.globalAlpha = 1;
  };

  const step = () => {
    if (!active) return;
    drawFrame();
    if (!REDUCE_MOTION.matches && !instantMode) {
      rafId = requestAnimationFrame(step);
    } else {
      rafId = 0;
    }
  };

  return {
    start() {
      cached.sync();
      if (active) return;
      active = true;
      drawFrame();
      if (!REDUCE_MOTION.matches && !instantMode) rafId = requestAnimationFrame(step);
    },
    stop() {
      active = false;
      if (rafId) {
        cancelAnimationFrame(rafId);
        rafId = 0;
      }
    },
  };
})();

function setImportPhase(phase) {
  state.importPhase = phase;
  importStudio.dataset.phase = phase;
  const map = [
    ['select', phaseSelect],
    ['configure', phaseConfigure],
    ['transfer', phaseTransfer],
  ];
  for (const [key, el] of map) {
    const on = key === phase;
    if (!on && document.activeElement instanceof Element && el.contains(document.activeElement)) {
      document.activeElement.blur();
    }
    el.dataset.active = String(on);
    el.inert = !on;
  }
  if (state.chapter === 6 && phase === 'transfer') importOrbitCtrl.start();
  else importOrbitCtrl.stop();
}

function setInlineNote(text) {
  if (!text) {
    inlineNoteEl.textContent = '';
    inlineNoteEl.hidden = true;
    importSelectStatusEl.textContent = '';
    importSelectStatusEl.hidden = true;
  } else {
    inlineNoteEl.textContent = text;
    inlineNoteEl.hidden = false;
    importSelectStatusEl.textContent = text;
    importSelectStatusEl.hidden = false;
  }
}

function openConfigureBrowser(bKey) {
  const spec = scannedMap.get(bKey) || PREVIEW_SCANS.find((b) => b.browserId === bKey) || {
    browserId: bKey,
    displayName: browserDisplayName(null, bKey),
    installed: true,
    hasData: true,
    tccBlocked: false,
    profiles: [],
  };
  state.browser = bKey;
  userToggledProfiles = false;
  userToggledCategories = new Set();
  // Always enable all 4 categories by default (never drop history/spaces/extensions on async load)
  selectedCategories = { bookmarks: true, spaces: true, history: true, extensions: true };
  setInlineNote('');

  $('imp-chosen-icon-wrap').replaceChildren(makeBrowserGraphic(spec, 28));
  $('imp-transfer-icon-wrap').replaceChildren(makeBrowserGraphic(spec, 48));
  $('imp-chosen-title').textContent = `From ${browserDisplayName(spec, bKey)}`;
  $('imp-chosen-summary').textContent = summarizeSpec(spec);

  const profs = Array.isArray(spec.profiles) ? spec.profiles : [];
  selectedProfiles = new Set(profs.map((p) => p.dirName));

  renderConfigureLists(spec);
  setImportPhase('configure');

  if (live && profs.length === 0) {
    send('ass.import.listProfiles', { source: bKey }).then(
      (res) => {
        if (state.browser !== bKey || !res || !Array.isArray(res.profiles) || !res.profiles.length) return;
        const updated = { ...spec, profiles: res.profiles };
        scannedMap.set(bKey, updated);
        if (!userToggledProfiles) {
          selectedProfiles = new Set(res.profiles.map((p) => p.dirName));
        }
        renderConfigureLists(updated);
      },
      () => {},
    );
  }
}

function renderConfigureLists(spec) {
  const blocked = Boolean(spec.tccBlocked);
  tccBanner.hidden = !blocked;
  columnsEl.hidden = blocked;
  importRunBtn.hidden = blocked;

  $('imp-chosen-summary').textContent = summarizeSpec(spec);
  if (blocked) return;

  const profs = Array.isArray(spec.profiles) ? spec.profiles : [];
  profilesListEl.textContent = '';
  if (profs.length > 0) {
    profs.forEach((prof, idx) => {
      const pressed = selectedProfiles.has(prof.dirName);
      const row = document.createElement('button');
      row.type = 'button';
      row.className = 'imp-row-toggle';
      row.setAttribute('aria-pressed', String(pressed));

      const left = document.createElement('div');
      left.className = 'imp-row-left';
      const text = document.createElement('div');
      text.className = 'imp-row-text';
      const lbl = document.createElement('span');
      lbl.className = 'imp-row-label';
      lbl.textContent = prof.displayName || prof.dirName;
      const sub = document.createElement('span');
      sub.className = 'imp-row-sub';
      sub.textContent = prof.email || (idx === 0 || prof.isPrimary ? 'Imports to Main Space' : 'Creates a new Space');
      text.append(lbl, sub);
      left.append(makeCheckEl(), text);

      const cnt = document.createElement('span');
      cnt.className = 'imp-row-count num';
      const notes = [];
      if (prof.bookmarksCount > 0) notes.push(plural(prof.bookmarksCount, 'bookmark'));
      if (prof.spacesCount > 0) notes.push(plural(prof.spacesCount, 'space'));
      cnt.textContent = notes.length ? notes.join(' · ') : 'Profile';

      row.append(left, cnt);
      profilesListEl.appendChild(row);

      row.addEventListener('click', () => {
        userToggledProfiles = true;
        if (selectedProfiles.has(prof.dirName)) {
          if (selectedProfiles.size > 1) selectedProfiles.delete(prof.dirName);
        } else {
          selectedProfiles.add(prof.dirName);
        }
        audio.playWoodTick(selectedProfiles.has(prof.dirName) ? 1.15 : 0.92);
        renderConfigureLists(spec);
      });
    });
  } else {
    const row = document.createElement('div');
    row.className = 'imp-row-toggle imp-row-action';
    row.setAttribute('aria-pressed', 'true');
    const left = document.createElement('div');
    left.className = 'imp-row-left';
    const text = document.createElement('div');
    text.className = 'imp-row-text';
    const lbl = document.createElement('span');
    lbl.className = 'imp-row-label';
    lbl.textContent = browserDisplayName(spec, spec.browserId);
    const sub = document.createElement('span');
    sub.className = 'imp-row-sub';
    sub.textContent = 'Imports cleanly into your active Space';
    text.append(lbl, sub);
    left.append(makeCheckEl(), text);
    const cnt = document.createElement('span');
    cnt.className = 'imp-row-count';
    cnt.textContent = 'Default';
    row.append(left, cnt);
    profilesListEl.appendChild(row);
  }

  const stats = computeBrowserStats(spec);
  const categories = [
    {
      id: 'bookmarks',
      label: 'Bookmarks & Folders',
      sub: 'Structured tree & favicons',
      count: stats.bookmarks > 0 ? plural(stats.bookmarks, 'item') : 'Ready',
    },
    {
      id: 'spaces',
      label: 'Spaces & Pinned Tabs',
      sub: 'Restores grouped workspaces',
      count: stats.spaces > 0 ? plural(stats.spaces, 'space') : 'If present',
    },
    {
      id: 'history',
      label: 'Browsing History',
      sub: 'Local omnibox & Command Bar search',
      count: stats.history > 0 ? plural(stats.history, 'visit') : 'If present',
    },
    {
      id: 'extensions',
      label: 'Extensions',
      sub: 'Web Store install checklist',
      count: stats.extensions > 0 ? plural(stats.extensions, 'extension') : 'If present',
    },
  ];

  typesListEl.textContent = '';
  for (const cat of categories) {
    const row = document.createElement('button');
    row.type = 'button';
    row.className = 'imp-row-toggle';
    row.setAttribute('aria-pressed', String(Boolean(selectedCategories[cat.id])));

    const left = document.createElement('div');
    left.className = 'imp-row-left';
    const text = document.createElement('div');
    text.className = 'imp-row-text';
    const lbl = document.createElement('span');
    lbl.className = 'imp-row-label';
    lbl.textContent = cat.label;
    const sub = document.createElement('span');
    sub.className = 'imp-row-sub';
    sub.textContent = cat.sub;
    text.append(lbl, sub);
    left.append(makeCheckEl(), text);

    const cnt = document.createElement('span');
    cnt.className = 'imp-row-count num';
    cnt.textContent = cat.count;
    row.append(left, cnt);
    typesListEl.appendChild(row);

    row.addEventListener('click', () => {
      userToggledCategories.add(cat.id);
      selectedCategories[cat.id] = !selectedCategories[cat.id];
      audio.playWoodTick(selectedCategories[cat.id] ? 1.12 : 0.9);
      renderConfigureLists(spec);
    });
  }

  const pwRow = document.createElement('button');
  pwRow.type = 'button';
  pwRow.className = 'imp-row-toggle imp-row-action';
  const pwLeft = document.createElement('div');
  pwLeft.className = 'imp-row-left';
  const pwIconWrap = document.createElement('span');
  pwIconWrap.className = 'imp-row-key-box';
  const pwIcon = document.createElement('kubai-icon');
  pwIcon.setAttribute('name', 'key');
  pwIcon.setAttribute('stroke', '1.5');
  pwIconWrap.appendChild(pwIcon);
  const pwText = document.createElement('div');
  pwText.className = 'imp-row-text';
  const pwLbl = document.createElement('span');
  pwLbl.className = 'imp-row-label';
  pwLbl.textContent = 'Saved Logins & Passwords';
  const pwSub = document.createElement('span');
  pwSub.className = 'imp-row-sub';
  pwSub.textContent = 'Protected by macOS Keychain — import via CSV';
  pwText.append(pwLbl, pwSub);
  pwLeft.append(pwIconWrap, pwText);
  const pwCnt = document.createElement('span');
  pwCnt.className = 'imp-row-count';
  pwCnt.textContent = 'Import CSV…';
  pwRow.append(pwLeft, pwCnt);
  typesListEl.appendChild(pwRow);

  pwRow.addEventListener('click', () => runPasswordsCsvImport());

  const anySelected = Object.values(selectedCategories).some(Boolean);
  importRunBtn.disabled = !anySelected;
}

function applyScanPayload(res) {
  scanResolved = true;
  const list = res && Array.isArray(res.browsers) ? res.browsers : [];
  const installed = list.filter((b) => b && b.installed && b.browserId);
  scannedList = installed;
  scannedMap = new Map(installed.map((b) => [b.browserId, b]));
  renderBrowserGrid();

  if (state.importPhase === 'configure' && state.browser) {
    const curSpec = scannedMap.get(state.browser);
    if (curSpec) {
      $('imp-chosen-icon-wrap').replaceChildren(makeBrowserGraphic(curSpec, 28));
      $('imp-transfer-icon-wrap').replaceChildren(makeBrowserGraphic(curSpec, 48));
      const profs = Array.isArray(curSpec.profiles) ? curSpec.profiles : [];
      if (!userToggledProfiles && profs.length > 0) {
        selectedProfiles = new Set(profs.map((p) => p.dirName));
      }
      // Keep non-unchecked categories active when real scan data arrives asynchronously
      for (const catKey of ['bookmarks', 'spaces', 'history', 'extensions']) {
        if (!userToggledCategories.has(catKey)) selectedCategories[catKey] = true;
      }
      renderConfigureLists(curSpec);
    }
  }
}

function scanLocalBrowsers(force = false) {
  if (!live) {
    scanResolved = true;
    renderBrowserGrid();
    return;
  }
  if (scanStarted && !force) return;
  scanStarted = true;
  send('ass.import.scan').then(
    (res) => applyScanPayload(res),
    () => {
      send('ass.getInstalledBrowsers').then(
        (found) => {
          const list = [];
          if (found && typeof found === 'object') {
            for (const [id, ok] of Object.entries(found)) {
              if (ok) {
                list.push({
                  browserId: id,
                  displayName: BROWSER_LABELS[id] || id,
                  installed: true,
                  hasData: true,
                  tccBlocked: false,
                  profiles: [],
                });
              }
            }
          }
          applyScanPayload({ browsers: list });
        },
        () => applyScanPayload({ browsers: [] }),
      );
    },
  );
}
renderBrowserGrid();

function renderTransferExtensions(res) {
  transferExtsEl.textContent = '';
  const list = res && Array.isArray(res.extensionsNeedingStore) ? res.extensionsNeedingStore : [];
  if (!list.length) {
    transferExtsEl.hidden = true;
    return;
  }
  for (const ext of list.slice(0, 6)) {
    const url = typeof ext.storeUrl === 'string' && ext.storeUrl.startsWith('https://') ? ext.storeUrl : null;
    if (!url) continue;
    const a = document.createElement('a');
    a.className = 'imp-ext-link';
    a.href = url;
    a.target = '_blank';
    a.rel = 'noopener noreferrer';
    const lbl = document.createElement('span');
    lbl.textContent = String(ext.name || ext.id || 'Extension');
    const ico = document.createElement('kubai-icon');
    ico.setAttribute('name', 'arrow-up-right');
    ico.setAttribute('stroke', '1.5');
    a.append(lbl, ico);
    transferExtsEl.appendChild(a);
  }
  transferExtsEl.hidden = transferExtsEl.childElementCount === 0;
}

function runHtmlImport() {
  audio.playWoodTick(1.1);
  if (!live) {
    setInlineNote('Preview only — Bookmarks HTML picker opens in live Ass.');
    return;
  }
  if (state.locked) {
    setInlineNote('Setup was already finished. Import HTML from Settings.');
    return;
  }
  send('ass.import.pickHtml').then(
    (res) => {
      setInlineNote((res && res.message) || 'Bookmarks imported.');
      audio.playImportComplete();
    },
    (reason) => {
      const str = String(reason);
      if (str !== 'cancelled') setInlineNote(`Could not import HTML: ${str}`);
    },
  );
}

function runPasswordsCsvImport() {
  audio.playWoodTick(1.1);
  if (!live) {
    setInlineNote('Preview only — Passwords CSV picker opens in live Ass.');
    return;
  }
  if (state.locked) {
    setInlineNote('Setup was already finished. Import CSV passwords from Settings.');
    return;
  }
  send('ass.import.pickPasswordsCsv').then(
    (res) => {
      setInlineNote((res && res.message) || 'Passwords imported into Ass.');
      audio.playImportComplete();
    },
    (reason) => {
      const str = String(reason);
      if (str !== 'cancelled') setInlineNote(`Could not import CSV: ${str}`);
    },
  );
}

$('btn-pick-html').addEventListener('click', runHtmlImport);
$('btn-pick-csv').addEventListener('click', runPasswordsCsvImport);
$('btn-safari-html').addEventListener('click', runHtmlImport);
$('btn-safari-privacy').addEventListener('click', () => {
  audio.playWoodTick(1.06);
  if (!live) return;
  send('ass.import.openSafariPrivacy').then(
    () => setInlineNote('System Settings opened. Allow Ass under Full Disk Access, then click Refresh.'),
    () => {},
  );
});
$('btn-safari-rescan').addEventListener('click', () => {
  audio.playWoodTick(1.08);
  scanLocalBrowsers(true);
});

$('btn-change-browser').addEventListener('click', () => {
  audio.playWoodTick(0.95);
  setInlineNote('');
  setImportPhase('select');
});

const skipImport = async () => {
  await ensureAudioStarted();
  audio.playWoodTick(0.95);
  goChapter(7);
};
$('btn-import-skip').addEventListener('click', skipImport);
$('btn-import-skip-2').addEventListener('click', skipImport);

$('btn-import-run').addEventListener('click', async () => {
  await ensureAudioStarted();
  const bKey = state.browser || 'chrome';
  const curSpec = scannedMap.get(bKey);
  const label = browserDisplayName(curSpec, bKey);
  setImportPhase('transfer');
  importNextBtn.hidden = true;
  transferExtsEl.hidden = true;
  transferStatus.textContent = `Bringing ${label} into your Spaces…`;
  audio.playImportOrbital();

  const done = (msg, res = null) => {
    transferStatus.textContent = msg;
    renderTransferExtensions(res);
    importNextBtn.hidden = false;
    audio.playImportComplete();
  };

  if (!live || state.locked) {
    if (instantMode) done('You’re home.');
    else setTimeout(() => done(state.locked ? 'Setup already finished — import in Settings.' : 'You’re home.'), 950);
    return;
  }

  const payload = {
    source: bKey,
    categories: {
      bookmarks: Boolean(selectedCategories.bookmarks),
      spaces: Boolean(selectedCategories.spaces),
      history: Boolean(selectedCategories.history),
      extensions: Boolean(selectedCategories.extensions),
    },
  };
  if (selectedProfiles.size > 0) {
    payload.profiles = Array.from(selectedProfiles);
  }
  send('ass.importBrowser', payload).then(
    (res) => done((res && res.message) || 'You’re home.', res),
    (reason) => done(`Could not import: ${String(reason)}`),
  );
});

importNextBtn.addEventListener('click', async () => {
  await ensureAudioStarted();
  audio.playAirMorph(2);
  goChapter(7);
});

// ---- CHAPTER 7: Values — Single-Loop 6 Pixel-Locked Chapters --------------
let speedY = 0;
let speedVel = 0;
let pointerX = 0.5;
let pointerY = 0.5;
let lastPointerY = 0.5;
let lastWheelStepAt = 0;
let wheelAccum = 0;

function setValStep(n, withAudio = true) {
  const clamped = Math.max(1, Math.min(6, n));
  state.valStep = clamped;
  for (const w of $$('#values-slot .value-word')) {
    w.dataset.active = String(Number(w.dataset.val) === clamped);
  }
  for (const c of $$('.values-row-copy .value-cap')) {
    c.dataset.active = String(Number(c.dataset.val) === clamped);
  }
  for (const t of $$('#values-ticks .v-tick')) {
    if (Number(t.dataset.valStep) === clamped) t.setAttribute('aria-current', 'step');
    else t.removeAttribute('aria-current');
  }
  const nextBtn = $('btn-ch7-next');
  const visible = clamped === 6;
  nextBtn.dataset.visible = String(visible);
  nextBtn.tabIndex = visible ? 0 : -1;

  if (withAudio) audio.playAirMorph((clamped - 1) % 4);
  if (state.chapter === 7) valuesCtrl.redraw();
}

for (const tick of $$('#values-ticks .v-tick')) {
  tick.addEventListener('click', async (e) => {
    e.stopPropagation();
    await ensureAudioStarted();
    setValStep(Number(tick.dataset.valStep), true);
  });
}

$('ch-7').addEventListener('wheel', async (e) => {
  if (state.chapter !== 7) return;
  e.preventDefault();
  const now = performance.now();
  if (now - lastWheelStepAt < 640) {
    wheelAccum = 0;
    return;
  }
  wheelAccum += e.deltaY;
  if (Math.abs(wheelAccum) < 18) return;
  const dir = wheelAccum > 0 ? 1 : -1;
  wheelAccum = 0;
  lastWheelStepAt = now;
  await ensureAudioStarted();
  if (dir > 0) {
    if (state.valStep < 6) setValStep(state.valStep + 1, true);
    else goChapter(8);
  } else if (state.valStep > 1) {
    setValStep(state.valStep - 1, true);
  }
}, { passive: false });

$('ch-7').addEventListener('pointermove', (e) => {
  if (state.chapter !== 7) return;
  const nx = e.clientX / Math.max(1, window.innerWidth);
  const ny = e.clientY / Math.max(1, window.innerHeight);
  const dy = ny - lastPointerY;
  lastPointerY = ny;
  pointerX = nx;
  pointerY = ny;
  if (state.valStep === 2 && !instantMode && !REDUCE_MOTION.matches) {
    speedVel += dy * 240;
  }
});

$('ch-7').addEventListener('click', async (e) => {
  if (e.target.closest('button')) return;
  await ensureAudioStarted();
  if (state.valStep < 6) {
    setValStep(state.valStep + 1, true);
  } else {
    audio.playAirMorph(3);
    goChapter(8);
  }
});

$('btn-ch7-next').addEventListener('click', async (e) => {
  e.stopPropagation();
  await ensureAudioStarted();
  audio.playAirMorph(3);
  goChapter(8);
});

const VAL_N = 1800;
const valU = new Float32Array(VAL_N);
const valV = new Float32Array(VAL_N);
const valW = new Float32Array(VAL_N);
const valPX = new Float32Array(VAL_N);
const valPY = new Float32Array(VAL_N);
const valRad = new Float32Array(VAL_N);
const valAlpha = new Float32Array(VAL_N);

for (let i = 0; i < VAL_N; i++) {
  valU[i] = (i * 2.39996323) % TAU;
  valV[i] = Math.sqrt((i + 0.5) / VAL_N);
  valW[i] = ((i * 73) % 100) / 100;
}

const valuesCtrl = (() => {
  const canvas = $('values-canvas');
  let rafId = 0;
  let active = false;
  const cached = createCachedCanvas(canvas, 1.5, () => {
    if (active) drawFrame(performance.now());
  });

  const drawFrame = (now) => {
    const ctx = cached.ctx;
    const w = cached.w;
    const h = cached.h;
    if (!ctx || w <= 0 || h <= 0) return;

    ctx.clearRect(0, 0, w, h);
    const ink = state.ink;
    const anim = !instantMode && !REDUCE_MOTION.matches;
    const t = anim ? now * 0.001 : 0.85;
    const cx = w * 0.5;
    const cy = h * 0.5;
    const px = pointerX * w;
    const py = pointerY * h;
    const step = state.valStep;
    let count = VAL_N;

    if (step === 1) {
      const cols = 48;
      const rows = 37;
      count = cols * rows;
      const dampX = pointerX === 0.5 ? w * 0.5 : px;
      const dampY = pointerY === 0.5 ? h * 0.72 : py;
      let k = 0;
      for (let r = 0; r < rows; r++) {
        const fy = (r + 0.5) / rows;
        const baseY = 36 + fy * (h - 72);
        for (let c = 0; c < cols; c++) {
          const fx = (c + 0.5) / cols;
          const baseX = 36 + fx * (w - 72);
          const dx = baseX - dampX;
          const dy = baseY - dampY;
          const d2 = dx * dx + dy * dy;
          const stillness = 1 - Math.exp(-d2 / (260 * 260));
          const wave = (Math.sin(fx * 11 + t * 2.2) * Math.cos(fy * 8 - t * 1.6)) * 11 * stillness;
          const sx = baseX;
          const sy = baseY + wave;
          const corridor = clamp((Math.hypot((sx - cx) / 420, (sy - cy) / 150) - 0.65) / 0.45, 0.08, 1.0);
          valPX[k] = sx;
          valPY[k] = sy;
          valRad[k] = 1.05 + 0.9 * stillness;
          valAlpha[k] = (0.14 + 0.34 * stillness) * corridor;
          k++;
        }
      }
    } else if (step === 2) {
      const force = -0.14 * speedY;
      speedVel = (speedVel + force) * 0.88;
      speedY += speedVel;
      if (!anim) speedY = 0;
      const lanes = 36;
      const perLane = 50;
      count = lanes * perLane;
      const boost = clamp(Math.abs(speedVel) * 0.14, 0, 2.4);
      let k = 0;
      for (let l = 0; l < lanes; l++) {
        const ly = (l + 0.5) / lanes;
        const baseY = 30 + ly * (h - 60);
        const speedMul = 0.22 + (l % 5) * 0.09 + boost * 0.3;
        const bend = (ly - 0.5) * speedY * 0.85;
        for (let p = 0; p < perLane; p++) {
          const prog = ((p / perLane + t * speedMul + valW[l] * 0.7) % 1 + 1) % 1;
          const sx = prog * (w + 60) - 30;
          const env = Math.sin(prog * Math.PI);
          const sy = baseY + Math.sin(prog * TAU + l * 0.4) * 14 * env + bend * env;
          const corridor = clamp((Math.hypot((sx - cx) / 420, (sy - cy) / 155) - 0.65) / 0.45, 0.06, 1.0);
          valPX[k] = sx;
          valPY[k] = sy;
          valRad[k] = (0.9 + (p % 3) * 0.4) * (0.75 + 0.5 * env);
          valAlpha[k] = (0.10 + 0.48 * env) * corridor;
          k++;
        }
      }
    } else if (step === 3) {
      const apX = pointerX === 0.5 ? w * 0.5 : px;
      const apY = pointerY === 0.5 ? h * 0.5 : py;
      const apR = Math.min(w, h) * 0.34;
      for (let i = 0; i < VAL_N; i++) {
        const ang = valU[i] + t * 0.08 * (i % 2 === 0 ? 1 : -1);
        const rad = valV[i] * Math.max(w, h) * 0.62;
        const sx = cx + Math.cos(ang) * rad;
        const sy = cy + Math.sin(ang) * rad * 0.72;
        const distAp = Math.hypot(sx - apX, sy - apY);
        const inFocus = clamp(1 - Math.max(0, distAp - apR * 0.45) / (apR * 0.65), 0, 1);
        const corridor = clamp((Math.hypot((sx - cx) / 420, (sy - cy) / 150) - 0.68) / 0.42, 0.08, 1.0);
        valPX[i] = sx;
        valPY[i] = sy;
        valRad[i] = 2.6 - inFocus * 1.45;
        valAlpha[i] = (0.12 + inFocus * 0.56) * corridor;
      }
    } else if (step === 4) {
      const cols = 45;
      const rows = 40;
      count = cols * rows;
      const barrierX = cx + (pointerX - 0.5) * 180;
      let k = 0;
      for (let r = 0; r < rows; r++) {
        const fy = (r + 0.5) / rows;
        const baseY = 34 + fy * (h - 68);
        for (let c = 0; c < cols; c++) {
          const fx = (c + 0.5) / cols;
          let sx = 34 + fx * (w - 68);
          const side = sx < barrierX ? -1 : 1;
          const distBar = Math.abs(sx - barrierX);
          const deflect = Math.exp(-(distBar * distBar) / (78 * 78)) * 34;
          sx += side * deflect;
          const drift = Math.sin(t * 1.1 + r * 0.35 + c * 0.25) * 6;
          const sy = baseY + drift * side;
          const corridor = clamp((Math.hypot((sx - cx) / 420, (sy - cy) / 155) - 0.65) / 0.45, 0.08, 1.0);
          valPX[k] = sx;
          valPY[k] = sy;
          valRad[k] = 1.15 + Math.exp(-(distBar * distBar) / (54 * 54)) * 1.1;
          valAlpha[k] = (0.18 + Math.exp(-(distBar * distBar) / (90 * 90)) * 0.46) * corridor;
          k++;
        }
      }
      ctx.strokeStyle = ink;
      ctx.lineWidth = 1;
      ctx.globalAlpha = 0.16;
      ctx.beginPath();
      ctx.moveTo(barrierX, 44);
      ctx.lineTo(barrierX, h - 44);
      ctx.stroke();
    } else if (step === 5) {
      const n3 = 12;
      count = n3 * n3 * n3;
      const rx = 0.42 + (pointerY - 0.5) * 0.55 + t * 0.14;
      const ry = (pointerX - 0.5) * 0.75 + t * 0.22;
      const cxR = Math.cos(rx), sxR = Math.sin(rx);
      const cyR = Math.cos(ry), syR = Math.sin(ry);
      const scale3 = Math.min(w, h) * 0.36;
      let k = 0;
      for (let ix = 0; ix < n3; ix++) {
        const x0 = (ix / (n3 - 1) - 0.5) * 2;
        for (let iy = 0; iy < n3; iy++) {
          const y0 = (iy / (n3 - 1) - 0.5) * 2;
          for (let iz = 0; iz < n3; iz++) {
            const z0 = (iz / (n3 - 1) - 0.5) * 2;
            const x1 = x0 * cyR - z0 * syR;
            const z1 = x0 * syR + z0 * cyR;
            const y2 = y0 * cxR - z1 * sxR;
            const z2 = y0 * sxR + z1 * cxR;
            const persp = 2.6 / Math.max(0.8, 2.6 - z2);
            const sx = cx + x1 * scale3 * persp * 1.45;
            const sy = cy + y2 * scale3 * persp * 0.95;
            const corridor = clamp((Math.hypot((sx - cx) / 420, (sy - cy) / 155) - 0.65) / 0.45, 0.07, 1.0);
            valPX[k] = sx;
            valPY[k] = sy;
            valRad[k] = clamp(0.8 + (z2 + 1) * 0.72, 0.6, 2.2);
            valAlpha[k] = clamp((0.12 + (z2 + 1) * 0.24) * corridor, 0.04, 0.72);
            k++;
          }
        }
      }
    } else {
      const cols = 75;
      const filaments = 24;
      count = cols * filaments;
      let k = 0;
      for (let f = 0; f < filaments; f++) {
        const streamId = f < filaments * 0.5 ? 0 : 1;
        const lanePos = (f % (filaments * 0.5)) / (filaments * 0.5 - 1);
        const yBand = streamId === 0 ? h * (0.22 + lanePos * 0.24) : h * (0.58 + lanePos * 0.24);
        const phase = streamId === 0 ? t * 1.3 : -t * 1.1;
        for (let c = 0; c < cols; c++) {
          const fx = c / (cols - 1);
          const sx = 32 + fx * (w - 64);
          const env = Math.sin(fx * Math.PI);
          const wave = Math.sin(fx * 5.2 + phase + lanePos * 2.1) * 18 * env;
          const sy = yBand + wave + (pointerY - 0.5) * 24 * env;
          const corridor = clamp((Math.hypot((sx - cx) / 420, (sy - cy) / 155) - 0.68) / 0.42, 0.08, 1.0);
          valPX[k] = sx;
          valPY[k] = sy;
          valRad[k] = 1.0 + env * 0.9;
          valAlpha[k] = (0.14 + 0.42 * env) * corridor;
          k++;
        }
      }
    }

    ctx.fillStyle = ink;
    for (let b = 0; b < 8; b++) {
      const lo = b * 0.11;
      const hi = (b + 1) * 0.11;
      ctx.globalAlpha = (lo + hi) * 0.5;
      ctx.beginPath();
      for (let i = 0; i < count; i++) {
        const a = valAlpha[i];
        if (a < lo || a >= hi) continue;
        const x = valPX[i];
        const y = valPY[i];
        if (x < -8 || x > w + 8 || y < -8 || y > h + 8) continue;
        const r = valRad[i];
        ctx.moveTo(x + r, y);
        ctx.arc(x, y, r, 0, TAU);
      }
      ctx.fill();
    }
    ctx.globalAlpha = 1;
  };

  const step = (now) => {
    if (!active) return;
    drawFrame(now);
    if (!instantMode && !REDUCE_MOTION.matches) rafId = requestAnimationFrame(step);
    else rafId = 0;
  };

  return {
    start() {
      cached.sync();
      if (active) return;
      active = true;
      drawFrame(performance.now());
      if (!instantMode && !REDUCE_MOTION.matches) rafId = requestAnimationFrame(step);
    },
    redraw() {
      if (active) drawFrame(performance.now());
    },
    stop() {
      active = false;
      if (rafId) {
        cancelAnimationFrame(rafId);
        rafId = 0;
      }
    },
  };
})();

// ---- CHAPTER 8: 3,200+ Dot Generative Visual Feast + Bloom Exit ----------
const FEAST_N = 3200;
const feastU = new Float32Array(FEAST_N);
const feastV = new Float32Array(FEAST_N);
const feastLayer = new Uint8Array(FEAST_N);
const feastSize = new Float32Array(FEAST_N);
const feastPXArr = new Float32Array(FEAST_N);
const feastPYArr = new Float32Array(FEAST_N);
const feastAlphaArr = new Float32Array(FEAST_N);
const feastRadArr = new Float32Array(FEAST_N);

for (let i = 0; i < FEAST_N; i++) {
  if (i < 2000) {
    feastLayer[i] = 0;
    feastU[i] = (i / 2000) * TAU * 4.0;
    feastV[i] = (((i * 13) % 100) / 100 - 0.5) * 2.0;
    feastSize[i] = 1.0 + (i % 3) * 0.35;
  } else if (i < 2900) {
    const j = i - 2000;
    feastLayer[i] = 1;
    feastU[i] = j * 2.39996323;
    feastV[i] = Math.sqrt((j + 0.5) / 900);
    feastSize[i] = 0.9 + (j % 4) * 0.3;
  } else {
    const j = i - 2900;
    feastLayer[i] = 2;
    feastU[i] = (j * 2.399963) % TAU;
    feastV[i] = 0.14 + ((j * 47) % 100) / 115;
    feastSize[i] = 1.0 + (j % 4) * 0.5;
  }
}

let feastPX = 0.5;
let feastPY = 0.5;

$('ch-8').addEventListener('pointermove', (e) => {
  if (state.chapter !== 8) return;
  feastPX = e.clientX / Math.max(1, window.innerWidth);
  feastPY = e.clientY / Math.max(1, window.innerHeight);
});

const feastCtrl = (() => {
  const canvas = $('feast-canvas');
  let rafId = 0;
  let active = false;
  const cached = createCachedCanvas(canvas, 1.5, () => {
    if (active) drawFrame(performance.now());
  });

  const drawFrame = (now) => {
    const ctx = cached.ctx;
    const w = cached.w;
    const h = cached.h;
    if (!ctx || w <= 0 || h <= 0) return;

    ctx.clearRect(0, 0, w, h);
    const ink = state.ink;
    const anim = !instantMode && !REDUCE_MOTION.matches;
    const t = anim ? now * 0.00042 : 0.65;

    let exitP = 0;
    if (state.finishing && state.finaleExitStart > 0) {
      const raw = clamp((now - state.finaleExitStart) / 450, 0, 1);
      exitP = 1 - Math.pow(1 - raw, 3);
      if (raw >= 1) {
        active = false;
        return;
      }
    }

    const cx = w * 0.5 + (feastPX - 0.5) * 44;
    const cy = h * 0.49 + (feastPY - 0.5) * 28;
    const scaleM = Math.min(w, h) * (1 + exitP * 0.58);
    const alphaExit = 1 - exitP;
    const rotY = (feastPX - 0.5) * 0.38 + t * 0.18;
    const cosR = Math.cos(rotY);
    const sinR = Math.sin(rotY);

    if (alphaExit > 0.04) {
      const g = ctx.createRadialGradient(cx, cy, 18, cx, cy, Math.max(w, h) * 0.58);
      g.addColorStop(0, `${ink}14`);
      g.addColorStop(0.5, `${ink}06`);
      g.addColorStop(1, `${ink}00`);
      ctx.fillStyle = g;
      ctx.globalAlpha = alphaExit;
      ctx.fillRect(0, 0, w, h);
      ctx.globalAlpha = 1;
    }

    for (let i = 0; i < FEAST_N; i++) {
      const layer = feastLayer[i];
      let wx = 0, wy = 0, wz = 0, baseA = 0.4;

      if (layer === 0) {
        const u = feastU[i];
        const v = feastV[i];
        const majorR = 0.56 + 0.14 * Math.sin(u * 0.75 - t * 1.4);
        const twist = u * 0.65 + t * 1.1;
        const ribbonW = 0.24 * v;
        const px3 = (majorR + ribbonW * Math.cos(twist)) * Math.cos(u * 0.5 + t * 0.25);
        const py3 = (majorR + ribbonW * Math.cos(twist)) * Math.sin(u * 0.5 + t * 0.25) * 0.54 + Math.sin(u + t) * 0.14;
        const pz3 = ribbonW * Math.sin(twist) + 0.16 * Math.cos(u * 0.75 + t);
        wx = px3 * cosR - pz3 * sinR;
        wz = px3 * sinR + pz3 * cosR;
        wy = py3;
        baseA = 0.18 + (1 - Math.abs(v)) * 0.44;
      } else if (layer === 1) {
        const a = feastU[i] + t * 0.12;
        const rad = feastV[i] * 0.92;
        const wave = Math.sin(rad * 12.0 - t * 2.2) * 0.065;
        const px3 = Math.cos(a) * rad * 1.35;
        const py3 = 0.26 + Math.sin(a) * rad * 0.36 + wave;
        const pz3 = Math.sin(a) * rad * 0.7;
        wx = px3 * cosR - pz3 * sinR;
        wz = px3 * sinR + pz3 * cosR;
        wy = py3;
        baseA = 0.12 + (1 - feastV[i]) * 0.32;
      } else {
        const a = feastU[i] + t * 0.08;
        const rad = feastV[i] * 1.15;
        wx = Math.cos(a) * rad * 1.25;
        wy = Math.sin(a) * rad * 0.78;
        wz = Math.sin(a * 3 + t) * 0.35;
        baseA = 0.22 + 0.36 * Math.abs(Math.sin(feastU[i] * 2 + t));
      }

      const persp = 1.65 / Math.max(0.45, 1.65 - wz);
      const sx = cx + wx * scaleM * 0.62 * persp;
      const sy = cy + wy * scaleM * 0.56 * persp;

      const centerDist = Math.hypot((sx - w * 0.5) / 280, (sy - h * 0.45) / 110);
      const textFade = clamp((centerDist - 0.55) / 0.65, 0.22, 1.0);

      feastPXArr[i] = sx;
      feastPYArr[i] = sy;
      feastRadArr[i] = feastSize[i] * clamp(persp * 0.85, 0.5, 2.2);
      feastAlphaArr[i] = clamp(baseA * persp * 0.68 * textFade * alphaExit, 0.02, 0.86);
    }

    ctx.fillStyle = ink;
    for (let b = 0; b < 8; b++) {
      const lo = b * 0.11;
      const hi = (b + 1) * 0.11;
      ctx.globalAlpha = (lo + hi) * 0.5;
      ctx.beginPath();
      for (let i = 0; i < FEAST_N; i++) {
        const a = feastAlphaArr[i];
        if (a < lo || a >= hi) continue;
        const x = feastPXArr[i];
        const y = feastPYArr[i];
        if (x < -8 || x > w + 8 || y < -8 || y > h + 8) continue;
        const r = feastRadArr[i];
        ctx.moveTo(x + r, y);
        ctx.arc(x, y, r, 0, TAU);
      }
      ctx.fill();
    }
    ctx.globalAlpha = 1;
  };

  const step = (now) => {
    if (!active) return;
    drawFrame(now);
    if (active && (!instantMode && !REDUCE_MOTION.matches || state.finishing)) {
      rafId = requestAnimationFrame(step);
    } else {
      rafId = 0;
    }
  };

  return {
    start() {
      cached.sync();
      if (active) return;
      active = true;
      drawFrame(performance.now());
      if (!instantMode && !REDUCE_MOTION.matches) rafId = requestAnimationFrame(step);
    },
    startBloomExit() {
      state.finaleExitStart = performance.now();
      if (!active) {
        active = true;
        rafId = requestAnimationFrame(step);
      } else if (!rafId) {
        rafId = requestAnimationFrame(step);
      }
    },
    redraw() {
      if (active) drawFrame(performance.now());
    },
    stop() {
      active = false;
      if (rafId) {
        cancelAnimationFrame(rafId);
        rafId = 0;
      }
    },
  };
})();

// ---- Finish & Cinematic Enter Ass ----------------------------------------
function finishWelcome(fromSkip = false) {
  if (state.finishing) return;
  const finaleStatus = $('finale-status');
  const enterBtn = $('btn-enter-ass');
  const skipBtn = $('skip');

  if (!live) {
    state.finishing = true;
    document.body.dataset.finishing = 'true';
    stopEqBars();
    if (!fromSkip && state.chapter === 8) {
      audio.playFinaleResolve();
      feastCtrl.startBloomExit();
    } else {
      audio.setEnabled(false);
    }
    setTimeout(() => {
      finaleStatus.textContent = 'Preview complete — in Ass this opens your browser.';
      finaleStatus.hidden = false;
      delete document.body.dataset.finishing;
      state.finishing = false;
    }, instantMode ? 0 : 480);
    return;
  }
  if (state.locked) {
    location.assign(START_URL);
    return;
  }

  state.finishing = true;
  document.body.dataset.finishing = 'true';
  enterBtn.disabled = true;
  skipBtn.disabled = true;
  stopEqBars();

  if (!fromSkip) {
    audio.playFinaleResolve();
    if (state.chapter === 8) feastCtrl.startBloomExit();
  } else {
    audio.setEnabled(false);
  }

  const submit = () => {
    send('ass.finishWelcome', { open_agents: false }).then(
      (res) => {
        const dest = res && typeof res.redirect === 'string' ? res.redirect : START_URL;
        if (!assTheme.isModal) {
          setTimeout(() => location.assign(dest), 240);
        }
      },
      (reason) => {
        state.finishing = false;
        delete document.body.dataset.finishing;
        enterBtn.disabled = false;
        skipBtn.disabled = false;
        if (String(reason) === 'welcome already completed') {
          state.locked = true;
          location.assign(START_URL);
          return;
        }
        finaleStatus.textContent = `Could not finish: ${String(reason)}`;
        finaleStatus.hidden = false;
      },
    );
  };

  if (instantMode || REDUCE_MOTION.matches || fromSkip) {
    submit();
  } else {
    setTimeout(submit, 120);
  }
}

$('btn-enter-ass').addEventListener('click', async () => {
  await ensureAudioStarted();
  finishWelcome(false);
});

$('skip').addEventListener('click', (e) => {
  e.stopPropagation();
  finishWelcome(true);
});

// ---- 8-Chapter Navigation & Single-Loop Coordinator ----------------------
const chapters = $$('.chapter');
const kNavs = $$('#kubai-rail .k-nav');

function syncChapterLoops() {
  const ch = state.chapter;
  if (ch === 1) overtureCtrl.start();
  else overtureCtrl.stop();

  if (ch === 6 && state.importPhase === 'transfer') importOrbitCtrl.start();
  else importOrbitCtrl.stop();

  if (ch === 7) valuesCtrl.start();
  else valuesCtrl.stop();

  if (ch === 8) feastCtrl.start();
  else feastCtrl.stop();

  syncBackdropForChapter();
}

function goChapter(next) {
  const clamped = Math.max(1, Math.min(8, next));
  state.chapter = clamped;
  document.body.dataset.chapter = String(clamped);

  chapters.forEach((el) => {
    const n = Number(el.dataset.chapter);
    const active = n === clamped;
    el.dataset.active = String(active);
    el.dataset.pos = n < clamped ? 'before' : n > clamped ? 'after' : 'active';
    el.inert = !active;
  });

  kNavs.forEach((btn) => {
    if (Number(btn.dataset.go) === clamped) btn.setAttribute('aria-current', 'step');
    else btn.removeAttribute('aria-current');
  });

  audio.setState({ chapter: clamped });
  syncChapterLoops();
  if (clamped === 2) syncRamsStudioUI();
  if (clamped === 3) maybeRenderVibeThumbnails();
  if (clamped === 6) scanLocalBrowsers(false);
}

for (const btn of kNavs) {
  btn.addEventListener('pointerenter', () => audio.playWoodTick(1.0 + Number(btn.dataset.go) * 0.03));
  btn.addEventListener('click', async () => {
    await ensureAudioStarted();
    audio.playWoodTick(1.05);
    goChapter(Number(btn.dataset.go));
  });
}

document.addEventListener('keydown', async (e) => {
  if (e.metaKey || e.ctrlKey || e.altKey || e.isComposing || e.defaultPrevented) return;
  if (e.target instanceof HTMLInputElement) return;
  if (e.key === 'Escape' && state.chapter === 6 && state.importPhase === 'configure') {
    e.preventDefault();
    setInlineNote('');
    setImportPhase('select');
    return;
  }
  if (e.key === 'ArrowRight') {
    e.preventDefault();
    await ensureAudioStarted();
    if (state.chapter === 7 && state.valStep < 6) setValStep(state.valStep + 1, true);
    else if (state.chapter < 8) {
      audio.playAirMorph(state.chapter % 4);
      goChapter(state.chapter + 1);
    }
  } else if (e.key === 'ArrowLeft') {
    e.preventDefault();
    if (state.chapter === 7 && state.valStep > 1) setValStep(state.valStep - 1, true);
    else if (state.chapter > 1) {
      audio.playWoodTick(0.92);
      goChapter(state.chapter - 1);
    }
  } else if ((e.key === 'Enter' || e.key === ' ') && e.target === document.body) {
    e.preventDefault();
    await ensureAudioStarted();
    if (state.chapter === 1) {
      audio.playOvertureAwaken();
      goChapter(2);
    } else if (state.chapter === 7 && state.valStep < 6) {
      setValStep(state.valStep + 1, true);
    } else if (state.chapter < 8) {
      audio.playAirMorph(state.chapter % 4);
      goChapter(state.chapter + 1);
    } else {
      finishWelcome(false);
    }
  }
});

// ---- Initial Boot & Host IPC Hydration -----------------------------------
function adoptSettingsFromHost(s) {
  if (!s || typeof s !== 'object') return;
  if (s.welcome_completed === true) state.locked = true;
  if (s.tab_layout === 'sidebar' || s.tab_layout === 'top') setLayoutMode(s.tab_layout);
  if (typeof s.spaceGlass === 'boolean') setMaterialGlass(s.spaceGlass);
}

function adoptStartPrefsFromHost(p) {
  if (!p || typeof p !== 'object') return;
  if (typeof p.art_style === 'string' && ART_CATALOG.some((a) => a.id === p.art_style)) {
    state.vibe = p.art_style;
    syncVibeSelection();
    syncBackdropForChapter();
  }
  if (typeof p.spaceGlass === 'boolean') setMaterialGlass(p.spaceGlass);
}

syncAudioUI(state.soundDesired);
applyColorsNow(state.ink, state.ground, { isSystem: state.isSystem, label: state.colorName });
setLayoutMode(state.layout);
setMaterialGlass(state.spaceGlass);
setValStep(state.valStep, false);
goChapter(state.chapter);

if (previewPick) {
  openConfigureBrowser(previewPick);
} else {
  setImportPhase('select');
}
if (previewHover) {
  $('btn-enter-ass').classList.add('is-hover-preview');
}

if (live) {
  assTheme.addWebUIListener('ass-theme-changed', (t) => adoptThemeFromHost(t));
  assTheme.addWebUIListener('ass-settings-changed', adoptSettingsFromHost);
  send('ass.getTheme').then((t) => adoptThemeFromHost(t), () => {});
  send('ass.getSettings').then(adoptSettingsFromHost, () => {});
  send('ass.getStartPrefs').then(adoptStartPrefsFromHost, () => {});
  // Eagerly scan installed browsers so Chapter 6 is instantaneous with zero race
  scanLocalBrowsers(false);
}

OS_DARK.addEventListener('change', () => {
  if (state.isSystem) {
    const dark = OS_DARK.matches;
    applyColorsNow(dark ? '#ffffff' : '#000000', dark ? '#000000' : '#ffffff', {
      isSystem: true,
      label: 'System',
    });
    if (state.chapter === 1) overtureCtrl.redraw();
  }
});

requestAnimationFrame(() => {
  requestAnimationFrame(() => {
    root.classList.remove('is-booting');
  });
});
